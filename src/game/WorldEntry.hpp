#pragma once

#ifdef EVERWARD_NATIVE_TRANSPORT
#include "game/Homes.hpp"
#include "game/PlayerLook.hpp"
#include "game/PlayerShow.hpp"
#include "game/PlayerMovement.hpp"
#include "game/PlayerStrike.hpp"
#include "game/ReplyProbe.hpp"
#include "game/ClientMotion.hpp"
#include "game/Riding.hpp"
#include "game/Character.hpp"
#include "game/BundledContent.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <string_view>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace everward {
struct Character;
class EquipmentRules;
class ShedStream;
class WorldUpdates;
class Storage;
class SettlementPhases;
class Levels;
class Damage;

// The places where the character can return from the dead: visited towns and
// the spirit shrines they have found. The client knows each by its index, so
// places are only ever added at the end.
class SettlementHomes {
public:
    bool visit(Storage const&,SettlementPhases const&,std::set<std::uint32_t> const& phases);
    struct Point {
        std::uint64_t id{};
        Vec3 place;
        enum class Kind { town, shrine, inn, camp } kind{};
        std::uint64_t used{}; // ns since 1970
        std::uint64_t rest{}; // the second half of its reference
        std::string name{};   // of an inn or a camp
    };
    bool shrine(std::uint64_t id,Vec3 place);
    // One inn and one camp. A new one takes the place of the last in the
    // client's list. Returns its index.
    std::size_t inn(HomeRef const& ref,Vec3 place,std::string name,std::uint64_t used);
    std::size_t camp(Camp const& camp,Vec3 place);
    // Takes the camp off the list. The last place moves into the gap, so that
    // the client's list needs only its end cut off. Returns the gap.
    std::optional<std::size_t> noCamp();
    // The index of the place the client names, "[id]0".
    [[nodiscard]] std::optional<std::size_t> find(std::string_view name) const;
    void use(std::size_t index);
    [[nodiscard]] std::vector<Point> const& points() const { return points_; }
private:
    std::size_t only(Point point);
    std::vector<Point> points_;
};

struct NativeInteraction {
    std::array<std::uint8_t,32> key{};
    unsigned kind{};
    std::uint32_t crc{};
    std::string label;
    std::array<double,2> numbers{}; // two the client fills in, of unknown meaning
};

struct NativeInput {
    std::uint16_t seq{},state{};
    // The client's own animation change: sequence of the body state, then
    // the upper-body state and its sequence. Values of the original server.
    std::uint16_t upper{};
    std::uint32_t sequence{},upperSequence{};
    double seconds{}; // length of the client frame
    std::uint64_t flags{};
    std::uint8_t stance{15};
    std::array<std::uint32_t,20> words{},edges{};
    bool marked{};
    std::array<std::uint8_t,32> target{};
    Vec3 camera{};
    double yaw{},pitch{};
    bool leftStick{},traversal{};
    // The client identifies an edge once at traversal start. This is not
    // the position of the player or a command to place it at that point.
    using Ledge=PlayerLedge;
    std::optional<Ledge> ledge{};
    [[nodiscard]] ClientView view() const;
    [[nodiscard]] PlayerInputState player() const;
    // The jump press and hold are separate actions (391 and 411).
    // Only a new press may launch the physical body.
    [[nodiscard]] bool startsJump() const { return pressed(391) && !traversal; }
    [[nodiscard]] bool held(unsigned bit) const {
        return bit/32<words.size() && ((words[bit/32]>>(bit%32))&1);
    }
    [[nodiscard]] bool bit(unsigned n) const { return held(n); }
    [[nodiscard]] bool pressed(unsigned bit) const {
        return bit/32<edges.size() && ((edges[bit/32]>>(bit%32))&1);
    }
    // The interact key is one key with eight bits.
    static constexpr std::array<unsigned,8> interactBits{64,95,132,233,265,268,321,436};
    [[nodiscard]] bool interacts() const {
        for (auto b:interactBits) if (!held(b)) return false;
        return true;
    }
};

