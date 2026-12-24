// Which part of a vehicle is inside: snow lies on all of a vehicle that looks up, but not on the seats under a roof.
// A cabin is a box about the vehicle's own middle, worked out from how high the vehicle is along its length (probes from
// above, snow_cars.h). Only the arithmetic is here: no game, no Windows (snow_tracks_test.cpp runs anywhere).
#pragma once

#include <algorithm>
#include <cmath>

namespace snow_cabin {

constexpr int kProbes = 25;       // along the vehicle, from its back to its front
constexpr float kNothing = -1e9f; // a probe that hit nothing

struct Box { float lo[3], hi[3]; };  // to the right, ahead, up (m)

inline float along(const Box& b, int i) { return b.lo[1] + (b.hi[1] - b.lo[1]) * (i + 0.5f) / kProbes; }

// The inside of a vehicle whose box this is and which is so high at each probe. False: it has no roof over anybody.
inline bool cabinOf(const Box& b, const float (&top)[kProbes], Box& cabin) {
    if (b.hi[0] - b.lo[0] < 1.1f || b.hi[2] - b.lo[2] < 0.9f) return false;  // a bike
    const float step = (b.hi[1] - b.lo[1]) / kProbes;
    float roof = kNothing;
    for (int i = kProbes / 5; i < kProbes - kProbes / 5; ++i) roof = std::max(roof, top[i]);
    if (roof < b.lo[2] + 0.9f) return false;
    // The longest piece that is about as high as the roof.
    int from = 0, to = -1;
    for (int i = 0, begin = 0; i <= kProbes; ++i)
        if (i == kProbes || top[i] < roof - 0.3f) {
            if (i - 1 - begin > to - from) from = begin, to = i - 1;
            begin = i + 1;
        }
    if ((to - from + 1) * step < 0.8f) return false;  // the frame of a windscreen, or seats
    // On from there to where the windscreen meets the hood, and the rear one the trunk.
    const auto end = [&](int at, int by) {
        const int last = by > 0 ? kProbes - 1 : 0;
        const float low = std::max(top[last - by], top[last - by * 2]);  // the hood, or the trunk, near the very end
        if (low >= roof - 0.3f) return last;                              // a van's front, a hatchback's back
        while (at != last && top[at + by] > low + 0.08f) at += by;
        return at;
    };
    const int back = end(from, -1), front = end(to, 1);
    cabin.lo[0] = b.lo[0] + 0.05f, cabin.hi[0] = b.hi[0] - 0.05f;
    cabin.lo[1] = along(b, back) - step / 2, cabin.hi[1] = along(b, front) + step / 2;
    cabin.lo[2] = b.lo[2] - 0.5f, cabin.hi[2] = roof - 0.16f;  // the roof itself is outside
    return true;
}

// What the snow pass is told of it: three rows for a place (east, north, up, 1), which all give -1 to 1 inside. `right`,
// `ahead`, `up` and `at`: how the vehicle stands.
inline void rows(const Box& c, const float (&right)[3], const float (&ahead)[3], const float (&up)[3], const float (&at)[3], float* to) {
    const float* axis[3] = {right, ahead, up};
    for (int i = 0; i < 3; ++i) {
        const double half = std::max(0.01, (double(c.hi[i]) - c.lo[i]) / 2), mid = (double(c.hi[i]) + c.lo[i]) / 2;
        double off = mid;
        for (int k = 0; k < 3; ++k) {
            to[i * 4 + k] = static_cast<float>(axis[i][k] / half);
            off += double(axis[i][k]) * at[k];
        }
        to[i * 4 + 3] = static_cast<float>(-off / half);
    }
}

}  // namespace snow_cabin
