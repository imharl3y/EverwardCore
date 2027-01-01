#include "game/Trades.hpp"
#include "game/ShedTransport.hpp"
#include "game/Quests.hpp"

#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace everward {
namespace {
using Id = CombatId;
using std::to_string;
void check(bool ok, char const* message) {
    if (!ok) throw std::invalid_argument(message);
}
FishPlan planned(WorkOrder const& j) { return {j.ticks,j.tool,j.definition,j.xp}; }
}

Trades::Trades(World const& world, std::map<Id,Character>& characters, Battle& battle, Combat& combat,
               std::filesystem::path const& dir, Combat::Events emit)
    : world_(world), characters_(characters), battle_(battle), combat_(combat), directory_(dir), levels_(dir/"levels.json"),
      skills_(dir), storage_(dir), gathering_(dir,world,battle), crafting_(dir), emit_(std::move(emit)) {
    if (std::filesystem::exists(dir/"fishing.sqlite")) fishing_.emplace(dir,world);
    sync();
}

void Trades::sync() {
    auto& w = battle_.work;
    if (w.catalog.empty()) w.catalog = gathering_.identity();
    check(w.catalog == gathering_.identity(),"Gathering catalog differs from saved world");
    for (auto& [id,c] : characters_) {
        skills_.validate(c);
        storage_.validate(c);
    }
    for (auto& [id,j] : w.jobs)
        if (j.fishing) fishing().validate(characters_.at(id),j.x,j.y,planned(j));
    HarvestCollision::restore(world_.map(),w);
}

Fishing const& Trades::fishing() const {
    check(fishing_.has_value(),"Fishing requires a local fishing catalog");
    return *fishing_;
}

Vec3 Trades::position(Id id) const {
    auto& e = world_.entity(id);
    return {e.x,e.y,e.z};
}

void Trades::requireIdle(Id id) const {
    check(!battle_.work.jobs.contains(id),"Finish or cancel the active job first");
}

bool Trades::reserved(Id node) const {
    return std::ranges::any_of(battle_.work.jobs,[&](auto& entry){ return entry.second.node == node; });
}

void Trades::start(Id id, WorkOrder j) {
    auto now = static_cast<Id>(world_.tick());
    check(j.ticks > 0 && j.ticks <= static_cast<Id>(World::maxTick)-now,"Job clock exhausted");
    j.origin = position(id);
    j.due = now+j.ticks;
    battle_.work.jobs.emplace(id,j);
    emit_("trade.started","id="+to_string(id)+" ticks="+to_string(j.ticks)+" due="+to_string(j.due));
}

GatherPlan Trades::gather(Id id, Id node) {
    combat_.requireAlive(id);
    combat_.encounters().requireParticipant(id);
    requireIdle(id);
    check(!battle_.work.depleted.contains(node),"Resource is depleted");
    check(!reserved(node),"Resource already in use");
    auto p = gathering_.plan(characters_.at(id),node);
    start(id,{node,0,p.tool,{},false,0,0,0,0,p.ticks});
    lastGather_.erase(id);
    return p;
}

void Trades::fish(Id id, double x, double y) {
    combat_.requireAlive(id);
    combat_.encounters().requireParticipant(id);
    requireIdle(id);
    auto p = fishing().plan(characters_.at(id),x,y,random_);
    start(id,{0,0,p.tool,{},true,x,y,p.definition,p.xp,p.ticks});
}

bool Trades::cancel(Id id) {
    if (!battle_.work.jobs.erase(id)) return false;
    emit_("trade.cancelled","id="+to_string(id));
    return true;
}

// Stage inventory, recipe history, coin and both XP tracks before publishing.
void Trades::publish(Character&& next, std::uint32_t skill, Id xp, std::string const& event) {
    auto id = next.id;
    if (xp) levels_.award(next,skills_.award(next,skill,xp),false);
    if (!event.empty()) levels_.award(next,skills_.event(event),false);
    if (quests_ && !next.quests.active.empty()) quests_->refresh(next);
    storage_.validate(next);
    auto before = combat_.maximum(id);
    characters_.at(id) = std::move(next);
    combat_.resize(id,before);
    ++completedChanges_;
}

CraftResult Trades::craft(Id id, std::string const& station, std::uint32_t recipe, int quantity,
                          std::vector<int> const& choices) {
    using namespace std::chrono;
    combat_.requireAlive(id);
    requireIdle(id);
    auto next = characters_.at(id);
    auto epoch = duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
    auto result = crafting_.craft(next,position(id),station,recipe,quantity,choices,epoch,random_);
    if (quests_ && !next.quests.active.empty())
        quests_->crafted(next,crafting_.recipe(recipe).name,quantity);
    publish(std::move(next),result.skill,result.xp);
    return result;
}

void Trades::transfer(Id id, bool deposit, std::string const& town, int slot, int count, std::string const& uuid,
                      ShedTransport const* session) {
    combat_.requireAlive(id);
    requireIdle(id);
    auto& c = characters_.at(id);
    if (deposit && quests_ && c.inventory.bag.contains(slot))
        check(!quests_->rules().missionItems.contains(c.inventory.bag.at(slot).definition),
              "Quest items must remain in the bag");
    if (session) {
        check(session->shown()==town,"Storage selection changed");
        storage_.transfer(c,position(id),*session,deposit,slot,count,uuid);
    }
    else if (deposit) storage_.deposit(c,position(id),town,slot,count,uuid);
    else storage_.withdraw(c,position(id),town,slot,count,uuid);
    if (quests_) quests_->refresh(c);
    ++completedChanges_;
}

void Trades::finish(Id id, WorkOrder const& j) {
    auto next = characters_.at(id);
    if (j.fishing) {
        fishing().finish(next,j.x,j.y,planned(j));
        publish(std::move(next),tradeKey("Fishing"),j.xp);
        emit_("trade.fished","id="+to_string(id)+" definition="+to_string(j.definition)+" xp="+to_string(j.xp));
    } else {
        auto r = gathering_.finish(next,j.node,j.tool,random_);
        check(r.regrowTick > static_cast<Id>(world_.tick()),"Resource no longer available");
        HarvestCollision::checkDepletion(world_,j.node);
        if (quests_ && !next.quests.active.empty())
            quests_->gathered(next,r.source);
        publish(std::move(next),r.skill,r.xp,r.event);
        HarvestCollision::deplete(world_,battle_.work,j.node,r.regrowTick);
        emit_("trade.gathered","id="+to_string(id)+" node="+to_string(j.node)+" xp="+to_string(r.xp)+
              " ready="+to_string(r.regrowTick));
        lastGather_.insert_or_assign(id,std::move(r));
    }
}

void Trades::tick() {
    auto now = static_cast<Id>(world_.tick());
    auto& w = battle_.work;
    HarvestCollision::regrow(world_,w);
    for (auto it = w.jobs.begin(); it != w.jobs.end();) {
        auto& [id,job] = *it;
        if (!battle_.population.participants.contains(id) || battle_.players.at(id).health<=0 ||
            position(id)!=job.origin) {
            emit_("trade.cancelled","id="+to_string(id));
        } else if (job.due<=now) {
            try { finish(id,job); }
            catch (std::invalid_argument const& e) {
                emit_("trade.interrupted","id="+to_string(id)+" reason="+e.what());
            }
        } else {
            ++it;
            continue;
        }
        it = w.jobs.erase(it);
    }
}

} // namespace everward
