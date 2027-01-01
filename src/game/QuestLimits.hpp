#pragma once

#include <map>
#include <string>

namespace everward {
// The journal and the public gameplay settings must agree on these limits.
inline std::map<std::string,int> const& questLimits() {
    static std::map<std::string,int> const limits{
        {"Journey",30},{"Mission",30},{"CommunityGoal",50},{"MainStoryQuest",20},{"Event",20},
        {"DailyChallenge",3},{"WeeklyChallenge",7},{"SkillProgression",20},{"EpicEquipment",20},
        {"FactionStory",10},{"SeasonQuest",20},{"SeasonEncounter",20},{"Artifact",10},
        {"MountRace",1},{"MountUnlock",9},{"Affinity",30}};
    return limits;
}
} // namespace everward
