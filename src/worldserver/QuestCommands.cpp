#include "worldserver/QuestCommands.hpp"
#include "common/Logger.hpp"

#include <algorithm>
#include <charconv>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace everward {
namespace {
using Key = std::uint32_t;
template<class T> T number(std::string_view s) {
    T n{};
    auto end = s.data()+s.size();
    auto [p,err] = std::from_chars(s.data(),end,n);
    if (err!=std::errc{} || p!=end) throw std::invalid_argument("Expected a number");
    return n;
}

void require(bool ok, char const* reason) {
    if (!ok) throw std::invalid_argument(reason);
}
} // namespace

bool questAction(std::string_view action, int n) {
    if (action=="--journal" || action=="--quests") return n==1;
    if (action=="--npcs" || action=="--quest" || action=="--pin" ||
        action=="--unpin" || action=="--abandon") return n==2;
    if (action=="--talk") return n==2 || n==3;
    return (action=="--accept" || action=="--turn-in") && n==3;
}

QuestCommands::QuestCommands(std::filesystem::path const& dir, World const& world, Combat& combat,
                             Trades& trades, Checkpoint& state)
    : world_(world), combat_(combat), trades_(trades), state_(state), quests_(dir), dialogue_(dir) {
    sync();
    combat_.attach(quests_);
    trades_.attach(quests_);
}

void QuestCommands::sync() {
    auto& catalog = state_.battle.questCatalog;
    if (catalog.empty()) catalog = quests_.rules().identity;
    require(catalog==quests_.rules().identity,"Quest rules do not match this world");
    require(dialogue_.population()==state_.battle.population.catalog,"Dialogue belongs to another population");
    for (auto& [id,c] : state_.profiles) quests_.validate(c);
}

// Emit receipts only after the world transaction has committed.
void QuestCommands::report() const {
    Logger output({});
    for (auto& [tag,message] : messages_) output.info(tag,message);
}

