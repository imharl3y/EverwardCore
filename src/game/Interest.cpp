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
    // World::nearby already returns an ID-ordered snapshot. Merge the two
    // sorted ranges directly and retain the fresh snapshot for the next poll.
    auto next = world.nearby(eye.x, eye.y, eye.z, radius_);
    std::erase_if(next,[&](Entity const& e) { return e.id == observer_; });
    auto old = visible_.begin();
    for (auto const& e : next) {
        while (old != visible_.end() && old->id < e.id)
            events.left.push_back((old++)->id);
        if (old == visible_.end() || old->id != e.id) {
            events.entered.push_back(e);
        } else {
            if (*old != e) events.updated.push_back(e);
            ++old;
        }
    }
    for (; old != visible_.end(); ++old) events.left.push_back(old->id);
    visible_.swap(next);
    return events;
}

} // namespace everward
