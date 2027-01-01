// Plays in a world on another computer of the home network. This computer has
// no world. It runs the game, which talks to this program on this computer
// only, and passes its traffic on through one encrypted connection.
#include "common/GameClient.hpp"
#include "common/Passage.hpp"

#include <charconv>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

int main(int argc,char** argv) {
    using namespace everward;
    using namespace std::chrono_literals;
    try {
        if (argc!=4 && argc!=6) {
            std::cerr<<"Usage: everward-join ADDRESS PORT FINGERPRINT [CLIENT-FOLDER LOGS]\n"
                       "The world's computer shows the first three. Without a client folder no game is started.\n";
            return 2;
        }
        Passage::Options to{argv[1],0,argv[3],"76561197960265728"};
        std::string_view port(argv[2]);
        auto read=std::from_chars(port.data(),port.data()+port.size(),to.port);
        if (read.ec!=std::errc{} || read.ptr!=port.data()+port.size() || !to.port)
            throw std::invalid_argument("The port must be a number from 1 to 65535");
        if (auto local=std::getenv("EVERWARD_JOIN_LOCAL"); local && *local) to.local=local; // for a test on one computer
        std::unique_ptr<GameClient> game;
        if (argc==6) {
            to.steamId=GameClient::steamUser();
            game=std::make_unique<GameClient>(argv[4],argv[5]);
        }
        auto answer=askSignIn();
        std::cout<<"Connecting to the world..."<<std::endl;
        Passage passage(to,answer.name,answer.password);
        std::cout<<R"({"event":"passage","https_port":)"<<passage.httpsPort()<<R"(,"dtls_port":)"<<passage.worldPort()<<'}'<<std::endl;
        if (game) {
            game->start(passage.httpsPort());
            std::cout<<"The game is starting. Keep this window open while you play."<<std::endl;
        }
        while (passage.open() && (game ? game->running() : !inputClosed())) std::this_thread::sleep_for(100ms);
        if (!passage.open()) std::cout<<"The world has closed or the connection was lost."<<std::endl;
        return 0;
    } catch (std::exception const& error) {
        std::cerr<<error.what()<<std::endl;
        return 1;
    }
}
