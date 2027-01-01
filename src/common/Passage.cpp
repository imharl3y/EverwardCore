#include "common/Passage.hpp"

#ifdef EVERWARD_NATIVE_TRANSPORT
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <future>
#include <map>
#include <functional>
#include <mutex>
#include <set>
#include <span>
#include <stdexcept>
#include <thread>
#include <vector>

#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

namespace everward {
namespace {
namespace asio=boost::asio;
namespace ssl=asio::ssl;
using Tcp=asio::ip::tcp;
using Udp=asio::ip::udp;
using Secure=ssl::stream<Tcp::socket>;
using Clock=std::chrono::steady_clock;
using Error=boost::system::error_code;
using Bytes=std::vector<std::uint8_t>;
using namespace std::chrono_literals;
using asio::awaitable;
using asio::use_awaitable;

// What travels inside the TLS connection: kind, number, length, content.
// The number names a web connection, or the game's own port for datagrams.
enum class Kind : std::uint8_t { hello=1, admitted, refused, connect, data, closed, datagram, alive };
constexpr std::size_t headSize=5,chunk=16384,helloLimit=2400;
constexpr std::size_t queueLimit=512*1024;     // above it datagrams are dropped, as a network does
constexpr std::size_t maxStreams=64,maxPorts=8;
constexpr std::string_view version="EVERWARD-PASSAGE-1";

// Before anybody has signed in.
constexpr std::size_t maxStrangers=16,maxStrangersEach=4;
constexpr auto strangerTime=10s;
constexpr int maxFailures=5;
constexpr auto failureTime=10min;
constexpr int maxArrivals=30; // connections from one address in a minute
constexpr std::size_t maxRemembered=256;
constexpr auto silence=20s;

void wipe(std::string& text) {
    text.resize(text.capacity()); // also what a move left behind
    OPENSSL_cleanse(text.data(),text.size());
    text.clear();
}
void wipe(Bytes& bytes) {
    OPENSSL_cleanse(bytes.data(),bytes.size());
    bytes.clear();
}

bool home(asio::ip::address const& address) {
    if (!address.is_v4()) return false;
    auto v=address.to_v4().to_uint();
    return v>>24==10 || v>>24==127 || v>>20==0xac1 || v>>16==0xc0a8 || v>>16==0xa9fe;
}

std::string digest(X509 const* certificate) {
    std::array<unsigned char,EVP_MAX_MD_SIZE> bytes;
    unsigned size{};
    if (!certificate || X509_digest(certificate,EVP_sha256(),bytes.data(),&size)!=1)
        throw std::runtime_error("Cannot read the certificate");
    std::string text;
    for (unsigned i=0;i<size;++i) {
        constexpr char digits[]="0123456789abcdef";
        text+=digits[bytes[i]>>4];
        text+=digits[bytes[i]&15];
    }
    return text;
}

Bytes frame(Kind kind,unsigned number,std::span<std::uint8_t const> content={}) {
    Bytes out;
    out.reserve(headSize+content.size());
    out.push_back(static_cast<std::uint8_t>(kind));
    out.push_back(static_cast<std::uint8_t>(number>>8)); out.push_back(static_cast<std::uint8_t>(number));
    out.push_back(static_cast<std::uint8_t>(content.size()>>8)); out.push_back(static_cast<std::uint8_t>(content.size()));
    out.insert(out.end(),content.begin(),content.end());
    return out;
}

// One TLS connection and everything that goes through it, on either side.
// All of it runs on the one thread of its io_context.
struct Tunnel : std::enable_shared_from_this<Tunnel> {
    // A web connection of the game. What waits here has left the tunnel.
    struct Stream {
        Tcp::socket socket;
        std::deque<Bytes> out{};
        std::size_t waiting{};
        bool writing{},ending{};
        explicit Stream(Tcp::socket s) : socket(std::move(s)) {}
    };
    Secure secure;
    asio::steady_timer watch;
    std::deque<Bytes> out{};
    std::size_t waiting{};
    bool writing{};
    std::atomic<bool> gone{};
    // What may wait for one web connection. Requests are small, and the web
    // server takes up to 1 MiB. Answers to the game may be larger.
    std::size_t streamLimit=2*1024*1024;
    Clock::time_point heard=Clock::now();
    std::map<unsigned,std::shared_ptr<Stream>> streams{};
    std::function<void(unsigned)> opened{};                                // the other side asks for a web connection
    std::function<void(unsigned,std::span<std::uint8_t const>)> packet{};  // a datagram came out
    std::function<void()> ended{};

