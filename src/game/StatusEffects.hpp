#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <utility>

namespace everward {

// One timeline per affected actor. The caller supplies simulation ticks and
// authored definitions. No client, wall clock or inventory state is required.
class StatusEffects {
public:
    using Key=std::uint32_t;
    using Source=std::uint64_t;
    using Tick=std::int64_t;
    struct Spec {
        Key id{};
        Tick duration{},period{};
        unsigned maxStacks{1};
        bool untilHit{},onDeath{true};
        std::set<Key> categories;
        std::map<Key,double> modifiers;
        double health{},percent{},mana{};
        bool shown{},light{};
        bool refreshDuration{true};
        int hitsLeft{};
        // A contact pulse belongs to [start,end). Food and regeneration
        // instead pay after a full period, including the final tick.
        bool contactPulse{};
        double sourcePower{},armorShare{1};
    };
    struct Entry {
        Spec spec;
        Tick start{},end{},next{};
        unsigned stacks{1},applications{1};
        [[nodiscard]] bool activeAt(Tick at) const { return start<=at && at<end; }
    };
    enum class Mode {Refresh,Replace,Stack};

    // Advance before processing applications for the tick. A delayed start
    // reserves this (effect,source) slot immediately. Replace restarts the
    // cadence, Refresh keeps it, and Stack also increases the active count.
    bool apply(Spec const& spec,Source source,Tick start,Mode mode=Mode::Refresh) {
        constexpr auto last=std::numeric_limits<Tick>::max();
        if (start<clock_ || spec.duration<=0 || spec.duration>last-start || spec.period<0 ||
            (spec.contactPulse && (!spec.period || spec.period>spec.duration ||
             !std::isfinite(spec.sourcePower) || !std::isfinite(spec.armorShare))) ||
            !spec.maxStacks || !std::isfinite(spec.health) || !std::isfinite(spec.percent) ||
            !std::isfinite(spec.mana)) return false;
        for (auto const& [key,value]:spec.modifiers)
            if (!std::isfinite(value)) return false;

        auto key=std::pair{spec.id,source};
        Entry entry{spec,start,start+spec.duration};
        if (spec.period && spec.period<=last-start)
            entry.next=spec.contactPulse ? start : start+spec.period;
        auto it=entries_.find(key);
        if (mode!=Mode::Replace && it!=entries_.end() && it->second.activeAt(start)) {
            auto const& old=it->second;
            if (!spec.refreshDuration) entry.end=old.end;
            entry.stacks=std::min(old.stacks,spec.maxStacks);
            if (mode==Mode::Stack && entry.stacks<spec.maxStacks) ++entry.stacks;
            entry.applications=old.applications;
            if (entry.applications<std::numeric_limits<unsigned>::max()) ++entry.applications;
            if (spec.period==old.spec.period && (old.next>start || (spec.contactPulse && old.next)))
                entry.next=old.next;
        }
        entries_.insert_or_assign(key,std::move(entry));
        return true;
    }

    // Restore a periodic entry without paying for pulses while disconnected.
    bool resume(Spec spec,Source source,Tick now,Tick left,Tick next) {
        if (left<=0 || left>spec.duration || spec.contactPulse || next<0 ||
            (spec.period ? (!next || next>spec.period) : next!=0) ||
            now>std::numeric_limits<Tick>::max()-next) return false;
        spec.duration=left;
        if (!apply(spec,source,now,Mode::Replace)) return false;
        if (next) entries_.at({spec.id,source}).next=now+next;
        return true;
    }

    // Pulses include the exact end tick. A terminating hit or death takes
    // precedence over a payout. Pending effects ignore hits during startup.
    // Catch-up runs in tick order, then by effect ID and source for ties.
    void advance(Tick now,bool hit,bool died,auto&& payout) {
        if (now<clock_) return;
        clock_=now;
        if (died) removeOnDeath();
        if (hit) std::erase_if(entries_,[&](auto const& pair){
            auto const& e=pair.second;
            return e.spec.untilHit && e.start<=now;
        });
        while (!entries_.empty()) {
            auto due=entries_.end();
            for (auto it=entries_.begin();it!=entries_.end();++it) {
                auto const& e=it->second;
                if (e.next>now || (e.spec.contactPulse ? e.next>=e.end : (!e.next || e.next>e.end))) continue;
                if (due==entries_.end() || e.next<due->second.next) due=it;
            }
            if (due==entries_.end()) break;
            auto& e=due->second;
            auto const at=e.next;
            // Consume before calling out and keep the definition alive if
            // the result clears a status or removes the source.
            auto const spec=e.spec;
            auto const stacks=e.stacks;
            auto const source=due->first.second;
            e.next=spec.period<=std::numeric_limits<Tick>::max()-at ? at+spec.period : (spec.contactPulse ? e.end : 0);
            payout(spec,stacks,source,at);
        }
        std::erase_if(entries_,[&](auto const& pair){return pair.second.end<=now;});
    }

    bool remove(Key id,Source source) { return entries_.erase({id,source})!=0; }
    bool spend(Key id,Source source,Tick now,unsigned count) {
        auto it=entries_.find({id,source});
        if (!count || it==entries_.end() || !it->second.activeAt(now) || it->second.stacks<count) return false;
        it->second.stacks-=count;
        if (!it->second.stacks) entries_.erase(it);
        return true;
    }
    // Count damage events, not simulated frames. A blocked, dodged or
    // otherwise zero-damage contact never reaches this path.
    void damageReceived(Tick now) {
        for (auto it=entries_.begin();it!=entries_.end();) {
            auto& entry=it->second;
            if (entry.spec.hitsLeft>0 && entry.activeAt(now) && --entry.spec.hitsLeft==0) it=entries_.erase(it);
            else ++it;
        }
    }
    std::size_t removeOnDeath() {
        return std::erase_if(entries_,[](auto const& pair){return pair.second.spec.onDeath;});
    }
    auto removeSource(Source source) {
        return std::erase_if(entries_,[&](auto const& pair){return pair.first.second==source;});
    }
    auto removeCategories(std::set<Key> const& categories) {
        return std::erase_if(entries_,[&](auto const& pair){
            for (auto key:categories) if (pair.second.spec.categories.contains(key)) return true;
            return false;
        });
    }
    void clear() { entries_.clear(); }
    [[nodiscard]] auto const& active() const { return entries_; }
    [[nodiscard]] double total(Key modifier,Tick now) const {
        double value=0;
        for (auto const& [key,e]:entries_) if (e.activeAt(now)) {
            auto it=e.spec.modifiers.find(modifier);
            if (it!=e.spec.modifiers.end()) value+=e.stacks*it->second;
        }
        return value;
    }
    [[nodiscard]] double total(Key modifier) const { return total(modifier,clock_); }

private:
    Tick clock_{};
    std::map<std::pair<Key,Source>,Entry> entries_;
};

} // namespace everward
