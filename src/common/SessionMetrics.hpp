#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace everward {
// Only a moderator's explicit observation can change the client result.
// A successful server action is evidence about that action alone.
class SessionMetrics {
public:
    using Clock=std::chrono::steady_clock;
    using Number=std::uint64_t;
    enum Stage { simulation, combat, trades, render, checkpoint, stages };
    enum Feature { entry, motion, abilities, storage, transfer, gathering, station, craft, dialogue, quest, commands, features };
    struct Frame {
        Number at{}, tick{}, active{}, actors{}, regions{}, hz100{}, dropped{};
        Number blocked{}, climbs{}, vaults{}, saves{}, deferred{}, lastSave{}, territory{};
        std::array<Number,stages> peakUs{};
        std::array<Number,features> accepted{}, refused{};
        std::array<Number,13> observations{};
        std::string line() const;
        static std::optional<Frame> parse(std::string const& line);
        std::string dashboard() const;
        std::string summary(std::string_view topic) const;
    } frame;
    void start(Number tick);
    void note(std::string_view action,bool success);
    void observeTime(Stage stage,Clock::time_point start);
    void observeTick(std::chrono::nanoseconds elapsed);
    [[nodiscard]] std::string recentTicks() const;
    void saved(bool success,Number tick);
    std::optional<std::string> mark(std::string_view args);
    void publish(Number tick,Number actors,Number regions,Number territory,bool active,bool force=false);
private:
    Clock::time_point since_{Clock::now()};
    Number startTick_{};
    std::array<Number,stages> peaks_{};
    std::array<Number,300> tickNs_{};
    Number recorded_{};
    bool dirty_{};
};

// Use the current user's existing launcher log. Never open the world
// database or echo unrelated lines from a launcher or client log.
int showDashboard(std::filesystem::path path,bool follow);
} // namespace everward
