#pragma once

#include "game/Combat.hpp"
#include "game/PlayerEffects.hpp"
#ifdef EVERWARD_NATIVE_TRANSPORT
#include "game/NativeScream.hpp"
#include "game/NativeStand.hpp"
#include "game/NativeSets.hpp"
#include "game/NativeConsumables.hpp"
#endif
#include <array>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

struct sqlite3;

namespace everward {
struct Gateway;
struct Presentation;

// Session-local presentation and client intent. Vitals, weapon ownership,
// cooldowns and outstanding damage always belong to the native world.
class ClientCombat {
public:
    static bool handles(std::string_view action);
#ifdef EVERWARD_NATIVE_TRANSPORT
    std::function<bool(CombatId)> replicated;
    // Resolve the guard impulse at contact, before Grit can suppress it.
    // Missing block distance does not erase a known table and row, and
    // an authored zero is distinct from the existing generic recoil.
    static EnemyImpact guardImpact(EnemyStrike const* attack,EnemyImpact const& fallback) {
        auto impact=attack ? attack->impact : fallback;
        impact.distance=attack && attack->blockDistance ? *attack->blockDistance : std::array{0.,.5,0.};
        if (!attack || !attack->blockDistance) impact.stun=0.;
        return impact;
    }
#endif
#ifdef EVERWARD_NATIVE_TRANSPORT
    // What bind needs from the game's files. Reading it touches no world.
    struct Files {
        struct Gear { int definition{}; double weight{},stability{}; };
        std::vector<Gear> gear;
        std::optional<NativeScreamRule> scream;
        std::optional<NativeStandRule> stand;
        NativeSets sets;
        bool setsLoaded{},catalog{};
        Files() = default;
        Files(sqlite3* db,std::filesystem::path const& rules);
    };
    void bind(sqlite3*, Gateway&, Presentation&, Files const* ready=nullptr);
#else
    void bind(sqlite3*, Gateway&, Presentation&);
#endif
    std::optional<std::string> order(sqlite3*, Gateway&, Presentation&, std::string_view action,
                                     std::string_view type, std::string_view value);
    void refresh(Gateway&, Presentation const&);
    void event(CombatNotice const&, std::uint64_t tick, CombatId player, Gateway* engine=nullptr);
    std::string fields(Battle const&, CombatId id, std::uint64_t tick) const;
    [[nodiscard]] std::uint32_t activePool() const { return activePool_; }
    std::string const& retry() const { return retry_; }
    void stop() { engaged_=0; }
    // Alive, and for ten seconds in no fight: what every journey asks for.
    [[nodiscard]] bool calm(Gateway const&) const;
    // An inn to go to, and no recall in the last 15 minutes.
    [[nodiscard]] bool canRecall(sqlite3*,Gateway const&) const;
    // Keeps a dead player from returning alone while they choose a place.
    void awaitRespawn(Gateway&);
    // Back to life at a place, or false where nobody can stand.
    bool respawnAt(Gateway&,Presentation&,Vec3 place);
    // Who struck this player last, 0 for a fall and the like.
    [[nodiscard]] CombatId killer() const { return killer_; }
    StatusEffects const& statuses() const { return effects_.statuses; }
#ifdef EVERWARD_NATIVE_TRANSPORT
    // The installed traits are the ones NativePerks knows by number.
    [[nodiscard]] bool knowsPerks() const { return gearEffects_; }
    // Grit of Quick Revive II, for as long as its wearer helps somebody up.
    // INFERRED from its text: no sheet says when the effect starts or ends.
    void steady(StatusEffects::Tick now,bool on);
#endif
private:
#ifdef EVERWARD_NATIVE_TRANSPORT
    friend class NativeCombat;
    NativeSets sets_;
    bool gearEffects_{};
    std::shared_ptr<NativeConsumables::Families const> families_;
    std::shared_ptr<NativeConsumables::HarmRules const> harms_;
    std::optional<double> baseStaminaRate_;
    std::uint64_t damageSerial_{};
    std::optional<NativeScreamRule> scream_;
    std::vector<std::uint32_t> statusFx_;
    // A native connection consumes each combat notification once. The JSON
    // view retains its own history for the existing application transport.
    struct Feedback {
        CombatNotice hit;
        bool blocked{};
        Vec3 attacker{},victim{};
        std::optional<double> victimYaw;
        EnemyImpact impact{};
        std::uint8_t level{};
        double maximum{};
        std::uint64_t tick{};
    };
    void feedback(Gateway&,CombatNotice,bool blocked,std::uint64_t tick);
    std::weak_ptr<std::deque<Feedback>> nativeNotices_;
#endif
    struct Effort {
        struct Gear { double weight{},stability{}; bool shield{}; };
        struct Guard { double cost{}; bool staggers{}; };
        std::map<int,Gear> items;
        std::map<std::string,Guard> enemies;
        double maximum{100}, cur{100}, rate{33.33/30}, capacity{500}, normal{26}, slow{46};
        double light{45}, medium{45}, heavy{50}, dodgeCost{45};
        int delay{30}, windedDelay{60}, regen{}, winded{}, dodge{};
        bool blocking{}, exhausted{};
        bool rolled{}; // a dodge took the last stamina, not a blocked hit
        std::optional<double> yaw;
        std::string hit{"null"};
        std::uint64_t tick{};
        void advance(std::uint64_t now);
        void reset();
        void load(Character const&);
        // Worn weight in percent of what a player can bear.
        [[nodiscard]] double burden(Character const&) const;
        bool spent() const { return cur<=0 || winded || exhausted; }
    } effort_;
    bool hasLore_{};
    PlayerEffects effects_;
    struct Stand {
        int startup{},duration{},cooldown{};
        double damage{},guard{},restoration{};
    } stand_;
    bool defend(Gateway&, Presentation const&, CombatId source,int& damage);
    void refreshAbilities(Gateway&,Presentation const&);
    CombatId lastTarget_{};
    struct Timer { CombatId start; int index; };
    std::uint32_t activePool_{};
    std::array<std::string,3> slots_;
    std::array<bool,3> nativeAim_{};
    std::map<std::string,Timer> timers_;
    std::string retry_, lastHit_{"null"}, lastStrike_{"null"};
    std::string_view refusal_;
    std::deque<std::string> events_;
    std::map<CombatId,std::string> contacts_;
    CombatId sequence_{}, engaged_{};
    std::optional<std::uint64_t> lastBlow_;
    bool waiting_{};
    CombatId killer_{};
    void moved(Gateway&,Presentation&);
};
} // namespace everward
