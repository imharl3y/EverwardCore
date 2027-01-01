#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace everward::carrier {

using Bytes = std::vector<std::uint8_t>;
inline constexpr std::uint8_t systemChannel = 3;
inline constexpr std::uint8_t ackId = 6;

struct Message {
    std::uint8_t channel{};
    std::uint16_t seq{}, relseq{};
    bool reliable{};
    std::uint16_t chunks{1};
    bool connecting{};
    Bytes data;
    std::uint8_t flags{};  // Original header for diagnostics. Writers use explicit sequence numbers.

    [[nodiscard]] std::optional<std::uint8_t> systemId() const {
        if (channel == systemChannel && !data.empty()) return data.back();
        return std::nullopt;
    }
};

struct Datagram {
    std::uint16_t seq{};
    bool compressed{};
    std::vector<Message> messages;
};

// One application datagram at a time. No connection, channel or reassembly
// state survives parsing. Malformed or oversized inputs throw invalid_argument.
[[nodiscard]] Datagram parseDatagram(std::span<std::uint8_t const> raw);
[[nodiscard]] Bytes buildMessage(Message const& message);
[[nodiscard]] Bytes buildDatagram(std::uint16_t seq, std::span<Message const> messages);

// Encoded payloads include the trailing system ID. Decode after dispatch,
// excluding the ID. A keep-alive has no acknowledgement list.
[[nodiscard]] std::vector<Bytes> encodeAcks(std::span<std::uint16_t const> sequences);
[[nodiscard]] std::optional<std::vector<std::uint16_t>> decodeAcks(std::span<std::uint8_t const> payload);

}  // namespace everward::carrier