    explicit Tunnel(Secure s) : secure(std::move(s)),watch(secure.get_executor()) {}

    void close() {
        if (gone.exchange(true)) return;
        Error ignored;
        watch.cancel(ignored);
        secure.lowest_layer().close(ignored);
        for (auto& [id,s]:streams) s->socket.close(ignored);
        streams.clear();
        if (ended) ended();
        opened={}; packet={}; ended={};
    }
    void send(Bytes bytes) {
        if (gone) return;
        waiting+=bytes.size();
        out.push_back(std::move(bytes));
        if (!writing) { writing=true; flush(); }
    }
    void flush() {
        asio::async_write(secure,asio::buffer(out.front()),[self=shared_from_this()](Error error,std::size_t) {
            if (self->gone) return;
            if (error) return self->close();
            self->waiting-=self->out.front().size();
            self->out.pop_front();
            if (self->out.empty()) self->writing=false;
            else self->flush();
        });
    }
    void drop(unsigned id,bool tell) {
        auto it=streams.find(id);
        if (it==streams.end()) return;
        Error ignored;
        it->second->socket.close(ignored);
        streams.erase(it);
        if (tell) send(frame(Kind::closed,id));
    }
    // Reads on only after the last piece has left, so a fast side waits for a slow one.
    void carry(unsigned id,Tcp::socket socket) {
        auto stream=std::make_shared<Stream>(std::move(socket));
        Error ignored;
        stream->socket.set_option(Tcp::no_delay(true),ignored);
        streams.insert_or_assign(id,stream);
        asio::co_spawn(secure.get_executor(),[](std::shared_ptr<Tunnel> self,std::shared_ptr<Stream> from,unsigned number)->awaitable<void> {
            Bytes buffer(chunk);
            auto same=[&]{ auto it=self->streams.find(number); return !self->gone && it!=self->streams.end() && it->second==from; };
            try {
                while (same()) {
                    auto size=co_await from->socket.async_read_some(asio::buffer(buffer),use_awaitable);
                    if (!same()) co_return;
                    self->send(frame(Kind::data,number,{buffer.data(),size}));
                    asio::steady_timer pause(co_await asio::this_coro::executor);
                    while (self->waiting>queueLimit/2 && same()) {
                        pause.expires_after(2ms);
                        co_await pause.async_wait(use_awaitable);
                    }
                }
            } catch (std::exception const&) {}
            if (same()) self->drop(number,true);
        }(shared_from_this(),stream,id),asio::detached);
    }
    void deliver(unsigned id,std::span<std::uint8_t const> content) {
        auto it=streams.find(id);
        if (it==streams.end() || it->second->ending) return; // it closed meanwhile
        auto& s=*it->second;
        if (s.waiting+content.size()>streamLimit) return drop(id,true);
        s.waiting+=content.size();
        s.out.emplace_back(content.begin(),content.end());
        if (!s.writing) { s.writing=true; pour(id,it->second); }
    }
    void pour(unsigned id,std::shared_ptr<Stream> s) {
        auto& next=s->out.front();
        asio::async_write(s->socket,asio::buffer(next),[self=shared_from_this(),id,s](Error error,std::size_t) {
            auto it=self->streams.find(id);
            if (self->gone || it==self->streams.end() || it->second!=s) return;
            if (error) return self->drop(id,true);
            s->waiting-=s->out.front().size();
            s->out.pop_front();
            if (!s->out.empty()) return self->pour(id,s);
            s->writing=false;
            if (s->ending) self->drop(id,false);
        });
    }
    void finish(unsigned id) {
        auto it=streams.find(id);
        if (it==streams.end()) return;
        if (it->second->writing) it->second->ending=true;
        else drop(id,false);
    }
    void datagram(unsigned port,std::span<std::uint8_t const> content) {
        if (waiting<queueLimit) send(frame(Kind::datagram,port,content));
    }
    struct Frame { Kind kind{}; unsigned number{}; Bytes content{}; };
    awaitable<Frame> read(std::size_t limit) {
        std::array<std::uint8_t,headSize> head;
        co_await asio::async_read(secure,asio::buffer(head),use_awaitable);
        Frame f{static_cast<Kind>(head[0]),static_cast<unsigned>(head[1]<<8|head[2])};
        auto size=static_cast<std::size_t>(head[3]<<8|head[4]);
        if (size>limit) throw std::runtime_error("Frame too long");
        f.content.resize(size);
        if (size) co_await asio::async_read(secure,asio::buffer(f.content),use_awaitable);
        heard=Clock::now();
        co_return f;
    }
    // After the sign-in, until either side goes.
    awaitable<void> run() {
        auto self=shared_from_this();
        asio::co_spawn(secure.get_executor(),[](std::shared_ptr<Tunnel> t)->awaitable<void> {
            try {
                while (!t->gone) {
                    t->watch.expires_after(5s);
                    co_await t->watch.async_wait(use_awaitable);
                    if (Clock::now()-t->heard>silence) break;
                    t->send(frame(Kind::alive,0));
                }
            } catch (std::exception const&) {}
            t->close();
        }(self),asio::detached);
        try {
            while (!gone) {
                auto f=co_await read(65535);
                if (f.kind==Kind::data) deliver(f.number,f.content);
                else if (f.kind==Kind::closed) finish(f.number);
                else if (f.kind==Kind::datagram && packet) packet(f.number,f.content);
                else if (f.kind==Kind::connect && opened) {
                    if (streams.contains(f.number) || streams.size()>=maxStreams) throw std::runtime_error("Too many connections");
                    opened(f.number);
                } else if (f.kind!=Kind::alive) throw std::runtime_error("Unexpected frame");
            }
        } catch (std::exception const&) {}
        close();
    }
};

// Hello: four texts, each with a length of two bytes.
Bytes introduce(std::array<std::string_view,4> texts) {
    Bytes out;
    std::size_t size{};
    for (auto text:texts) size+=text.size()+2;
    out.reserve(size); // never moved, so no copy of the password stays behind
    for (auto text:texts) {
        out.push_back(static_cast<std::uint8_t>(text.size()>>8));
        out.push_back(static_cast<std::uint8_t>(text.size()));
        out.insert(out.end(),text.begin(),text.end());
    }
    return out;
}
std::array<std::string,4> introduced(Bytes const& bytes) {
    std::array<std::string,4> texts;
    std::size_t at{};
    for (auto& text:texts) {
        if (bytes.size()-at<2) throw std::runtime_error("Short hello");
        auto size=static_cast<std::size_t>(bytes[at]<<8|bytes[at+1]);
        at+=2;
        if (bytes.size()-at<size) throw std::runtime_error("Short hello");
        text.assign(bytes.begin()+static_cast<std::ptrdiff_t>(at),bytes.begin()+static_cast<std::ptrdiff_t>(at+size));
        at+=size;
    }
    if (at!=bytes.size()) throw std::runtime_error("Long hello");
    return texts;
}

void restrict(ssl::context& tls) {
    if (SSL_CTX_set_min_proto_version(tls.native_handle(),TLS1_3_VERSION)!=1)
        throw std::runtime_error("TLS 1.3 is not available");
    // One sign-in per connection: nothing to resume, no early data.
    SSL_CTX_set_session_cache_mode(tls.native_handle(),SSL_SESS_CACHE_OFF);
    SSL_CTX_set_num_tickets(tls.native_handle(),0);
}
} // namespace

bool homeAddress(std::string const& ip) {
    Error error;
    auto address=asio::ip::make_address_v4(ip,error);
    return !error && home(address);
}

Guest::~Guest() { wipe(password); }

// ---- the world's computer

struct GuestLine::State {
    std::mutex lock;
    std::function<void(unsigned short,unsigned short)> admit; // on the gate's thread
    std::function<void(bool)> over;                           // true: refused
    std::atomic<bool> alive{true};
};
GuestLine::GuestLine() : state_(std::make_shared<State>()) {}
GuestLine::~GuestLine() { end(); }
void GuestLine::admit(unsigned short https,unsigned short world) {
    std::scoped_lock hold(state_->lock);
    if (state_->admit) state_->admit(https,world);
}
void GuestLine::refuse() {
    std::scoped_lock hold(state_->lock);
    if (state_->over) std::exchange(state_->over,{})(true);
    state_->admit={};
}
void GuestLine::end() {
    std::scoped_lock hold(state_->lock);
    if (state_->over) std::exchange(state_->over,{})(false);
    state_->admit={};
}
bool GuestLine::open() const { return state_->alive; }

struct Gate::Impl {
    Options options;
    std::string print;
    std::mutex lock;            // between the gate's thread and the world's
    std::optional<Guest> waiting;
    // Only the gate's thread from here. Before `io`, which ends last of all
    // those who still count in them.
    bool deciding{};            // somebody's password is being checked
    std::size_t playing{};
    std::set<std::shared_ptr<Tunnel>> tunnels{};

