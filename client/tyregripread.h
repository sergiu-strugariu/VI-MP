// Where a vehicle's wheels keep their grip, for SetVehicleTyreGrip (tyregrip.h says what is held). Included by vimp.cpp
// after drivetrainread.h. Addresses and layout: docs/ENGINE-ADDRESSES.md, "Tyre grip".
//
// The way to the wheel sets comes from Dynamic Weather & Seasons (GPL-3.0-or-later, THIRD_PARTY.md), src/snow/native.rs.
// Written new here: every index and pointer has a bound, and a wheel counts only when its radius reads the same twice.
#pragma once
#include "tyregrip.h"

namespace tyregripread {

constexpr uint32_t kBuild = 1794606036u;       // 1.0.2.1
constexpr uint32_t kVehicles = 0x0ABBDFE0;     // uint32: how many vehicles the slots are for
constexpr uint32_t kSlotsPer = 0x0ABBDFE4;     // uint32: component slots of one
constexpr uint32_t kSlots = 0x0ABBDFF0;        // pointer: their table (uint16)
constexpr uint32_t kWheelSets = 0x0ABBE000;    // pointer: the wheel sets' pool
constexpr uint32_t kWheelSlot = 0x32;          // which slot is the wheel set's
constexpr size_t kRadius = 0xA7C, kRadiusAgain = 0x1290, kGrip = 0xB08;  // floats, in a wheel

template <typename T> bool rd(uintptr_t a, T& v) { return a > 0x10000 && readBytes(a, &v, sizeof v); }

struct Game {
    int wheels(uintptr_t entity, uint32_t id, float* (&at)[tyregrip::kMostWheels]) const {
        const uintptr_t base = drivetrainread::gameBase();
        if (!base || ::vimp::gamehost::runtime_info().game_build_stamp() != kBuild) return 0;
        uint32_t is = 0, vehicles = 0, per = 0, count = 0;
        uint16_t index = 0xFFFF;
        uintptr_t slots = 0, pool = 0, first = 0, size = 0, whose = 0, list = 0;
        const uint32_t row = id & 0x1FFFF;
        if (!rd(entity + 0x9C, is) || is != id || (id & 0x3E0000) != 0x40000) return 0;  // gone, or not a vehicle
        if (!rd(base + kVehicles, vehicles) || row >= vehicles || !rd(base + kSlotsPer, per) || per <= kWheelSlot || per > 4096) return 0;
        if (!rd(base + kSlots, slots) || !rd(slots + (uintptr_t{row} * per + kWheelSlot) * 2, index) || index == 0xFFFF) return 0;
        if (!rd(base + kWheelSets, pool) || !rd(pool + 0x320, first) || !rd(pool + 0x328, size) || !size || size > 1u << 20) return 0;
        const uintptr_t set = first + index * size;
        if (!rd(set + 8, whose) || (whose & ~uintptr_t{0xF}) != entity) return 0;  // another vehicle's
        if (!rd(set + 0x94, count) || !count || count > static_cast<uint32_t>(tyregrip::kMostWheels) || !rd(set + 0x98, list)) return 0;
        for (uint32_t i = 0; i < count; ++i) {
            uintptr_t wheel = 0;
            float radius = 0, again = 0, grip = 0;
            if (!rd(list + i * sizeof wheel, wheel) || !rd(wheel + kRadius, radius) || !rd(wheel + kRadiusAgain, again) || !rd(wheel + kGrip, grip)) return 0;
            if (!(radius > 0.1f && radius < 2.f) || !(std::fabs(radius - again) < 0.05f * radius) || !(grip > 0.f && grip < 10.f)) return 0;
            at[i] = reinterpret_cast<float*>(wheel + kGrip);
        }
        return static_cast<int>(count);
    }
    bool put(float* at, float grip) const {
        __try {
            *static_cast<volatile float*>(at) = grip;
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
} g_game;
tyregrip::Held g_held;

const char* set(const std::string& resource, Entity vehicle, float part) {
    const uintptr_t entity = resolveEntity(&vehicle);
    uint32_t id = 0;
    if (!entity || !rd(entity + 0x9C, id)) return "invalid vehicle";
    const size_t before = g_held.size();
    const char* error = g_held.set(g_game, resource, entity, id, part);
    if (g_held.size() > before) logf("tyre grip: %s: %.2f of its own on a vehicle, %zu held", resource.c_str(), part, g_held.size());
    return error;
}
void step() { g_held.step(g_game); }
void resourceStopped(const std::string& resource) { g_held.stopped(g_game, resource); }
void shutdown() { g_held.back(g_game); }  // the client is unloaded while the game goes on

}  // namespace tyregripread
