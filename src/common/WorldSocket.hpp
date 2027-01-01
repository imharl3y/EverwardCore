#pragma once

#ifdef EVERWARD_NATIVE_TRANSPORT

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace boost::asio { class io_context; }

namespace everward {
// One handler per DTLS association, invoked on the socket's strand. The input
// span lasts only for that call. An empty vector sends no reply.
class WorldSocket {
public:
    struct Handler {
        std::function<std::vector<std::uint8_t>(std::span<const std::uint8_t>)> receive;
        std::function<std::vector<std::uint8_t>()> poll;
    };
    using HandlerFactory = std::function<Handler()>;
    WorldSocket(boost::asio::io_context& io, unsigned short port, std::string const& cert,
                std::string const& key, HandlerFactory onConnect);
    ~WorldSocket();
    WorldSocket(WorldSocket const&) = delete;
    WorldSocket& operator=(WorldSocket const&) = delete;
    [[nodiscard]] unsigned short port() const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};
} // namespace everward
#endif
