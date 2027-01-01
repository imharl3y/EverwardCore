#pragma once

#include "game/ShedTransport.hpp"

#include <cstddef>
#include <cstdint>
#include <set>
#include <vector>

namespace everward {
// Entity update payloads for the authenticated player's own interest (1).
// The caller owns transport acknowledgements and field sequences. An empty
// result is an invalid/unsupported update and must not be transmitted.
struct ShedReplication {
    using Bytes = std::vector<std::uint8_t>;
    static Bytes listing(Storage const&,Character const&,std::string const& key,std::uint32_t seq,bool first);
    static Bytes summary(Storage const&, Character const&, ShedTransport::StockRules const&, std::uint32_t seq,
                         std::set<std::string> const& changed={});
    static std::size_t slots(Character const&, ShedTransport const&);
    static Bytes layout(Storage const&, Character const&, ShedTransport const&, ShedTransport::Bonuses const&,
                        std::uint32_t seq, std::size_t previousSlots=0);
    // Refresh occupied slots after the full layout's acknowledgement.
    static Bytes refresh(Storage const&, Character const&, ShedTransport const&, std::uint32_t seq);
    static Bytes close(std::uint32_t seq, std::size_t previousSlots=0);
    static Bytes close();
};
} // namespace everward
