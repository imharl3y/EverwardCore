// Optional local network build. Define EVERWARD_NATIVE_TRANSPORT and supply
// Boost headers, OpenSSL 3 headers and the SSL and Crypto libraries. The
// regular CLI build remains usable without the network dependencies.
#ifdef EVERWARD_NATIVE_TRANSPORT
#include "game/NativeTransport.hpp"
#include "game/GameplaySettings.hpp"
#include "common/CarrierSession.hpp"
#include "common/WorldSocket.hpp"

#include <chrono>
#include <csignal>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/ssl.hpp>
#include <openssl/evp.h>

namespace everward {
namespace {
namespace asio=boost::asio;
namespace ssl=asio::ssl;
namespace beast=boost::beast;
namespace http=beast::http;
using tcp=asio::ip::tcp;
using Error=boost::system::error_code;
using namespace std::chrono_literals;

// Match the existing host's cache identifier. It has no role in authentication.
std::string contentTag(std::string_view body) {
    constexpr char digits[]="0123456789abcdef";
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned size{};
    if (EVP_Digest(body.data(),body.size(),digest,&size,EVP_md5(),nullptr)!=1 || size!=16)
        return {};
    std::string tag(1,'"');
    for (unsigned i=0;i<size;++i) {
        tag+=digits[digest[i]>>4];
        tag+=digits[digest[i]&15];
    }
    return tag+'"';
}

// Each listener belongs to a single world session. Build both responses
// once from the same startup decision as the native settlement directory.
struct ConfigurationCache {
    struct Document {
        std::string body;
        std::string tag=contentTag(body);
    };
    Document product;
    Document empty{"{}"};
    bool selector;
    bool reported{};

    explicit ConfigurationCache(StorageReadiness storage)
        : product{gameplaySettings({},storage)},selector(storage.enabled()) {}

    static void publish(Document doc,http::request<http::string_body> const& request,
                        http::response<http::string_body>& response) {
        if (doc.tag.empty()) {
            response.result(http::status::internal_server_error);
            return;
        }
        response.set(http::field::etag,doc.tag);
        response.set(http::field::last_modified,"Wed, 01 Jan 2020 00:00:00 GMT");
        response.set(http::field::accept_ranges,"bytes");
        // This decision may differ on the next login even at the same URL.
        response.set(http::field::cache_control,"private, no-cache, must-revalidate");
        std::string condition;
        auto [it,end]=request.equal_range(http::field::if_none_match);
        for (;it!=end;++it) {
            if (!condition.empty()) condition+=',';
            auto value=it->value();
            condition.append(value.data(),value.size());
        }
        if (configurationTagMatches(condition,doc.tag)) {
            response.result(http::status::not_modified);
        } else {
            response.result(http::status::ok);
            response.body()=std::move(doc.body);
        }
    }

    void serve(ConfigurationLayer layer,http::request<http::string_body> const& request,
               http::response<http::string_body>& response) {
        if (layer==ConfigurationLayer::unsupported) {
            response.result(http::status::not_found);
            return;
        }
        publish(layer==ConfigurationLayer::product ? product : empty,request,response);
        if (layer==ConfigurationLayer::product && !reported) {
            reported=true;
            std::cerr << "Native gameplay settings status=" << response.result_int()
                      << " selector=" << selector << '\n';
        }
    }
};

// A bounded HTTP/1.1 settings endpoint. No fallback success response for
// unsupported services, and no request bodies, account data or credentials
// are written to logs. All operations run on a single io_context thread.
class Request : public std::enable_shared_from_this<Request> {
    beast::ssl_stream<beast::tcp_stream> stream_;
    beast::flat_buffer input_{16384};
    std::optional<http::request_parser<http::string_body>> parser_;
    NativeTransport::Dispatch const& dispatch_;
    NativeTransport::Service const& service_;
    ConfigurationCache& settings_;
    unsigned requests_{};
    http::response<http::string_body> response_;
    std::shared_ptr<unsigned> active_;
public:
    Request(tcp::socket socket,ssl::context& tls,std::shared_ptr<unsigned> active,
            NativeTransport::Dispatch const& dispatch,NativeTransport::Service const& service,ConfigurationCache& settings)
        : stream_(std::move(socket),tls),dispatch_(dispatch),service_(service),settings_(settings),active_(std::move(active)) {
        ++*active_;
    }
    ~Request() { --*active_; }

