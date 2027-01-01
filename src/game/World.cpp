#include "game/World.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace everward {
namespace {

constexpr std::uint64_t nanosPerSecond = 1'000'000'000;

// These are persistence constraints on all entities, not player naming rules.
bool validName(std::string_view name) {
    if (name.empty() || name.size() > 255 || name.find_first_not_of(' ') == name.npos)
        return false;
    unsigned remaining = 0, low = 0x80, high = 0xbf;
    for (char ch : name) {
        auto byte = static_cast<unsigned char>(ch);
        if (remaining != 0) {
            if (byte < low || byte > high)
                return false;
            --remaining;
            low = 0x80;
            high = 0xbf;
        } else if (byte < 0x80) {
            if (byte < 0x20 || byte == 0x7f)
                return false;
        } else {
            if (byte < 0xc2 || byte > 0xf4)
                return false;
            remaining = byte < 0xe0 ? 1 : byte < 0xf0 ? 2 : 3;
            // Reject overlong encodings, surrogates and values past U+10FFFF.
            if (byte == 0xe0) low = 0xa0;
            if (byte == 0xed) high = 0x9f;
            if (byte == 0xf0) low = 0x90;
            if (byte == 0xf4) high = 0x8f;
        }
    }
    return remaining == 0;
}

double cellIndex(double coordinate) {
    double value = std::floor(coordinate / World::regionSize);
    return coordinate < 0 && value == 0 ? -1.0 : value;
}

std::int32_t cell(double coordinate) {
    auto value = cellIndex(coordinate);
    if (!std::isfinite(value) || value < INT32_MIN || value > INT32_MAX)
        throw std::invalid_argument("Coordinate outside the region grid");
    return static_cast<std::int32_t>(value);
}

void checkHeight(double z) {
    if (!std::isfinite(z))
        throw std::invalid_argument("Height must be finite");
}

} // namespace

Region World::regionAt(double x, double y) {
    return {cell(x), cell(y)};
}

void World::validate(Entity const& entity) {
    if (entity.id <= 0 || !validName(entity.name))
        throw std::invalid_argument("Expected positive entity ID and nonblank UTF-8 name (1-255 bytes)");
    (void)regionAt(entity.x, entity.y);
    checkHeight(entity.z);
}

void World::attach(std::int64_t id, Region region) {
    auto [it, created] = regions_.try_emplace(region);
    try {
        it->second.insert(id);
    } catch (...) {
        if (created)
            regions_.erase(it);
        throw;
    }
}

void World::detach(std::int64_t id, Region region) {
    auto it = regions_.find(region);
    it->second.erase(id);
    if (it->second.empty())
        regions_.erase(it);
}

void World::spawn(Entity entity) {
    validate(entity);
    auto region = regionAt(entity.x, entity.y);
    auto [it, inserted] = entities_.try_emplace(entity.id, std::move(entity));
    if (!inserted)
        throw std::invalid_argument("Duplicate entity ID");
    try {
        if (map_) {
            auto& e = it->second;
            auto state = map_->place({e.x, e.y, e.z});
            e.z = state.feet.z;
            bodies_.emplace(e.id, state);
        }
        attach(it->first, region);
    } catch (...) {
        bodies_.erase(it->first);
        entities_.erase(it);
        throw;
    }
}

void World::despawn(std::int64_t id) {
    auto const& entity = entities_.at(id);
    detach(id, regionAt(entity.x, entity.y));
    motion_.erase(id);
    bodies_.erase(id);
    entities_.erase(id);
}

void World::relocate(Entity& entity, Point destination) {
    auto from = regionAt(entity.x, entity.y);
    auto to = regionAt(destination.x, destination.y);
    checkHeight(destination.z);
    if (from != to) {
        attach(entity.id, to);
        detach(entity.id, from);
    }
    entity.x = destination.x;
    entity.y = destination.y;
    entity.z = destination.z;
}

void World::move(std::int64_t id, double x, double y, double z, Stature const& stature) {
    if (map_) {
        auto state = map_->place({x, y, z},stature);
        relocate(entities_.at(id), {x, y, state.feet.z});
        bodies_.at(id) = state;
        return;
    }
    relocate(entities_.at(id), {x, y, z});
    motion_.erase(id);
}

Kinematics const& World::body(std::int64_t id) const {
    if (!map_) throw std::logic_error("Configure terrain to use character physics");
    return bodies_.at(id);
}

void World::followHeight(std::int64_t id,double z) {
    if (!std::isfinite(z)) throw std::invalid_argument("Invalid height");
    bodies_.at(id).followHeight=z;
}

