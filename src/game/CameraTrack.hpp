#pragma once
#include <algorithm>
#include <array>
#include <cmath>

namespace everward {
// Place, height, camera distance and pace of a player whose camera may glide.
// A small Kalman filter. The camera says exactly which line the player is on,
// the keys and gravity say how it moves along it, and solid ground or a turn
// of the camera tells how far along the line it is.
class CameraTrack {
public:
    enum Part { X,Y,Distance,Speed,Z,Fall,Parts };
    using Row=std::array<double,Parts>;

    void start(double x,double y,double z,double distance,double speed,double spread) {
        v_={x,y,distance,speed,z,0};
        p_={};
        p_[X][X]=p_[Y][Y]=p_[Z][Z]=.01; p_[Distance][Distance]=spread*spread;
        p_[Speed][Speed]=.5; p_[Fall][Fall]=.25;
    }
    struct Noise { double drift,glide,effort,rise,lift; };
    // hx, hy is the direction of the keys, or zero. down is the pull of
    // gravity, or zero on the ground.
    void predict(double hx,double hy,double down,double dt,Noise const& n) {
        v_[X]+=hx*v_[Speed]*dt;
        v_[Y]+=hy*v_[Speed]*dt;
        v_[Z]+=v_[Fall]*dt-.5*down*dt*dt;
        v_[Fall]-=down*dt;
        auto carry=[&](Part to,Part from,double by) {
            for (int i=0;i<Parts;++i) p_[to][i]+=by*p_[from][i];
            for (int i=0;i<Parts;++i) p_[i][to]+=by*p_[i][from];
        };
        carry(X,Speed,hx*dt); carry(Y,Speed,hy*dt); carry(Z,Fall,dt);
        p_[X][X]+=n.drift*dt; p_[Y][Y]+=n.drift*dt; p_[Distance][Distance]+=n.glide*dt;
        p_[Speed][Speed]+=n.effort*dt; p_[Z][Z]+=n.rise*dt; p_[Fall][Fall]+=n.lift*dt;
    }
    // One observation: the sum of h times the state should be z.
    bool observe(Row const& h,double z,double deviation,double gate=1e9) {
        Row ph{};
        double s=deviation*deviation,off=z;
        for (int i=0;i<Parts;++i) {
            for (int j=0;j<Parts;++j) ph[i]+=p_[i][j]*h[j];
            off-=h[i]*v_[i];
        }
        for (int i=0;i<Parts;++i) s+=h[i]*ph[i];
        if (!(s>0) || off*off>gate*gate*s) return false;
        for (int i=0;i<Parts;++i) v_[i]+=ph[i]*off/s;
        for (int i=0;i<Parts;++i) for (int j=0;j<Parts;++j) p_[i][j]-=ph[i]*ph[j]/s;
        return true;
    }
    void limit(double nearest,double furthest,double fastest) {
        v_[Distance]=std::clamp(v_[Distance],nearest,furthest);
        v_[Speed]=std::clamp(v_[Speed],0.,fastest);
        v_[Fall]=std::clamp(v_[Fall],-40.,12.);
    }
    void shift(double by,double spread) { v_[Distance]+=by; p_[Distance][Distance]+=spread*spread; }
    void pace(double speed) { v_[Speed]=speed; }
    [[nodiscard]] double x() const { return v_[X]; }
    [[nodiscard]] double y() const { return v_[Y]; }
    [[nodiscard]] double z() const { return v_[Z]; }
    [[nodiscard]] double distance() const { return v_[Distance]; }
    [[nodiscard]] double speed() const { return v_[Speed]; }
    [[nodiscard]] double spread() const { return std::sqrt(std::max(0.,p_[Distance][Distance])); }
private:
    Row v_{};
    std::array<Row,Parts> p_{};
};
} // namespace everward
