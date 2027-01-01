#include "game/Quests.hpp"
#include "game/QuestLimits.hpp"
#include "game/BundledContent.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace everward {
namespace {
using Key = std::uint32_t;
using Counts = std::map<int,int>;
using Text = std::string_view;
constexpr std::size_t maxPins = 8;

void require(bool ok, char const* reason = "Invalid quest progress") {
    if (!ok) throw std::invalid_argument(reason);
}

std::string lower(Text text) {
    std::string result(text);
    for (char& c : result) if (c >= 'A' && c <= 'Z') c += 'a'-'A';
    return result;
}

// Parse the whole requirement, including branches whose truth is already
// known. Malformed expressions must never unlock an offer.
struct Requirement {
    std::set<std::string> const& known;
    Text input;
    bool valid{true};

    bool take(Text token) {
        input.remove_prefix(std::min(input.size(),input.find_first_not_of(" \t\r\n")));
        if (!input.starts_with(token)) return false;
        input.remove_prefix(token.size());
        return true;
    }
    bool term(int depth) {
        if (depth > 64) { valid = false; return false; }
        if (take("!")) return !term(depth+1);
        if (take("(")) {
            bool result = either(depth+1);
            if (!take(")")) valid = false;
            return result;
        }
        auto n = input.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.");
        if (!n || input.empty()) { valid = false; return false; }
        auto name = input.substr(0,n);
        input.remove_prefix(name.size());
        return BundledContent::unlocked(known,lower(name));
    }
    bool both(int depth) {
        bool result = term(depth);
        while (take("&&")) result = term(depth) && result;
        return result;
    }
    bool either(int depth) {
        bool result = both(depth);
        while (take("||")) result = both(depth) || result;
        return result;
    }
};

bool inventoryTask(Text t) {
    return t=="taskhaveitems" || t=="taskhaveandreturnitems" || t=="taskgatheritems" ||
           t=="taskgatherandreturnitems" || t=="taskrequiregatheritems";
}
bool gatheringTask(Text t) {
    return t=="taskgatheritems" || t=="taskgatherandreturnitems" || t=="taskrequiregatheritems";
}
bool handIn(Text t) { return t=="taskhaveandreturnitems" || t=="taskgatherandreturnitems"; }
bool areaTask(Text t) { return t=="tasktriggerarea" || t=="taskgotopoitag" || t=="taskgotopoitagonterritory"; }

// TaskCraftMultipleRecipes stores a list of eligible recipe IDs in ItemDropVC
// (e.g. Quest_03194_Task_18). The craft event names a single recipe. Never
// interpret this list as creature families or count one batch multiple times.
bool recipeList(Text csv, Text recipe = {}) {
    bool matched=false;
    for (;;) {
        auto separator=csv.find(',');
        auto token=csv.substr(0,separator);
        auto start=token.find_first_not_of(" \t");
        if (start==Text::npos) return false;
        token=token.substr(start,token.find_last_not_of(" \t")-start+1);
        matched|=recipe==token;
        if (separator==Text::npos) return recipe.empty() || matched;
        csv.remove_prefix(separator+1);
    }
}

Key eventTarget(QuestTask const& t, QuestEvent event) {
    switch (event) {
    case QuestEvent::ScreenOpened:
        if (t.type=="taskopenuiscreen") return tradeKey(t.topic);
        break;
    case QuestEvent::ItemUsed:
        if (t.type=="taskuseitems") return static_cast<Key>(t.definition);
        break;
    case QuestEvent::Interaction:
        if (t.type=="taskinteract") return tradeKey(t.tag);
        break;
    case QuestEvent::GameEvent:
        if (t.type=="taskgameevent") return tradeKey(t.target);
        break;
    case QuestEvent::ModeEntered:
        if (t.type=="taskgamemode") return tradeKey(t.target);
        break;
    }
    return 0;
}

bool supported(QuestTask const& task, EquipmentRules const& equipment) {
    auto& t = task.type;
    if (!task.children.empty())
        return t=="simpletaskcontainer" || t=="consecutivetaskcontainer" || t=="partialtaskcontainer";
    if (inventoryTask(t) || t=="taskgiveitem" || t=="taskremoveitem")
        return task.definition && equipment.stack(task.definition)>0 && (t!="taskgiveitem" || task.quantity<=10000);
    if (t=="taskachievement" || t=="taskunlockachievement" || t=="tasklockachievement" ||
        t=="taskconversationstate") return !task.name.empty();
    if (t=="taskconversationtopic") return !task.name.empty() && !task.topic.empty();
    if (t=="taskopenuiscreen") return !task.topic.empty();
    if (t=="taskinteract") return !task.tag.empty() && task.tag!="returntogiver";
    if (t=="taskobjective") return !task.name.empty() && task.quantity==1;
    if (t=="taskuseitems" || t=="taskequipitem") return task.definition>0 && equipment.stack(task.definition)>0;
    if (t=="taskgamemode" || t=="taskgameevent") return !task.target.empty();
    if (t=="taskcraftmultiplerecipes") return recipeList(task.target);
    if (t=="taskrefinerecipe") return !task.target.empty() && task.target.find(',')==std::string::npos;
    if (t=="taskkillcontribution" || t=="taskcraftrecipe") return !task.target.empty();
    if (areaTask(t)) return task.radius>0;
    return t=="taskhavelevel" || t=="taskdie";
}

int inBag(Character const& c, int definition) {
    int total = 0;
    for (auto& [slot,item] : c.inventory.bag) if (item.definition == definition) total += item.count;
    return total;
}

// A give task or an objective drop can grant equipment before the final
// hand-in. Use the same catalog initializer on every route. A failed roll
// must not leave a bare item in a bag that will be retried next tick.
void grantQuest(EquipmentRules const& rules, Inventory& inventory, int definition, int quantity,
                std::function<void(Item&)> const& initialize) {
    if (!initialize || rules.stack(definition)!=1) {
        rules.grant(inventory,definition,quantity);
        return;
    }
    auto next=inventory;
    rules.grant(next,definition,quantity);
    for (auto& [slot,item]:next.bag)
        if (!inventory.bag.contains(slot)) initialize(item);
    rules.validate(next);
    inventory=std::move(next);
}

void take(Character& c, int definition, int amount, bool strict) {
    auto& bag = c.inventory.bag;
    for (auto it=bag.begin(); it!=bag.end() && amount;) {
        auto& item = it->second;
        if (item.definition == definition) {
            int n = std::min(item.count,amount);
            item.count -= n;
            amount -= n;
        }
        if (item.count) ++it;
        else it = bag.erase(it);
    }
    require(!strict || !amount,"Quest turn-in items are missing");
}

// Recompute the dependency graph from leaf counters. A watched bag requirement
// can fall below its target, closing a later step without losing past work.
struct Tree {
    std::vector<bool> done, open;
    Tree(QuestRule const& q, Counts const& progress) : done(q.tasks.size()), open(q.tasks.size()) {
        for (std::size_t i=0; i<q.tasks.size(); ++i) {
            auto& t = q.tasks[i];
            if (t.children.empty()) {
                auto row = progress.find(static_cast<int>(i));
                done[i] = row!=progress.end() && row->second>=t.quantity;
            } else {
                auto finished = [&](int child){ return bool(done.at(child)); };
                done[i] = t.type=="partialtaskcontainer" ? std::ranges::any_of(t.children,finished)
                                                         : std::ranges::all_of(t.children,finished);
            }
        }
        open.back() = !done.back();
        for (auto i=q.tasks.size(); i--;) {
            if (!open[i]) continue;
            auto& t = q.tasks[i];
            for (int child : t.children) {
                if (done[child]) continue;
                open[child] = true;
                if (t.type=="consecutivetaskcontainer") break;
            }
        }
    }
};

// Snapshot eligible steps before delivering an event. Completing one step
// cannot consume the same kill, dialogue choice or craft again in its successor.
bool deliver(QuestRules const& rules, Character& c, auto event) {
    bool advanced=false;
    for (auto& [id,progress] : c.quests.active) {
        auto& q = rules.quests.at(id);
        Tree tree(q,progress);
        for (auto& [index,count] : progress) {
            if (!tree.open[index]) continue;
            auto& t = q.tasks[index];
            int delta=std::min(t.quantity-count,event(t));
            count+=delta;
            advanced|=delta>0;
        }
    }
    return advanced;
}

bool matches(Text csv, std::string const& name, QuestRules const& rules) {
    auto it = rules.families.find(name);
    while (!csv.empty()) {
        auto token = csv.substr(0,csv.find(','));
        csv.remove_prefix(std::min(csv.size(),token.size()+1));
        token.remove_prefix(std::min(token.size(),token.find_first_not_of(" \t")));
        token = token.substr(0,token.find_last_not_of(" \t")+1);
        if (!token.empty() && (token==name || (it!=rules.families.end() && it->second.contains(std::string(token)))))
            return true;
    }
    return false;
}

bool room(QuestRules const& rules, Character const& c, std::string const& type) {
    auto const& limits=questLimits();
    auto group = [](std::string const& name) { return name.starts_with("FactionStory_") ? "FactionStory" : name; };
    auto category = group(type);
    if (!limits.contains(category)) return true;
    int left = limits.at(category);
    for (auto& [id,progress] : c.quests.active)
        if (group(rules.quests.at(id).type)==category && --left==0) return false;
    return true;
}

void removeQuest(Character& c, Key id) {
    std::erase(c.quests.pinned,id);
    c.quests.active.erase(id);
}
} // namespace