    struct Caller {
        std::size_t strangers{};
        int failures{},arrivals{};
        Clock::time_point firstFailure{},firstArrival{};
    };
    std::map<std::uint32_t,Caller> callers;
    std::size_t strangers{};

    asio::io_context io{1};
    ssl::context tls{ssl::context::tls_server};
    Tcp::acceptor acceptor{io};
    std::thread thread;

    explicit Impl(Options const& o) : options(o) {
        Error error;
        auto address=asio::ip::make_address_v4(o.address,error);
        // Never "all networks of this computer".
        if (error || !home(address)) throw std::invalid_argument("The gate needs one home network address of this computer");
        if (!o.guests) throw std::invalid_argument("The gate needs a place for a guest");
        restrict(tls);
        tls.set_password_callback([](std::size_t,ssl::context::password_purpose){ return std::string{}; });
        tls.use_certificate_chain_file(o.chain.string());
        tls.use_private_key_file(o.key.string(),ssl::context::pem);
        if (SSL_CTX_check_private_key(tls.native_handle())!=1) throw std::runtime_error("Invalid gate certificate and key");
        print=digest(SSL_CTX_get0_certificate(tls.native_handle()));
        acceptor.open(Tcp::v4());
#ifdef _WIN32
        // No other program may share the port.
        acceptor.set_option(asio::detail::socket_option::boolean<SOL_SOCKET,SO_EXCLUSIVEADDRUSE>(true));
#endif
        acceptor.bind({address,o.port});
        acceptor.listen(16);
    }
    void start() {
        asio::co_spawn(io,accept(),asio::detached);
        thread=std::thread([this]{
            for (;;) try { io.run(); return; } catch (std::exception const&) {} // one connection's trouble is its own
        });
    }
    ~Impl() {
        asio::post(io,[this]{
            Error ignored;
            acceptor.close(ignored);
            for (auto all=std::exchange(tunnels,{});auto const& t:all) t->close();
            io.stop();
        });
        if (thread.joinable()) thread.join();
        waiting.reset();
    }

