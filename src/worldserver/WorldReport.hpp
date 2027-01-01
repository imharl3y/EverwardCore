#pragma once

#include "worldserver/Market.hpp"
#include "worldserver/Social.hpp"
#include <chrono>
#include <sstream>

namespace everward {
// Build the report from a single database revision. Never include identity
// data, account bindings, invitation contents or raw extension payloads.
inline std::string worldReport(Checkpoint const& state, std::int64_t revision, bool extensions) {
    auto roster=social::read(state.profiles);
    social::validate(roster);
    std::size_t parties=0,companies=0,members=0,links=0,quests=0,done=0,timers=0;
    std::size_t asks=0,bids=0,expired=0;
    auto const now=std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    std::set<std::string> orderIds,itemIds;
    for (auto const& [id,c]:state.profiles) {
        auto const& m=roster.at(id);
        parties+=m.leader==id;
        companies+=m.chief==id;
        members+=m.chief!=0;
        links+=m.friends.size();
        quests+=c.quests.active.size();
        done+=c.quests.completed.size();
        timers+=c.extensions.contains("consumables");
        for (auto const* items:{&c.inventory.bag,&c.inventory.worn,&c.inventory.reserve})
            for (auto const& [slot,item]:*items)
                if (!itemIds.insert(item.instance).second) throw std::runtime_error("Duplicate inventory instance");
        for (auto const& o:market::detail::read(c)) {
            if (!orderIds.insert(o.key).second || (!o.bid() && !itemIds.insert(o.item.instance).second))
                throw std::runtime_error("Duplicate order or escrowed item");
            if (o.expires<=now) ++expired;
            else if (o.bid()) ++bids;
            else ++asks;
        }
    }
    std::ostringstream out;
    out<<"EVERWARDCORE    /    SAVED WORLD    /    revision "<<revision<<"   tick "<<state.tick
       <<"\nCharacters "<<state.profiles.size()<<"   extensions "<<(extensions?"enabled":"disabled")
       <<"   timer records "<<timers<<"\nMarket   sell "<<asks<<"   buy "<<bids<<"   expired "<<expired
       <<"\nSocial   friendships "<<links/2<<"   groups "<<parties<<"   companies "<<companies
       <<"   company members "<<members<<"\nQuests   active "<<quests<<"   completed "<<done<<'\n';
    return out.str();
}
} // namespace everward