Quests::Quests(std::filesystem::path const& dir)
    : directory_(dir), rules_(dir), equipment_(dir/"equipment.json"), levels_(dir/"levels.json") {
    for (auto& [id,q] : rules_.quests) {
        auto& r = q.reward;
        bool items = true;
        for (auto [definition,quantity] : r.items) {
            rewards_.insert(definition);
            if (!equipment_.stack(definition) || quantity>10000) items = false;
        }
        if (q.unsupportedReward) blocked_[id]="catalog-blocked";
        else if (!items) blocked_[id]="invalid-item-reward";
        else if (r.tokens || r.reputation) blocked_[id]="faction-reward";
        else if (r.azoth && r.azothChance!=100) blocked_[id]="conditional-azoth";
        else if (q.tasks.empty() || q.tasks.size()>256) blocked_[id]="journal-size";
        else if (q.destination.empty()) blocked_[id]="missing-turn-in";
        else for (auto const& task:q.tasks) {
            if (!supportsTask(task)) {
                blocked_[id]="unsupported-"+task.type;
                break;
            }
        }
        if (!blocked_.contains(id)) supported_.insert(id);
    }
    // Resolve child objectives from the leaves up. A cycle, missing target or
    // blocked child must never strand an accepted parent in the journal.
    std::set<Key> pending;
    for (auto id:supported_)
        if (std::ranges::any_of(rules_.quests.at(id).tasks,[](auto& t){return t.type=="taskobjective";}))
            pending.insert(id);
    while (std::erase_if(pending,[&](Key id){
        for (auto& t:rules_.quests.at(id).tasks) if (t.type=="taskobjective") {
            auto child=tradeKey(t.name);
            if (!supported_.contains(child) || pending.contains(child) ||
                lower(rules_.quests.at(child).id)!=lower(t.name)) return false;
        }
        return true;
    })) {}
    for (auto id:pending) {
        supported_.erase(id);
        blocked_[id]="unresolved-child-objective";
    }
}

