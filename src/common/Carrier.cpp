#include "common/Carrier.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <limits>
#include <stdexcept>
#include <utility>

namespace everward::carrier {
namespace {

constexpr std::uint8_t plain = 0x80, compressed = 0x81, version = 1;
constexpr std::uint8_t reliable = 1, chunks = 4, nextSeq = 8, nextRel = 16, channel = 32, connecting = 128;
constexpr std::uint8_t unused = 0x42;
constexpr std::uint8_t ackBits = 0x80, continuous = 0x40, keepAlive = 0x20;
// Limit both incoming bytes and expanded output independently of the
// potentially much smaller MTU chosen by the sender.
constexpr std::size_t limit = std::numeric_limits<std::uint16_t>::max();
constexpr std::size_t header = 4;

void require(bool ok) {
    if (!ok) throw std::invalid_argument("Invalid carrier frame");
}

struct Reader {
    std::span<std::uint8_t const> rest;

    auto take(std::size_t count) {
        require(count <= rest.size());
        auto bytes = rest.first(count);
        rest = rest.subspan(count);
        return bytes;
    }

    std::uint8_t byte() { return take(1).front(); }
    std::uint16_t word() {
        auto bytes = take(2);
        return static_cast<std::uint16_t>((bytes[0] << 8) | bytes[1]);
    }
};

void writeWord(Bytes& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}

// The compressed body is an LZ4 block without a decoded length prefix.
Bytes expand(Reader in) {
    Bytes out;
    auto length = [&](std::size_t n) {
        if (n == 15) {
            std::uint8_t extra;
            do {
                extra = in.byte();
                n += extra;
                require(n <= limit - header);
            } while (extra == 255);
        }
        return n;
    };
    while (!in.rest.empty()) {
        auto token = in.byte();
        auto literals = in.take(length(token >> 4));
        require(literals.size() <= limit - header - out.size());
        out.insert(out.end(), literals.begin(), literals.end());
        if (in.rest.empty()) break;
        auto pair = in.take(2);  // Match offsets alone are little endian.
        auto offset = std::size_t{pair[0]} + (std::size_t{pair[1]} << 8);
        require(offset && offset <= out.size());
        auto count = 4 + length(token & 15);
        require(count <= limit - header - out.size());
        // Matches may overlap their own output.
        for (std::size_t i = 0; i < count; ++i)
            out.push_back(out[out.size() - offset]);
    }
    return out;
}

void append(Bytes& out, Message const& m) {
    require(m.channel <= systemChannel && m.chunks > 0);
    std::size_t size = m.chunks > 1 ? 10 : 8;
    require(size <= limit - out.size() && m.data.size() <= limit - out.size() - size);
    std::uint8_t flags = channel;
    if (m.reliable) flags |= reliable;
    if (m.chunks > 1) flags |= chunks;
    if (m.connecting) flags |= connecting;
    out.push_back(flags);
    writeWord(out, static_cast<std::uint16_t>(m.data.size()));
    out.push_back(m.channel);
    if (m.chunks > 1) writeWord(out, m.chunks);
    writeWord(out, m.seq);
    writeWord(out, m.relseq);
    out.insert(out.end(), m.data.begin(), m.data.end());
}

}  // namespace

Datagram parseDatagram(std::span<std::uint8_t const> raw) {
    require(raw.size() <= limit);
    Reader in{raw};
    auto hint = in.byte();
    require((hint == plain || hint == compressed) && in.byte() == version);
    Datagram result{in.word(), hint == compressed, {}};
    Bytes expanded;
    if (result.compressed) {
        expanded = expand(in);
        in.rest = expanded;
    }
    std::uint8_t current{};
    std::array<std::uint16_t, 4> seq{}, rel{};
    while (!in.rest.empty()) {
        Message m;
        m.flags = in.byte();
        require(!(m.flags & unused));
        auto size = in.word();
        if (m.flags & channel) current = in.byte();
        require(current <= systemChannel);
        m.channel = current;
        if (m.flags & chunks) {
            m.chunks = in.word();
            require(m.chunks != 0);
        }
        m.reliable = (m.flags & reliable) != 0;
        m.connecting = (m.flags & connecting) != 0;
        if (m.flags & nextSeq) ++seq[current];
        else seq[current] = in.word();
        if (!(m.flags & nextRel)) rel[current] = in.word();
        else if (m.reliable) ++rel[current];
        m.seq = seq[current];
        m.relseq = rel[current];
        auto bytes = in.take(size);
        m.data.assign(bytes.begin(), bytes.end());
        result.messages.push_back(std::move(m));
    }
    return result;
}

Bytes buildMessage(Message const& message) {
    Bytes out;
    append(out, message);
    return out;
}

Bytes buildDatagram(std::uint16_t seq, std::span<Message const> messages) {
    Bytes out{plain, version};
    writeWord(out, seq);
    for (auto const& m : messages) append(out, m);
    return out;
}

std::vector<Bytes> encodeAcks(std::span<std::uint16_t const> sequences) {
    std::vector<std::uint16_t> ordered(sequences.begin(), sequences.end());
    std::ranges::sort(ordered);
    std::vector<Bytes> out;
    for (std::size_t i = 0; i < ordered.size();) {
        auto first = ordered[i++];
        auto last = first;
        while (i < ordered.size() && ordered[i] <= last + 1) last = ordered[i++];
        Bytes payload;
        payload.push_back(first == last ? 0 : continuous);
        writeWord(payload, last);
        if (first != last) writeWord(payload, first);
        payload.push_back(ackId);
        out.push_back(std::move(payload));
    }
    return out;
}

std::optional<std::vector<std::uint16_t>> decodeAcks(std::span<std::uint8_t const> payload) {
    Reader in{payload};
    auto flags = in.byte();
    if (flags == keepAlive) {
        require(in.rest.empty());
        return std::nullopt;
    }
    auto last = in.word();
    std::vector<std::uint16_t> result;
    if (flags & ackBits) {
        require(in.rest.size() == (flags & 0x7fu));
        result.push_back(last);
        for (auto mask : in.rest)
            for (int bit = 0; bit < 8; ++bit) {
                --last;
                if (mask & (1 << bit)) result.push_back(last);
            }
    } else {
        require(flags == 0 || flags == continuous);
        auto first = flags == continuous ? in.word() : last;
        require(in.rest.empty());
        auto count = std::size_t{static_cast<std::uint16_t>(last - first)} + 1;
        result.reserve(count);
        while (count--) result.push_back(first++);
    }
    return result;
}

}  // namespace everward::carrier
