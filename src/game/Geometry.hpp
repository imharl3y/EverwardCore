#pragma once

namespace everward {

struct Vec3 {
    double x{}, y{}, z{};
    bool operator==(Vec3 const&) const = default;
};

struct Triangle {
    Vec3 a, b, c;
};

struct Box {
    Vec3 min, max;
};

} // namespace everward
