// Which of the vehicles near the camera have a roof over their seats, and where: native_snow lays no snow in there. An open
// car has it on its seats. Included by vimp.cpp after clearworld.h.
//
// A probe from above at 25 places along a vehicle says how high it is there. That is the same for all of its model, so each
// model is looked at once.
#pragma once

namespace snowcars {

constexpr float kNear = 45.f;    // m from the camera
constexpr uint64_t kRoofState = 0xB0FD0B996326BA85ull;  // GET_CONVERTIBLE_ROOF_STATE: 0 up (vehsync.h)
constexpr int kTries = 4;

struct Model { bool settled = false, closed = false; int tries = 0; uint64_t next = 0; snow_cabin::Box cabin{}; };
struct Car { uintptr_t ptr; uint32_t id; float off; };
std::unordered_map<uintptr_t, Model> g_models;  // by the game's record of the model
struct Roof { uint32_t id; bool open; uint64_t next; };
std::unordered_map<uintptr_t, Roof> g_roofs;
int g_measured = 0, g_open = 0, g_guessed = 0;

bool axes(uintptr_t e, float (&m)[3][3]) {
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 3; ++k)
            if (!readF32(e + 0x40 + i * 16 + k * 4, m[i][k]) || !(std::fabs(m[i][k]) < 1.1f)) return false;
    return true;
}

// The box of the model about its middle.
bool boxOf(uintptr_t record, snow_cabin::Box& b) {
    for (int k = 0; k < 3; ++k)
        if (!readF32(record + 0x30 + k * 4, b.lo[k]) || !readF32(record + 0x40 + k * 4, b.hi[k])) return false;
    const float wide = b.hi[0] - b.lo[0], lng = b.hi[1] - b.lo[1], high = b.hi[2] - b.lo[2];
    return wide > 0.3f && wide < 12.f && lng > 1.f && lng < 30.f && high > 0.4f && high < 8.f;
}

// How high it is at each probe. The number of those that hit it.
int measure(const float (&at)[3], const float (&m)[3][3], const snow_cabin::Box& b, float (&top)[snow_cabin::kProbes]) {
    int hits = 0;
    const float x = (b.lo[0] + b.hi[0]) / 2 - (b.hi[0] - b.lo[0]) * 0.12f;  // beside the middle: no mirror, no aerial
    for (int i = 0; i < snow_cabin::kProbes; ++i) {
        top[i] = snow_cabin::kNothing;
        const float y = snow_cabin::along(b, i);
        const auto place = [&](float z) {
            return vec(at[0] + m[0][0] * x + m[1][0] * y + m[2][0] * z, at[1] + m[0][1] * x + m[1][1] * y + m[2][1] * z, at[2] + m[0][2] * x + m[1][2] * y + m[2][2] * z);
        };
        const int probe = SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE(place(b.hi[2] + 0.6f), place(b.lo[2]), 2, PLAYER::PLAYER_PED_ID(), 7);
        if (!probe) continue;
        alignas(16) uint8_t hit[32] = {}, end[32] = {}, normal[32] = {}, ent[32] = {};
        const int state = static_cast<int>(vh::invoke<uint64_t>(0xAEF704E212175383ull, probe, (uint64_t)(uintptr_t)hit, (uint64_t)(uintptr_t)end,
                                                                (uint64_t)(uintptr_t)normal, (uint64_t)(uintptr_t)ent, 0ull));
        if (state != 2 || !hit[0]) continue;
        float p[3];
        std::memcpy(p, end, sizeof p);
        const float z = (p[0] - at[0]) * m[2][0] + (p[1] - at[1]) * m[2][1] + (p[2] - at[2]) * m[2][2];
        if (!(z > b.lo[2] - 0.1f && z < b.hi[2] + 0.5f)) continue;
        top[i] = z;
        ++hits;
    }
    return hits;
}

void step(uint64_t now) {
    static uint64_t lookAt = 0, saidAt = 0;
    static int said = -1;
    float camera[3];
    if (!native_snow::tracksOn(camera) || !native_snow::carsCovered() || now - lookAt < 100) return;
    lookAt = now;
    std::vector<Car> cars;
    for (uintptr_t ptr : poolEntries(2, 8192)) {
        float x, y, z;
        uint32_t id = 0;
        if (!cellPos(ptr, x, y, z) || !readU32(ptr + 0x9C, id)) continue;
        const float off = std::hypot(std::hypot(x - camera[0], y - camera[1]), z - camera[2]);
        if (off < kNear) cars.push_back({ptr, id, off});
    }
    std::sort(cars.begin(), cars.end(), [](const Car& a, const Car& b) { return a.off < b.off; });
    std::vector<native_snow::Cabin> cabins;
    bool measured = false;
    int asked = 0;
    for (const Car& car : cars) {
        if (cabins.size() >= native_snow::kCabins) break;
        uint64_t record = 0;
        snow_cabin::Box b;
        if (!readU64(car.ptr + 0x20, record) || !record || !boxOf(record, b)) continue;
        // The roof of one that can let it down.
        Roof& roof = g_roofs[car.ptr];
        if (roof.id != car.id) roof = {car.id, false, 0};
        if (now >= roof.next && asked < 2) {
            ++asked;
            Entity e;
            if (clearworld::refOf(car.ptr, e, refbudget::For::Client)) roof.open = vh::invoke<int>(kRoofState, e) != 0;
            roof.next = now + 1500 + car.ptr / 64 % 500;
        }
        if (roof.open) continue;
        Model& model = g_models[record];
        if (!model.settled && !measured && now >= model.next) {
            float at[3], m[3][3], top[snow_cabin::kProbes];
            if (!cellPos(car.ptr, at[0], at[1], at[2]) || !axes(car.ptr, m) || m[2][2] < 0.7f) continue;  // it lies on its side
            measured = true;
            model.next = now + 700;
            const int hits = measure(at, m, b, top);
            if (hits >= snow_cabin::kProbes / 2) {
                model.settled = true;
                model.closed = snow_cabin::cabinOf(b, top, model.cabin);
                ++(model.closed ? g_measured : g_open);
            } else if (++model.tries >= kTries) {
                // Not to be measured: as most cars are, by its box alone.
                model.settled = true;
                const float lng = b.hi[1] - b.lo[1];
                model.closed = b.hi[0] - b.lo[0] > 1.4f && b.hi[2] - b.lo[2] > 1.1f;
                model.cabin = {{b.lo[0] + 0.05f, b.lo[1] + lng * 0.18f, b.lo[2] - 0.5f}, {b.hi[0] - 0.05f, b.lo[1] + lng * 0.7f, b.hi[2] - 0.2f}};
                ++g_guessed;
            }
        }
        // Until it is known: all of it but its roof, or its seats would be white for a moment.
        if (!model.settled) cabins.push_back({car.ptr, car.id, {{b.lo[0], b.lo[1], b.lo[2] - 0.5f}, {b.hi[0], b.hi[1], b.hi[2] - 0.2f}}});
        else if (model.closed) cabins.push_back({car.ptr, car.id, model.cabin});
    }
    native_snow::cabins(cabins);
    if (g_roofs.size() > 512) g_roofs.clear();
    const int all = g_measured + g_open + g_guessed + native_snow::cabinsTold() * 1000;
    if (all != said && now - saidAt > 15000) {
        saidAt = now;
        said = all;
        logf("snow on vehicles: %d models with a roof, %d open, %d by their box; the pass %s of them", g_measured, g_open, g_guessed,
             native_snow::cabinsTold() > 0 ? "is told" : native_snow::cabinsTold() < 0 ? "cannot be told" : "was not told yet");
    }
}

}  // namespace snowcars
