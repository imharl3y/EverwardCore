#pragma once
#include "game/Inventory.hpp"
#include "game/QuestRules.hpp"
#include "game/StatusEffects.hpp"
#include "game/World.hpp"
#include <algorithm>
#include <string>
#include <string_view>

namespace everward::gmtools {
// Route aliases to the original handlers so permission checks, validation
// and replication stay identical. Never supply a target account or player.
inline std::string canonical(std::string text) {
    std::size_t used=0;
    for (char c:text) {
        if (c==' ' && (!used || text[used-1]==' ')) continue;
        text[used++]=c>='A' && c<='Z' ? static_cast<char>(c-'A'+'a') : c;
    }
    if (used && text[used-1]==' ') --used;
    text.resize(used);
    if (text=="tele" || text.starts_with("tele ")) return "teleport"+text.substr(4);
    if (text=="character level" || text.starts_with("character level ")) return text.substr(10);
    if (text=="reset stats") return "reset attributes";
    if (text=="cooldown") return "cooldowns reset";
    if (text.starts_with("commands ")) return "help "+text.substr(9);
    return text;
}

// Only static command names and outcomes are suitable for the server log.
// In particular a misspelling or unsupported chat slash command can contain
// private text. Do not return a view into the submitted line.
enum class Issue { none, unknown, permission, usage, missing, unavailable, inventory, grant, busy };

struct Command {
    std::string_view name;
    int rank;
    std::string_view arguments{};
};

inline Command identify(std::string_view text) {
    static constexpr Command commands[]{
        {"help debug",1},{"help planned",1},{"help",0},{"commands",0},{"gps",0},{"server info",0},
        {"pinfo",1},{"lookup tele",1,"[text]"},{"lookup item",1,"<name or ID>"},
        {"iteminfo",1,"<ID or exact name>"},{"list item",1,"<ID or exact name>"},
        {"debug position",1},{"debug collision",1},{"debug combat",1},{"debug ai",1},{"debug performance",1},
        {"debug structures",1},{"structure",2,"<id> off|on"},
        {"debug timing",1},{"debug storage",1},{"debug saves",1},{"debug checks",1},
        {"debug check",1,"<key> pass|fail|reset"},
        {"teleport",2,"<town or login>"},{"additem",2,"<ID or exact name> [count]"},
        {"removeitem",2,"<ID or exact name> [count]"},{"repairitems",2},{"heal",2},
        {"level",2,"<level>"},{"xp",2,"<amount>"},{"gold",2,"<amount>"},
        {"reset attributes",2},{"cooldowns reset",2},
#ifdef EVERWARD_NATIVE_TRANSPORT
        {"account addon",0},{"lookup itemset",1,"[text]"},{"list auras",1,"[text]"},
        {"lookup quest",1,"<ID fragment>"},{"quest status",1,"<ID or numeric key>"},
        {"additemset",2,"<set> <light|medium|heavy>"},
#endif
    };
    for (auto cmd:commands) {
        auto n=cmd.name.size();
        if (text.starts_with(cmd.name) && (text.size()==n || text[n]==' ')) return cmd;
    }
    return {"unknown",0};
}

struct Attempt {
    Command command{"unknown",0};
    Issue issue=Issue::none;

    template<class Allowed>
    bool authorize(std::string_view text,Allowed allowed) {
        command=identify(text);
        if (command.name=="unknown") issue=Issue::unknown;
        else if (!allowed(command.rank)) issue=Issue::permission;
        else if (command.arguments.empty() ? text.size()!=command.name.size() :
                 (command.arguments.front()!='[' && text.size()==command.name.size())) issue=Issue::usage;
        else issue=Issue::none;
        return issue==Issue::none;
    }

    std::string message() const {
        switch (issue) {
        case Issue::unknown: return "Unknown command. Use .commands to see available commands.";
        case Issue::permission: return "Permission denied. Use .commands to see your available commands.";
        case Issue::missing: return "No matching entry. Check the name or ID.";
        case Issue::unavailable: return "Command unavailable in the current state.";
        case Issue::inventory: return "Check free bag slots and available unlocked items.";
        case Issue::grant: return "Item rules prevented this grant. No items added.";
        case Issue::busy: return "Command queue full. Wait for the last reply and retry.";
        case Issue::usage:
            return "Use ."+std::string(command.name)+(command.arguments.empty()?"":" "+std::string(command.arguments));
        case Issue::none: return {};
        }
        return {};
    }

