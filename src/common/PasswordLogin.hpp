#pragma once

#ifdef EVERWARD_NATIVE_TRANSPORT
#include <filesystem>
#include <string>
#include <string_view>

namespace everward::auth {
// Server-private, short-lived session. Never put the returned token on the wire.
[[nodiscard]] std::string passwordLogin(std::filesystem::path const& accounts,
                                        std::string_view name, std::string_view password);
// Another hour for a session in use. One that has ended stays ended.
void prolong(std::filesystem::path const& accounts,std::string_view token);
void logout(std::filesystem::path const& accounts, std::string_view token);
}
#endif
