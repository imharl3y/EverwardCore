#pragma once

#include "game/Character.hpp"

#include <filesystem>
#include <functional>
#include <memory>
#include <random>

namespace everward {

struct Drop {
    int definition{}, count{}, score{};
    bool operator==(Drop const&) const = default;
};

// Roll once at death using the killer's level before XP is awarded.
// The caller owns ground bag lifetime, proximity and ownership checks.
class Loot {
public:
    explicit Loot(std::filesystem::path const& directory);
    [[nodiscard]] std::string const& identity() const;
    [[nodiscard]] std::string const& source() const;
    [[nodiscard]] std::vector<Drop> roll(std::string const& base, int level,
                                         Character const&, std::mt19937&) const;
    void take(Character&, Drop const&) const;
    void take(Character&, std::vector<Drop> const&) const;
    using InitializeGear=std::function<void(Item&)>;
    void initializeGear(InitializeGear f) { initialize_=std::move(f); }

private:
    struct Rules;
    std::shared_ptr<Rules const> rules_;
    InitializeGear initialize_;
};

} // namespace everward
