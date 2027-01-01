#include "common/CarrierSession.hpp"

#include <algorithm>
#include <bitset>
#include <stdexcept>
#include <utility>

namespace everward::carrier {
void ControlSession::close() {
    closed_=true;
    pending_.clear();
    assembling_.clear();
    recent_.clear();
}

bool ControlSession::writable() const {
    // Keep the tail short. Large bundles can still use the full fragment window.
    return connected() && (idle() || (streaming_ && pending_.size()<8));
}

void ControlSession::stream(Bytes bundle) {
    if (!writable()) throw std::invalid_argument("Carrier state window full");
    append(std::move(bundle),1);
    streaming_=true;
}

void ControlSession::enqueue(Bytes bundle,std::uint8_t channel) {
    if (!idle()) throw std::invalid_argument("Carrier run in progress");
    append(std::move(bundle),channel);
    streaming_=false;
}

void ControlSession::append(Bytes bundle,std::uint8_t channel) {
    constexpr std::size_t payload=1115;
    if (channel>=outgoing_.size() || !connected() || bundle.empty() || bundle.size()>256*1024)
        throw std::invalid_argument("Unavailable or invalid Carrier state bundle");
    // Reliable fragments advance sequence and reliable sequence together.
    std::deque<Fragment> run;
    auto sequence=outgoing_[channel];
    for (std::size_t offset=0;offset<bundle.size();offset+=payload) {
        auto count=static_cast<std::uint16_t>((bundle.size()-offset+payload-1)/payload);
        auto end=std::min(bundle.size(),offset+payload);
        ++sequence;
        run.push_back({Message{channel,sequence,sequence,true,count,false,
                               Bytes(bundle.begin()+offset,bundle.begin()+end)}});
    }
    if (idle()) pending_.swap(run);
    else for (auto& part:run) pending_.push_back(std::move(part));
    outgoing_[channel]=sequence;
}

Bytes ControlSession::poll(Clock::time_point now) {
    using namespace std::chrono_literals;
    if (!connected() || idle()) return {};
    if (pending_.front().attempts && now>=pending_.front().expires) {
        close();
        return {};
    }
    // Anchor the window at the oldest missing fragment. Keep the same
    // reliable sequence on retry but give each send a fresh datagram ID.
    constexpr std::size_t window=32;
    for (std::size_t i=0;i<std::min(window,pending_.size());++i) {
        auto& part=pending_[i];
        if (part.acknowledged || (part.attempts && now<part.retry)) continue;
        if (part.attempts==part.sends.size()) {
            // Skipping a missing reliable fragment would corrupt the next run.
            close();
            return {};
        }
        if (!part.attempts) part.expires=now+10s;
        part.sends[part.attempts++]=++datagram_;
        part.retry=now+250ms;
        return buildDatagram(datagram_,{&part.message,1});
    }
    return {};
}

// Channel zero is reliable and ordered. Wait for retransmission of gaps,
// and ACK a duplicate only if the original bytes and chunk count match.
bool ControlSession::accept(Message const& m) {
    constexpr std::size_t maxSize=16384;
    if (m.data.empty() || m.chunks>32) return false;
    for (auto const& seen:recent_)
        if (seen.relseq==m.relseq) return seen.chunks==m.chunks && seen.data==m.data;
    if (!recent_.empty() && m.relseq!=static_cast<std::uint16_t>(recent_.back().relseq+1)) return false;
    if (remaining_ && m.chunks!=remaining_) return false;
    if (m.data.size()>maxSize-assembling_.size()) return false;
    auto left=remaining_ ? remaining_ : m.chunks;
    if (left==1) {
        auto body=assembling_;
        body.insert(body.end(),m.data.begin(),m.data.end());
        if (!consume_(body)) return false;
        assembling_.clear();
    } else {
        assembling_.insert(assembling_.end(),m.data.begin(),m.data.end());
    }
    remaining_=static_cast<std::uint16_t>(left-1);
    recent_.push_back(m);
    if (recent_.size()>32) recent_.pop_front();
    return true;
}

Bytes ControlSession::receive(std::span<std::uint8_t const> data) {
    if (closed_) return {};
    Datagram incoming;
    constexpr std::uint8_t connect=1, accepted=2, disconnect=3, networkWarning=7;
    bool request=false, leave=false, keepAlive=false, application=false;
    std::array<Message const*,32> reliable;
    std::size_t count{};
    std::bitset<65536> confirmed;
    try {
        incoming=parseDatagram(data);
        if (incoming.messages.empty() || incoming.messages.size()>reliable.size()) return {};
        // Validate the full envelope before changing any channel state.
        for (auto const& message:incoming.messages) {
            if (message.channel==0 && message.reliable && consume_) {
                reliable[count++]=&message;
                application=true;
                continue;
            }
            if (message.channel==1 && !message.reliable && input_ && message.chunks==1 && !message.data.empty()) {
                application=true;
                continue;
            }
            auto id=message.systemId();
            if (!id || message.chunks!=1) return {};
            switch (*id) {
            case connect:
                request=true;
                break;
            case disconnect:
                leave=true;
                break;
            case networkWarning:
                // Advisory only: four-byte warning count followed by ID 7.
                // The game can pack this beside its first player orders.
                if (!connected_ || message.reliable || message.data.size()!=5) return {};
                break;
            case ackId: {
                auto ack=decodeAcks(std::span(message.data).first(message.data.size()-1));
                if (!ack) keepAlive=true;
                else if (!idle()) for (auto sequence:*ack) confirmed.set(sequence);
                break;
            }
            default: return {};
            }
        }
    } catch (std::invalid_argument const&) {
        return {};
    }
    if (application && (leave || request || !connected_)) return {};
    if (leave) {
        close();
        return {};
    }
    // The game packs its ACKs with its messages. They count even when a
    // message beside them is refused.
    if (!idle() && confirmed.any()) {
        for (auto& part:pending_) {
            if (!part.attempts) break;
            for (std::size_t i=0;i<part.attempts;++i)
                if (confirmed.test(part.sends[i])) { part.acknowledged=true; break; }
        }
        while (!idle() && pending_.front().acknowledged) pending_.pop_front();
    }
    // Retries can bundle several runs newest-first. Order just the reliable
    // messages in this datagram relative to the retained sequence window,
    // including duplicates and the 65535 -> 0 wrap. accept still checks
    // missing fragments, conflicting retries and application acceptance.
    if (count>1 && !recent_.empty()) {
        auto base=recent_.front().relseq;
        std::sort(reliable.begin(),reliable.begin()+count,[base](auto a,auto b) {
            return static_cast<std::uint16_t>(a->relseq-base)<static_cast<std::uint16_t>(b->relseq-base);
        });
    }
    for (std::size_t i=0;i<count;++i)
        if (!accept(*reliable[i])) return {};
    // Unreliable positional frames cannot register a player, advance the
    // reliable control sequence or trigger an inventory operation.
    if (application) for (auto const& m:incoming.messages)
        if (m.channel==1 && !input_(m.data)) return {};
    // A pure ACK must not trigger a reciprocal ACK loop.
    if (!application && !request && (!connected_ || !keepAlive)) return {};
    std::vector<Message> messages;
    if (request && !connected_) {
        connected_=true;
        messages.push_back({systemChannel,++sequence_,++reliable_,true,1,false,{0,0,0,5,accepted}});
    }
    auto acks=encodeAcks({&incoming.seq,1});
    Message ack{systemChannel,++sequence_,reliable_,false,1,false,std::move(acks.front())};
    messages.insert(messages.begin(),std::move(ack));
    return buildDatagram(++datagram_,messages);
}
} // namespace everward::carrier
