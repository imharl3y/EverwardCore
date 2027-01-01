#include "common/WorldSocket.hpp"

#ifdef EVERWARD_NATIVE_TRANSPORT
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <map>
#include <stdexcept>
#include <utility>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

namespace everward {
namespace {
namespace asio = boost::asio;
using Udp = asio::ip::udp;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr std::size_t maxPeers=64;
constexpr std::size_t maxHandshakes=16;
constexpr std::size_t maxRecords=64;
constexpr int datagramMtu=1472;
using Context = std::unique_ptr<SSL_CTX,decltype(&SSL_CTX_free)>;
using Method = std::unique_ptr<BIO_METHOD,decltype(&BIO_meth_free)>;

Context makeContext(std::string const& cert, std::string const& key) {
    ERR_clear_error();
    Context ctx(SSL_CTX_new(DTLS_server_method()),SSL_CTX_free);
    if (!ctx || !SSL_CTX_set_min_proto_version(ctx.get(),DTLS1_2_VERSION) ||
        !SSL_CTX_set_max_proto_version(ctx.get(),DTLS1_2_VERSION))
        throw std::runtime_error("Cannot initialize the DTLS 1.2 server");
    SSL_CTX_set_session_cache_mode(ctx.get(),SSL_SESS_CACHE_OFF);
    SSL_CTX_set_options(ctx.get(),SSL_OP_NO_TICKET | SSL_OP_NO_RENEGOTIATION | SSL_OP_NO_QUERY_MTU);
    SSL_CTX_set_default_passwd_cb(ctx.get(),[](char*,int,int,void*) { return 0; });
    if (SSL_CTX_use_certificate_chain_file(ctx.get(),cert.c_str())!=1 ||
        SSL_CTX_use_PrivateKey_file(ctx.get(),key.c_str(),SSL_FILETYPE_PEM)!=1 ||
        SSL_CTX_check_private_key(ctx.get())!=1)
        throw std::runtime_error("Cannot load matching DTLS server certificate and private key");
    auto leaf=SSL_CTX_get0_certificate(ctx.get());
    if (!leaf || X509_cmp_current_time(X509_get0_notBefore(leaf))>=0 ||
        X509_cmp_current_time(X509_get0_notAfter(leaf))<=0 ||
        X509_check_purpose(leaf,X509_PURPOSE_SSL_SERVER,0)!=1)
        throw std::runtime_error("Invalid or expired DTLS server certificate");
    return ctx;
}

// OpenSSL 3.0 lacks a memory datagram BIO. Give each SSL object its own
// datagram boundary and fixed reply endpoint instead of letting one peer's
// SSL_read pull another peer's packet from the shared socket.
struct Peer {
    Udp::socket& socket;
    Udp::endpoint const endpoint;
    std::span<std::uint8_t const> input;
    Clock::time_point expires=Clock::now()+15s;
    WorldSocket::Handler handler;
    std::unique_ptr<SSL,decltype(&SSL_free)> ssl;

    static Peer& owner(BIO* bio) { return *static_cast<Peer*>(BIO_get_data(bio)); }
    static int read(BIO* bio, char* out, int capacity) {
        BIO_clear_retry_flags(bio);
        auto& packet=owner(bio).input;
        if (packet.empty()) {
            BIO_set_retry_read(bio);
            return -1;
        }
        if (!out || capacity<=0) return -1;
        auto bytes=std::min(packet.size(),static_cast<std::size_t>(capacity));
        std::memcpy(out,packet.data(),bytes);
        packet={};
        return static_cast<int>(bytes);
    }
    static int write(BIO* bio, char const* bytes, int size) {
        BIO_clear_retry_flags(bio);
        if (!bytes || size<=0) return -1;
        auto& peer=owner(bio);
        boost::system::error_code error;
        auto sent=peer.socket.send_to(asio::buffer(bytes,static_cast<std::size_t>(size)),peer.endpoint,0,error);
        return error ? -1 : static_cast<int>(sent);
    }
    static long ctrl(BIO* bio, int action, long, void*) {
        switch (action) {
            case BIO_CTRL_PENDING: return static_cast<long>(owner(bio).input.size());
            case BIO_CTRL_FLUSH:
            case BIO_CTRL_DGRAM_SET_NEXT_TIMEOUT: return 1;
            case BIO_CTRL_DGRAM_GET_MTU_OVERHEAD: return 28;
            case BIO_CTRL_DGRAM_GET_FALLBACK_MTU:
            case BIO_CTRL_DGRAM_GET_MTU:
            case BIO_CTRL_DGRAM_QUERY_MTU: return datagramMtu;
            default: return 0;
        }
    }
    static BIO_METHOD const* method() {
        static auto const method=[] {
            auto index=BIO_get_new_index();
            if (index<0) throw std::runtime_error("Cannot allocate a DTLS BIO type");
            Method m(BIO_meth_new(index|BIO_TYPE_SOURCE_SINK,"Loopback UDP"),BIO_meth_free);
            if (!m || !BIO_meth_set_read(m.get(),read) || !BIO_meth_set_write(m.get(),write) ||
                !BIO_meth_set_ctrl(m.get(),ctrl))
                throw std::runtime_error("Cannot configure a DTLS datagram BIO");
            return m;
        }();
        return method.get();
    }
    Peer(SSL_CTX* context, Udp::socket& transport, Udp::endpoint const& remote)
        : socket(transport), endpoint(remote), ssl(SSL_new(context),SSL_free) {
        if (!ssl || SSL_set_mtu(ssl.get(),datagramMtu)<=0)
            throw std::runtime_error("Cannot initialize DTLS connection");
        auto bio=BIO_new(method());
        if (!bio) throw std::runtime_error("Cannot allocate DTLS datagram BIO");
        BIO_set_data(bio,this);
        BIO_set_init(bio,1);
        SSL_set_bio(ssl.get(),bio,bio);
        SSL_set_accept_state(ssl.get());
    }
    bool send(std::span<std::uint8_t const> reply) {
        if (reply.empty()) return true;
        if (reply.size()>SSL3_RT_MAX_PLAIN_LENGTH) return false;
        ERR_clear_error();
        std::size_t sent{};
        return SSL_write_ex(ssl.get(),reply.data(),reply.size(),&sent)==1 && sent==reply.size();
    }
    bool flush() {
        if (!handler.poll) return true;
        for (int i=0;i<4;++i) {
            auto next=handler.poll();
            if (next.empty()) break;
            if (!send(next)) return false;
        }
        return true;
    }
    bool receive(std::span<std::uint8_t const> packet, WorldSocket::HandlerFactory const& factory) {
        input=packet;
        std::array<std::uint8_t,SSL3_RT_MAX_PLAIN_LENGTH> plain;
        // A single UDP datagram may contain several independent DTLS records.
        for (std::size_t count=0; ; ++count) {
            ERR_clear_error();
            std::size_t bytes{};
            int result=SSL_read_ex(ssl.get(),plain.data(),plain.size(),&bytes);
            if (result!=1) {
                auto error=SSL_get_error(ssl.get(),result);
                if (error!=SSL_ERROR_WANT_READ) {
                    if (error==SSL_ERROR_ZERO_RETURN) SSL_shutdown(ssl.get());
                    return false;
                }
            }
            if (!handler.receive && SSL_is_init_finished(ssl.get())) {
                handler=factory();
                if (!handler.receive) return false;
                expires=Clock::now()+60s;
            }
            // Service acknowledgements and new game requests without waiting
            // for the maintenance timer. flush() has a per-datagram budget.
            if (result!=1) return input.empty() && flush();
            if (!handler.receive || count>=maxRecords) return false;
            expires=Clock::now()+60s;
            if (!send(handler.receive({plain.data(),bytes}))) return false;
        }
    }
};
} // namespace

struct WorldSocket::Impl : std::enable_shared_from_this<Impl> {
    Context context;
    Udp::socket socket;
    asio::steady_timer timer;
    unsigned short const localPort;
    HandlerFactory factory;
    std::map<unsigned short,Peer> peers;
    std::array<std::uint8_t,65536> packet;

