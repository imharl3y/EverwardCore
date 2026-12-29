#include "common/Config.hpp"
#include "common/Logger.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
namespace fs = std::filesystem;
using everward::Config;
using everward::Logger;

struct Scratch {
    fs::path root = fs::temp_directory_path() / ("everward-common-" + std::to_string(std::random_device{}()));
    Scratch() {
        if (!fs::create_directory(root))
            throw std::runtime_error("Cannot reserve temporary directory");
    }
    ~Scratch() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

void check(bool ok, char const* message) {
    if (!ok)
        throw std::runtime_error(message);
}

void rejects(auto&& action) {
    try {
        action();
    } catch (std::exception const& e) {
        check(std::string_view(e.what()).find("do-not-log") == std::string_view::npos, "Reflected config value");
        return;
    }
    throw std::runtime_error("Expected invalid input to be rejected");
}

void configuration(fs::path const& root) {
    auto file = root / "config" / "worldserver.conf";
    fs::create_directory(file.parent_path());
    rejects([&] { static_cast<void>(Config::load(file)); });
    auto parse = [&](std::string const& text) {
        std::ofstream out(file, std::ios::binary);
        out << text;
        out.close();
        check(out.good(), "Could not write test config");
        return Config::load(file);
    };
    auto config = parse("\xef\xbb\xbf# test\r\n backend = sqlite \r\n"
                        "database = ../var/one world=2.sqlite\r\n log=../var/test.jsonl\r\n");
    check(config.backend == "sqlite", "SQLite backend");
    check(config.database == fs::weakly_canonical(root / "var" / "one world=2.sqlite"), "Database path");
    check(config.log == fs::weakly_canonical(root / "var" / "test.jsonl"), "Log path");
    check(!fs::exists(root / "var"), "Config parsing created files");
    auto remote = parse("backend=mysql\nlog=\n");
    check(remote.backend == "mysql" && remote.database.empty() && remote.log.empty(), "MySQL environment defaults");
    for (auto text : {"", "# empty", "database=w", "backend=postgres", "backend=sqlite", "backend=sqlite\ndatabase=",
                      "backend=mysql\nquests=yes", "backend=mysql\nquests=on", "backend=mysql\nquests=off\nquests=off",
                      "backend=mysql\ndatabase=ignored", "backend=mysql\npassword=do-not-log", "backend=mysql\nbad",
                      "backend=mysql\nlog=\nlog=other", "backend=mysql\nbackend=sqlite\ndatabase=db",
                      "backend=sqlite\ndatabase=world\ndatabase=world", "backend=sqlite\ndatabase=:memory:",
                      "backend=sqlite\ndatabase=file:some.db", "backend=sqlite\ndatabase=../data/local/terrain-world.sqlite",
                      "backend=sqlite\ndatabase=CHARACTERS.SQLITE", "backend=sqlite\ndatabase=worldserver.conf",
                      "backend=sqlite\ndatabase=world\nlog=./world", "backend=mysql\nlog=worldserver.conf",
                      "backend=mysql\nlog=characters.sqlite-wal", "backend=mysql\nlog=game.db", "backend=mysql\nlog=.",
                      "backend=sqlite\ndatabase=world.sqlite\nlog=world.sqlite-wal",
                      "backend=sqlite\ndatabase=world.sqlite\nlog=world.sqlite-shm",
                      "backend=sqlite\ndatabase=world.sqlite\nlog=world.sqlite-journal"})
        rejects([&] { parse(text); });
    rejects([&] { parse(std::string("backend=mysql") + '\0' + "do-not-log"); });
}

void logging(fs::path const& root) {
    auto path = root / "logs" / "events.jsonl";
    rejects([&] { Logger invalid(root); });
    rejects([&] { Logger invalid(root / "terrain-world.sqlite"); });
    {
        Logger log(path);
        log.info("test\"start", std::string("one\n\\") + '\0' + "\x01\t\r");
        log.error("stop", "caf\xc3\xa9\xff");
    }
    {
        Logger log(path);
        std::vector<std::jthread> threads;
        for (int i = 0; i < 4; ++i)
            threads.emplace_back([&] {
                for (int j = 0; j < 20; ++j)
                    log.info("task", "done");
            });
    }
    std::ifstream input(path, std::ios::binary);
    std::string line;
    std::getline(input, line);
    check(line.starts_with(R"({"time":")") && line.ends_with(
              R"(Z","level":"info","event":"test\"start","message":"one\u000a\\\u0000\u0001\u0009\u000d"})"),
          "Timestamp, escaped event and single-line message");
    std::getline(input, line);
    check(line.ends_with("Z\",\"level\":\"error\",\"event\":\"stop\",\"message\":\"caf\xc3\xa9\\ufffd\"}"),
          "Error record must be valid UTF-8");
    int count = 0;
    while (std::getline(input, line)) {
        check(line.ends_with(R"("event":"task","message":"done"})"), "Concurrent records interleaved");
        ++count;
    }
    check(count == 80, "Missing concurrent records");

    std::ostringstream capture;
    auto previous = std::cout.rdbuf(capture.rdbuf());
    Logger console({});
    console.info("ready", "console");
    std::cout.rdbuf(previous);
    check(capture.str().ends_with("\"message\":\"console\"}\n"), "Console sink");
}
}  // namespace

int main() {
    try {
        Scratch scratch;
        configuration(scratch.root);
        logging(scratch.root);
        std::cout << "Common configuration and logging tests passed\n";
        return 0;
    } catch (std::exception const& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
