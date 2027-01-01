#pragma once

#include "game/Dialogue.hpp"
#include "game/WorldEntry.hpp"
#include <array>
#include <cmath>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>

namespace everward {
// Resolve a local speaker using the level reference and authoritative feet.
// The diagnostic search outside talk range must never grant a conversation.
struct NativeSpeaker {
    std::string npc,nearest;
    std::string_view reason{"no-nearby-speaker"};
    Vec3 reference{};
    bool placed{};
    double distance{},reach{},horizontal{},vertical{};
    std::size_t nearby{},labels{},references{};

    static NativeSpeaker resolve(Dialogue const& dialogue,Vec3 feet,NativeInteraction const& action) {
        NativeSpeaker m;
        std::uint64_t ref{};
        for (int i=7;i>=0;--i) ref=(ref<<8)|action.key[i];
        m.placed=(ref&7)==7;
        // Placed references use eighths of a metre horizontally, quarters vertically.
        m.reference={((ref>>3)&0x3ffff)/8.,((ref>>21)&0x3ffff)/8.,((ref>>39)&0xfff)/4.};
        auto fold=[](std::string s) {
            for (auto& ch:s) if (ch>='A' && ch<='Z') ch=static_cast<char>(ch+'a'-'A');
            return s;
        };
        auto label=fold(action.label);
        if (label.starts_with('@')) label.erase(0,1);
        auto candidates=dialogue.nearby(feet,12);
        m.nearby=candidates.size();
        auto describe=[&](Speaker const& s) {
            m.nearest=s.npc;
            auto p=s.position;
            m.distance=std::hypot(feet.x-p.x,feet.y-p.y,feet.z-p.z);
            m.reach=s.reach;
            m.horizontal=std::hypot(m.reference.x-p.x,m.reference.y-p.y);
            m.vertical=std::abs(m.reference.z-p.z);
        };
        if (candidates.empty()) {
            auto outside=dialogue.nearby(feet,192);
            if (!outside.empty()) describe(outside.front());
            return m;
        }
        describe(candidates.front());
        if (!m.placed && action.label.empty()) { m.reason="no-identity"; return m; }
        for (auto const& s:candidates) {
            if (!action.label.empty() && label!=fold(s.name) && label!=s.npc && label!=s.npc+"_name") continue;
            if (!m.labels++) describe(s);
            auto p=s.position;
            if (m.placed && (std::hypot(m.reference.x-p.x,m.reference.y-p.y)>.5 ||
                             std::abs(m.reference.z-p.z)>1)) continue;
            if (!m.references++) describe(s);
            if (std::hypot(feet.x-p.x,feet.y-p.y,feet.z-p.z)>s.reach) continue;
            if (!m.npc.empty() && m.npc!=s.npc) {
                m.npc.clear();
                m.reason="ambiguous";
                return m;
            }
            m.npc=s.npc;
        }
        if (!m.labels) m.reason="label-mismatch";
        else if (!m.references) m.reason="reference-mismatch";
        else if (m.npc.empty()) m.reason="outside-reach";
        else m.reason="matched";
        return m;
    }

    void report(std::ostream& out,Vec3 feet,NativeInteraction const& a) const {
        out<<" reason="<<reason<<" feet="<<feet.x<<','<<feet.y<<','<<feet.z
           <<" nearby="<<nearby<<" labels="<<labels<<" references="<<references
           <<" label-size="<<a.label.size()<<" label-id="<<tradeKey(a.label)<<" action-id="<<a.crc;
        if (placed) out<<" reference="<<reference.x<<','<<reference.y<<','<<reference.z;
        if (!nearest.empty()) {
            out<<" candidate="<<nearest<<" distance="<<distance<<" reach="<<reach;
            if (placed) out<<" horizontal-error="<<horizontal<<" vertical-error="<<vertical;
        }
    }
};

// The cancel message has no key. Do not send it over another active owner
// or a newer key in the same input batch. An already released key still
// needs a server cancellation when the client is waiting for a response.
inline bool releaseRefusedNpc(NativeInteraction const& a,
        std::optional<std::array<std::uint8_t,32>> const& held,
        bool gathering,bool storage,bool crafting) {
    return a.kind==63 && !gathering && !storage && !crafting && (!held || *held==a.key);
}
} // namespace everward
