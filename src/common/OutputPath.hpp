#pragma once

#include <filesystem>
#include <stdexcept>
#include <string>
#include <system_error>

namespace everward::detail {

inline std::string lowerAscii(std::filesystem::path const& path) {
    auto bytes = path.generic_u8string();
    std::string result(bytes.begin(), bytes.end());
    for (auto& ch : result)
        if (ch >= 'A' && ch <= 'Z')
            ch = static_cast<char>(ch - 'A' + 'a');
    return result;
}

inline bool sameFile(std::filesystem::path const& first, std::filesystem::path const& second) {
    if (first.empty() || second.empty())
        return false;
    std::error_code ec;
    return lowerAscii(first) == lowerAscii(second) || std::filesystem::equivalent(first, second, ec);
}

// Catch common configuration mistakes before opening either output.
inline std::filesystem::path outputPath(std::filesystem::path const& path, bool isLog) {
    namespace fs = std::filesystem;
    auto resolved = fs::weakly_canonical(fs::absolute(path));
    if (path.filename().empty() || path.filename() == "." || path.filename() == ".." ||
        (fs::exists(resolved) && !fs::is_regular_file(resolved)))
        throw std::runtime_error("Output must be a file");

    auto name = lowerAscii(resolved.filename());
    if (name.ends_with(".terrain"))
        throw std::runtime_error("A terrain asset cannot be used for output");
    for (std::string const baseline : {"terrain-world.sqlite", "characters.sqlite", "accounts.sqlite", "nw.sqlite"})
        if (name == baseline || name.starts_with(baseline + "-"))
            throw std::runtime_error("The baseline database is reserved for the existing server");
    if (isLog) {
        if (name.ends_with(".sqlite") || name.ends_with(".db") || name.ends_with(".sqlite3"))
            throw std::runtime_error("A database cannot be used as a log");
        if (fs::exists(resolved) && fs::hard_link_count(resolved) > 1)
            throw std::runtime_error("Select a dedicated log file without other hard links");
    }
    return resolved;
}

}  // namespace everward::detail
