#pragma once

#include <cstdint>
#include <string_view>

namespace everward {

// Aiming, shooting and reloading of one player as others see it. The client
// names none of it, so it follows the keys: three recordings of the original
// server with a bow and a musket give the clips, their order and lengths.
// It decides no shot and knows no ammunition.
class PlayerAim {
public:
    struct Clips {
        std::uint16_t still,walk,poseStill,poseMoves;      // legs, and the pose over them
        std::uint16_t fullStill,fullWalk,fullPoseStill,fullPoseMoves; // drawn all the way. 0: does not charge
        std::uint16_t ready,hold,lower,charge,full,shot,fullShot,lowerShot,lowerFullShot,load,loaded;
        double readyFor,lowerFor,chargeFor,shotFor,lowerShotFor,loadFor,loadedFor;
    };
    // State of the upper body: 36 aims and shoots, 39 reloads. 0: nothing of this.
    struct Shown { std::uint16_t state{},clip{}; };

    static constexpr Clips bow{4008,1246,422,421,1026,1080,3077,4275,2225,3302,2958,29,928,35,38,1733,4981,2206,0,.4,.333,.667,.433,.364,.7,0};
    static constexpr Clips musket{4029,2097,406,405,0,0,0,0,3544,4249,3527,0,0,1535,0,0,0,888,1716,.267,.1,0,.267,0,.6,.6};
    // INFERRED: clips by their names, lengths of the musket. Reloading was never recorded and is not shown.
    static constexpr Clips blunderbuss{4027,1071,408,407,0,0,0,0,4225,4248,4241,0,0,1636,0,0,0,0,0,.267,.1,0,.267,0,0,0};
    [[nodiscard]] static constexpr Clips const* clipsOf(std::string_view weapon) {
        return weapon=="bow" ? &bow : weapon=="musket" ? &musket : weapon=="blunderbuss" ? &blunderbuss : nullptr;
    }

    // free: the body can aim, so it does not roll, climb or strike.
    Shown observe(std::string_view weapon,double seconds,bool aims,bool attack,bool free) {
        auto const* c=clipsOf(weapon);
        if (c!=clips_) { *this={}; clips_=c; }
        bool press=attack && !held_;
        held_=attack;
        if (!c) return {};
        if (!free) { step_=Step::none; aimed_=wants_=false; return {}; } // a reload starts anew afterwards
        aimed_=aims;
        for_+=seconds;
        auto go=[&](Step next) { step_=next; for_=seconds; };
        auto over=[&](double length) { return for_>length+1e-4; };
        if (press && (step_==Step::ready || step_==Step::hold)) wants_=true;
        // Without the next round the weapon is loaded first.
        auto rest=[&] { if (empty_) go(Step::load); else if (aims) go(Step::ready); else go(Step::none); };
        switch (step_) {
        case Step::none:
            if (aims || empty_) rest();
            break;
        case Step::ready:
        case Step::hold:
            if (!aims) { wants_=false; go(Step::lower); }
            else if (step_==Step::hold || over(c->readyFor)) {
                if (c->charge && (attack || wants_)) { wants_=false; go(Step::charge); }
                else if (wants_) { wants_=false; shoot(*c,false); go(Step::shot); }
                else if (step_==Step::ready) go(Step::hold);
            }
            break;
        case Step::charge:
            if (!aims) go(Step::lower);
            else if (!attack) { shoot(*c,false); go(Step::shot); }
            else if (over(c->chargeFor)) go(Step::full);
            break;
        case Step::full:
            if (!aims) go(Step::lower);
            else if (!attack) { shoot(*c,true); go(Step::shot); }
            break;
        case Step::shot:
            if (!over(c->shotFor)) break;
            if (c->lowerShot && !aims) { empty_=false; go(Step::lowerShot); } // the next arrow comes with raising the bow
            else if (empty_) go(Step::load);
            else go(aims ? Step::hold : Step::lower);
            break;
        case Step::load:
            if (!over(c->loadFor)) break;
            if (c->loaded) { go(Step::loaded); break; }
            empty_=false;
            go(!aims ? Step::lower : attack ? Step::charge : Step::hold);
            break;
        case Step::loaded:
            if (!over(c->loadedFor)) break;
            empty_=false;
            rest();
            break;
        case Step::lower:
        case Step::lowerShot:
            if (aims) go(Step::ready);
            else if (over(step_==Step::lower ? c->lowerFor : c->lowerShotFor)) go(Step::none);
            break;
        }
        return show(*c);
    }
    // Legs and pose belong to the aim.
    [[nodiscard]] bool aimed() const { return clips_ && aimed_; }
    [[nodiscard]] std::uint16_t legs(bool moving) const {
        return fully() ? moving ? clips_->fullWalk : clips_->fullStill : moving ? clips_->walk : clips_->still;
    }
    [[nodiscard]] std::uint16_t pose(bool moving) const {
        return fully() ? moving ? clips_->fullPoseMoves : clips_->fullPoseStill : moving ? clips_->poseMoves : clips_->poseStill;
    }
private:
    enum class Step : std::uint8_t { none,ready,hold,charge,full,shot,load,loaded,lower,lowerShot };
    void shoot(Clips const& c,bool full) { fullShot_=full; empty_=c.load!=0; }
    // The stance of a full draw lasts a moment into the shot.
    [[nodiscard]] bool fully() const { return step_==Step::full || (step_==Step::shot && fullShot_ && for_<.1); }
    [[nodiscard]] Shown show(Clips const& c) const {
        switch (step_) {
        case Step::ready: return {36,c.ready};
        case Step::hold: return {36,c.hold};
        case Step::charge: return {36,c.charge};
        case Step::full: return {36,c.full};
        case Step::shot: return {36,fullShot_ ? c.fullShot : c.shot};
        case Step::load: return {39,c.load};
        case Step::loaded: return {39,c.loaded};
        case Step::lower: return {36,c.lower};
        case Step::lowerShot: return {36,fullShot_ ? c.lowerFullShot : c.lowerShot};
        case Step::none: break;
        }
        return {};
    }
    Clips const* clips_{};
    Step step_{};
    double for_{}; // seconds of this step
    bool held_{},wants_{},empty_{},fullShot_{},aimed_{};
};

} // namespace everward
