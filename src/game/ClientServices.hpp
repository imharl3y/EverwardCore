#pragma once

#ifdef EVERWARD_NATIVE_TRANSPORT
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace everward {
struct NativeCharacter;

struct ClientRequest {
    std::string_view method, host, path, body; // path without the query
};
struct ClientReply {
    unsigned status{200};
    std::string type{"application/json"}, body, error;
    bool file{}; // the client requires an ETag on these
};

// Answers the web requests the game makes before it opens a world connection,
// for one player who has already signed in to EverwardCore. Everything here is
// made for this machine: the tokens carry random bytes for a signature and no
// request leaves the process. They grant nothing. The account token, the lease
// and the client's own Steam ticket never enter a reply or a log.
class ClientServices {
public:
    struct Player {
        std::function<bool()> valid;                           // still signed in with the game lease
        std::function<std::vector<NativeCharacter>()> roster;  // this account's characters only
        std::function<bool(std::string const& uuid)> choose;   // reserve one of them for entry
        enum class Entry { waiting, ready, refused };
        // Pair the queue ticket with the world. It then admits one connection.
        std::function<Entry(std::string const& ticket,std::string const& uuid)> open;
    };
    ClientServices(std::string steamId,std::function<unsigned short()> worldPort,Player player);
    // Once the world has the character, the gateway decides on entry.
    void enter(decltype(Player::choose) choose,decltype(Player::open) open);
    [[nodiscard]] ClientReply answer(ClientRequest const& request);

private:
    [[nodiscard]] ClientReply account(ClientRequest const&) const;
    [[nodiscard]] ClientReply content(ClientRequest const&) const;
    [[nodiscard]] ClientReply store(ClientRequest const&) const;
    [[nodiscard]] ClientReply queue(ClientRequest const&);
    [[nodiscard]] std::string token(std::string const& ticket,std::string const& uuid,std::string const& world) const;
    std::string steam_, persona_, ags_, agsPersona_;
    std::function<unsigned short()> worldPort_;
    Player player_;
    std::string ticket_, chosen_, world_;
    bool listed_{}, issued_{};
};

// Whether a client's first world message is its registration with this queue
// ticket, for this character and world. Checks the envelope and its checksum.
[[nodiscard]] bool registersWith(std::span<std::uint8_t const> bundle,std::string_view ticket,
                                 std::string_view character,std::string_view world);
} // namespace everward
#endif
