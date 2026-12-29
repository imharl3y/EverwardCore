#pragma once

#include "game/Combat.hpp"
#include <array>
#include <deque>
#include <optional>
#include <string_view>

struct sqlite3;

namespace everward {
struct Gateway;
struct Presentation;

// Session-local presentation and client intent. Vitals, weapon ownership,
// cooldowns and outstanding damage always belong to the native world.
class ClientCombat {
public:
    static bool handles(std::string_view action);
    void bind(sqlite3*, Gateway&, Presentation&);
    std::optional<std::string> order(sqlite3*, Gateway&, Presentation&, std::string_view action,
                                     std::string_view type, std::string_view value);
    void refresh(Gateway&, Presentation const&);
    void event(CombatNotice const&, std::uint64_t tick, CombatId player);
    std::string fields(Battle const&, CombatId id, std::uint64_t tick) const;
    std::string const& retry() const { return retry_; }
    void stop() { engaged_=0; }
private:
    struct Effort {
        struct Gear { double weight{},stability{}; bool shield{}; };
        struct Guard { double cost{}; bool staggers{}; };
        std::map<int,Gear> items;
        std::map<std::string,Guard> enemies;
        double maximum{100}, cur{100}, rate{33.33/30}, capacity{500}, normal{26}, slow{46};
        double light{45}, medium{45}, heavy{50}, dodgeCost{45};
        int delay{30}, windedDelay{60}, regen{}, winded{}, dodge{};
        bool blocking{}, exhausted{};
        std::optional<double> yaw;
        std::string hit{"null"};
        std::uint64_t tick{};
        void advance(std::uint64_t now);
        void reset();
        void load(Character const&);
        bool spent() const { return cur<=0 || winded || exhausted; }
    } effort_;
    bool hasLore_{};
    bool defend(Gateway&, Presentation const&, CombatId source);
    CombatId lastTarget_{};
    struct Timer { CombatId start; int index; };
    std::array<std::string,3> slots_;
    std::map<std::string,Timer> timers_;
    std::string retry_, lastHit_{"null"}, lastStrike_{"null"};
    std::deque<std::string> events_;
    std::map<CombatId,std::string> contacts_;
    CombatId sequence_{}, engaged_{};
    std::optional<std::uint64_t> lastBlow_;
    bool waiting_{};
};
} // namespace everward
