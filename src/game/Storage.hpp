#pragma once

#include "game/Geometry.hpp"
#include "game/Inventory.hpp"

#include <vector>

namespace everward {

struct Shed {
    std::string key, name;
    Vec3 position;
};

// An owner-authenticated, living character may move items only at a shed
// belonging to that settlement. Each command checks its own position.
class Storage {
public:
    static constexpr int limit = 500;
    static constexpr double reach = 10;
    explicit Storage(std::filesystem::path const& dir);
    [[nodiscard]] std::vector<Shed> nearby(Vec3 p, double radius = reach) const;
    [[nodiscard]] std::string const& name(std::string const& key) const;
    [[nodiscard]] std::map<std::string, Vec3> const& markers() const { return markers_; }
    [[nodiscard]] EquipmentRules const& equipment() const { return equipment_; }
    void read(Character&, std::string const& storageJson) const;
    void validate(Character const&) const;
    void deposit(Character&, Vec3 p, std::string const& key, int slot, int count,
                 std::string const& expectedUuid) const;
    void withdraw(Character&, Vec3 p, std::string const& key, int slot, int count,
                  std::string const& expectedUuid) const;

private:
    std::map<std::string, std::string> names_;
    std::map<std::string, Vec3> markers_;
    std::vector<Shed> sheds_;
    EquipmentRules equipment_;
    void move(Character&, Vec3, std::string const&, int, int, std::string const&, bool) const;
};

} // namespace everward