    // Whether this address may knock now. Forgets what is long past.
    bool welcome(std::uint32_t who) {
        auto now=Clock::now();
        std::erase_if(callers,[&](auto const& c) {
            return !c.second.strangers && now-c.second.firstArrival>1min && (!c.second.failures || now-c.second.firstFailure>failureTime);
        });
        if (!callers.contains(who) && callers.size()>=maxRemembered) return false;
        auto& c=callers[who];
        if (now-c.firstArrival>1min) { c.firstArrival=now; c.arrivals=0; }
        if (now-c.firstFailure>failureTime) c.failures=0;
        return ++c.arrivals<=maxArrivals && c.failures<maxFailures && c.strangers<maxStrangersEach && strangers<maxStrangers;
    }
    void failed(std::uint32_t who) {
        auto& c=callers[who];
        if (!c.failures++) c.firstFailure=Clock::now();
    }

    awaitable<void> accept() {
        for (;;) {
            Error error;
            Tcp::endpoint from;
            auto socket=co_await acceptor.async_accept(from,asio::redirect_error(use_awaitable,error));
            if (!acceptor.is_open()) co_return;
            if (error) {
                // Out of handles, for example. Do not spin.
                asio::steady_timer pause(io,100ms);
                co_await pause.async_wait(asio::redirect_error(use_awaitable,error));
                continue;
            }
            if (!home(from.address()) || !welcome(from.address().to_v4().to_uint())) continue; // closes it
            asio::co_spawn(io,serve(std::make_shared<Tunnel>(Secure(std::move(socket),tls)),from.address().to_v4().to_uint()),asio::detached);
        }
    }