    void start() {
        beast::get_lowest_layer(stream_).expires_after(5s);
        stream_.async_handshake(ssl::stream_base::server,[self=shared_from_this()](Error error) {
            if (!error) self->read();
        });
    }
private:
    void read() {
        parser_.emplace();
        parser_->header_limit(8192);
        // The game keeps idle connections open and sends telemetry batches.
        parser_->body_limit(service_ ? 1024*1024 : dispatch_ ? 8192 : 0);
        beast::get_lowest_layer(stream_).expires_after(service_ ? 60s : 5s);
        http::async_read(stream_,input_,*parser_,[self=shared_from_this()](Error ec,std::size_t) {
            if (!ec) self->respond();
        });
    }
    // A request the game client addressed to one of its own services.
    void serve(http::request<http::string_body> const& request,std::string_view path) {
        auto view=[](beast::string_view text) { return std::string_view(text.data(),text.size()); };
        ClientReply reply;
        if (request.count(http::field::origin)) {
            response_.result(http::status::forbidden); // a web page, never the game
            return;
        }
        try {
            reply=service_({view(request.method_string()),view(request[http::field::host]),
                            path.substr(0,path.find('?')),request.body()});
        } catch (std::exception const&) {
            std::cerr<<"Native client service unavailable\n";
            response_.result(http::status::service_unavailable);
            return;
        }
        response_.set(http::field::content_type,reply.type);
        if (!reply.error.empty()) response_.set("x-amzn-ErrorType",reply.error);
        if (reply.file && reply.status==200) {
            ConfigurationCache::publish({std::move(reply.body)},request,response_);
            return;
        }
        response_.set(http::field::cache_control,"no-store");
        response_.result(reply.status);
        response_.body()=std::move(reply.body);
    }
    void respond() {
        auto const& request=parser_->get();
        response_={};
        auto view=request.target();
        std::string_view path(view.data(),view.size());
        response_.version(request.version());
        response_.keep_alive(request.keep_alive() && ++requests_<64);
        response_.set(http::field::content_type,"application/json");
        constexpr std::string_view runtimePath="/runtime/v6/";
        if (dispatch_ && path.starts_with(runtimePath)) {
            // Only private RuntimeLink requests. The world validates the
            // account, character, lease and activation on every call.
            response_.set(http::field::cache_control,"no-store");
            if (request.method()!=http::verb::post) {
                response_.result(http::status::method_not_allowed);
                response_.set(http::field::allow,"POST");
            } else if (request.body().size()>8192) {
                response_.result(http::status::payload_too_large);
            } else if (request.count(http::field::origin) || request.count(http::field::content_type)!=1 ||
                       request[http::field::content_type]!="application/json") {
                response_.result(http::status::forbidden);
            } else if (auto reply=dispatch_(path.substr(runtimePath.size()),request.body())) {
                response_.result(http::status::ok);
                response_.body()=std::move(*reply);
            } else {
                response_.result(http::status::forbidden);
                response_.body()=R"({"error":"Request denied"})";
            }
        } else if (service_ && !path.starts_with("/applications/")) {
            serve(request,path);
        } else if (request.method()!=http::verb::get) {
            response_.result(http::status::method_not_allowed);
            response_.set(http::field::allow,"GET");
        } else {
            settings_.serve(configurationLayer(path),request,response_);
        }
        auto& body=parser_->get().body();
        if (!body.empty()) OPENSSL_cleanse(body.data(),body.size());
        if (response_.result()!=http::status::not_modified) response_.prepare_payload();
        http::async_write(stream_,response_,[self=shared_from_this()](Error error,std::size_t) {
            if (error) return;
            if (self->response_.keep_alive()) return self->read();
            beast::get_lowest_layer(self->stream_).expires_after(1s);
            self->stream_.async_shutdown([self](Error){});
        });
    }
};

class SettingsServer {
    ssl::context tls_{ssl::context::tls_server};
    tcp::acceptor acceptor_;
    NativeTransport::Dispatch dispatch_;
    NativeTransport::Service service_;
    ConfigurationCache settings_;
    std::shared_ptr<unsigned> active_=std::make_shared<unsigned>(0);
public:
    SettingsServer(asio::io_context& io,unsigned short port,std::string const& chain,std::string const& key,
                   NativeTransport::Dispatch dispatch={},StorageReadiness storage={},NativeTransport::Service service={})
        : acceptor_(io,{asio::ip::address_v4::loopback(),port}),dispatch_(std::move(dispatch)),
          service_(std::move(service)),settings_(storage) {
        if (SSL_CTX_set_min_proto_version(tls_.native_handle(),TLS1_2_VERSION)!=1)
            throw std::runtime_error("Cannot configure settings TLS");
        tls_.set_password_callback([](std::size_t,ssl::context::password_purpose){return std::string{};});
        tls_.use_certificate_chain_file(chain);
        tls_.use_private_key_file(key,ssl::context::pem);
        if (SSL_CTX_check_private_key(tls_.native_handle())!=1)
            throw std::runtime_error("Invalid settings certificate and key");
        accept();
    }
    void activate(NativeTransport::Dispatch dispatch,StorageReadiness storage) {
        dispatch_=std::move(dispatch);
        settings_=ConfigurationCache(storage);
    }
    unsigned short port() const { return acceptor_.local_endpoint().port(); }
private:
    void accept() {
        acceptor_.async_accept([this](Error error,tcp::socket socket) {
            if (error==asio::error::operation_aborted) return;
            if (error && error!=asio::error::connection_aborted) throw boost::system::system_error(error);
            if (!error && *active_<(service_ ? 128u : 32u))
                std::make_shared<Request>(std::move(socket),tls_,active_,dispatch_,service_,settings_)->start();
            accept();
        });
    }
};
WorldSocket::Handler controls(NativeTransport::Channel channel={}) {
    auto control=std::make_shared<carrier::ControlSession>(std::move(channel.receive),std::move(channel.input));
    WorldSocket::Handler handlers;
    handlers.receive=[control,heard=std::move(channel.heard)](std::span<std::uint8_t const> data) {
        auto reply=control->receive(data);
        if (heard && control->connected()) heard();
        return reply;
    };
    if (channel.next && channel.authorized) {
        handlers.poll=[control,channel=std::move(channel),event=NativeTransport::Packet{}]() mutable -> carrier::Bytes {
            // Authorization covers new sends, deferred events and retransmissions.
            if (!control->connected() || !channel.authorized()) return {};
            auto now=std::chrono::steady_clock::now();
            auto bytes=control->poll(now);
            if (!control->connected()) {
                std::cerr<<"Native world connection closed: the game stopped confirming messages\n";
                return {};
            }
            if (!bytes.empty() || !control->writable()) return bytes;

            // A change of channel is an ordering barrier. In particular the
            // search notification must arrive before the new bag contents.
            if (!event.bytes.empty()) {
                if (!control->idle()) return {};
                control->enqueue(std::exchange(event.bytes,{}),event.channel);
            } else {
                bool live=channel.streaming && channel.streaming();
                auto bundle=channel.next();
                if (bundle.bytes.empty()) return {};
                if (live && bundle.channel==1 && !bundle.exclusive) control->stream(std::move(bundle.bytes));
                else if (control->idle()) control->enqueue(std::move(bundle.bytes),bundle.channel);
                else {
                    event=std::move(bundle);
                    return {};
                }
            }
            return control->poll(now);
        };
    }
    return handlers;
}
} // namespace

struct NativeTransport::Impl {
    asio::io_context io{1};
    SettingsServer settings;
    OnConnect connect;
    WorldSocket world;
    Impl(ListenOptions const& options,Dispatch dispatch,OnConnect onConnect,StorageReadiness storage,Service service)
        : settings(io,options.httpsPort,options.chain,options.key,std::move(dispatch),storage,std::move(service)),
          connect(std::move(onConnect)),
          world(io,options.worldPort,options.chain,options.key,[this]{return controls(connect());}) {}
};

NativeTransport::NativeTransport(ListenOptions const& options,Dispatch dispatch,OnConnect connect,
                                 StorageReadiness storage,Service service)
    : impl_(std::make_unique<Impl>(options,std::move(dispatch),std::move(connect),storage,std::move(service))) {}
NativeTransport::~NativeTransport()=default;
unsigned short NativeTransport::httpsPort() const { return impl_->settings.port(); }
unsigned short NativeTransport::worldPort() const { return impl_->world.port(); }

void NativeTransport::activate(Dispatch dispatch,OnConnect connect,StorageReadiness storage) {
    // Called between polls, after character selection. Preserve the listening
    // sockets and existing HTTPS connections, including the selection reply.
    impl_->settings.activate(std::move(dispatch),storage);
    impl_->connect=std::move(connect);
}

void NativeTransport::poll() {
    auto until=std::chrono::steady_clock::now()+std::chrono::milliseconds(2);
    for (int i=0;i<16 && std::chrono::steady_clock::now()<until;++i)
        if (!impl_->io.poll_one()) break;
}

int runNativeTransport(std::string const& chain,std::string const& key,
                       unsigned short httpsPort,unsigned short worldPort) {
    asio::io_context io(1);
    asio::signal_set signals(io,SIGINT,SIGTERM);
    signals.async_wait([&io](Error,int){io.stop();});
    SettingsServer settings(io,httpsPort,chain,key);
    WorldSocket world(io,worldPort,chain,key,[]{return controls();});
    std::cout<<"EverwardCore transport preview on 127.0.0.1 https="<<settings.port()
             <<" dtls="<<world.port()<<" (settings and control messages only, no login or world entry)"<<std::endl;
    io.run();
    return 0;
}
} // namespace everward
#endif
