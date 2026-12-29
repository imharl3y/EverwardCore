#pragma once

#include <filesystem>
#include <fstream>
#include <mutex>
#include <string_view>

namespace everward {

// One UTF-8 JSON object per line. Every completed write is flushed.
class Logger {
public:
    explicit Logger(std::filesystem::path const& file);
    void info(std::string_view event, std::string_view message);
    void error(std::string_view event, std::string_view message);

private:
    void write(std::string_view level, std::string_view event, std::string_view message);

    std::ofstream file_;
    std::mutex mutex_;
};

}  // namespace everward
