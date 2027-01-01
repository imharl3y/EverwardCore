#pragma once
#include "common/SessionMetrics.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <map>
#include <sstream>

namespace everward {
// Read only recognized counters. Never copy a raw launcher line into the console.
class WorldDashboard {
    using Frame=SessionMetrics::Frame;
    using N=SessionMetrics::Number;
    struct Seat {
        Frame frame{};
        N holds{},worst{},summed{},steps{},corrections{},hits{},misses{},incoming{};
        std::array<N,4> buckets{};
    };
    std::map<unsigned,Seat> seats_;
    N snapshots_{},longest_{},commits_{},lastTick_{},failed_{},recovered_{};
    static bool read(std::string_view text,std::string_view key,N& n) {
        auto pos=text.find(key);
        if (pos==text.npos || (pos && text[pos-1]!=' ')) return false;
        const auto end=text.data()+text.size();
        auto [p,ec]=std::from_chars(text.data()+pos+key.size(),end,n);
        return ec==std::errc{} && (p==end || *p==' ' || *p=='\r');
    }
public:
    void consume(std::string_view s) {
        if (s.empty() || s.size()>2048) return;
        unsigned id=0;
        if (s.starts_with("[P")) {
            auto pos=s.find("] ");
            if (pos==s.npos || pos<3 || pos>5) return;
            auto [p,ec]=std::from_chars(s.data()+2,s.data()+pos,id);
            if (p!=s.data()+pos || ec!=std::errc{} || !id || id>64) return;
            s.remove_prefix(pos+2);
        }
        N value{};
        if (s.starts_with("EWCORE/")) {
            if (auto frame=Frame::parse(std::string(s))) seats_[id].frame=*frame;
        } else if (s.starts_with("Native turn held the world ") && read(s,"elapsed_ms=",value) &&
                   value>=100 && value<=86400000) {
            auto& a=seats_[id];
            ++a.holds;
            a.summed+=value;
            a.worst=std::max(a.worst,value);
            ++a.buckets[value<150?0:value<250?1:value<500?2:3];
        } else if (s.starts_with("Native world snapshot ") && read(s,"held_ms=",value)) {
            ++snapshots_;
            longest_=std::max(longest_,value);
        } else if ((s.starts_with("Native MySQL periodic save committed ") ||
                    s.starts_with("Native MySQL final save committed ")) && read(s,"tick=",value)) {
            ++commits_;
            lastTick_=value;
        } else if (s.starts_with("Native MySQL periodic save failed") || s.starts_with("Native final save unsafe")) ++failed_;
        else if (s.starts_with("Native recovered committed profile ")) ++recovered_;
        else if (s.starts_with("Native keys step tick=")) ++seats_[id].steps;
        else if (s.starts_with("Native position corrected")) ++seats_[id].corrections;
        else if (s.starts_with("Native combat hit damage=")) ++seats_[id].hits;
        else if (s.starts_with("Native combat swing missed ")) ++seats_[id].misses;
        else if (s.starts_with("Native combat incoming damage=")) ++seats_[id].incoming;
        else if (s.starts_with("Native player ended ")) seats_[id].frame.active=0;
    }
    std::string screen() const {
        std::ostringstream out;
        out<<"EVERWARDCORE    /    WORLD HEALTH    /    "<<seats_.size()<<" sessions observed\n"
           <<"MySQL commits "<<commits_<<"   last tick "<<lastTick_<<"   failed or unsafe "<<failed_
           <<"   profiles recovered "<<recovered_<<"\n"
           <<"Shared snapshots "<<snapshots_<<"   longest snapshot hold "<<longest_<<" ms\n";
        N total{},worst{};
        for (auto const& [id,a]:seats_) {total+=a.holds; worst=std::max(worst,a.worst);}
        out<<"Turns >=100 ms "<<total<<"   worst "<<worst<<" ms   target 33.3 ms/tick\n";
        for (auto const& [id,a]:seats_) {
            out<<(id?"P"+std::to_string(id):"Local")<<"   steps "<<a.steps<<"   corrections "<<a.corrections
               <<"   hits "<<a.hits<<"   missed swings "<<a.misses<<"   incoming "<<a.incoming<<"\n"
               <<"     Slow turns "<<a.holds<<"   mean "<<(a.holds?a.summed/a.holds:0)<<" ms   max "
               <<a.worst<<" ms   [100-149 / 150-249 / 250-499 / 500+] "
               <<a.buckets[0]<<" / "<<a.buckets[1]<<" / "<<a.buckets[2]<<" / "<<a.buckets[3]<<"\n";
        }
        if (seats_.empty()) out<<Frame{}.dashboard();
        for (auto const& [id,a]:seats_) {
            out<<"\n"<<(id?"P"+std::to_string(id):"Local")<<"    "<<a.frame.dashboard();
        }
        return out.str();
    }
};
} // namespace everward