void World::walk(std::int64_t id, double vx, double vy, bool jump) {
    auto const& state = body(id);
    if (jump && !state.grounded)
        throw std::invalid_argument("Jump requires ground contact");
    setVelocity(id, vx, vy, jump ? PhysicalMap::jumpSpeed : state.velocity.z);
}

void World::setVelocity(std::int64_t id, double vx, double vy, double vz) {
    auto const& e = entities_.at(id);
    if (!std::isfinite(vx) || !std::isfinite(vy) || !std::isfinite(vz))
        throw std::invalid_argument("Velocity must be finite");
    if (map_) {
        auto& state = bodies_.at(id);
        state.velocity = {vx, vy, vz};
        if (vz > 0) state.grounded = false;
        return;
    }
    if (vx == 0 && vy == 0 && vz == 0)
        motion_.erase(id);
    else
        motion_.insert_or_assign(id, Motion{tick_, {e.x, e.y, e.z}, {vx, vy, vz}});
}

std::vector<Entity> World::snapshot() const {
    std::vector<Entity> result;
    result.reserve(size());
    for (auto const& [id, entity] : entities_)
        result.push_back(entity);
    return result;
}

std::vector<Entity> World::inRegion(Region region) const {
    std::vector<Entity> result;
    if (auto it = regions_.find(region); it != regions_.end()) {
        result.reserve(it->second.size());
        for (auto id : it->second)
            result.push_back(entities_.at(id));
    }
    return result;
}

std::vector<Entity> World::nearby(double x, double y, double z, double radius) const {
    (void)regionAt(x, y);
    checkHeight(z);
    if (!std::isfinite(radius) || radius < 0)
        throw std::invalid_argument("Radius must be finite and nonnegative");
    // Bound work by the number of populated regions, even for huge radii.
    auto bound = [](double axis) {
        return static_cast<std::int32_t>(std::clamp(cellIndex(axis), double(INT32_MIN), double(INT32_MAX)));
    };
    Region lo{bound(x - radius), bound(y - radius)};
    Region hi{bound(x + radius), bound(y + radius)};
    std::vector<Entity> result;
    for (auto it = regions_.lower_bound(lo); it != regions_.end() && it->first <= hi;) {
        // Regions are ordered by (x,y). Skip out-of-range runs in a column
        // without walking its entire population or probing empty columns.
        if (it->first.y < lo.y) {
            it = regions_.lower_bound({it->first.x,lo.y});
            continue;
        }
        if (it->first.y > hi.y) {
            // The loop guard implies x < hi.x here, even at INT32_MAX.
            it = regions_.lower_bound({it->first.x+1,lo.y});
            continue;
        }
        for (auto id : it->second) {
            auto const& e = entities_.at(id);
            if (std::hypot(e.x - x, e.y - y, e.z - z) <= radius)
                result.push_back(e);
        }
        ++it;
    }
    std::ranges::sort(result, {}, &Entity::id);
    return result;
}

void World::restore(std::uint64_t tick, std::vector<Entity> entities) {
    if (tick > maxTick)
        throw std::invalid_argument("Invalid persisted tick");
    // Build a replacement before publishing. Velocity and scheduler phase
    // belong to the previous process, never to a restored character.
    World replacement(map_);
    replacement.tick_ = tick;
    for (auto& entity : entities)
        replacement.spawn(std::move(entity));
    *this = std::move(replacement);
}

bool World::setStructureActive(std::int64_t instance,bool active) {
    auto scene=map_?map_->scene():nullptr;
    if (!scene) return false;
    if (active) {
        for (auto const& [id,state]:bodies_)
            if (scene->structureOverlaps(instance,state.feet)) return false;
    }
    return scene->setStructureActive(instance,active);
}

void World::dropCamp(std::int64_t owner) {
    if (auto scene=map_ ? map_->scene() : nullptr) scene->dropCamp(owner);
}

bool World::setCamp(std::int64_t owner,int tier,Vec3 at,double turn) {
    auto scene=map_?map_->scene():nullptr;
    if (!scene || !scene->setCamp(owner,tier,at,turn)) return false;
    auto fits=[&](Vec3 p,Stature const& stature)->std::optional<Kinematics> {
        try {
            auto body=map_->place(p,stature);
            if (body.feet.z-p.z<=.01) return body;
        } catch (std::invalid_argument const&) {}
        return {};
    };
    for (auto& [id,body]:bodies_) {
        auto from=body.feet;
        if (std::hypot(from.x-at.x,from.y-at.y)>6 || std::abs(from.z-at.z)>4 || fits(from,body.stature)) continue;
        std::optional<Kinematics> room;
        for (double up=.02;up<=.5 && !room;up+=.02) room=fits({from.x,from.y,from.z+up},body.stature);
        // In the middle of a tent or fire: the nearest place out of it.
        for (double side=.25;side<=4 && !room;side+=.25) for (int i=0;i<16 && !room;++i) {
            double a=i*std::numbers::pi/8;
            for (double up:{0.,.1,.2,.3}) if (!room)
                room=fits({from.x+side*std::cos(a),from.y+side*std::sin(a),from.z+up},body.stature);
        }
        if (!room) continue;
        room->velocity=body.velocity;
        relocate(entities_.at(id),{room->feet.x,room->feet.y,room->feet.z});
        body=*room;
    }
    return true;
}

