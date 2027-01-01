#pragma once

#include "common/Accounts.hpp"
#include "common/Config.hpp"
#include "database/Database.hpp"
#include "game/NativeProfile.hpp"
#include "worldserver/Snapshot.hpp"

#include <optional>
#include <span>
#include <string_view>

namespace everward {

// An invocation is a single request. Operator configuration is trusted,
// but neither an entity ID nor the name of its owner authenticates a caller.
class Characters {
public:
    Characters(Config const& config, Profiles& profiles);
    [[nodiscard]] static int arity(std::string_view action);
    [[nodiscard]] Checkpoint importSnapshot(std::filesystem::path const& file, Combat const*, Trades const*,
                                             QuestRules const*) const;
    void validate() const;
    void authorize(std::int64_t id);
    void requirePlayer(std::int64_t id);
    void requireAdmin() { authenticate(true); }
    void login(std::string token);
    [[nodiscard]] std::string acquireLease();
    void heartbeat(std::string_view lease, bool playing);
    void releaseLease(std::string_view lease);
    [[nodiscard]] std::vector<NativeCharacter> nativeRoster(World const& world,
                                                           std::filesystem::path const& profile);
    [[nodiscard]] std::int64_t selectNative(World const& world, std::filesystem::path const& profile,
                                            std::string_view uuid);
    void recheck() const;
    [[nodiscard]] bool leased(std::string_view lease, int minimumRank=0) const {
        return accounts_ && !owner_.empty() && accounts_->leased(token_,lease,minimumRank);
    }
    void filter(std::vector<Entity>& rows);
    void available(std::string_view name, World const& world) const;
    // False for a read-only command, true if the caller must save.
    bool execute(World& world, std::string_view action, std::span<char* const> args);

private:
    void authenticate(bool admin = false);
    [[nodiscard]] bool owns(Character const& c) const;
    Config const& config_;
    Profiles& profiles_;
    std::optional<Accounts> accounts_;
    std::string token_, owner_, binding_;
    bool admin_{};
};

} // namespace everward
