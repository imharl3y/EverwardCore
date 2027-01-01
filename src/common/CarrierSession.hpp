#pragma once

#include "common/Carrier.hpp"
#include <array>
#include <chrono>
#include <deque>
#include <functional>
#include <utility>

namespace everward::carrier {
// Per DTLS association. Carrier connection alone grants no world access.
class ControlSession {
public:
    using Consumer=std::function<bool(std::span<std::uint8_t const>)>;
    explicit ControlSession(Consumer consume={},Consumer input={})
        : consume_(std::move(consume)), input_(std::move(input)) {}
    [[nodiscard]] Bytes receive(std::span<std::uint8_t const> data);
    [[nodiscard]] bool connected() const { return connected_ && !closed_; }
    [[nodiscard]] bool idle() const { return pending_.empty(); }
    // The owner authorizes each bundle before handing it to the carrier.
    // Entry and cross-channel events use an exclusive run. Ordered channel
    // one updates may overlap after entry, bounded by the oldest missing ACK.
    void enqueue(Bytes bundle,std::uint8_t channel=1);
    [[nodiscard]] bool writable() const;
    void stream(Bytes bundle);
    [[nodiscard]] Bytes poll(std::chrono::steady_clock::time_point now);
private:
    using Clock=std::chrono::steady_clock;
    struct Fragment {
        Message message;
        std::array<std::uint16_t,6> sends{};
        std::size_t attempts{};
        Clock::time_point retry{},expires{};
        bool acknowledged{};
    };
    bool accept(Message const&);
    void close();
    Consumer consume_,input_;
    std::deque<Message> recent_;
    Bytes assembling_;
    std::uint16_t remaining_{};
    bool connected_{}, closed_{};
    std::uint16_t datagram_{1}, sequence_{0xffff}, reliable_{0xffff};
    std::array<std::uint16_t,2> outgoing_{0xffff,0xffff};
    std::deque<Fragment> pending_;
    bool streaming_{};
    void append(Bytes bundle,std::uint8_t channel);
};
} // namespace everward::carrier