struct WorldEntryOptions {
    EquipmentRules const* equipment{};
    Damage const* damage{};
    int level{}; // Displayed level. Only the entry fragment uses a zero-based index.
    int weaponSlot{-1};
    std::uint64_t account{};
    std::uint64_t playedNs{};
    std::uint32_t carryBonus{};
    double baseHealth{};
    std::uint32_t mountId{};
    Riding::Rules riding{};
    TradeProgress ridingSkill{};
    [[nodiscard]] std::uint32_t ownedMount(Character const&) const;
    std::array<std::uint8_t,12> appearance{};
    bool hasAppearance{};
    std::uint32_t backstory{0xe54e82f9}; // key of Archetype_Swordsman
    Levels const* levels{};
    bool storageCounts{true};
    SettlementHomes homes;
    std::vector<std::uint8_t> initialStorage; // verified fragment 77, without the record header
    // Fragment 66 carries a bit per achievement, indexed by the installed catalog.
    std::array<std::uint8_t,2159> achievements=[] {
        std::array<std::uint8_t,2159> flags{};
        constexpr auto index=BundledContent::achievementIndex;
        static_assert(index>=0 && index/8<2159);
        flags[index/8]=1u<<(index%8);
        return flags;
    }();
    void markAchievement(std::int64_t index) {
        if (index>=0 && static_cast<std::size_t>(index/8)<achievements.size())
            achievements[index/8]|=static_cast<std::uint8_t>(1u<<(index%8));
    }
    static constexpr int cutlassAchievement=15275;
    static constexpr std::string_view cutlassName="10_cutlasskeysunlock_modal";
    bool cutlassModal{}; // enabled only when the local catalog matches
    [[nodiscard]] static WorldEntryOptions fromCharacter(Character const&,Levels const&,Damage const&,
                                                         EquipmentRules const&);
};