    awaitable<void> serve(std::shared_ptr<Tunnel> tunnel,std::uint32_t who) {
        struct Stranger {
            Impl& gate; std::uint32_t who; bool counted{true};
            Stranger(Impl& g,std::uint32_t w) : gate(g),who(w) { ++gate.strangers; ++gate.callers[who].strangers; }
            void known() {
                if (!std::exchange(counted,false)) return;
                --gate.strangers;
                --gate.callers[who].strangers;
            }
            ~Stranger() { known(); }
        } stranger(*this,who);
        struct Listed {
            Impl& gate; std::shared_ptr<Tunnel> tunnel;
            ~Listed() { gate.tunnels.erase(tunnel); tunnel->close(); }
        } listed{*this,tunnel};
        tunnels.insert(tunnel);
        asio::steady_timer limit(io,strangerTime);
        limit.async_wait([weak=std::weak_ptr(tunnel)](Error error) {
            if (auto t=weak.lock(); t && !error) t->close();
        });
        try {
            Error ignored;
            tunnel->secure.next_layer().set_option(Tcp::no_delay(true),ignored);
            co_await tunnel->secure.async_handshake(ssl::stream_base::server,use_awaitable);
            auto hello=co_await tunnel->read(helloLimit);
            if (hello.kind!=Kind::hello) co_return;
            Guest guest;
            {
                auto texts=introduced(hello.content);
                wipe(hello.content);
                guest.name=std::move(texts[1]);
                guest.password=std::move(texts[2]);
                guest.steamId=std::move(texts[3]);
                wipe(texts[2]);
                if (texts[0]!=version) co_return;
            }
            bool sound=!guest.name.empty() && guest.name.size()<=64 && !guest.password.empty() && guest.steamId.size()==17 &&
                std::ranges::all_of(guest.steamId,[](char c){ return c>='0' && c<='9'; });
            // One password at a time, whoever asks. The others wait, within their ten seconds.
            asio::steady_timer pause(io);
            while (sound && deciding) {
                pause.expires_after(50ms);
                co_await pause.async_wait(use_awaitable);
                if (tunnel->gone) co_return;
            }
            // Several may have waited together while one of them failed again and again.
            if (!sound || playing>=options.guests || callers[who].failures>=maxFailures) {
                co_await turnAway(tunnel,sound && playing>=options.guests ? 1 : 0);
                co_return;
            }
            struct Deciding { bool& on; explicit Deciding(bool& b) : on(b) { on=true; } ~Deciding(){ on=false; } };
            std::pair<unsigned short,unsigned short> ports{};
            auto line=std::make_unique<GuestLine>();
            auto state=line->state_;
            struct Dead { std::shared_ptr<GuestLine::State> s; ~Dead(){ s->alive=false; } } dead{state};
            {
                Deciding now(deciding);
                // The world answers in its own time: its check and writes may take a while.
                limit.expires_after(30s);
                limit.async_wait([weak=std::weak_ptr(tunnel)](Error error) {
                    if (auto t=weak.lock(); t && !error) t->close();
                });
                enum class Answer { none, yes, no };
                auto answer=std::make_shared<Answer>(Answer::none);
                auto given=std::make_shared<std::pair<unsigned short,unsigned short>>();
                {
                    std::scoped_lock hold(state->lock);
                    state->admit=[this,answer,given](unsigned short https,unsigned short world) {
                        asio::post(io,[answer,given,https,world]{ if (*answer==Answer::none) { *given={https,world}; *answer=Answer::yes; } });
                    };
                    state->over=[this,answer,weak=std::weak_ptr(tunnel)](bool) {
                        asio::post(io,[answer,weak] {
                            if (*answer==Answer::none) *answer=Answer::no;
                            else if (auto t=weak.lock()) t->close();
                        });
                    };
                }
                guest.line=std::move(line);
                {
                    std::scoped_lock hold(lock);
                    waiting=std::move(guest);
                }
                while (*answer==Answer::none && !tunnel->gone) {
                    pause.expires_after(20ms);
                    co_await pause.async_wait(use_awaitable);
                }
                // Nobody took them in time, or they hung up: take it back.
                std::optional<Guest> taken;
                {
                    std::scoped_lock hold(lock);
                    if (waiting && waiting->line && waiting->line->state_==state) taken=std::exchange(waiting,std::nullopt);
                }
                // A caller who hangs up while the password is being checked
                // counts as a failure, or hanging up would hide the guesses.
                if (*answer!=Answer::yes) failed(who);
                if (*answer==Answer::no && !tunnel->gone) {
                    pause.expires_after(1s); // and nobody else is asked meanwhile
                    co_await pause.async_wait(use_awaitable);
                }
                if (tunnel->gone) co_return;
                if (*answer!=Answer::yes) {
                    co_await turnAway(tunnel,0);
                    co_return;
                }
                ports=*given;
            }
            limit.cancel();
            stranger.known();
            struct Seat { std::size_t& n; explicit Seat(std::size_t& c) : n(c) { ++n; } ~Seat(){ --n; } } seat(playing);
            connect(*tunnel,ports);
            std::array<std::uint8_t,2> world{static_cast<std::uint8_t>(ports.second>>8),static_cast<std::uint8_t>(ports.second)};
            tunnel->send(frame(Kind::admitted,0,world));
            co_await tunnel->run();
        } catch (std::exception const&) {}
    }
    awaitable<void> turnAway(std::shared_ptr<Tunnel> tunnel,unsigned why) {
        auto bytes=frame(Kind::refused,why);
        co_await asio::async_write(tunnel->secure,asio::buffer(bytes),use_awaitable);
        // Let it arrive before the connection closes.
        asio::steady_timer pause(io,100ms);
        co_await pause.async_wait(use_awaitable);
    }

