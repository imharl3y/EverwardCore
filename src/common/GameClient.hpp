#pragma once

#if defined(EVERWARD_NATIVE_TRANSPORT) && defined(_WIN32)
#include <filesystem>
#include <memory>
#include <string>

namespace everward {
// Starts the redirected test client and reports when it has closed. It never
// changes the game's files, never touches the Steam install and never stops a
// running game.
class GameClient {
public:
    // The folder that holds Bin64, and where to keep this run's logs. Throws
    // with a readable reason when something the game needs is missing, or when
    // the client is not the one that is limited to this computer.
    GameClient(std::filesystem::path folder,std::filesystem::path const& logs);
    ~GameClient();
    // SteamID64 of the account signed in to Steam on this computer.
    [[nodiscard]] static std::string steamUser();
    void start(unsigned short httpsPort);
    [[nodiscard]] bool running() const;
    [[nodiscard]] std::filesystem::path const& logs() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct SignIn { std::string name, password; };
// Asks at the console without showing the password. Reads two lines when
// input is a pipe.
[[nodiscard]] SignIn askSignIn();
// The other end of an input pipe has closed. Never true at a console.
[[nodiscard]] bool inputClosed();
} // namespace everward
#endif
