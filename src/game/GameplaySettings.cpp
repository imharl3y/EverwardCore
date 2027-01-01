#include "game/GameplaySettings.hpp"

#include <charconv>
#include <cmath>
#include <stdexcept>

namespace everward {
namespace {
constexpr std::string_view productPath =
    "/applications/publicGameplay/configuration-sets/ProductId/STEAM_APP_ID.1063730/versionless";

// Keep the exact public names and order for the existing HTTP response cache.
constexpr struct { char const* type; char const* suffix; } objectiveKeys[] = {
    {"Journey","journey"}, {"Mission","missions"}, {"CommunityGoal","communitygoals"},
    {"MainStoryQuest","MSQ"}, {"Event","events"}, {"DailyChallenge","dailychallenges"},
    {"WeeklyChallenge","weeklychallenges"}, {"SkillProgression","skillprogression"},
    {"EpicEquipment","epicequipment"}, {"FactionStory","factionstory"},
    {"SeasonQuest","season-quests"}, {"SeasonEncounter","season-encounters"},
    {"Artifact","artifact-quests"}, {"MountRace","mountrace"}, {"MountUnlock","mountunlock"},
    {"Affinity","affinity"}
};

std::string reduction(double fraction) {
    if (!std::isfinite(fraction) || fraction<0 || fraction>1)
        throw std::invalid_argument("Invalid shared cooldown fraction");
    // The simulation uses the remaining fraction. The setting is the signed
    // change, rounded to eight decimal places independently of the locale.
    char buffer[32];
    auto [end,error]=std::to_chars(buffer,buffer+sizeof buffer,fraction-1,std::chars_format::fixed,8);
    if (error!=std::errc{}) throw std::invalid_argument("Invalid cooldown reduction");
    while (end[-1]=='0' && end[-2]!='.') --end;
    return {buffer,end};
}
} // namespace

std::string gameplaySettings(GameplaySettings const& rules, StorageReadiness storage) {
    std::string out=R"({"javelin": {"housing": {"house-level-reqs": [)";
    int previous=0;
    for (int level:rules.houseLevels) {
        if (level<=previous) throw std::invalid_argument("Invalid house levels");
        if (previous) out+=", ";
        out+=std::to_string(level);
        previous=level;
    }
    out+="]}";
    if (rules.objectiveLimits) {
        auto const& limits=*rules.objectiveLimits;
        for (auto [type,suffix]:objectiveKeys) {
            auto found=limits.find(type);
            if (found==limits.end() || found->second<0)
                throw std::invalid_argument("Missing or invalid objective limit");
            out+=R"(, "objectives-max-)";
            out+=suffix;
            out+=R"(": )";
            out+=std::to_string(found->second);
        }
    }
    if (rules.sharedCooldownFraction) {
        out+=R"(, "enable-shared-cooldown-reduction": true, "shared-cooldown-reduction-percent": )";
        out+=reduction(*rules.sharedCooldownFraction);
    }
    out+=R"(}, "UIFeatures": {"enable-remote-storage-transfer": )";
    out+=storage.enabled() ? "true}}" : "false}}";
    return out;
}

ConfigurationLayer configurationLayer(std::string_view path) {
    path=path.substr(0,path.find('?'));
    if (!path.starts_with("/applications/")) return ConfigurationLayer::unsupported;
    return path==productPath ? ConfigurationLayer::product : ConfigurationLayer::emptyOverride;
}

// Conditional GET uses weak comparison. Match complete quoted entity tags,
// including lists, so a cached local-only body cannot satisfy a changed
// selector setting. A malformed condition gets a fresh response.
bool configurationTagMatches(std::string_view input, std::string_view quotedTag) {
    if (quotedTag.empty()) return false;
    auto trim=[&] {
        while (!input.empty() && (input.front()==' ' || input.front()=='\t')) input.remove_prefix(1);
    };
    trim();
    if (input.starts_with('*')) {
        input.remove_prefix(1);
        trim();
        return input.empty();
    }
    bool found=false;
    while (!input.empty()) {
        if (input.starts_with("W/")) input.remove_prefix(2);
        if (!input.starts_with('"')) return false;
        auto end=input.find('"',1);
        if (end==input.npos) return false;
        auto tag=input.substr(0,end+1);
        for (unsigned char c:tag) if (c<=32 || c==127) return false;
        if (tag==quotedTag) found=true;
        input.remove_prefix(end+1);
        trim();
        if (input.empty()) return found;
        if (input.front()!=',') return false;
        input.remove_prefix(1);
        trim();
    }
    return false;
}

std::string gameplayConfiguration(std::string_view path, GameplaySettings const& rules, StorageReadiness storage) {
    return configurationLayer(path)==ConfigurationLayer::product ? gameplaySettings(rules,storage) : "{}";
}
} // namespace everward