bool Quests::meets(Character const& c, Text expression) {
    if (expression.empty()) return true;
    Requirement req{c.quests.achievements,expression};
    return req.either(0) && req.valid && req.input.empty();
}

bool Quests::supportsTask(QuestTask const& task) const { return supported(task,equipment_); }

Text Quests::ruleBlocker(Key id) const {
    if (!rules_.quests.contains(id)) return "missing-catalog-entry";
    if (auto it=blocked_.find(id); it!=blocked_.end()) return it->second;
    return {};
}

Text Quests::blocker(Character const& c, Key id, std::string const& npc) const {
    if (auto why=ruleBlocker(id); !why.empty()) return why;
    if (c.quests.active.contains(id)) return "already-active";
    auto& q = rules_.quests.at(id);
    if (!q.offers.contains(lower(npc))) return "wrong-giver";
    if (!q.repeatable && c.quests.completed.contains(id)) return "already-completed";
    if (levels_.level(c)<q.level) return "level";
    if (!meets(c,q.requiresAchievement)) return "prerequisite";
    if (!room(rules_,c,q.type)) return "category-full";
    return {};
}

bool Quests::available(Character const& c, Key id, std::string const& npc) const {
    return blocker(c,id,npc).empty();
}

bool Quests::event(Character& c, QuestEvent kind, Key target, int count) const {
    require(target && count>0,"Invalid objective event");
    if (c.quests.active.empty()) return false;
    bool advanced=deliver(rules_,c,[&](QuestTask const& task){
        return eventTarget(task,kind)==target ? count : 0;
    });
    if (advanced) settle(c);
    return advanced;
}

