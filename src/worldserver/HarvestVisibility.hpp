#pragma once
#include "game/Battle.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <span>
#include <string_view>

namespace everward {
// The world owns the regrowth tick. A connection can rebuild a placed
// reference from the catalog, but must never borrow another plant's suffix.
class HarvestVisibility {
public:
    using Reference=std::array<std::uint8_t,16>;
    static constexpr CombatId placed=(CombatId{1}<<40)+(CombatId{1}<<39),carcass=CombatId{1}<<41;
    struct Site { Reference ref{}; Vec3 position{}; CombatId due{}; };
    static std::optional<Reference> reference(std::string_view hex) {
        if (hex.size()!=16) return {};
        constexpr std::string_view digits="0123456789abcdef";
        Reference ref{};
        for (std::size_t i=0;i<8;++i) {
            auto hi=digits.find(hex[2*i]),lo=digits.find(hex[2*i+1]);
            if (hi==digits.npos || lo==digits.npos) return {};
            ref[i]=static_cast<std::uint8_t>(hi*16+lo);
        }
        return ref;
    }
    void remember(CombatId id,CombatId due,Vec3 position,std::span<std::uint8_t const,16> bytes) {
        if (id<=0 || id>=carcass) return;
        auto& site=sites_[id];
        std::ranges::copy(bytes,site.ref.begin());
        site.position=position;
        site.due=due;
    }
    template<class Lookup,class Locate,class Publish>
    void scan(WorkState const& work,Vec3 player,Lookup lookup,Locate locate,Publish publish) {
        std::erase_if(sites_,[&](auto const& row){
            auto it=work.depleted.find(row.first);
            return it==work.depleted.end() || it->second!=row.second.due;
        });
        for (auto it=work.depleted.lower_bound(placed);it!=work.depleted.end() && it->first<carcass;++it) {
            auto [id,due]=*it;
            if (sites_.contains(id)) continue;
            auto ref=reference(lookup(id));
            if (!ref) continue;
            auto position=locate(id);
            if (position) sites_.emplace(id,Site{*ref,*position,due});
        }
        for (auto const& [id,site]:sites_)
            if (std::hypot(player.x-site.position.x,player.y-site.position.y)<=100)
                publish(id,site);
    }
private:
    std::map<CombatId,Site> sites_;
};
} // namespace everward
