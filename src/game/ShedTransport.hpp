#pragma once

#include "game/GameplaySettings.hpp"

#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace everward {
class Storage;
class SettlementPhases;
struct Character;

// One per authenticated link. The physical town stays fixed when the
// character looks at another town's contents in the same window.
class ShedTransport {
public:
    // Share the same actor directory between the login summary and each
    // physical open. A selection never grants remote transfer rights.
    [[nodiscard]] static StorageReadiness readiness(Storage const&, Character const&);
    [[nodiscard]] static std::string prompt(std::string const& location,std::string_view requested);
    static void appendDirectory(std::ostream&, Storage const&);
    using StockRules=std::map<int,std::pair<int,std::string>>;
    // Optional local datasheets extend the exported master items. A missing
    // or mismatched catalog leaves the original rules untouched.
    static std::size_t appendHousingStock(StockRules&,std::filesystem::path const& sheets);
    using Bonuses=std::map<std::string,std::int64_t>;
    static void appendSummary(std::ostream&, Storage const&, Character const&,
                              StockRules const&, Bonuses const&, bool native, bool allowDirectory=true);

    [[nodiscard]] std::string const& physical() const { return physical_; }
    [[nodiscard]] std::string const& shown() const { return shown_; }
    // A trade order does not include the selector's town. Invalidate the
    // old grant before dispatch, including failures before select() runs.
    void beginView() { awaitingView_=true; }
    [[nodiscard]] bool canTransfer() const { return !awaitingView_ && !physical_.empty() && writable_; }
    [[nodiscard]] bool belongsTo(Character const&) const;
    void visit(Storage const&,SettlementPhases const&,std::set<std::uint32_t> const&);
    [[nodiscard]] std::set<std::uint32_t> visitPois(Storage const&) const;

    // ClientWorld checks life and proximity on each request. Publish response
    // fields and commit the new selection only after validating the actor.
    [[nodiscard]] bool select(std::ostream&, Storage const&, Character&, std::string const& actor,
                              bool opening,bool native=false,bool allowDirectory=true);
    void appendSelection(std::ostream&, Storage const&) const;
    bool close(Character&);
    void reset();

private:
    std::string physical_, shown_;
    std::string character_, owner_;
    std::set<std::string> visited_;
    bool awaitingView_{}, writable_{};
};
} // namespace everward
