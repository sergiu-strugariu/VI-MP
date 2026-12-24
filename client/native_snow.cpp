// Turns the game's own snow on. All of it stands in the game: a renderer for snow on the ground with its look, and a
// kind of particle that falls in place of the rain. No weather of build 1.0.2.1 asks for either.
//
// Ported from Dynamic Weather & Seasons, src/snow/native.rs, src/snow/drops.rs and src/snow/flakes.rs, commit de89393
// (0.9.1), https://github.com/kGierek/dynamic-weather-seasons, by lagman-kgierek, GPL-3.0-or-later. Changed: C++, on the
// game's script thread, and only the switches: no shader is changed, no tracks, no snow on vehicles, one kind of snow.
#include "native_snow.h"

#include <windows.h>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <initializer_list>

namespace native_snow {
namespace {

constexpr uint32_t kBuild = 1794606036u;
// The list with the source of each is in docs/ENGINE-ADDRESSES.md, "Snow".
constexpr uintptr_t kRenderer   = 0x092E32C8;  // pointer: the snow renderer
constexpr uintptr_t kGroundTex  = 0x09165038;  // pointer: the ground snow's texture
constexpr uintptr_t kWhiteTex   = 0x09F361D0;  // pointer: the game's white texture
constexpr uintptr_t kSnowShare  = 0x09E6FFD8;  // float: how much of the rain falls as snow
constexpr uintptr_t kDrawPass   = 0x09E6FEC1;  // byte: the lit pass for what falls
constexpr uintptr_t kDrops      = 0x09E6F0E8;  // pointer: the shaders' copy of the kinds that fall
constexpr uintptr_t kKinds      = 0x09E6FC60;  // pointer: the table of the kinds that fall
constexpr uintptr_t kKindCount  = 0x09E6FC5C;  // uint32: how many
constexpr uintptr_t kLook       = 0x091650B0;  // 26 floats: the game's own look of the ground's snow
constexpr uintptr_t kCityArea   = 0x06176240;  // 2 floats, read-only: where the city's cover tiles begin
constexpr uintptr_t kFarGrass   = 0x068BA328;  // 2 floats: from where the ground is lit as grass
constexpr uintptr_t kBufLock    = 0x05121690;  // bool (lock*): the game's lock for writing a buffer
constexpr uintptr_t kBufUnlock  = 0x04E8ABE0;  // void (lock*)

constexpr uintptr_t kMode = 0x220, kEnabled = 0x810, kBuilt = 0x218, kLookBuf = 0x2B0, kSpot = 0x3F0;  // in the renderer
constexpr size_t kLookCount = 26;
constexpr uint32_t kKindsKnown = 26, kSnowKind = 4;  // "hail_drop": the kind the game lets fall as snow
constexpr uint32_t kSnowName = 0x62F8544C;
constexpr size_t kKindSize = 0x240, kRecord = 0x110;
constexpr size_t kComes = 0x00, kDoes = 0xE4, kLeaves = 0xFC;  // in the shaders' copy: what comes of it where it lands
constexpr float kNowhere[2] = {1.0e9f, 1.0e9f}, kCity[2] = {-3584.f, -4096.f}, kNoGrass[2] = {1.0e6f, 1.01e6f};
constexpr float kFall[2] = {5.0f, 6.5f};  // m/s; the game's hail falls with 7 to 10
constexpr uint64_t kEvery = 500, kLastFlakes = 6500;

uintptr_t g_base = 0;
void (*g_log)(const char*) = nullptr;
bool g_wantGround = false, g_wantFalling = false;
uint64_t g_next = 0;

struct Ground {
    bool on = false, city = false, grass = false, look = false;
    uintptr_t renderer = 0;
    uint32_t mode = 0;
    uint8_t enabled = 0;
    uint64_t texture = 0;
    float ownGrass[2]{};
    bool built = false;
    int rechecks = 0;
    uint64_t nextRecheck = 0;
} g_ground;
struct Falling {
    bool on = false, landing = false;
    float share = 0;
    uint8_t pass = 0;
    uint32_t comes = 0, does = 0;
    uintptr_t speedAt = 0;
    float speed[2]{};
    uint64_t endedAt = 0;  // the last flakes are still in the air
} g_falling;

void say(const char* fmt, ...) {
    if (!g_log) return;
    char line[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof line, fmt, args);
    va_end(args);
    g_log(line);
}

bool readRaw(uintptr_t at, void* to, size_t size) {
    if (at < 0x10000) return false;
    __try {
        std::memcpy(to, reinterpret_cast<const void*>(at), size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool writeRaw(uintptr_t at, const void* from, size_t size) {
    if (at < 0x10000) return false;
    __try {
        std::memcpy(reinterpret_cast<void*>(at), from, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
template <class T> bool rd(uintptr_t at, T& v) { return readRaw(at, &v, sizeof v); }
// Only when it is another: most looks write nothing.
template <class T> bool put(uintptr_t at, const T& v) {
    T is;
    if (!rd(at, is)) return false;
    return !std::memcmp(&is, &v, sizeof v) || writeRaw(at, &v, sizeof v);
}
bool writeConst(uintptr_t at, const float (&v)[2]) {
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(at), sizeof v, PAGE_READWRITE, &old)) return false;
    const bool ok = writeRaw(at, v, sizeof v);
    VirtualProtect(reinterpret_cast<void*>(at), sizeof v, old, &old);
    return ok;
}

// The game's own lock for writing one of its buffers.
struct alignas(16) BufferLock { uint8_t bytes[64]; };
uintptr_t lockBuffer(uintptr_t buffer, BufferLock& lock) {
    std::memset(&lock, 0, sizeof lock);
    std::memcpy(lock.bytes + 0x30, &buffer, 8);
    lock.bytes[0x3C] = 3;
    __try {
        if (!reinterpret_cast<bool (*)(BufferLock*)>(g_base + kBufLock)(&lock)) return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    uintptr_t p = 0;
    std::memcpy(&p, lock.bytes, 8);
    return p;
}
void unlockBuffer(BufferLock& lock) {
    __try { reinterpret_cast<void (*)(BufferLock*)>(g_base + kBufUnlock)(&lock); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// ---- on the ground

// The game's look leaves everything bare that is not almost level: 13 numbers for the terrain, then 13 for the rest.
void fuller(const float (&own)[kLookCount], float (&to)[kLookCount]) {
    std::memcpy(to, own, sizeof to);
    to[5] = -0.25f;          // less cover from the start, with more lean and strength for it
    to[6] = 2.f / 0.75f;     // how far a surface may lean before no snow stays on it
    to[10] = 4.f / 0.75f;    // how strongly it covers
    to[12] = to[25] = 0.075f;  // from which strength on it is drawn
    to[19] = own[19] > 0.9f ? own[19] : 0.9f;
    to[23] = own[23] > 4.f ? own[23] : 4.f;
    to[1] = to[14] = 0.f;    // no cover tiles near the camera: the game ships none
    to[2] = to[15] = 1.f;
}

void look(bool on) {
    float own[kLookCount], ours[kLookCount], is[kLookCount];
    if (!rd(g_base + kLook, own)) return;
    for (float f : own) if (!std::isfinite(f) || std::fabs(f) > 1.0e6f) return;
    fuller(own, ours);
    uintptr_t buffer = 0;
    uint32_t shape[2]{};
    if (!rd(g_ground.renderer + kLookBuf, buffer) || !rd(buffer + 8, shape) || shape[0] != 2 || (shape[1] & 0xFFF) != 0x34) return;
    BufferLock lock;
    const uintptr_t at = lockBuffer(buffer, lock);
    if (!at) return;
    const float (&to)[kLookCount] = on ? ours : own;
    // Only over the one or the other of these two.
    if (rd(at, is) && std::memcmp(is, to, sizeof is) && (!std::memcmp(is, own, sizeof is) || !std::memcmp(is, ours, sizeof is)))
        writeRaw(at, to, sizeof to);
    const bool now = rd(at, is) && !std::memcmp(is, to, sizeof is);
    unlockBuffer(lock);
    if (on && now != g_ground.look) say("snow: the fuller look %s", now ? "is on" : "is not there");
    g_ground.look = on && now;
}

// The game looks at the mode again only once the camera is 1 m from this spot.
void recheck() {
    float x;
    if (rd(g_ground.renderer + kSpot, x) && !std::isnan(x)) {
        x += 100.f;
        writeRaw(g_ground.renderer + kSpot, &x, sizeof x);
    }
}

void groundOff() {
    if (!g_ground.on) return;
    uintptr_t now = 0;
    if (rd(g_base + kRenderer, now) && now == g_ground.renderer) {
        put(now + kMode, g_ground.mode);
        put(now + kEnabled, g_ground.enabled);
        look(false);
        recheck();
    }
    put(g_base + kGroundTex, g_ground.texture);
    if (g_ground.city) writeConst(g_base + kCityArea, kCity);
    if (g_ground.grass) writeRaw(g_base + kFarGrass, g_ground.ownGrass, sizeof kNoGrass);
    g_ground = Ground{};
    say("snow: none on the ground, the game's own values are back");
}

void groundOn(uint64_t now, uintptr_t renderer, uint64_t white) {
    if (g_ground.on && g_ground.renderer != renderer) g_ground.on = false;  // a new world: its numbers are the game's
    if (!g_ground.on) {
        const Ground was = g_ground;
        g_ground = Ground{};
        g_ground.renderer = renderer;
        if (!rd(renderer + kMode, g_ground.mode) || !rd(renderer + kEnabled, g_ground.enabled) || !rd(g_base + kGroundTex, g_ground.texture)) return;
        if (was.renderer) {  // these are not the world's, and still ours
            g_ground.texture = was.texture;
            g_ground.city = was.city;
            g_ground.grass = was.grass;
            std::memcpy(g_ground.ownGrass, was.ownGrass, sizeof was.ownGrass);
        }
        g_ground.on = true;
        say("snow: on the ground");
    }
    put(renderer + kMode, uint32_t{2});
    put(renderer + kEnabled, uint8_t{1});
    put(g_base + kGroundTex, white);
    float is[2];
    if (!g_ground.city && rd(g_base + kCityArea, is) && !std::memcmp(is, kCity, sizeof is)) g_ground.city = writeConst(g_base + kCityArea, kNowhere);
    if (rd(g_base + kFarGrass, is) && std::memcmp(is, kNoGrass, sizeof is) && is[0] >= 0.f && is[0] <= 5000.f && is[1] >= is[0] && is[1] <= 10000.f) {
        std::memcpy(g_ground.ownGrass, is, sizeof is);
        g_ground.grass = writeRaw(g_base + kFarGrass, kNoGrass, sizeof kNoGrass);
    }
    look(true);
    uint32_t built = 0;
    rd(renderer + kBuilt, built);
    if ((built != 0) != g_ground.built) {
        g_ground.built = built != 0;
        g_ground.nextRecheck = 0;
        say("snow: the ground's cover is %s (%d re-checks)", built ? "built" : "gone", g_ground.rechecks);
        g_ground.rechecks = 0;
    }
    if (!built && g_ground.rechecks < 120 && now >= g_ground.nextRecheck) {
        recheck();
        ++g_ground.rechecks;
        g_ground.nextRecheck = now + 1000;
    }
}

// ---- falling

// The snow's record in the shaders' copy: as hail it jumps where it lands, as snow it is gone there.
void landing(bool snow) {
    uintptr_t buffer = 0;
    uint32_t shape[2]{};
    if (!rd(g_base + kDrops, buffer) || !rd(buffer + 8, shape) || shape[0] != kKindsKnown || (shape[1] & 0xFFFF) != kRecord) return;
    BufferLock lock;
    uintptr_t at = lockBuffer(buffer, lock);
    if (!at) return;
    at += kSnowKind * kRecord;
    uint32_t does = 0, comes = 0;
    float leaves[3]{};
    if (rd(at + kDoes, does) && rd(at + kComes, comes) && rd(at + kLeaves, leaves)) {
        const bool hail = does == 0x18 && std::fabs(leaves[0] - 0.15f) < 1e-3f && std::fabs(leaves[1] - 0.3f) < 1e-3f && std::fabs(leaves[2] - 0.36f) < 1e-3f;
        const bool ours = does == 8 && comes == UINT32_MAX;
        const uint32_t noJump = 8, nothing = UINT32_MAX;
        if (snow && hail) {
            g_falling.does = does;
            g_falling.comes = comes;
            g_falling.landing = writeRaw(at + kDoes, &noJump, 4) && writeRaw(at + kComes, &nothing, 4);
        } else if (!snow && ours && g_falling.landing) {
            writeRaw(at + kDoes, &g_falling.does, 4);
            writeRaw(at + kComes, &g_falling.comes, 4);
        }
    }
    unlockBuffer(lock);
}

// Where the snow's one speed is in the game's table, or 0 when the table is not the known one.
uintptr_t speedOf() {
    uint32_t count = 0, name = 0;
    uintptr_t table = 0, list = 0;
    uint16_t keys = 0;
    if (!rd(g_base + kKindCount, count) || count != kKindsKnown || !rd(g_base + kKinds, table)) return 0;
    const uintptr_t kind = table + kSnowKind * kKindSize;
    if (!rd(kind, name) || name != kSnowName || !rd(kind + 0x60, list) || !rd(kind + 0x68, keys) || keys != 1) return 0;
    return list + 0x10;
}

void speed() {
    const uintptr_t at = speedOf();
    float is[2];
    if (!at || !rd(at, is) || !std::memcmp(is, kFall, sizeof is)) return;
    if (!(is[0] >= 0.5f && is[0] < 60.f && is[1] >= 0.5f && is[1] < 60.f)) return;
    std::memcpy(g_falling.speed, is, sizeof is);
    g_falling.speedAt = writeRaw(at, kFall, sizeof kFall) ? at : 0;
}

// What the flakes themselves are goes back when the last are down: until then they would turn into hail in the air.
void flakesOff() {
    landing(false);
    if (g_falling.speedAt && speedOf() == g_falling.speedAt) writeRaw(g_falling.speedAt, g_falling.speed, sizeof kFall);
    g_falling = Falling{};
    say("snow: none in the air, the game's own hail is back");
}

void fallingOff(uint64_t now) {
    if (g_falling.on) {
        put(g_base + kSnowShare, g_falling.share);
        put(g_base + kDrawPass, g_falling.pass);
        g_falling.on = false;
        g_falling.endedAt = now;
    }
    if (g_falling.endedAt && now - g_falling.endedAt >= kLastFlakes) flakesOff();
}

void fallingOn() {
    if (!g_falling.on) {
        if (!rd(g_base + kSnowShare, g_falling.share) || !rd(g_base + kDrawPass, g_falling.pass)) return;
        g_falling.on = true;
        g_falling.endedAt = 0;
        say("snow: the rain falls as snow (the game's share was %.2f)", g_falling.share);
    }
    put(g_base + kSnowShare, 1.f);
    put(g_base + kDrawPass, uint8_t{1});
    landing(true);
    speed();
}

}  // namespace

const char* init(uintptr_t image, uint32_t build, void (*log)(const char*)) {
    g_log = log;
    if (!image || build != kBuild) return "game_build";
    // The numbers no other build has at these places, and the two functions, in code that can run.
    float look[kLookCount], city[2];
    if (!rd(image + kLook, look) || !rd(image + kCityArea, city) || std::memcmp(city, kCity, sizeof city)) return "city_area";
    for (uintptr_t fn : {kBufLock, kBufUnlock}) {
        MEMORY_BASIC_INFORMATION mi{};
        if (!VirtualQuery(reinterpret_cast<const void*>(image + fn), &mi, sizeof mi) ||
            !(mi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) return "buffer_lock";
    }
    g_base = image;
    return nullptr;
}

bool set(bool ground, bool falling) {
    if (!g_base) return false;
    if (ground != g_wantGround || falling != g_wantFalling) g_next = 0;
    g_wantGround = ground;
    g_wantFalling = falling;
    return true;
}

void step(uint64_t now) {
    if (!g_base || now < g_next) return;
    g_next = now + kEvery;
    if (!g_wantGround) groundOff();
    if (!g_wantFalling) fallingOff(now);
    if (!g_wantGround && !g_wantFalling) return;
    uintptr_t renderer = 0, drops = 0;
    uint64_t white = 0;
    if (!rd(g_base + kRenderer, renderer) || !renderer || !rd(g_base + kWhiteTex, white) || !white || !rd(g_base + kDrops, drops) || !drops) return;  // no world yet
    if (g_wantGround) groundOn(now, renderer, white);
    if (g_wantFalling) fallingOn();
}

void off() {
    g_wantGround = g_wantFalling = false;
    if (!g_base) return;
    groundOff();
    if (g_falling.on || g_falling.endedAt) {
        fallingOff(1);
        flakesOff();
    }
}

bool built() { return g_ground.on && g_ground.built; }

}  // namespace native_snow
