#pragma once

#include "game/Dialogue.hpp"
#include <algorithm>
#include <iomanip>
#include <optional>
#include <ostream>

namespace everward {

// Static audit of the installed rules, never a claim of client verification.
// Count objectives once, even when several NPCs offer the same objective.
inline void questCoverage(Quests const& quests, std::ostream& out) {
    auto const& rules=quests.rules();
    std::optional<Dialogue> dialogue;
    if (std::filesystem::is_regular_file(quests.directory()/"dialogue.sqlite"))
        dialogue.emplace(quests.directory());
    struct Totals {
        std::size_t catalog{}, accepted{}, offered{}, placed{};
        void add(bool valid,bool giver,bool endpoints) {
            ++catalog;
            accepted+=valid;
            offered+=valid && giver;
            placed+=valid && endpoints;
        }
    };
    Totals all;
    std::map<std::string,Totals> categories;
    std::map<std::string,std::size_t> blockers;
    struct Tasks { std::size_t count{},unsupported{}; };
    std::map<std::string,Tasks> types;
    auto printable=[](std::string value) {
        for (char& c:value) if (static_cast<unsigned char>(c)<32 || c==127) c='?';
        return value;
    };
    for (auto const& [key,rule]:rules.quests) {
        auto reason=quests.ruleBlocker(key);
        if (!reason.empty()) ++blockers[std::string(reason)];
        bool giver=!rule.offers.empty();
        bool placed=dialogue && std::ranges::any_of(rule.offers,[&](auto& npc){return dialogue->placed(npc);});
        bool destination=dialogue && dialogue->placed(rule.destination);
        all.add(reason.empty(),giver,placed && destination);
        categories[rule.type].add(reason.empty(),giver,placed && destination);
        out<<"quest.entry key="<<key<<" id="<<std::quoted(printable(rule.id))
           <<" category="<<std::quoted(printable(rule.type))<<" level="<<rule.level
           <<" blocker="<<std::quoted(printable(std::string(reason)))<<" offers="<<rule.offers.size()
           <<" destination="<<std::quoted(printable(rule.destination))
           <<" prerequisite="<<std::quoted(printable(rule.requiresAchievement))
           <<" achievement="<<std::quoted(printable(rule.achievement));
        if (dialogue) out<<" giver_placed="<<placed<<" destination_placed="<<destination;
        out<<'\n';
        for (auto const& npc:rule.offers) {
            out<<"quest.giver key="<<key<<" npc="<<std::quoted(printable(npc));
            if (dialogue) out<<" placed="<<dialogue->placed(npc);
            out<<'\n';
        }
        for (auto const& task:rule.tasks) {
            auto& counts=types[task.type];
            ++counts.count;
            std::string_view issue;
            if (!quests.supportsTask(task)) {
                ++counts.unsupported;
                issue="unsupported";
            } else if (task.type=="taskobjective" && !quests.ruleBlocker(tradeKey(task.name)).empty())
                issue="child-unresolved";
            else if (task.type=="taskgamemode" || task.type=="taskgameevent")
                issue="event-source-unverified";
            else if (dialogue && (task.type=="taskconversationtopic" || task.type=="taskconversationstate")) {
                if (!dialogue->placed(task.name)) issue="speaker-unplaced";
                else if (task.type=="taskconversationtopic" && !dialogue->definesTopic(task.name,tradeKey(task.topic)))
                    issue="topic-undefined";
            }
            if (!issue.empty())
                out<<"quest.issue key="<<key<<" task="<<std::quoted(printable(task.id))
                   <<" type="<<std::quoted(printable(task.type))<<" issue="<<issue
                   <<" name="<<std::quoted(printable(task.name))<<" target="<<std::quoted(printable(task.target))
                   <<" topic="<<std::quoted(printable(task.topic))<<" tag="<<std::quoted(printable(task.tag))<<'\n';
        }
    }
    for (auto const& [name,t]:types)
        out<<"quest.tasks type="<<std::quoted(printable(name))<<" instances="<<t.count<<" unsupported="<<t.unsupported<<'\n';
    for (auto const& [reason,count]:blockers)
        out<<"quest.blocker reason="<<std::quoted(printable(reason))<<" objectives="<<count<<'\n';
    auto summarize=[&](Totals const& t) {
        out<<" catalog="<<t.catalog<<" rules_supported="<<t.accepted<<" supported_with_offer="<<t.offered;
        if (dialogue) out<<" supported_endpoints_placed="<<t.placed;
        out<<'\n';
    };
    for (auto const& [name,t]:categories) {
        out<<"quest.category name="<<std::quoted(printable(name));
        summarize(t);
    }
    out<<"quest.coverage dialogue="<<(dialogue ? "checked" : "absent");
    summarize(all);
}
} // namespace everward