bool QuestCommands::execute(Characters& auth, std::string_view action, std::span<char* const> args) {
    auto id = number<CombatId>(args[0]);
    auth.requirePlayer(id);
    auto& c = state_.profiles.at(id);
    auto& e = world_.entity(id);
    Vec3 here{e.x,e.y,e.z};
    auto& rules = quests_.rules().quests;
    auto log = [&](std::string tag,auto write) {
        std::ostringstream out;
        out << "id=" << id;
        write(out);
        messages_.emplace_back(std::move(tag),out.str());
    };
    auto describe = [&](Key key) {
        auto& rule = rules.at(key);
        auto active = c.quests.active.contains(key);
        log("quest.entry",[&](auto& s) {
            s << " quest=" << key << " name=" << std::quoted(rule.id) << " type=" << rule.type
              << " destination=" << std::quoted(rule.destination) << " active=" << active
              << " pinned=" << (std::ranges::find(c.quests.pinned,key)!=c.quests.pinned.end())
              << " completed=" << c.quests.completed.contains(key)
              << " ready=" << (active && quests_.ready(c,key));
        });
        if (!active) return;
        for (auto& step : quests_.steps(c,key)) {
            auto& task = rule.tasks.at(static_cast<std::size_t>(step.index));
            log("quest.step",[&](auto& s) {
                s << " quest=" << key << " task=" << task.id << " type=" << task.type
                  << " name=" << std::quoted(task.name) << " target=" << std::quoted(task.target)
                  << " topic=" << std::quoted(task.topic) << " definition=" << task.definition
                  << " count=" << step.count << " required=" << task.quantity << " done=" << step.done;
            });
        }
    };
    auto preview = [&](Key key) {
        auto& rule = rules.at(key);
        auto& reward = rule.reward;
        log("quest.reward",[&](auto& s) {
            s << " quest=" << key << " name=" << std::quoted(rule.id) << " level=" << rule.level
              << " xp=" << reward.xp << " copper=" << reward.copper << " standing=" << reward.standing
              << " azoth=" << reward.azoth << " chance=" << reward.azothChance;
            for (auto [item,count] : reward.items) s << " item=" << item << "x" << count;
        });
    };
    if (action=="--journal" || action=="--quests") {
        log("quest.journal",[&](auto& s) {
            s << " active=" << c.quests.active.size() << " completed=" << c.quests.completed.size()
              << " pinned=" << c.quests.pinned.size() << " azoth=" << c.quests.azoth;
        });
        for (auto key : c.quests.pinned) describe(key);
        for (auto& [key,progress] : c.quests.active)
            if (std::ranges::find(c.quests.pinned,key)==c.quests.pinned.end()) describe(key);
        for (auto key : c.quests.completed)
            if (!c.quests.active.contains(key)) describe(key);
        for (auto& [territory,p] : c.quests.standing)
            log("quest.standing",[&](auto& s){ s << " territory=" << territory << " rank=" << p.rank << " xp=" << p.xp; });
        return false;
    }
    if (action=="--quest") {
        auto key = number<Key>(args[1]);
        require(c.quests.active.contains(key) || c.quests.completed.contains(key),"Quest is not in your journal");
        describe(key);
        preview(key);
        return false;
    }
    combat_.requireAlive(id);
    if (action=="--npcs") {
        auto npcs = dialogue_.nearby(here,number<double>(args[1]));
        for (auto& npc : npcs) log("quest.npc",[&](auto& s) {
            s << " npc=" << npc.npc << " name=" << std::quoted(npc.name)
              << std::setprecision(12) << " x=" << npc.position.x << " y=" << npc.position.y
              << " z=" << npc.position.z << " territory=" << npc.territory << " reach=" << npc.reach;
        });
        log("quest.nearby",[&](auto& s){ s << " count=" << npcs.size(); });
        return false;
    }
    trades_.requireIdle(id);
    int before = combat_.maximum(id);
    if (action=="--pin" || action=="--unpin" || action=="--abandon") {
        auto key = number<Key>(args[1]);
        if (action=="--abandon") quests_.abandon(c,key);
        else quests_.pin(c,key,action=="--pin");
        log("quest.updated",[&](auto& s){ s << " quest=" << key << " action=" << action.substr(2); });
    } else {
        combat_.encounters().requireParticipant(id);
        auto& speaker = dialogue_.require(here,args[1]);
        auto& npc = speaker.npc;
        int level = combat_.level(id);
        if (action=="--talk") {
            if (args.size()==3) {
                auto choice = dialogue_.choose(c,level,quests_,here,npc,args[2]);
                quests_.talk(c,npc,choice.id);
                log("quest.reply",[&](auto& s){ s << " npc=" << npc << " text=" << std::quoted(choice.response); });
            } else {
                auto visible = dialogue_.view(c,level,quests_,here,npc);
                require(!visible.lines.empty(),"No available conversation with this NPC");
                quests_.talk(c,npc);
            }
            auto menu = dialogue_.view(c,combat_.level(id),quests_,here,npc);
            for (auto& line : menu.lines)
                log("quest.dialogue",[&](auto& s){ s << " npc=" << npc << " text=" << std::quoted(line); });
            for (auto& topic : menu.topics)
                log("quest.topic",[&](auto& s){ s << " topic=" << topic.id << " prompt=" << std::quoted(topic.prompt); });
            for (auto key : menu.offers) {
                log("quest.offer",[&](auto& s){ s << " npc=" << npc << " quest=" << key; });
                preview(key);
            }
            for (auto& [key,progress] : c.quests.active)
                if (rules.at(key).destination==npc && quests_.ready(c,key))
                    log("quest.return",[&](auto& s){ s << " npc=" << npc << " quest=" << key; });
        } else if (action=="--accept") {
            auto key = number<Key>(args[2]);
            auto menu = dialogue_.view(c,level,quests_,here,npc);
            require(menu.offers.contains(key),"Quest is not offered in this conversation");
            quests_.accept(c,key,npc);
            describe(key);
        } else if (action=="--turn-in") {
            auto key = number<Key>(args[2]);
            auto xp = c.xp, coin = c.currency, azoth = c.quests.azoth;
            quests_.complete(c,key,npc,speaker.territory);
            log("quest.completed",[&](auto& s) {
                s << " quest=" << key << " xp=" << c.xp-xp << " copper=" << c.currency-coin
                  << " azoth=" << c.quests.azoth-azoth << " territory=" << speaker.territory;
                for (auto [item,count] : rules.at(key).reward.items) s << " item=" << item << "x" << count;
            });
        } else throw std::invalid_argument("Unknown quest command");
    }
    quests_.validate(c);
    combat_.resize(id,before);
    return true;
}

} // namespace everward
