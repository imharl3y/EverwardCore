#pragma once

#if defined(EVERWARD_NATIVE_TRANSPORT) && defined(_WIN32)
#include "common/Passage.hpp"
#include "common/Task.hpp"
#include "game/NativeTransport.hpp"
#include "worldserver/WorldHost.hpp"

#include <charconv>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace everward {
// Players from a second computer in the home network. Off unless
// EVERWARD_HOME_GATE names an address and port of this computer, e.g.
// 192.168.1.20:47800. EVERWARD_GUESTS says for how many, one without it.
struct GuestSeats {
    std::unique_ptr<Gate> gate{};
    std::size_t hosts{};              // players at this computer who have not left
    std::function<bool()> stopping{};

    static std::optional<Gate::Options> wanted(std::string const& chain,std::string const& key,std::size_t places) {
        auto text=std::getenv("EVERWARD_HOME_GATE");
        if (!text || !*text) return {};
        std::string_view value(text);
        auto colon=value.rfind(':');
        Gate::Options options;
        int port{};
        if (colon!=value.npos) {
            auto end=value.data()+value.size();
            auto read=std::from_chars(value.data()+colon+1,end,port);
            if (read.ec!=std::errc{} || read.ptr!=end) port=0;
            options.address=value.substr(0,colon);
        }
        if (port<1024 || port>65535 || !homeAddress(options.address))
            throw std::invalid_argument("EVERWARD_HOME_GATE must be this computer's home network address and a port, like 192.168.1.20:47800");
        options.port=static_cast<unsigned short>(port);
        options.chain=chain;
        options.key=key;
        auto guests=std::getenv("EVERWARD_GUESTS");
        std::string_view number(guests && *guests ? guests : "1");
        if (number.size()!=1 || number[0]<'1' || number[0]>'7' || places+static_cast<std::size_t>(number[0]-'0')>8)
            throw std::invalid_argument("EVERWARD_GUESTS must be from 1 to 7, and no more than 8 players in all");
        options.guests=static_cast<std::size_t>(number[0]-'0');
        return options;
    }

    // Somebody at this computer. With the last of them the world closes for newcomers.
    Task host(Task player) {
        struct Left { std::size_t& n; ~Left(){ --n; } } left{hosts};
        co_return co_await player;
    }
    // One place for a guest, used again and again. `login` signs one in and plays to the end.
    Task guest(std::function<Task(ListenOptions&,NativeClient&)> login,ListenOptions ports) {
        ports.httpsPort=ports.worldPort=0;
        while (hosts && !stopping()) {
            auto caller=gate->next();
            if (!caller) {
                co_await Pause{};
                continue;
            }
            auto& line=*caller->line;
            NativeClient client;
            client.name=std::move(caller->name);
            client.password.swap(caller->password);
            client.steamId=std::move(caller->steamId);
            client.start=[](unsigned short){};
            client.ready=[&line](unsigned short https,unsigned short world){ line.admit(https,world); };
            client.finished=[this,&line]{ return stopping() || !line.open(); };
            auto listen=ports;
            // One guest's trouble leaves the place free for the next.
            try {
                (void)co_await login(listen,client);
                std::cerr<<"Guest left\n";
            } catch (std::exception const& error) {
                std::cerr<<"Guest ended: "<<error.what()<<'\n';
            }
            line.refuse(); // says "denied" if nobody was admitted, and hangs up otherwise
        }
        co_return 0;
    }
};
} // namespace everward
#endif
