#pragma once
#ifdef _WIN32
#include "game/Scene.hpp"
#include "game/Abilities.hpp"
#include "game/Population.hpp"
#include "worldserver/NativeSweep.hpp"
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <type_traits>
#include <string_view>
#include <iterator>

namespace everward::inspector {
// Local to this desktop session. Only the simulation writes, and it never
// waits for a reader. No pointers, credentials, packet bytes or commands.
constexpr wchar_t presence[]=L"Local\\Everward.Inspector.v3.viewer";
constexpr wchar_t mapping[]=L"Local\\Everward.Inspector.v3.frame";
constexpr wchar_t guard[]=L"Local\\Everward.Inspector.v3.lock";
struct Actor {
    std::int64_t id{};
    Vec3 position{}, path[8]{};
    double yaw{}, distance{}, arc{}, radius{};
    int hp{}, count{}, hostile{}, attacking{}, targeting{};
    char name[60]{},mode[16]{};
};
struct Volume {
    ContactShape shape{};
    Vec3 aim{};
    double reach{};
    std::int64_t due{};
    char name[60]{};
};
// How the server moves the player. The body and the last safe place are
// results of the simulation. The camera place and the drift are estimates.
struct Movement {
    Vec3 velocity{},camera{},safe{};
    double drift{},cameraDistance{},hz{};
    std::uint64_t corrected{},actionTicks{},corrections{};
    std::uint32_t sequence{};
    int runtime{},resting{},cameraKnown{},hasSafe{},swimming{},state{},clientNamed{};
    char mode[12]{},action[12]{},phase[12]{},ended[12]{},lastReason[24]{},support[64]{};
};
struct Frame {
    std::uint64_t stamp{},tick{},revision{},viewStamp{},session{};
    Vec3 feet{},velocity{},eye{},estimate{},correction{};
    double yaw{},pitch{},reach{},enemyReach{},gap{};
    std::int64_t mark{},probe{};
    int grounded{},blocked{},swing{},count{},masks{},shapes{},truncated{},lookOnly{};
    char name[64]{},reason[48]{},model[150]{};
    Actor actors[48]{};
    Scene::Mask inactive[1024]{};
    Volume contacts[12]{};
    Movement movement{};
};
static_assert(std::is_trivially_copyable_v<Frame>);
template<size_t N> void store(char (&dest)[N],std::string_view s) {
    auto n=std::min(N-1,s.size());
    if (n) std::memcpy(dest,s.data(),n);
    dest[n]=0;
}

// Town residents are active without a battle.enemies entry. Missing
// vitals must remain distinct from a dead creature with zero health.
inline Actor describeActor(CombatId id,Spawn const& spawn,Battle const& battle,CombatId player,double adjustment) {
    Actor a{};
    a.id=id;
    a.hp=-1;
    store(a.name,spawn.base);
    if (spawn.civilian) return a;
    auto it=battle.enemies.find(id);
    if (it==battle.enemies.end()) return a;
    auto const& enemy=it->second;
    a.hp=enemy.health;
    a.targeting=enemy.target==player;
    a.hostile=spawn.hostile;
    a.radius=spawn.radius; // Zero means the placement has no measured capsule.
    bool known=enemy.target && spawn.combatSight>0 && spawn.combatCone>0;
    a.arc=known ? spawn.combatCone : spawn.cone;
    a.distance=known ? spawn.combatSight : spawn.sight;
    if (a.distance>0) a.distance+=adjustment;
    return a;
}

struct Channel {
    HANDLE file{},lock{};
    void* data{};
    Channel()=default;
    Channel(Channel const&)=delete;
    ~Channel(){close();}
    void close() {
        if (data) UnmapViewOfFile(data);
        if (file) CloseHandle(file);
        if (lock) CloseHandle(lock);
        file=lock=nullptr;
        data=nullptr;
    }
    bool attach(bool write) {
        if (data) return true;
        auto access=write ? FILE_MAP_WRITE : FILE_MAP_READ;
        file=write ? CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(Frame),mapping)
                   : OpenFileMappingW(FILE_MAP_READ,FALSE,mapping);
        if (!file) return false;
        lock=CreateMutexW(nullptr,FALSE,guard);
        if (lock) data=MapViewOfFile(file,access,0,0,sizeof(Frame));
        if (!data) close();
        return data!=nullptr;
    }
    bool transfer(Frame& f,bool write) {
        if (!data) return false;
        auto result=WaitForSingleObject(lock,0);
        if (result!=WAIT_OBJECT_0 && result!=WAIT_ABANDONED) return false;
        if (write) std::memcpy(data,&f,sizeof f);
        else std::memcpy(&f,data,sizeof f);
        ReleaseMutex(lock);
        return write || result!=WAIT_ABANDONED;
    }
};
struct Publisher {
    Channel channel{};
    std::uint64_t check{},session=GetTickCount64() ^ (std::uint64_t(GetCurrentProcessId())<<40);
    bool enabled() {
        auto now=GetTickCount64();
        if (now>=check) {
            check=now+500;
            if (auto viewer=OpenEventW(SYNCHRONIZE,FALSE,presence)) {
                CloseHandle(viewer);
                channel.attach(true);
            } else channel.close();
        }
        return channel.data!=nullptr;
    }
    bool publish(Frame& f) {
        f.stamp=GetTickCount64();
        f.session=session;
        return channel.transfer(f,true);
    }
};
} // namespace everward::inspector
#endif