    std::string diagnostic() const {
        static constexpr std::string_view reasons[]{"ok","unknown","permission","usage","missing",
                                                   "unavailable","inventory","grant","busy"};
        std::string label(command.name);
        std::replace(label.begin(),label.end(),' ','_');
        return (issue==Issue::none?"accepted command=":"refused command=")+label+
               " reason="+std::string(reasons[static_cast<unsigned>(issue)]);
    }
};

inline std::string itemCounts(Character const& c,int definition) {
    auto count=[&](auto const& slots) {
        std::int64_t n=0;
        for (auto const& [slot,item]:slots) if (item.definition==definition) n+=item.count;
        return n;
    };
    std::int64_t stored=0;
    for (auto const& [site,items]:c.storage) stored+=count(items);
    return std::to_string(definition)+" | bag "+std::to_string(count(c.inventory.bag))+
        " | equipped "+std::to_string(count(c.inventory.worn))+
        " | reserve "+std::to_string(count(c.inventory.reserve))+" | storage "+std::to_string(stored);
}

inline int repair(EquipmentRules const& equipment,Inventory& inventory) {
    auto next=inventory;
    int repaired=0;
    for (auto slots:{&next.bag,&next.worn}) {
        for (auto& [slot,item]:*slots) {
            if (item.count!=1 || item.unsetCondition || equipment.slots(item.definition).none()) continue;
            auto [limit,current]=equipment.condition(item);
            if (limit<=current) continue;
            item.durability=limit;
            ++repaired;
        }
    }
    equipment.validate(next);
    inventory=std::move(next);
    return repaired;
}

inline std::string searchKey(std::string_view text) {
    std::string out;
    for (char c:text) {
        if (c>='A' && c<='Z') c=static_cast<char>(c-'A'+'a');
        if ((c>='a' && c<='z') || (c>='0' && c<='9')) out+=c;
    }
    return out;
}

// Keep private replies within the original chat envelope, even when
// hundreds of objectives or many status effects match a short filter.
struct Matches {
    std::string text;
    bool append(std::string const& line) {
        if (text.size()+line.size()>700) {
            text+=" ... narrow the filter";
            return false;
        }
        if (!text.empty()) text+=" | ";
        text+=line;
        return true;
    }
};

inline std::string quests(std::map<std::uint32_t,QuestRule> const& records,QuestState const& journal,
                          std::string const& filter,bool exact) {
    auto key=searchKey(filter);
    if (key.empty()) return "Specify a quest ID or numeric key.";
    Matches out;
    for (auto const& [id,q]:records) {
        auto number=std::to_string(id);
        if (exact ? (filter!=number && tradeKey(filter)!=id) :
                    (number!=filter && !searchKey(q.id).contains(key))) continue;
        auto active=journal.active.find(id);
        auto line=number+" "+q.id+" Lv"+std::to_string(q.level);
        if (active!=journal.active.end()) line+=" active";
        else if (journal.completed.contains(id)) line+=" completed";
        else line+=" not started";
        if (exact) {
            line+=" "+q.type;
            if (!q.requiresAchievement.empty()) line+=" requires "+q.requiresAchievement;
            if (active!=journal.active.end()) {
                for (auto const& [task,count]:active->second) {
                    if (line.size()>560) { line+=" ..."; break; }
                    line+=" task "+std::to_string(task)+"="+std::to_string(count);
                }
            }
        }
        if (!out.append(line)) break;
    }
    return out.text.empty()?"No matching quest ID":out.text;
}

inline std::string auras(StatusEffects const& statuses,std::map<std::uint32_t,std::string> const& names,
                         StatusEffects::Tick now,std::string_view filter) {
    auto key=searchKey(filter);
    Matches out;
    for (auto const& [id,e]:statuses.active()) {
        if (!e.activeAt(now)) continue;
        auto it=names.find(id.first);
        auto name=it==names.end()?std::to_string(id.first):it->second;
        if (!searchKey(name).contains(key)) continue;
        auto seconds=1+(e.end-now-1)/World::ticksPerSecond;
        if (!out.append(name+" x"+std::to_string(e.stacks)+" "+std::to_string(seconds)+"s")) break;
    }
    return out.text.empty()?"No matching active effects":out.text;
}
} // namespace everward::gmtools