bool Quests::ready(Character const& c, Key id) const {
    if (!c.quests.active.contains(id)) return false;
    return Tree(rules_.quests.at(id),c.quests.active.at(id)).done.back();
}

bool Quests::started(Character const& c, Key id, std::string const& task) const {
    if (!c.quests.active.contains(id)) return false;
    auto& q = rules_.quests.at(id);
    auto& p = c.quests.active.at(id);
    Tree tree(q,p);
    for (std::size_t i=0; i<q.tasks.size(); ++i)
        if (tree.open[i] && lower(q.tasks[i].id)==lower(task)) return true;
    return false;
}

std::vector<QuestStep> Quests::steps(Character const& c, Key id) const {
    std::vector<QuestStep> out;
    if (!c.quests.active.contains(id)) return out;
    auto& q = rules_.quests.at(id);
    auto& p = c.quests.active.at(id);
    Tree tree(q,p);
    for (auto [idx,count] : p)
        if (tree.done[idx] || tree.open[idx]) out.push_back({idx,count,tree.done[idx]});
    return out;
}

void Quests::validate(Character const& c) const {
    auto& state = c.quests;
    require(state.azoth>=0 && state.azoth<=rules_.azothCap,"Invalid Azoth progress");
    for (auto& [territory,s] : state.standing) {
        require(territory>0 && s.rank>=0 && s.xp>=0);
        // Some imported progression IDs lack a standing rank table.
        if (!rules_.standingTerritories.contains(territory)) continue;
        auto rank = static_cast<std::size_t>(s.rank);
        require(rank<=rules_.standing.size() && (rank==rules_.standing.size() ? !s.xp : s.xp<rules_.standing[rank]),
                "Invalid territory standing");
    }
    for (auto id : state.completed)
        require(rules_.quests.contains(id),"Unknown completed quest");
    for (auto& [id,p] : state.active) {
        require(supported_.contains(id),"Unsupported active quest");
        auto& q = rules_.quests.at(id);
        require(!state.completed.contains(id) || q.repeatable);
        for (auto [idx,count] : p) {
            require(idx>=0 && static_cast<std::size_t>(idx)<q.tasks.size());
            auto& t = q.tasks[idx];
            require(t.children.empty() && count>=0 && count<=t.quantity);
        }
    }
    std::set<Key> seen;
    require(state.pinned.size()<=maxPins);
    for (Key id : state.pinned) require(state.active.contains(id) && seen.insert(id).second,"Invalid quest pin");
}

void Quests::pin(Character& c, Key id, bool enabled) const {
    require(c.quests.active.contains(id),"Quest is inactive");
    auto& pins = c.quests.pinned;
    if (!enabled) std::erase(pins,id);
    else if (std::ranges::find(pins,id)==pins.end()) {
        require(pins.size()<maxPins,"Pin limit reached");
        pins.push_back(id);
    }
}

void Quests::accept(Character& c, Key id, std::string const& npc) const {
    require(available(c,id,npc),"Quest unavailable at this NPC");
    Character next = c;
    next.quests.active.try_emplace(id);
    if (next.quests.pinned.size()<maxPins) pin(next,id,true);
    settle(next,id);
    c = std::move(next);
}

