#pragma once
#include <algorithm>
#include <cstdint>
#include <deque>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace everward {
// Only the private, authenticated game channel can dispatch an operator
// command. No account, role, or sender ID comes from the chat text.
class NativeCommands {
    using Bytes=std::vector<std::uint8_t>;
    using Span=std::span<std::uint8_t const>;
    std::deque<Bytes> pending_;
    static constexpr std::size_t capacity=4;
    bool overflow_{};
    static std::uint64_t component(std::uint64_t entity) {
        return (entity^0x324664440d3d1c2aULL)+0x4dc150c680622a0aULL;
    }
    static void put(Bytes& out,std::uint64_t value,unsigned width) {
        while (width) out.push_back(static_cast<std::uint8_t>(value>>(8*--width)));
    }
    static void size(Bytes& out,std::size_t n) {
        if (n<128) put(out,n,1);
        else { put(out,0x80|(n&63),1); put(out,n>>6,1); }
    }
public:
    // Called after player addressing, type, and reliable delivery checks.
    static std::string parse(Span message,std::uint64_t entity) {
        if (message.size()<53 || message.size()>308 || !entity) return {};
        auto match=[&](unsigned offset,std::uint64_t value) {
            for (int i=7;i>=0;--i,value>>=8)
                if (message[offset+i]!=(value&255)) return false;
            return true;
        };
        if (!match(28,component(entity)) || !match(36,entity)) return {};
        auto args=message.subspan(44);
        if (args[0] || args[1] || args[2] || args[args.size()-1] || args[args.size()-2]) return {};
        std::size_t n=args[4],start=5;
        if (n>=128) {
            if (n>=192) return {};
            n=(n&63)+(std::size_t(args[5])<<6);
            if (n<128) return {};
            ++start;
        }
        if (n<2 || n>256 || args.size()!=start+n+2 || (args[start]!='.' && args[start]!='/')) return {};
        std::string command(args.begin()+start,args.end()-2);
        if (std::ranges::any_of(command,[](unsigned char c){return c<32 || c>126;})) return {};
        return command;
    }
    bool busy() const { return !pending_.empty(); }
    // A single incoming datagram can contain several reliable commands.
    // Reserve room for each response before mutating state. On overflow
    // send one extra warning and wait for the whole queue to drain.
    bool ready() const { return !overflow_ && pending_.size()<capacity; }
    void reply(std::uint64_t entity,std::string_view line) {
        if (overflow_) return;
        overflow_=pending_.size()>=capacity;
        // A private system response, with no player identity or formatting parameters.
        line=line.substr(0,768);
        Bytes body{0,1};
        size(body,1886);
        put(body,component(entity),8); put(body,entity,8);
        body.insert(body.end(),{0,0,2,0,0,0,0,13});
        size(body,line.size());
        body.insert(body.end(),line.begin(),line.end());
        body.insert(body.end(),10,0);
        body.insert(body.end(),{1,0,0,3,0});
        auto& next=pending_.emplace_back();
        size(next,body.size());
        next.insert(next.end(),body.begin(),body.end());
    }
    Bytes take() {
        if (!busy()) return {};
        auto next=std::move(pending_.front());
        pending_.pop_front();
        if (!busy()) overflow_=false;
        return next;
    }
};
} // namespace everward
