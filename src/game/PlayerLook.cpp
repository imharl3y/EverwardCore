#include "game/PlayerLook.hpp"
#include "game/Character.hpp"
#include "game/StateWriter.hpp"

#include <algorithm>
#include <cmath>
#include <span>

namespace everward {
namespace {
void bits(StateWriter& out,std::uint64_t slots) {
    for (int i=0;i<7;++i) out.byte(slots>>(i*8));
}

void pieces(StateWriter& out,PlayerLook const& p,unsigned sequence) {
    out.full(p.worn.size(),sequence);
    for (auto const& piece:p.worn) {
        out.vlq(static_cast<std::uint64_t>(piece.definition)); out.byte(0);
        out.fixed(piece.x32,4); out.zeros(4);
    }
}

// Key 1 is the maximum health in ten thousandths of the base.
void multiplier(StateWriter& out,PlayerLook const& p,unsigned sequence) {
    auto ratio=p.maxHealth/p.baseHealth*10000.,whole=std::round(ratio);
    out.fragment(43,1525,4,1);
    out.full(1,sequence);
    out.byte(1);
    out.fixed(static_cast<std::uint64_t>(std::abs(ratio-whole)<1e-3 ? whole : std::floor(ratio)),4);
    out.byte(1);
}

// The life a player is in. A recorded one who had given up got 120 s and a
// little, those who never could be helped up got 0.
void life(StateWriter& out,PlayerLook const& p,std::uint64_t since) {
    out.byte(static_cast<std::uint8_t>(p.fate)); out.fixed(since,8);
    out.fixed(p.fate==PlayerLook::Fate::dead ? 120000 : 0,8); out.byte(255);
}

void effects(StateWriter& out,PlayerLook const& p,unsigned sequence) {
    out.fragment(44,4236,8,2);
    out.full(p.effects.size(),sequence);
    for (auto [number,stacks]:p.effects) {
        out.fixed(number,2);
        out.byte(0x80u|std::min<unsigned>(stacks,127));
    }
}

// Somebody who is down shows the prompt to help them up. Both switches went
// together in every recorded fall.
void help(StateWriter& out,unsigned slot,bool possible) {
    out.fragment(slot,slot==64 ? 670 : 2930,1,1); out.byte(possible);
}

void block(StateWriter& out,bool up,unsigned why) {
    out.fragment(14,1528,1,3); out.byte(up); out.fixed(why,4);
}

std::uint64_t cap(PlayerLook const& p) { return static_cast<std::uint64_t>(std::ceil(p.maxHealth)); }
} // namespace

void LookTrace::birth(PlayerLook const& p,std::uint64_t time,std::uint16_t interest,WorldUpdates& updates) {
    StateWriter out;
    auto add=[&](std::uint16_t slot) { updates.set(interest,slot,std::exchange(out.data,{})); };
    out.fragment(0,10,1,3);
    out.hex("a660eeebebc75cb7be6bab11eb831731"); out.fixed(2,4); // the same template as the own player
    out.raw(p.body);
    add(0);
    out.fragment(9,3935,4,0x9f);
    out.byte(5); out.raw(p.character); out.text(p.name);
    out.byte(5); out.raw(p.world); out.fields({1,0}); // connected, not looking through a loadout
    out.byte(3); out.fixed(p.account,8); out.byte(1);
    add(9);
    out.fragment(12,1195,1,0xff);
    auto look=std::span(p.appearance);
    out.raw(look.first(7));
    out.byte(0x7f); out.raw(look.subspan(7));
    for (int part:{0,1,2,3,5,4,6}) out.byte(p.appearance[part]); // portrait
    out.fields({0,0,0}); // its background, then no change in progress
    add(12);
    out.fragment(13,603,1,1); out.byte(0); add(13);
    block(out,p.blocking,p.blocking ? 52 : 32); add(14);
    out.fragment(29,6234,1,0x0c); out.full(0); out.full(0); add(29);
    out.fragment(39,5620,0x0c,1); out.fixed(p.mount,4);
    out.byte(3); out.byte(p.riding ? 5 : 4); out.zeros(4); // riding or on foot, no dyes
    add(39);
    out.fragment(41,15,1,0xff);
    out.real(p.health); out.real(100);
    life(out,p,p.since ? p.since : time); out.byte(0);
    out.real(p.baseHealth); out.zeros(2); out.real(100);
    out.byte(0x43); out.fixed(0x5100,2);
    out.fixed(tradeKey("Player"),4); out.fixed(cap(p),2);
    add(41);
    multiplier(out,p,sequence_); add(43);
    effects(out,p,sequence_); add(44);
    out.fragment(49,3152,4,0x0e); out.fields({0,1,0}); add(49); // no faction: left out, as in 27 recorded births
    out.fragment(55,4176,1,3); out.zeros(5); add(55); // no title, the same bytes as 21 recorded ones
    out.fragment(62,3183,4,0x1f);
    bits(out,p.sheathed); bits(out,p.attached); bits(out,p.active);
    out.full(p.worn.size(),sequence_);
    for (auto const& piece:p.worn) out.fixed(piece.slot,4);
    pieces(out,p,sequence_);
    add(62);
    help(out,64,p.fate==PlayerLook::Fate::down); add(64);
    out.fragment(70,899,1,1); out.fixed(p.level,4); add(70);
    out.fragment(71,4878,1,1); out.zeros(4); out.fixed(0xffffffffu,4); add(71);
    help(out,78,p.fate==PlayerLook::Fate::down); add(78);
    sent_=p;
}

void LookTrace::changes(PlayerLook const& p,std::uint16_t interest,WorldUpdates& updates) {
    StateWriter out;
    auto add=[&](std::uint16_t slot) { updates.set(interest,slot,std::exchange(out.data,{})); };
    bool helpable=p.fate==PlayerLook::Fate::down;
    bool prompts=helpable!=(sent_.fate==PlayerLook::Fate::down);
    bool limits=p.baseHealth!=sent_.baseHealth || p.maxHealth!=sent_.maxHealth;
    bool turns=p.fate!=sent_.fate,spares=p.spared!=sent_.spared;
    if (limits || turns || spares || p.health!=sent_.health) {
        unsigned more=(spares ? 0x10u : 0u)|(limits ? 0x40u : 0u);
        bool hurts=!hurt_ && p.health<sent_.health;
        out.fragment(41,15,1,1|(turns ? 4 : 0)|(hurts ? 8 : 0)|(limits ? 0x10 : 0)|(more ? 0x80 : 0));
        out.real(p.health);
        if (turns) life(out,p,p.since);
        if (hurts) { out.byte(3); hurt_=true; }
        if (limits) out.real(p.baseHealth);
        if (more) out.byte(more);
        if (spares) out.byte(p.spared);
        if (limits) out.fixed(cap(p),2);
        add(41);
        sent_.health=p.health; sent_.fate=p.fate; sent_.spared=p.spared;
    }
    if (prompts) for (unsigned slot:{64u,78u}) { help(out,slot,helpable); add(static_cast<std::uint16_t>(slot)); }
    if (p.blocking!=sent_.blocking) {
        block(out,p.blocking,p.blocking ? 52 : 55); add(14);
        sent_.blocking=p.blocking;
    }
    if (p.effects!=sent_.effects) {
        effects(out,p,++sequence_); add(44);
        sent_.effects=p.effects;
    }
    if (limits) {
        multiplier(out,p,++sequence_); add(43);
        sent_.baseHealth=p.baseHealth; sent_.maxHealth=p.maxHealth;
    }
    if (p.level!=sent_.level) {
        out.fragment(70,899,1,1); out.fixed(p.level,4); add(70);
        sent_.level=p.level;
    }
    bool mounts=p.riding!=sent_.riding;
    if (p.mount!=sent_.mount || mounts) {
        // Two groups of fields: which mount, and whether the player sits on it.
        bool other=p.mount!=sent_.mount;
        out.vlq(39); out.vlq(5620); out.byte((other ? 4 : 0)|(mounts ? 8 : 0));
        if (other) { out.byte(1); out.fixed(p.mount,4); }
        if (mounts) { out.byte(1); out.byte(p.riding ? 5 : 4); }
        add(39);
        sent_.mount=p.mount; sent_.riding=p.riding;
    }
    unsigned mask=(p.sheathed!=sent_.sheathed ? 1u : 0u)|(p.attached!=sent_.attached ? 2u : 0u)|
                  (p.active!=sent_.active ? 4u : 0u)|(p.worn!=sent_.worn ? 16u : 0u);
    if (!mask) return;
    out.fragment(62,3183,4,mask);
    if (mask&1) bits(out,sent_.sheathed=p.sheathed);
    if (mask&2) bits(out,sent_.attached=p.attached);
    if (mask&4) bits(out,sent_.active=p.active);
    if (mask&16) { pieces(out,p,++sequence_); sent_.worn=p.worn; }
    add(62);
}

} // namespace everward