void Quests::settle(Character& c, Key accepting) const {
    // Only activation or a one-time transition can drive another pass. Full
    // bags leave an in-progress give step pending until a later inventory edit.
    bool changed;
    do {
        changed = false;
        for (auto& [id,p] : c.quests.active) {
            auto& q = rules_.quests.at(id);
            for (auto& [idx,count] : p) {
                auto& t = q.tasks[idx];
                if (inventoryTask(t.type)) count = std::min(t.quantity,inBag(c,t.definition));
                if (t.type=="taskequipitem" && t.stay)
                    count=std::min(t.quantity,static_cast<int>(std::ranges::count_if(c.inventory.worn,
                        [&](auto& slot){return slot.second.definition==t.definition;})));
            }
            Tree tree(q,p);
            for (std::size_t i=0; i<q.tasks.size(); ++i) {
                auto& t = q.tasks[i];
                if (!tree.open[i] || !t.children.empty()) continue;
                auto [row,added] = p.try_emplace(static_cast<int>(i),0);
                int& count = row->second;
                if (inventoryTask(t.type)) {
                    count = std::min(t.quantity,inBag(c,t.definition));
                    if (added && count>=t.quantity) changed = true;
                    continue;
                }
                if (t.type=="taskgiveitem") {
                    try { grantQuest(equipment_,c.inventory,t.definition,t.quantity,initialize_); }
                    catch (std::invalid_argument const&) {
                        if (id==accepting) throw;
                        continue;
                    }
                } else if (t.type=="taskremoveitem") take(c,t.definition,t.quantity,false);
                else if (t.type=="taskunlockachievement") c.quests.achievements.insert(t.name);
                else if (t.type=="tasklockachievement") c.quests.achievements.erase(t.name);
                else if (t.type=="taskobjective") {
                    if (!c.quests.completed.contains(tradeKey(t.name))) continue;
                } else if (t.type=="taskequipitem") {
                    count=std::min(t.quantity,static_cast<int>(std::ranges::count_if(c.inventory.worn,
                        [&](auto& slot){return slot.second.definition==t.definition;})));
                    if (count<t.quantity) continue;
                }
                else if (t.type=="taskachievement") {
                    if (!BundledContent::unlocked(c.quests.achievements,t.name)) continue;
                } else if (t.type=="taskhavelevel") {
                    auto skill = tradeKey(t.name);
                    int level = t.name.empty() ? levels_.level(c) : c.trades.contains(skill) ? c.trades.at(skill).rank : 0;
                    if (level<t.quantity) continue;
                } else continue;
                count = t.quantity;
                changed = true;
            }
        }
    } while (changed);
}

void Quests::refresh(Character& c) const { settle(c); }

void Quests::complete(Character& c, Key id, std::string const& npc, int territory) const {
    require(c.quests.active.contains(id),"Quest is inactive");
    auto& q = rules_.quests.at(id);
    require(q.destination==lower(npc),"Wrong turn-in NPC");
    Character next = c;
    settle(next);
    require(ready(next,id),"Quest is incomplete");
    auto& p = next.quests.active.at(id);
    // Partial containers describe alternative ways to meet one objective.
    // Several alternatives can watch the same stack. Charge only the first
    // satisfied branch in authored order, never the same delivery twice.
    Tree tree(q,p);
    auto consume = [&](auto&& self, std::size_t index) -> void {
        auto& t = q.tasks[index];
        if (handIn(t.type)) take(next,t.definition,t.quantity,true);
        for (auto child : t.children) {
            if (!tree.done[child]) continue;
            self(self,static_cast<std::size_t>(child));
            if (t.type=="partialtaskcontainer") break;
        }
    };
    consume(consume,q.tasks.size()-1);
    auto& reward = q.reward;
    for (auto [definition,n] : reward.items) grantQuest(equipment_,next.inventory,definition,n,initialize_);
    require(next.currency<=std::numeric_limits<std::int64_t>::max()-reward.copper,"Quest currency overflow");
    next.currency += reward.copper;
    levels_.award(next,reward.xp,false);
    auto& state = next.quests;
    state.azoth = std::min<std::int64_t>(rules_.azothCap,state.azoth + reward.azoth);
    if (rules_.standingTerritories.contains(territory) && reward.standing) {
        auto& s = state.standing[territory];
        s.xp += reward.standing;
        auto& costs = rules_.standing;
        while (static_cast<std::size_t>(s.rank)<costs.size() && s.xp>=costs[s.rank]) {
            s.xp -= costs[s.rank];
            ++s.rank;
        }
        if (static_cast<std::size_t>(s.rank)==costs.size()) s.xp = 0;
    }
    state.completed.insert(id);
    if (!q.achievement.empty()) state.achievements.insert(q.achievement);
    removeQuest(next,id);
    settle(next);
    validate(next);
    c = std::move(next);
}

