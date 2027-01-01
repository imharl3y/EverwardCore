#pragma once

#ifdef EVERWARD_NATIVE_TRANSPORT
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

namespace everward {
// Play from a second computer in the home network. The world and the game both
// keep talking to their own computer only. Between them goes one TLS 1.3
// connection: `Passage` on the player's computer, `Gate` on the world's. The
// gate passes nothing on before the person has signed in with their ordinary
// account, and afterwards only to the two ports made for that person.

// 10/8, 172.16/12, 192.168/16, 169.254/16 and this computer. Anything else is
// turned away, also when the router should let it through.
[[nodiscard]] bool homeAddress(std::string const& ip);

// A guest's line as the world's thread sees it. Every call may come from any thread.
class GuestLine {
public:
    GuestLine();
    ~GuestLine();
    GuestLine(GuestLine const&)=delete;
    void admit(unsigned short httpsPort,unsigned short worldPort); // both on this computer
    void refuse();
    void end();                    // the player has left the world
    [[nodiscard]] bool open() const;
private:
    friend class Gate;
    struct State;
    std::shared_ptr<State> state_;
};

struct Guest {
    std::string name,password,steamId;
    std::unique_ptr<GuestLine> line;
    Guest()=default;
    Guest(Guest&&) noexcept=default;
    Guest& operator=(Guest&&) noexcept=default;
    ~Guest(); // wipes the password
};

// The world's side. It has a thread of its own, so a flood of connections
// never costs the world a step.
class Gate {
public:
    struct Options {
        std::string address;           // one of this computer's own, e.g. 192.168.1.20
        unsigned short port{};
        std::filesystem::path chain,key;
        std::size_t guests{1};         // how many may play at once
    };
    explicit Gate(Options const&);
    ~Gate();
    Gate(Gate const&)=delete;
    [[nodiscard]] unsigned short port() const;
    // SHA-256 of the certificate. Public: the other computer compares it.
    [[nodiscard]] std::string fingerprint() const;
    // Somebody who waits to be signed in. One at a time: the next one comes
    // only after this one was admitted or refused.
    [[nodiscard]] std::optional<Guest> next();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// The player's side. Connects, checks the fingerprint, signs in, and then
// offers the two ports to the game on this computer.
class Passage {
public:
    struct Options {
        std::string address;
        unsigned short port{};
        std::string fingerprint,steamId;
        // Where the game finds it. Another 127.x.x.x lets a test have both ends on one computer.
        std::string local="127.0.0.1";
    };
    // Throws with a readable reason. The password is wiped either way.
    Passage(Options const&,std::string const& name,std::string& password);
    ~Passage();
    Passage(Passage const&)=delete;
    [[nodiscard]] unsigned short httpsPort() const;
    [[nodiscard]] unsigned short worldPort() const;
    [[nodiscard]] bool open() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace everward
#endif
