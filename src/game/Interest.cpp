#include "game/Interest.hpp"

#include <cmath>
#include <stdexcept>

namespace everward {

Interest::Interest(std::int64_t observer, double radius) : observer_(observer), radius_(radius) {
    if (observer <= 0 || !std::isfinite(radius) || radius < 0)
        throw std::invalid_argument("Invalid observer ID or radius");
}

Visibility Interest::poll(World const& world) {
    auto const& eye = world.entity(observer_);
    Visibility events;
    std::map<std::int64_t, Entity> next;
    for (auto& e : world.nearby(eye.x, eye.y, eye.z, radius_)) {
        if (e.id == observer_) continue;
        auto old = visible_.find(e.id);
        if (old == visible_.end()) events.entered.push_back(e);
        else if (old->second != e) events.updated.push_back(e);
        next.emplace(e.id, std::move(e));
    }
    for (auto const& [id, e] : visible_)
        if (!next.contains(id)) events.left.push_back(id);
    visible_.swap(next);
    return events;
}

} // namespace everward