void Quests::abandon(Character& c, Key id) const {
    require(c.quests.active.contains(id),"Quest is inactive");
    auto& q = rules_.quests.at(id);
    require(q.abandonable,"Quest cannot be abandoned");
    std::set<int> keep = rewards_;
    for (auto& [other,progress] : c.quests.active)
        if (other!=id) for (auto& t : rules_.quests.at(other).tasks) keep.insert(t.definition);
    for (auto [idx,count] : c.quests.active.at(id)) {
        auto& t = q.tasks[idx];
        if (!rules_.missionItems.contains(t.definition) || keep.contains(t.definition)) continue;
        if ((t.type=="taskgiveitem" && count>=t.quantity) || (inventoryTask(t.type) && !t.target.empty()))
            take(c,t.definition,t.quantity,false);
    }
    removeQuest(c,id);
    settle(c);
}

void Quests::talk(Character& c, std::string const& npc, std::string const& topic) const {
    deliver(rules_,c,[&](QuestTask const& t){
        return t.name==lower(npc) && (t.type=="taskconversationstate" ||
               (t.type=="taskconversationtopic" && t.topic==lower(topic))) ? t.quantity : 0;
    });
    settle(c);
}

void Quests::visit(Character& c, Vec3 pos) const {
    if (c.quests.active.empty()) return;
    // Most journals have no location objectives. Avoid building their
    // dependency trees on every simulation step.
    bool watching = false;
    for (auto& [id,progress] : c.quests.active) {
        auto& tasks = rules_.quests.at(id).tasks;
        for (auto [index,count] : progress) {
            auto& task = tasks.at(static_cast<std::size_t>(index));
            if (count<task.quantity && areaTask(task.type)) watching = true;
        }
        if (watching) break;
    }
    if (!watching) return;
    bool hit = false;
    deliver(rules_,c,[&](QuestTask const& t){
        if (!areaTask(t.type) || !(std::hypot(t.x-pos.x,t.y-pos.y)<=t.radius)) return 0;
        hit = true;
        return t.quantity;
    });
    if (hit) settle(c);
}

void Quests::drops(Character& c, std::string const& name, bool gather) {
    if (c.quests.active.empty()) return;
    auto source = lower(name);
    deliver(rules_,c,[&](QuestTask const& t){
        if (!matches(t.target,source,rules_)) return 0;
        if (!gather && t.type=="taskkillcontribution") return 1;
        if (inventoryTask(t.type) && gatheringTask(t.type)==gather && inBag(c,t.definition)<t.quantity &&
            std::uniform_int_distribution<int>(1,100)(rng_)<=t.chance) {
            // The kill or gather already succeeded. A full bag cannot erase
            // that event, and no quest item is credited unless it fits.
            try { grantQuest(equipment_,c.inventory,t.definition,1,initialize_); }
            catch (std::invalid_argument const&) { return 0; }
        }
        return 0;
    });
    settle(c);
}

void Quests::killed(Character& c, std::string const& base) { drops(c,base,false); }
void Quests::gathered(Character& c, std::string const& resource) { drops(c,resource,true); }

void Quests::crafted(Character& c, std::string const& recipe, int count) const {
    require(count>0 && !recipe.empty(),"Invalid crafting event");
    auto name=lower(recipe);
    deliver(rules_,c,[&](QuestTask const& t){
        if (t.type=="taskcraftmultiplerecipes") return recipeList(t.target,name) ? count : 0;
        // Refining has the same confirmed crafting completion and exact
        // CraftingRecipeId target, e.g. Vector_Kiln_Craft -> GypsumOrb.
        return (t.type=="taskcraftrecipe" || t.type=="taskrefinerecipe") && t.target==name ? count : 0;
    });
    settle(c);
}

void Quests::died(Character& c) const {
    deliver(rules_,c,[](QuestTask const& t){ return t.type=="taskdie" ? 1 : 0; });
    settle(c);
}

} // namespace everward
