#pragma once

#include "game/Quests.hpp"

#include <stdexcept>
#include <utility>

namespace everward {
// ObjectivesComponent, interest 1, fragment 22. Full vectors have implicit
// indices. Only activation instances are exposed to pin/abandon requests.
struct NativeJournal {
    using Key=std::uint32_t;
    using Instances=std::map<Key,std::int64_t>;
    struct Task { std::uint64_t instance; std::uint32_t index,key,count,state; };
    std::vector<std::uint8_t> data;

    void fixed(std::uint64_t n,unsigned width=1) {
        while (width) data.push_back(static_cast<std::uint8_t>(n>>(8*--width)));
    }
    void number(std::size_t value) {
        if (!std::in_range<std::uint32_t>(value)) throw std::length_error("Journal field too long");
        auto n=static_cast<std::uint32_t>(value);
        unsigned extra=0;
        while (n>=(1ULL<<(7*(extra+1)))) ++extra;
        auto bits=7-extra;
        fixed((0xffu<<(8-extra))|(n&((1u<<bits)-1)));
        for (n>>=bits;extra;--extra,n>>=8) fixed(n);
    }
    void full(std::uint32_t sequence,std::size_t entries) {
        fixed(0); fixed(1); number(sequence); number(entries);
    }
    static std::vector<Task> tasks(Quests const& rules,Character const& c,Key key,std::uint64_t instance) {
        auto const& all=rules.rules().quests.at(key).tasks;
        std::vector<int> states(all.size(),1),counts(all.size());
        for (auto step:rules.steps(c,key)) {
            auto const& t=all.at(step.index);
            bool reversible=t.stay || t.type=="taskhaveitems" || t.type=="taskhaveandreturnitems" ||
                t.type=="taskgatheritems" || t.type=="taskgatherandreturnitems" || t.type=="taskrequiregatheritems";
            counts[step.index]=step.count;
            if (step.done) states[step.index]=reversible ? 3 : 2;
        }
        std::vector<Task> rows;
        for (std::size_t i=0;i<all.size();++i) {
            auto const& task=all[i];
            bool reversible=false;
            for (int child:task.children) {
                if (states[child]>1) ++counts[i];
                if (states[child]==3) reversible=true;
            }
            if (!counts[i]) continue;
            if (!task.children.empty() && (task.type=="partialtaskcontainer" ||
                static_cast<std::size_t>(counts[i])==task.children.size())) states[i]=reversible ? 3 : 2;
            rows.push_back({instance,static_cast<Key>(i),tradeKey(task.id),static_cast<Key>(counts[i]),
                            static_cast<Key>(states[i])});
        }
        return rows;
    }
    // The first turn-in identifies the completed instance and retains its
    // final task state. The follow-up replaces all four vectors.
    static std::vector<std::uint8_t> encode(Quests const& journal,Character const& c,
            Instances const& ids,Key seq,Key completing=0) {
        NativeJournal out;
        out.number(22); out.number(3857); out.fixed(2); out.fixed(completing ? 0x14 : 0x1e);
        if (completing) {
            out.full(seq,1); out.fixed(ids.at(completing),8);
        } else {
            out.full(seq,c.quests.pinned.size());
            for (auto key:c.quests.pinned) out.fixed(ids.at(key),8);
            out.full(seq,0);
            out.full(seq,c.quests.active.size());
            for (auto const& [key,progress]:c.quests.active) {
                out.fixed(key,4); out.fixed(ids.at(key),8);
                // NPC objectives have no board mission, provider, time or territory.
                out.data.insert(out.data.end(),30,0);
                out.fixed(1);
                out.data.insert(out.data.end(),13,0);
            }
        }
        std::vector<Task> all;
        for (auto const& [key,progress]:c.quests.active) {
            auto rows=tasks(journal,c,key,ids.at(key));
            all.insert(all.end(),rows.begin(),rows.end());
        }
        out.full(seq,all.size());
        for (auto const& row:all) {
            if (row.index>255) throw std::length_error("Invalid objective task index");
            out.fixed(row.instance,8); out.fixed(row.index); out.fixed(row.key,4);
            out.fixed(row.count,4); out.fixed(row.state);
        }
        return std::move(out.data);
    }
};
} // namespace everward