    // From here a guest reaches these two ports of this computer and nothing else.
    void connect(Tunnel& tunnel,std::pair<unsigned short,unsigned short> ports) {
        auto weak=std::weak_ptr(tunnel.shared_from_this());
        tunnel.opened=[this,weak,port=ports.first](unsigned id) {
            auto self=weak.lock();
            if (!self) return;
            // Connecting to this computer does not wait, and the world always listens.
            Tcp::socket socket(io);
            Error error;
            socket.connect({asio::ip::address_v4::loopback(),port},error);
            if (error) self->send(frame(Kind::closed,id));
            else self->carry(id,std::move(socket));
        };
        // One socket for each port the game uses, as the world tells its connections apart by them.
        struct Port {
            Udp::socket socket;
            Clock::time_point used{Clock::now()};
            explicit Port(Udp::socket s) : socket(std::move(s)) {}
        };
        auto all=std::make_shared<std::map<unsigned,std::shared_ptr<Port>>>();
        tunnel.packet=[this,weak,all,port=ports.second](unsigned from,std::span<std::uint8_t const> content) {
            Error error;
            auto& entry=(*all)[from];
            if (!entry) {
                if (all->size()>maxPorts) {
                    auto oldest=all->end();
                    for (auto it=all->begin();it!=all->end();++it)
                        if (it->second && (oldest==all->end() || it->second->used<oldest->second->used)) oldest=it;
                    oldest->second->socket.close(error);
                    all->erase(oldest);
                }
                Udp::socket socket(io);
                socket.open(Udp::v4(),error);
                if (!error) socket.bind({asio::ip::address_v4::loopback(),0},error);
                if (!error) socket.connect({asio::ip::address_v4::loopback(),port},error);
                if (error) { all->erase(from); return; }
                entry=std::make_shared<Port>(std::move(socket));
                asio::co_spawn(io,[](std::weak_ptr<Tunnel> to,std::shared_ptr<Port> own,unsigned number)->awaitable<void> {
                    Bytes buffer(65536);
                    try {
                        for (;;) {
                            Error trouble;
                            auto size=co_await own->socket.async_receive(asio::buffer(buffer),asio::redirect_error(use_awaitable,trouble));
                            if (!own->socket.is_open()) co_return;
                            auto t=to.lock();
                            if (!t || t->gone) co_return;
                            if (trouble==asio::error::connection_refused || trouble==asio::error::connection_reset) continue;
                            if (trouble) co_return;
                            if (size<=65535) t->datagram(number,{buffer.data(),size});
                        }
                    } catch (std::exception const&) {}
                }(weak,entry,from),asio::detached);
            }
            entry->used=Clock::now();
            entry->socket.send(asio::buffer(content.data(),content.size()),0,error);
        };
        tunnel.ended=[all] {
            Error ignored;
            for (auto& [port,p]:*all) if (p) p->socket.close(ignored);
            all->clear();
        };
    }
};

Gate::Gate(Options const& options) : impl_(std::make_unique<Impl>(options)) { impl_->start(); }
Gate::~Gate()=default;
unsigned short Gate::port() const { return impl_->acceptor.local_endpoint().port(); }
std::string Gate::fingerprint() const { return impl_->print; }
std::optional<Guest> Gate::next() {
    std::scoped_lock hold(impl_->lock);
    return std::exchange(impl_->waiting,std::nullopt);
}

// ---- the player's computer

struct Passage::Impl {
    asio::io_context io{1};
    ssl::context tls{ssl::context::tls_client};
    Tcp::acceptor web{io};
    Udp::socket world{io};
    std::shared_ptr<Tunnel> tunnel;
    Bytes buffer=Bytes(65536);
    Udp::endpoint from;
    unsigned next{};
    asio::ip::address_v4 local;
    unsigned short httpsPort{},worldPort{};
    std::thread thread;

