#pragma once

#include "game/World.hpp"

#include <cstdint>

namespace everward {

// One player's recall to the inn: ten seconds in place, then the journey. The
// recordings took 10.0 to 10.1 s, and a step ended it at once.
class Recall {
    enum class Stage { idle,channel,journey };
    Stage stage_{};
    std::uint64_t due_{};
public:
    static constexpr std::uint64_t channel=10*World::ticksPerSecond;
    enum class Next { wait,go,stop };
    bool begin(std::uint64_t tick) {
        if (stage_!=Stage::idle) return false;
        stage_=Stage::channel;
        due_=tick+channel;
        return true;
    }
    [[nodiscard]] bool channelling() const { return stage_==Stage::channel; }
    // Calm means alive and out of every fight.
    [[nodiscard]] Next step(std::uint64_t tick,bool calm) const {
        if (!channelling()) return Next::wait;
        return !calm ? Next::stop : tick>=due_ ? Next::go : Next::wait;
    }
    void away() { stage_=Stage::journey; }
    void stop() { stage_=Stage::idle; }
    // True once, when the client has loaded the place.
    bool arrived(bool loading) {
        if (stage_!=Stage::journey || loading) return false;
        stage_=Stage::idle;
        return true;
    }
};

} // namespace everward
