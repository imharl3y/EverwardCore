#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace everward {

// Read-only adapter for the local account service. Keep passwords, token
// digests and policy in the existing service's database.
class Accounts {
public:
    explicit Accounts(std::filesystem::path const& path);
    [[nodiscard]] std::string authenticate(std::string_view sessionToken, bool requireAdmin = false) const;
    [[nodiscard]] bool leased(std::string_view sessionToken, std::string_view lease, int minimumRank=0) const;

    // Import checks identity only. A ban must not release someone's characters.
    void requireOwner(std::string const& owner) const;
    [[nodiscard]] std::string binding(std::string const& owner) const;

private:
    std::filesystem::path path_;
    bool split_{};
};

} // namespace everward