    Impl(Options const& o,std::string const& name,std::string& password) {
        struct Erase { std::string& text; ~Erase(){ wipe(text); } } erase{password};
        Error error;
        auto address=asio::ip::make_address_v4(o.address,error);
        if (error || !home(address)) throw std::invalid_argument("This is not an address of a home network");
        local=asio::ip::make_address_v4(o.local,error);
        if (error || !local.is_loopback()) throw std::invalid_argument("The game's side is for this computer only");
        if (o.fingerprint.size()!=64) throw std::invalid_argument("The fingerprint has 64 characters");
        if (name.size()>64 || password.empty() || password.size()>2048) throw std::runtime_error("Sign-in denied");
        restrict(tls);
        // Not trusted for being signed by somebody, but for being this one certificate.
        // The password goes out only after the handshake, and so after this check.
        tls.set_verify_mode(ssl::verify_peer);
        tunnel=std::make_shared<Tunnel>(Secure(io,tls));
        tunnel->streamLimit=64*1024*1024;
        tunnel->secure.set_verify_callback([wanted=o.fingerprint](bool,ssl::verify_context& context) {
            auto store=context.native_handle();
            if (X509_STORE_CTX_get_error_depth(store)!=0) return true; // the chain says nothing here
            auto shown=digest(X509_STORE_CTX_get0_cert(store));
            bool same=CRYPTO_memcmp(shown.data(),wanted.data(),wanted.size())==0;
            if (same) X509_STORE_CTX_set_error(store,X509_V_OK);
            return same;
        });
        auto done=std::make_shared<std::promise<void>>();
        auto result=done->get_future();
        asio::co_spawn(io,enter({address,o.port},introduce({version,name,password,o.steamId}),done),asio::detached);
        thread=std::thread([this]{
            for (;;) try { io.run(); return; } catch (std::exception const&) {}
        });
        try { result.get(); }
        catch (...) { stop(); throw; }
    }
    ~Impl() { stop(); }
    void stop() {
        if (!thread.joinable()) return;
        asio::post(io,[this]{ tunnel->close(); io.stop(); });
        thread.join();
    }