    Impl(asio::io_context& io, unsigned short port, std::string const& cert, std::string const& key,
         HandlerFactory onConnect)
        : context(makeContext(cert,key)), socket(asio::make_strand(io),{asio::ip::address_v4::loopback(),port}),
          timer(socket.get_executor()), localPort(socket.local_endpoint().port()), factory(std::move(onConnect)) {
        if (!factory) throw std::invalid_argument("Missing DTLS handler factory");
        socket.non_blocking(true);
    }
    void receive() {
        Udp::endpoint remote;
        boost::system::error_code error;
        auto bytes=socket.receive_from(asio::buffer(packet),remote,0,error);
        if (error || bytes<DTLS1_RT_HEADER_LENGTH ||
            remote.address()!=asio::ip::address_v4::loopback() || !remote.port()) return;
        auto port=remote.port();
        try {
            auto it=peers.find(port);
            if (it==peers.end()) {
                // Empty packets and unrelated local traffic cannot start a
                // handshake. Let OpenSSL validate all handshake contents.
                if (packet[0]!=SSL3_RT_HANDSHAKE || peers.size()>=maxPeers) return;
                auto pending=std::count_if(peers.begin(),peers.end(),[](auto const& entry) {
                    return !SSL_is_init_finished(entry.second.ssl.get());
                });
                if (static_cast<std::size_t>(pending)>=maxHandshakes) return;
                it=peers.try_emplace(port,context.get(),socket,remote).first;
            }
            if (!it->second.receive({packet.data(),bytes},factory)) peers.erase(it);
        } catch (std::exception const&) {
            peers.erase(port);
        }
    }
    void listen() {
        // Wait without borrowing member buffers, so disposing an idle server
        // releases its socket immediately even when the context has stopped.
        socket.async_wait(Udp::socket::wait_read,[weak=weak_from_this()](boost::system::error_code ec) {
            if (auto self=weak.lock(); self && !ec) {
                self->receive();
                self->listen();
            }
        });
    }
    void maintain() {
        // Deliver world changes even when a client has no input to send.
        timer.expires_after(10ms);
        timer.async_wait([weak=weak_from_this()](boost::system::error_code ec) {
            if (auto self=weak.lock(); self && !ec) {
                auto now=Clock::now();
                for (auto it=self->peers.begin();it!=self->peers.end();) {
                    auto& peer=it->second;
                    bool keep=false;
                    try {
                        ERR_clear_error();
                        keep=now<peer.expires && DTLSv1_handle_timeout(peer.ssl.get())>=0 && peer.flush();
                    } catch (std::exception const&) {
                        // A failed association must not stop other world sessions.
                    }
                    if (keep) ++it;
                    else it=self->peers.erase(it);
                }
                self->maintain();
            }
        });
    }
};

WorldSocket::WorldSocket(asio::io_context& io, unsigned short port, std::string const& cert,
                         std::string const& key, HandlerFactory onConnect)
    : impl_(std::make_shared<Impl>(io,port,cert,key,std::move(onConnect))) {
    impl_->listen();
    impl_->maintain();
}
WorldSocket::~WorldSocket()=default;
unsigned short WorldSocket::port() const { return impl_->localPort; }
} // namespace everward
#endif
