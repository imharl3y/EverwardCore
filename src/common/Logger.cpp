#include "common/Logger.hpp"
#include "common/OutputPath.hpp"

#include <chrono>
#include <format>
#include <iostream>
#include <stdexcept>
#include <string>

namespace everward {
namespace {

// Preserve valid UTF-8 text, even when adjacent OS error bytes are malformed.
std::size_t sequenceLength(std::string_view input) {
    auto lead = static_cast<unsigned char>(input[0]);
    if (lead < 0xc2 || lead > 0xf4)
        return 0;
    std::size_t size = lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
    if (input.size() < size)
        return 0;
    for (std::size_t i = 1; i < size; ++i)
        if ((input[i] & 0xc0) != 0x80)
            return 0;
    auto second = static_cast<unsigned char>(input[1]);
    if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second >= 0xa0) ||
        (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second >= 0x90))
        return 0;
    return size;
}

std::string escape(std::string_view input) {
    std::string result;
    result.reserve(input.size());
    while (!input.empty()) {
        auto ch = static_cast<unsigned char>(input[0]);
        if (ch >= 0x80) {
            if (auto length = sequenceLength(input)) {
                result.append(input.substr(0, length));
                input.remove_prefix(length);
                continue;
            }
            result += "\\ufffd";
        } else if (ch < 0x20) {
            result += std::format("\\u{:04x}", ch);
        } else {
            if (ch == '"' || ch == '\\')
                result += '\\';
            result += static_cast<char>(ch);
        }
        input.remove_prefix(1);
    }
    return result;
}

}  // namespace

Logger::Logger(std::filesystem::path const& file) {
    if (file.empty())
        return;
    auto resolved = detail::outputPath(file, true);
    std::filesystem::create_directories(resolved.parent_path());
    file_.open(resolved, std::ios::app | std::ios::binary);
    if (!file_)
        throw std::runtime_error("Cannot open the configured log file");
}

void Logger::write(std::string_view level, std::string_view event, std::string_view message) {
    std::scoped_lock lock(mutex_);
    auto now = std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
    auto line = std::format(
        R"({{"time":"{:%FT%TZ}","level":"{}","event":"{}","message":"{}"}})",
        now, level, escape(event), escape(message));
    std::ostream& out = file_.is_open() ? file_ : std::cout;
    out << line << '\n' << std::flush;
    if (!out)
        throw std::runtime_error("Failed writing to log");
}

void Logger::info(std::string_view event, std::string_view message) {
    write("info", event, message);
}

void Logger::error(std::string_view event, std::string_view message) {
    write("error", event, message);
}

}  // namespace everward
