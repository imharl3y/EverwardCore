#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace everward {

// Validation uses the world reader. Only explicit login lifecycle operations
// open a writer transaction against the existing account service database.
class Accounts {
public:
    explicit Accounts(std::filesystem::path const& path);
    [[nodiscard]] std::string authenticate(std::string_view sessionToken, bool requireAdmin = false) const;
    [[nodiscard]] bool leased(std::string_view sessionToken, std::string_view lease, int minimumRank=0) const;
    [[nodiscard]] std::string acquireLease(std::string_view sessionToken) const;
    void heartbeat(std::string_view sessionToken, std::string_view lease, bool playing) const;
    void releaseLease(std::string_view sessionToken, std::string_view lease) const;

    // Import checks identity only. A ban must not release someone's characters.
    void requireOwner(std::string const& owner) const;
    [[nodiscard]] std::string binding(std::string const& owner) const;

private:
    std::filesystem::path path_;
    bool split_{};
};

} // namespace everward