void World::simulate(std::uint64_t steps) {
    if (steps > maxTick - tick_)
        throw std::overflow_error("World tick overflow");
    if (!steps) return;
    if (map_) {
        // Publish only after every moving body finishes the full catch-up.
        // Invalid inputs or a failed asset read leave the clock and grid intact.
        std::vector<std::pair<std::int64_t, Kinematics>> changes;
        auto revision=map_->scene()?map_->scene()->revision():0;
        for (auto const& [id, state] : bodies_) {
            // Removing a deck or stump can remove the last support beneath
            // an idle player. Recheck once on the next simulation tick.
            if (revision==collisionRevision_ && state.grounded && !state.followHeight && state.velocity == Vec3{} &&
                !state.blocked && !state.ceiling) {
                auto contact=map_->water(state.feet,state.stature);
                if (!contact.swimming && (!contact.wet || contact.flow==Vec3{})) continue;
            }
            auto next = state;
            try {
                for (std::uint64_t i = 0; i < steps; ++i)
                    next = map_->advance(next);
            } catch (SolidOverlap const&) {
                // A wedged capsule cannot sweep out of its starting solid.
                // Leave it unsaveable for recovery on this tick. Other
                // collision/asset errors still abort the step atomically.
                next={next.feet,{},false,true,false};
            }
            (void)regionAt(next.feet.x, next.feet.y);
            checkHeight(next.feet.z);
            changes.emplace_back(id, next);
        }
        for (auto const& [id, next] : changes) {
            relocate(entities_.at(id), {next.feet.x, next.feet.y, next.feet.z});
            bodies_.at(id) = next;
        }
        collisionRevision_=revision;
        tick_ += steps;
        return;
    }
    // Anchor straight-line motion at its input tick to avoid accumulating
    // floating-point error. Validate every endpoint before publishing a step.
    auto prepare = [&](std::uint64_t at) {
        for (auto& [id, m] : motion_) {
            // Scale by elapsed ticks before dividing. A rounded 1/30 s can
            // put an exact crossing of zero just inside a negative cell.
            auto elapsed = static_cast<double>(at - m.since);
            m.next = {m.origin.x + m.velocity.x * elapsed / ticksPerSecond,
                      m.origin.y + m.velocity.y * elapsed / ticksPerSecond,
                      m.origin.z + m.velocity.z * elapsed / ticksPerSecond};
            (void)regionAt(m.next.x, m.next.y);
            checkHeight(m.next.z);
        }
    };
    if (steps > 1)
        prepare(tick_ + steps); // check the whole linear path before catch-up
    for (std::uint64_t i = 0; i < steps; ++i) {
        prepare(tick_ + 1);
        for (auto const& [id, m] : motion_)
            relocate(entities_.at(id), m.next);
        ++tick_;
    }
}

void World::step() {
    simulate(1);
}

AdvanceResult World::advance(std::chrono::nanoseconds elapsed, std::function<void()> const& afterStep) {
    if (elapsed.count() < 0)
        throw std::invalid_argument("Elapsed time cannot be negative");
    // Keep fractional ticks exactly. Rounding a 1/30 s period to integer
    // nanoseconds would accumulate drift. Split before multiplying by 30.
    auto ns = static_cast<std::uint64_t>(elapsed.count());
    auto phase = phase_ + (ns % nanosPerSecond) * ticksPerSecond;
    auto due = (ns / nanosPerSecond) * ticksPerSecond + phase / nanosPerSecond;
    auto steps = (std::min)(due, maxCatchUp);
    if (afterStep) {
        if (steps > maxTick - tick_) throw std::overflow_error("World tick overflow");
        for (std::uint64_t i = 0; i < steps; ++i) {
            step();
            afterStep();
        }
    } else simulate(steps);
    phase_ = phase % nanosPerSecond;
    return {steps, due - steps};
}

std::chrono::nanoseconds World::untilNextStep() const noexcept {
    return std::chrono::nanoseconds{(nanosPerSecond - phase_ + ticksPerSecond - 1) / ticksPerSecond};
}

} // namespace everward
