#pragma once

#include "game/World.hpp"

namespace everward {

struct Visibility {
    std::vector<Entity> entered, updated;
    std::vector<std::int64_t> left;
};

// One cursor per observer. Polling does not change the world or another
// observer's view. Deltas are ordered by ID within each event type.
class Interest {
public:
    Interest(std::int64_t observer, double radius);
    [[nodiscard]] Visibility poll(World const& world);
private:
    std::int64_t observer_;
    double radius_;
    std::vector<Entity> visible_;
};

} // namespace everward