// One instance per authenticated world connection. Supply simulation
// coordinates in metres. Construction snapshots only the selected character.
class WorldEntry {
public:
    struct Message {
        std::uint8_t channel{};
        std::vector<std::uint8_t> bytes;
    };
    WorldEntry(std::string const& worldUuid, Character const& character, std::string const& name,
               std::array<double,3> position, double health, double maxHealth,
               std::uint8_t context, std::uint32_t started, std::uint32_t settlement=0,
               WorldEntryOptions const& options={});
    // Call at reliable bundle boundaries. A finished stream continues
    // producing clock pings and leaves normal gameplay to its caller.
    [[nodiscard]] Message next(bool pingAnswered,
                               std::chrono::steady_clock::time_point now=std::chrono::steady_clock::now());
    [[nodiscard]] bool pong(std::span<std::uint8_t const> bundle) const;
    // A valid message for this player, once its record has been sent.
    [[nodiscard]] bool addressed(std::span<std::uint8_t const> bundle);
    [[nodiscard]] bool input(std::span<std::uint8_t const> bundle);
    // Frames with a position that the latest accepted input added, oldest first.
    [[nodiscard]] std::vector<ClientView> const& views() const { return views_; }
    [[nodiscard]] std::vector<NativeInput> const& inputs() const { return inputs_; }
    [[nodiscard]] std::vector<NativeInteraction> const& interactions() const { return interactions_; }
    [[nodiscard]] bool interacting(NativeInteraction const& request) const {
        return lastInteraction_ && *lastInteraction_==request.key;
    }
    [[nodiscard]] auto const& heldInteraction() const { return lastInteraction_; }
    [[nodiscard]] std::uint64_t entity() const;
    // What others see of this player now. Valid until the next call.
    [[nodiscard]] PlayerLook const& look(Character const&,double health);
    // Changes each time the player is put somewhere else.
    [[nodiscard]] std::uint8_t migration() const { return teleport_; }
    [[nodiscard]] static std::uint64_t gameTime(); // nanoseconds of the game's clock
    void weapon(NativeInput const&,Character const&,std::string const& hand,std::function<bool(int)> const& wield);
    [[nodiscard]] std::string_view locomotion(Character const&) const;
    // What the block and attack keys do with the drawn weapon, for the keys.
    [[nodiscard]] PlayerHand hand(Character const&) const;
    // Usual camera distance of the drawn weapon, for the player runtime.
    [[nodiscard]] double viewDistance(Character const&) const;
    [[nodiscard]] bool weaponDrawn() const { return drawn_; }
    // For showing the player to others: the weapon in the hands, and "" without one or for a kind nobody recorded.
    [[nodiscard]] std::string_view family(Character const&) const;
    [[nodiscard]] bool stowing() const { return stow_!=Clock::time_point{}; }
    [[nodiscard]] std::uint16_t takeAbility() { return std::exchange(ability_,std::uint16_t{}); }
    // Seconds of a heavy hit that moves the client, once per hit.
    [[nodiscard]] double takePush() { return std::exchange(push_,0.); }
    Riding ride;
    void riderInput(NativeInput const&,std::uint64_t tick,bool eligible);
    [[nodiscard]] bool completeRide(std::span<std::uint8_t const>,std::uint64_t tick,bool eligible);
    void riderUpdate(ShedStream&,std::uint64_t tick);
    void draw();
    void sheathe();
    void holdTool(int slot);
    [[nodiscard]] bool holdingTool() const { return toolSlot_!=-1; }
    [[nodiscard]] int tool() const { return holdingTool() ? toolSlot_ : 0; }
    void abilityBarChanged() { barDirty_=true; }
    void abilityAnimation(std::uint16_t seq,std::uint16_t sid);
    // Clips of the hit layer, which plays over whatever the body does. Read in
    // recordings of the original server, the same with every weapon.
    static constexpr std::uint16_t hitState=32;
    static constexpr std::uint16_t flinchFront=3317,flinchBack=1564,flinchRight=1553,flinchLeft=3413;
    static constexpr std::uint16_t recoilStanding=1438,recoilWalking=1431;
    void guardRecoil(bool active,std::uint64_t tick,std::uint16_t clip=recoilStanding);
    struct Impact {
        std::uint64_t source{};
        std::uint8_t level{},count{};
        std::uint32_t table{};
        std::uint16_t row{};
        Vec3 attacker{},victim{};
        std::array<double,3> distance{};
        double stun{};
        bool blocked{};
        double facing{};          // of the body, like the yaw of the input
        bool moving{},striking{}; // what the player was doing
    };
    [[nodiscard]] static std::uint16_t hitClip(Impact const&);
    void impact(ShedStream&,Impact const&);
    void settleImpact(ShedStream&);
    [[nodiscard]] ShownState::Hit hitShown() const; // the same for everybody around
    void mana(double value);
    void bagChanged(int slot);
    void temporaryCarry(std::uint32_t tenths) { temporaryCarry_=tenths; }
    // What the client multiplies its run speed with, in ten thousandths.
    void pace(unsigned share) { if (share!=pace_) { pace_=share; paceDirty_=true; } }
    void crafted(Inventory const& before,Inventory const& after);
    void progressUpdate(ShedStream&,Character const&,std::span<int const> newAchievements={},
                        std::span<int const> revokedAchievements={});
    void wornChanged(int slot,bool removed=false);
    // Move the client to the simulation's position on the next tick.
    void place(Vec3 position);
    // Answer the newest input records with a place, or with nothing for the
    // old reply, which names a record the client has forgotten.
    void answer(std::optional<PlaceReply> const& reply) { reply_=reply; }
    // WaterContact::depthStep at the player. The login record says 0.
    void waterDepth(std::uint8_t step) {
        if (step==depth_) return;
        depth_=step;
        depthDue_=true;
        depthSequence_=0;
    }
    // The server has an animation of its own to send.
    [[nodiscard]] bool animating() const { return !animations_.empty() || recoil_ || recoilDirty_; }
    [[nodiscard]] Message teleportNotice() const;
    // PlayerHousing: a journey the client asks for from the map, true for the
    // one to the inn. It may also give one up.
    [[nodiscard]] std::optional<bool> recallRequest(std::span<std::uint8_t const>);
    [[nodiscard]] bool recallCancelled(std::span<std::uint8_t const>);
    // The bar of ten seconds, and how it ended.
    void channelling(ShedStream&,bool on,bool alive);
    void recallEnded(bool arrived);
    using Order=std::function<bool(std::string_view,std::string const&)>;
    // nullopt for other messages, false for backpressure (do not ACK).
    [[nodiscard]] std::optional<bool> gear(std::span<std::uint8_t const>,Character const&,Order const&);
    [[nodiscard]] Message gearUpdate(ShedStream&,Character const&,EquipmentRules const&,std::string_view hand);
    [[nodiscard]] Message tick(ShedStream& stream,double health);
    [[nodiscard]] Message phase(Vec3 feet,std::uint32_t settlement);
    // One new place in the client's list, or the one the player returns to.
    void homePoint(SettlementHomes const&,std::size_t index,bool chosen=false);
    // The player's wish to put down a camp, the answer to it, and which camp
    // is theirs. Until is the end of the time without another one, or 0.
    [[nodiscard]] std::optional<CampOrder> campRequest(std::span<std::uint8_t const>);
    void campPlaced(CampOrder const&);
    void ownCamp(Camp const&,std::uint64_t until);
    // Camping.RequestDemolishCamp, and no camp any more. The list has lost its
    // last place, which now stands in the gap.
    [[nodiscard]] bool campPacking(std::span<std::uint8_t const>);
    void campPacked(SettlementHomes const&,std::size_t gap);
    [[nodiscard]] bool milestone(std::span<std::uint8_t const>,Character&,ShedStream&);
    static void bindTerritoryManager(WorldUpdates&,std::string const& worldUuid);
    [[nodiscard]] bool positioned() const { return positioned_; }
    [[nodiscard]] bool controlAcknowledged() const { return released_; }
    // Back from the dead and held until the client has loaded the place, or
    // helped up and not yet on their feet.
    [[nodiscard]] bool returning() const { return fall_==Fall::held || fall_==Fall::freed || fall_==Fall::up; }
    // Before the next tick, when this player is alive again where they lay.
    void helpedUp() { helped_=true; }
    // An enemy's finishing blow, which ends it like giving up.
    void finishedOff() { giveUp_=true; }
    // Killed without lying down first. Nobody can help them up.
    void killedOutright() { outright_=true; }
    // Given up, with the respawn screen open.
    [[nodiscard]] bool dead() const { return fall_==Fall::dead; }
    [[nodiscard]] bool fallen() const { return fall_!=Fall::none; }
    // Who it was, for the recap. The client translates the name.
    void killedBy(std::string name) { killer_=std::move(name); }
    // The place a dead player asks for: its name, or nothing for any place.
    // No value for another message.
    [[nodiscard]] std::optional<std::string> respawnRequest(std::span<std::uint8_t const>);
    // The client walked into a named area of the map.
    [[nodiscard]] bool areaEntered(std::span<std::uint8_t const>);
    [[nodiscard]] bool answered() const { return answered_; }
    [[nodiscard]] unsigned copies() const { return copies_; }
    [[nodiscard]] bool finished() const { return copies_>=3; }

private:
    std::uint32_t node_{},started_{},settlement_{};
    std::array<int,2> cell_{};
    std::uint8_t phaseSequence_{};
    using Clock=std::chrono::steady_clock;
    [[nodiscard]] Message copy(Clock::time_point now);
    std::vector<Message> messages_;
    std::size_t index_{};
    std::vector<std::uint8_t> record_,repeat_;
    unsigned copies_{};
    Clock::time_point nextCopy_{};
    bool answered_{};
    std::vector<std::uint8_t> ping_,previousPing_;
    Clock::time_point lastPing_{};
    Clock::time_point lastMove_{},lastVitals_{},lastClock_{};
    std::array<std::uint8_t,16> player_{};
    std::string characterUuid_;
    decltype(WorldEntryOptions::achievements) achievements_{};
    std::set<int> changedAchievements_,changedTrades_;
    std::uint32_t progressSeq_{3};
    std::int64_t currency_{};
    decltype(Character::trades) trades_;
    std::uint32_t mountId_{},preferredMount_{};
    int ridingLevel_{};
    bool mountKey_{};
    std::map<int,int> craftCodes_;
    bool cutlassModal_{},cutlassShown_{};
    std::uint8_t context_{};
    std::uint16_t sequence_{};
    bool positioned_{},released_{},notified_{};
    std::uint32_t releaseSequence_{};
    std::vector<ClientView> views_;
    std::vector<NativeInput> inputs_;
    std::vector<NativeInteraction> interactions_;
    std::array<std::uint32_t,20> down_{};
    std::optional<std::array<std::uint8_t,32>> lastInteraction_;
    std::optional<Vec3> correction_;
    std::optional<PlaceReply> reply_;
    std::optional<std::uint16_t> replied_; // the last record answered with a place
    bool layersHidden_{}; // the client was told not to compare animation layers
    std::uint8_t depth_{};
    bool depthDue_{}; // not yet acknowledged
    std::uint32_t depthSequence_{}; // a packet that carried it
    std::uint8_t teleport_{1};

