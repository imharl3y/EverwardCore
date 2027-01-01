#pragma once

#include "game/QuestLimits.hpp"

#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace everward {
struct GameplaySettings {
    std::array<int,3> houseLevels{15,35,55};
    std::optional<std::map<std::string,int>> objectiveLimits{questLimits()};
    std::optional<double> sharedCooldownFraction{0.8};
};

// A validated world directory alone does not populate the client's selector.
// Until the session can supply both, retain physical shed access and icons.
struct StorageReadiness {
    bool directoryValidated{};
    bool selectorReady{};
    [[nodiscard]] constexpr bool enabled() const { return directoryValidated && selectorReady; }
};

std::string gameplaySettings(GameplaySettings const& rules={}, StorageReadiness storage={});
// Called for the remote configuration route with an origin-form request path.
enum class ConfigurationLayer { unsupported, emptyOverride, product };
ConfigurationLayer configurationLayer(std::string_view path);
bool configurationTagMatches(std::string_view ifNoneMatch, std::string_view quotedTag);
std::string gameplayConfiguration(std::string_view path, GameplaySettings const& rules={},
                                  StorageReadiness storage={});
} // namespace everward
