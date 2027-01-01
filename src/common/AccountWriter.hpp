#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace everward::auth {

#if defined(EVERWARD_MYSQL) && defined(EVERWARD_NATIVE_TRANSPORT)
// Read the same local split-world configuration and active profile as the
// launcher. Only for initialization before starting any worker threads.
[[nodiscard]] std::filesystem::path loadLocalWorld(std::filesystem::path const& directory);
#endif

// Only the local login service uses these transactions. The world reader
// retains its own restricted connection. Never pass SQL from the wire here.
class Writer {
public:
    using Rows = std::vector<std::vector<std::string>>;

    explicit Writer(std::filesystem::path const& accountsPath);
    ~Writer();
    Writer(Writer const&) = delete;
    Writer& operator=(Writer const&) = delete;

    [[nodiscard]] bool mysql() const;
    [[nodiscard]] double now() const;
    // Rows preserve binary lengths. SQL NULL is returned as an empty string.
    [[nodiscard]] Rows query(std::string const& sql) const;
    std::uint64_t exec(std::string const& sql) const;
    void commit();

private:
    struct Impl;
    std::unique_ptr<Impl> db_;
};

[[nodiscard]] std::string hex(std::string_view bytes);
[[nodiscard]] std::string digestHex(std::string_view token);
[[nodiscard]] std::string nameDigestHex(std::string_view key);
[[nodiscard]] std::string newToken();

} // namespace everward::auth