    // The player's own death. The client only stands up, and only walks
    // again, when it is told to.
    enum class Fall : std::uint8_t { none,down,dead,held,freed,up };
    void falls(ShedStream&,double health,Clock::time_point now);
    [[nodiscard]] Message recap();
    Fall fall_{};
    Clock::time_point fallAt_{}; // start of that state
    bool spared_{};              // told that nothing can hurt them
    bool stateDue_{},sparedDue_{};
    std::uint64_t life_{};       // when this life began, on the game's clock
    std::uint16_t poseStarted_{};
    std::uint32_t freeSequence_{}; // a packet that let the player go
    std::optional<Vec3> putDown_;
    Clock::time_point putDownAt_{};
    bool giveUp_{},recapDue_{},bornDead_{};
    bool outright_{};
    bool helped_{},rises_{}; // rises_: the movement of getting up is not sent yet
    std::string killer_;
    std::uint64_t longestLife_{};
    std::deque<std::vector<std::uint8_t>> homeChanges_;
    std::vector<std::uint8_t> recallAnswer_;
    std::vector<std::uint8_t> campAnswer_,campRef_;
    bool campStands_{true};

    // Client indices are fixed by the login record. Preserve handles on swaps.
    std::vector<int> visible_,hidden_;
    std::map<int,int> handles_;
    int bagSize_{};
    std::uint32_t sentCarry_{};
    std::uint32_t temporaryCarry_{};
    std::uint32_t gearSequence_{3};
    std::uint32_t homeSequence_{3};
    std::set<int> dirtyHandles_,dirtySlots_,dirtyBag_,returned_;
    std::vector<std::uint8_t> gearEvents_;
    bool pairsDirty_{};
    Damage const* damage_{};
    Levels const* levels_{};
    std::array<int,5> food_{},spent_{};
    std::int64_t statXp_{};
    double baseHp_{},topHp_{};
    bool limitsDirty_{};
    unsigned pace_{10000};
    bool healthDirty_{},paceDirty_{};
    bool healthPending_{},pacePending_{}; // in the fragment not sent yet
    bool drawn_{},masksDirty_{},barDirty_{};
    std::uint64_t sentActive_{},sentAttached_{};
    std::uint64_t sentSheathed_{(1ULL<<9)|(63ULL<<24)}; // of the login record
    PlayerLook look_{};
    std::string sentWeaponInstance_;
    int drawnSlot_{-1};
    int toolSlot_{-1};
    Clock::time_point mainAttach_{},shieldAttach_{};
    std::uint16_t ability_{}; // clip of the last ability, until others were told
    Clock::time_point stow_{}; // the hand puts the weapon away then
    std::deque<std::array<std::uint16_t,2>> animations_;
    bool recoil_{},recoilDirty_{};
    std::uint16_t recoilFrame_{},recoilStarted_{},recoilClip_{recoilStanding};
    Clock::time_point recoilAt_{};
    bool hurt_{}; // the client knows the last change of health was a hurt
    double push_{};
    std::optional<double> mana_;
    double sentMana_{100};
    double sentHealth_{-1};
};
} // namespace everward
#endif