    awaitable<void> enter(Tcp::endpoint to,Bytes content,std::shared_ptr<std::promise<void>> done) {
        std::string reason="The world's computer does not answer. Is the world open to the home network?";
        asio::steady_timer limit(io,45s);
        limit.async_wait([t=tunnel](Error error){ if (!error) t->close(); });
        try {
            {
                struct Erase { Bytes& b; ~Erase(){ wipe(b); } } erase{content};
                co_await tunnel->secure.next_layer().async_connect(to,use_awaitable);
                tunnel->secure.next_layer().set_option(Tcp::no_delay(true));
                reason="This is not the world you were given the fingerprint of. Nothing was sent to it.";
                co_await tunnel->secure.async_handshake(ssl::stream_base::client,use_awaitable);
                reason="The world's computer ended the connection.";
                auto hello=frame(Kind::hello,0,content);
                Erase also{hello};
                co_await asio::async_write(tunnel->secure,asio::buffer(hello),use_awaitable);
            }
            auto answer=co_await tunnel->read(64);
            if (answer.kind==Kind::refused) {
                reason=answer.number==1 ? "The world has no free place" : "Sign-in denied";
                throw std::runtime_error(reason);
            }
            if (answer.kind!=Kind::admitted || answer.content.size()!=2) throw std::runtime_error(reason);
            worldPort=static_cast<unsigned short>(answer.content[0]<<8|answer.content[1]);
            // The game is told this number by the world, so it has to be the same one here.
            reason="Port "+std::to_string(worldPort)+" is taken by another program on this computer. Try again.";
            world.open(Udp::v4());
            world.bind({local,worldPort});
            web.open(Tcp::v4());
            web.bind({local,0});
            web.listen();
            httpsPort=web.local_endpoint().port();
            tunnel->packet=[this](unsigned port,std::span<std::uint8_t const> bytes) {
                Error ignored;
                world.send_to(asio::buffer(bytes.data(),bytes.size()),
                              {local,static_cast<unsigned short>(port)},0,ignored);
            };
            tunnel->ended=[this]{ Error ignored; web.close(ignored); world.close(ignored); };
            asio::co_spawn(io,browse(),asio::detached);
            asio::co_spawn(io,listen(),asio::detached);
            limit.cancel();
            done->set_value();
        } catch (std::exception const&) {
            limit.cancel();
            tunnel->close();
            done->set_exception(std::make_exception_ptr(std::runtime_error(reason)));
            co_return;
        }
        co_await tunnel->run();
    }
    awaitable<void> browse() {
        while (web.is_open() && !tunnel->gone) {
            Error error;
            auto socket=co_await web.async_accept(asio::redirect_error(use_awaitable,error));
            if (error) {
                if (!web.is_open()) co_return;
                asio::steady_timer pause(io,20ms);
                co_await pause.async_wait(asio::redirect_error(use_awaitable,error));
                continue;
            }
            if (tunnel->streams.size()>=maxStreams) continue; // closes it
            do next=next%65535+1; while (tunnel->streams.contains(next));
            tunnel->send(frame(Kind::connect,next));
            tunnel->carry(next,std::move(socket));
        }
    }
    awaitable<void> listen() {
        while (world.is_open() && !tunnel->gone) {
            Error error;
            auto size=co_await world.async_receive_from(asio::buffer(buffer),from,asio::redirect_error(use_awaitable,error));
            // Windows reports here that an earlier packet found nobody.
            if (!error && from.address().is_loopback() && size<=65535) tunnel->datagram(from.port(),{buffer.data(),size});
        }
    }
};

Passage::Passage(Options const& options,std::string const& name,std::string& password)
    : impl_(std::make_unique<Impl>(options,name,password)) {}
Passage::~Passage()=default;
unsigned short Passage::httpsPort() const { return impl_->httpsPort; }
unsigned short Passage::worldPort() const { return impl_->worldPort; }
bool Passage::open() const { return !impl_->tunnel->gone; }
} // namespace everward
#endif
