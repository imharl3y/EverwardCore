#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace everward {

// Transport scalars and fragment masks as defined by the local server's
// nwrepl_enc.Writer and docs/schema/snapshot_layouts.md.
struct StateWriter {
    std::vector<std::uint8_t> data;
    void byte(std::uint64_t n) { data.push_back(static_cast<std::uint8_t>(n)); }
    void fixed(std::uint64_t n,unsigned width) {
        while (width) byte(n>>(8*--width));
    }
    void real(double value) { fixed(std::bit_cast<std::uint32_t>(static_cast<float>(value)),4); }
    void zeros(std::size_t n) { data.insert(data.end(),n,0); }
    void raw(std::span<std::uint8_t const> input) { data.insert(data.end(),input.begin(),input.end()); }
    void fields(std::initializer_list<std::uint8_t> input) { data.insert(data.end(),input); }
    void vlq(std::uint64_t n) {
        unsigned extra{};
        while (extra<8 && n>=(1ULL<<(7*(extra+1)))) ++extra;
        auto bits=extra<7 ? 7-extra : 0;
        byte((0xffu<<(8-extra))|(n&((1u<<bits)-1)));
        n>>=bits;
        for (unsigned i=0;i<extra;++i,n>>=8) byte(n);
    }
    void hex(std::string_view s) {
        constexpr std::string_view digits="0123456789abcdef";
        for (std::size_t i=0;i+1<s.size();i+=2) byte((digits.find(s[i])<<4)|digits.find(s[i+1]));
    }
    void text(std::string_view s) {
        vlq(s.size());
        data.insert(data.end(),s.begin(),s.end());
    }
    void full(std::size_t count,unsigned sequence=3) {
        fields({0,1});
        vlq(sequence);
        vlq(count);
    }
    void fragment(unsigned slot,unsigned type,unsigned groups,unsigned mask) {
        vlq(slot); vlq(type); byte(groups); byte(mask);
    }
    std::vector<std::uint8_t> bundle() const {
        StateWriter result;
        result.vlq(data.size());
        result.raw(data);
        return std::move(result.data);
    }
};

} // namespace everward
