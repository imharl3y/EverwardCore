#include "worldserver/WorldHost.hpp"

#include "game/World.hpp"

#include <algorithm>
#include <future>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>

namespace everward {
using namespace std::chrono_literals;

int PlayerLog::overflow(int ch) {
    static thread_local std::string line;
    if (ch==traits_type::eof()) return 0;
    if (line.empty() && PlayerTurn::place && ch!='\n') line="[P"+std::to_string(PlayerTurn::place)+"] ";
    line+=static_cast<char>(ch);
    if (ch!='\n') return ch;
    std::scoped_lock lock(writing_);
    next_->sputn(line.data(),static_cast<std::streamsize>(line.size()));
    next_->pubsync();
    line.clear();
    return ch;
}

Task beside(std::function<void()> work) {
    if (!PlayerTurn::place) {
        work();
        co_return 0;
    }
    // Waits for the thread if this player is given up meanwhile.
    auto done=std::async(std::launch::async,[&work,place=PlayerTurn::place] {
        PlayerTurn turn(place);
        work();
    });
    while (done.wait_for(0s)!=std::future_status::ready) co_await Pause{};
    done.get();
    co_return 0;
}

WorldClock::WorldClock(World& world,std::function<void()> combat,std::function<void()> trades,bool shared)
    : world_(world),combat_(std::move(combat)),trades_(std::move(trades)),shared_(shared) {}

void WorldClock::add(CombatId id,Player& player) {
    if ((!shared_ && !seats_.empty()) || !seats_.try_emplace(id,Seat{&player,PlayerTurn::place}).second)
        throw std::logic_error("Player is already in this world");
}

bool WorldClock::idle() const {
    return std::ranges::none_of(seats_,[](auto const& seat){ return seat.second.player->entered(); });
}

void WorldClock::each(std::function<void(Seat&)> const& part) {
    for (auto& [id,seat]:seats_) {
        if (seat.failure || !seat.player->entered()) continue;
        if (!shared_) {
            part(seat);
            continue;
        }
        PlayerTurn turn(seat.place);
        try { part(seat); }
        catch (...) { seat.failure=std::current_exception(); }
    }
}

void WorldClock::notify(CombatNotice const& notice) {
    // Also outside the world, e.g. while a player enters it.
    for (auto& [id,seat]:seats_) {
        if (!seat.notice || seat.failure) continue;
        if (!shared_) {
            seat.notice(notice);
            continue;
        }
        PlayerTurn turn(seat.place);
        try { seat.notice(notice); }
        catch (...) { seat.failure=std::current_exception(); }
    }
}

void WorldClock::advance(CombatId id) {
    if (broken_) std::rethrow_exception(broken_);
    auto& own=seats_.at(id);
    if (own.failure) std::rethrow_exception(own.failure);
    if (!own.player->entered()) return;
    auto now=Clock::now();
    auto elapsed=std::chrono::duration_cast<std::chrono::nanoseconds>(now-last_);
    last_=now;
    // World::advance steps motion and collision before the callback.
    // Include that work on each tick, including each catch-up step.
    auto tickStart=now;
    try {
        auto advance=world_.advance(elapsed,[&] {
            each([](Seat& s){ s.player->contact(); });
            auto fighting=Clock::now();
            combat_();
            // Resolve input at each authoritative body sample, even during
            // multi-step catch-up or while a reliable send is awaiting ACK.
            each([](Seat& s){ s.player->act(); });
            each([&](Seat& s){ s.player->measured().observeTime(SessionMetrics::combat,fighting); });
            auto crafting=Clock::now();
            trades_();
            each([&](Seat& s){ s.player->measured().observeTime(SessionMetrics::trades,crafting); });
            each([](Seat& s){ s.player->steer(); });
            auto finished=Clock::now();
            each([&](Seat& s){ s.player->measured().observeTick(finished-tickStart); });
            tickStart=finished;
        });
        each([&](Seat& s){ s.player->measured().frame.dropped+=advance.dropped; });
    } catch (...) {
        broken_=std::current_exception();
        throw;
    }
    if (own.failure) std::rethrow_exception(own.failure);
}

int runPlayer(Task player) {
    for (;;) {
        player.resume();
        if (player.done()) return player.result();
        std::this_thread::sleep_for(3ms);
    }
}

int runPlayers(std::vector<Task> players,std::function<void()> const& between) {
    struct Log {
        std::streambuf* before=std::cerr.rdbuf();
        PlayerLog lines{before};
        Log() { std::cerr.rdbuf(&lines); }
        ~Log() { std::cerr.rdbuf(before); }
    } log;
    std::vector<std::optional<Task>> seats;
    for (auto& player:players) seats.emplace_back(std::move(player));
    int worst{};
    for (bool anyone=true;anyone;) {
        anyone=false;
        for (std::size_t i=0;i<seats.size();++i) {
            auto& seat=seats[i];
            if (!seat) continue;
            PlayerTurn turn(static_cast<int>(i+1));
            auto start=std::chrono::steady_clock::now();
            seat->resume();
            auto held=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-start);
            // More than five ticks cannot be caught up with.
            if (held>=100ms) std::cerr<<"Native turn held the world elapsed_ms="<<held.count()<<'\n';
            if (!seat->done()) {
                anyone=true;
                continue;
            }
            try {
                auto result=seat->result();
                worst=std::max(worst,result);
                std::cerr<<"Native player ended result="<<result<<'\n';
            } catch (std::exception const& error) {
                worst=std::max(worst,1);
                std::cerr<<"Native player ended: "<<error.what()<<'\n';
            }
            seat.reset();
        }
        if (between) between();
        if (anyone) std::this_thread::sleep_for(3ms);
    }
    return worst;
}
} // namespace everward
