#pragma once

#include "game/Geometry.hpp"
#include "game/Inventory.hpp"

#include <optional>
#include <vector>

namespace everward {
class ShedTransport;

struct Shed {
    std::string key, name;
    Vec3 position;
};

// The map's optional named cells are polygon footprints. Their IDs are
// independent of the claim ID used to label an individual shed.
class SettlementPhases {
public:
    explicit SettlementPhases(std::filesystem::path const& directory);
    [[nodiscard]] std::uint32_t at(Vec3 point) const;
private:
    std::map<std::uint32_t,std::vector<std::pair<double,double>>> regions_;
};

// The spirit shrines of the world, where the dead can return.
class Shrines {
public:
    struct Place { std::uint64_t id{}; Vec3 position; };
    Shrines() = default;
    explicit Shrines(std::filesystem::path const& directory);
    // The closest one on the map, or null without one within reach.
    [[nodiscard]] Place const* nearest(Vec3 point,double reach=1e9) const;
    [[nodiscard]] Place const* at(std::uint64_t id) const;
private:
    std::vector<Place> places_;
};

// A remote view can change which stock moves, never the physical shed
// whose reach the server checks on each command.
class Storage {
public:
    static constexpr int limit = 500;
    static constexpr double reach = 10;
    explicit Storage(std::filesystem::path const& dir);
    struct Destination {
        int territory;
        std::string label;
        bool physical{true};
        std::uint32_t visitPoi{};
    };
    struct Claim {
        int territory;
        std::optional<Vec3> fort;
    };
    // Slot order shared by all claim-manager vectors. Outposts are storage
    // destinations but do not own claims.
    [[nodiscard]] auto const& claims() const { return claims_; }
    [[nodiscard]] auto const& destinations() const { return destinations_; }
    [[nodiscard]] std::vector<Shed> nearby(Vec3 p, double radius = reach) const;
    [[nodiscard]] std::string const& name(std::string const& key) const;
    [[nodiscard]] std::map<std::string, Vec3> const& markers() const { return markers_; }
    [[nodiscard]] EquipmentRules const& equipment() const { return equipment_; }
    void addStackRules(std::map<int,std::pair<int,int>> const& missing,
                       std::map<std::int64_t,Character> const& loaded = {}) {
        equipment_.addStackRules(missing,loaded);
    }
    void read(Character&, std::string const& storageJson) const;
    void validate(Character const&) const;
    void deposit(Character&, Vec3 p, std::string const& key, int slot, int count,
                 std::string const& expectedUuid) const;
    void withdraw(Character&, Vec3 p, std::string const& key, int slot, int count,
                  std::string const& expectedUuid) const;
    void transfer(Character&,Vec3,ShedTransport const&,bool deposit,int slot,int count,
                  std::string const& expectedUuid) const;

private:
    std::map<std::string, std::string> names_;
    std::map<std::string, Vec3> markers_;
    std::vector<Shed> sheds_;
    std::map<std::string,Destination> destinations_;
    std::vector<Claim> claims_;
    EquipmentRules equipment_;
    void move(Character&, Vec3, std::string const& physical,std::string const& shown,
              int, int, std::string const&, bool) const;
};

} // namespace everward
