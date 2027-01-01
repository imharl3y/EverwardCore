#pragma once

#include "game/ClientServices.hpp"
#include "game/GameplaySettings.hpp"

#include <functional>
#include <vector>
#include <cstdint>
#include <span>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace everward {
struct NativeSession;
// The person at this computer, for a login through the game's own menu.
struct NativeClient {
    std::string name, password, steamId;
    std::function<void(unsigned short httpsPort)> start; // once the menu can be served
    std::function<bool()> finished;                      // ends the session, checked on every pass
    std::function<void(unsigned short httpsPort,unsigned short worldPort)> ready{}; // for a guest's line
};
struct ListenOptions {
    std::string chain, key;
    unsigned short httpsPort{}, worldPort{};
    NativeSession* session{};
    StorageReadiness storage{};
    bool gmShedVisit{}; // local, disposable game-menu preview only
};

#ifdef EVERWARD_NATIVE_TRANSPORT
// The gateway pumps socket completions on the simulation thread. Never
// expose a world object, a queue connection or a lease to an I/O worker.
class NativeTransport {
public:
    using Dispatch = std::function<std::optional<std::string>(std::string_view,std::string const&)>;
    using Consumer=std::function<bool(std::span<std::uint8_t const>)>;
    struct Packet {
        std::uint8_t channel{};
        std::vector<std::uint8_t> bytes;
        bool exclusive{}; // wait for ACK on both sides, e.g. layouts and removals
    };
    struct Channel {
        Consumer receive,input;
        std::function<bool()> authorized;
        std::function<Packet()> next;
        std::function<bool()> streaming{}; // only after the final login run was acknowledged
        std::function<void()> heard{}; // any valid datagram on a live connection
    };
    using OnConnect=std::function<Channel()>;
    // Answers every request that is neither RuntimeLink nor a settings layer.
    // Stays in place when a world is activated. Omit it for tools and tests.
    using Service=std::function<ClientReply(ClientRequest const&)>;
    NativeTransport(ListenOptions const&,Dispatch,OnConnect,StorageReadiness,Service service={});
    ~NativeTransport();
    unsigned short httpsPort() const;
    unsigned short worldPort() const;
    void poll();
    void activate(Dispatch dispatch,OnConnect connect,StorageReadiness storage);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

int runNativeTransport(std::string const& chain, std::string const& key,
                       unsigned short httpsPort, unsigned short worldPort);
#endif
} // namespace everward
