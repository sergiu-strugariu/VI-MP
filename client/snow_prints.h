// Footprints in the snow: of every person and animal that walks near the camera (native_snow.h). Included by vimp.cpp
// inside its namespace, after clearworld.h and cellPos. Nothing runs while there is no snow on the ground.
#pragma once

namespace snowprints {

constexpr float kNear = 45.f, kHeight = 40.f;  // m from the camera
constexpr float kFoot = 0.06f, kPaw = 0.055f;  // half as wide as a print

struct Someone {
    snow_tracks::Walker walk;
    uint64_t seen = 0, asked = 0;
    bool onFoot = false, animal = false;
};
std::unordered_map<uintptr_t, Someone> g_people;

void step(uint64_t now) {
    static uint64_t lookAt = 0;
    float camera[3];
    if (!native_snow::tracksOn(camera)) {
        if (!g_people.empty()) g_people.clear();
        return;
    }
    if (now - lookAt < 33) return;
    const float passed = lookAt ? (now - lookAt) / 1000.f : 0.f;
    lookAt = now;
    for (uintptr_t ptr : poolEntries(3, 8192)) {
        float x, y, z;
        if (!cellPos(ptr, x, y, z) || !(std::hypot(x - camera[0], y - camera[1]) < kNear) || !(std::fabs(z - camera[2]) < kHeight)) continue;
        Someone& one = g_people[ptr];
        if (now - one.seen > 1000) one = Someone{};  // somebody else may have this place by now
        one.seen = now;
        if (now >= one.asked) {
            Entity e;
            if (!clearworld::refOf(ptr, e)) {
                one.asked = now + 1000;
                continue;
            }
            one.asked = now + 500 + ptr / 64 % 200;
            one.onFoot = !PED::IS_PED_IN_ANY_VEHICLE(e, FALSE, FALSE, FALSE) && !ENTITY::IS_ENTITY_IN_AIR(e) && !ENTITY::IS_ENTITY_IN_WATER(e);
            one.animal = !PED::IS_PED_HUMAN(e);
        }
        float print[4];
        if (one.walk.step(x, y, passed, print) && one.onFoot)
            native_snow::print(print[0], print[1], print[2], print[3], one.animal ? kPaw : kFoot, one.animal ? z - 0.5f : z - 1.f);
    }
    for (auto it = g_people.begin(); it != g_people.end();) it = now - it->second.seen > 3000 ? g_people.erase(it) : std::next(it);
}

}  // namespace snowprints
