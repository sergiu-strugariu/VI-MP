// Turns the game's own snow on. All of it stands in the game: a renderer for snow on the ground with its look, and a
// kind of particle that falls in place of the rain. No weather of build 1.0.2.1 asks for either.
//
// Ported from Dynamic Weather & Seasons, src/snow/native.rs, drops.rs, flakes.rs and kinds.rs, commit de89393
// (0.9.1), https://github.com/kGierek/dynamic-weather-seasons, by lagman-kgierek, GPL-3.0-or-later. Changed: C++, on the
// game's script thread, no tracks and
// prints, the same snow on all vehicles, and one box of flakes that fits the game's own list of particles.
#include "native_snow.h"
#include "snow_shader.h"

#include <windows.h>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <mutex>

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
constexpr uintptr_t kSun        = 0x08617FD0;  // 3 floats: the way to the sun, the third is up
constexpr uintptr_t kDevice     = 0x075DF048;  // pointer: the ID3D12Device the game keeps
constexpr uintptr_t kMakeDevice = 0x06793C18;  // import: D3D12XboxCreateDevice
constexpr uint32_t kImageSize   = 0x0ABBEF50;  // at least
constexpr int kSlotGraphics = 10, kSlotStream = 86;  // CreateGraphicsPipelineState, CreatePipelineState

constexpr uintptr_t kMode = 0x220, kEnabled = 0x810, kBuilt = 0x218, kLookBuf = 0x2B0, kSpot = 0x3F0;  // in the renderer
constexpr size_t kLookCount = 26;
constexpr uint32_t kKindsKnown = 26, kSnowKind = 4;  // "hail_drop": the kind the game lets fall as snow
constexpr uint32_t kSnowName = 0x62F8544C;
constexpr size_t kKindSize = 0x240, kRecord = 0x110;
constexpr size_t kComes = 0x00, kDoes = 0xE4, kLeaves = 0xFC;  // in the shaders' copy: what comes of it where it lands
constexpr size_t kCopyDepth = 0x40, kCopyColour = 0x98, kDepth = 0x128, kRates = 0x98, kSpeeds = 0x60, kKeySize = 0x20, kKeyValue = 0x10;
constexpr float kNowhere[2] = {1.0e9f, 1.0e9f}, kCity[2] = {-3584.f, -4096.f}, kNoGrass[2] = {1.0e6f, 1.0e6f + 1.0e6f / 104.5f};
// kNoGrass also tells the far fields' shader that snow lies, and that plants up to 4.5 m are white (100 + 4.5).
constexpr float kOwnDepth = 27.f, kDeeper = 42.86f;  // m: the box the flakes fall in, four times as large
constexpr float kMostTimes = 4.6f;  // as many flakes as the game's list of 16384 has room for, each there for 2 s
constexpr float kCarsAll = -2.0f, kCarsNone = -4.4f, kGathers = 240.f, kMelts = 300.f;  // snow on vehicles, and in how many s
constexpr uint64_t kEvery = 500, kLastFlakes = 6500;

uintptr_t g_base = 0;
void (*g_log)(const char*) = nullptr;
bool g_wantGround = false;
float g_wantFalling = 0;
float g_onCars = 0;  // how much snow lies on vehicles, 0 to 1
uint64_t g_carsAt = 0;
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
    uintptr_t kind = 0;    // its entry in the game's table, while its numbers there are ours
    float speed[2]{}, rate = 0, setRate = 0;
    bool lit = false;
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
    float to[kLookCount];
    std::memcpy(to, on ? ours : own, sizeof to);
    // A number the game's shaders never read: ours reads there how much snow is on vehicles.
    if (on && carsCovered() && g_onCars > 0.f) to[21] = kCarsNone + (kCarsAll - kCarsNone) * std::round(g_onCars * 32.f) / 32.f;
    auto known = [](const float (&a)[kLookCount], const float (&b)[kLookCount]) {
        return !std::memcmp(a, b, 21 * sizeof(float)) && !std::memcmp(a + 22, b + 22, 4 * sizeof(float));
    };
    // Only over the one or the other of these two.
    if (rd(at, is) && std::memcmp(is, to, sizeof is) && (known(is, own) || known(is, ours)))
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

// How much a flake glows by the sun's height, as many times as by day.
float glows() {
    static const float at[8][2] = {{-0.21f, 1.f}, {-0.18f, 1.6f}, {-0.157f, 2.3f}, {-0.139f, 3.5f}, {-0.122f, 6.f}, {-0.11f, 8.f}, {-0.02f, 8.f}, {0.045f, 1.f}};
    float sun[3];
    if (!rd(g_base + kSun, sun) || !(std::fabs(sun[0] * sun[0] + sun[1] * sun[1] + sun[2] * sun[2] - 1.f) < 0.01f)) return 1.f;
    for (int i = 1; i < 8; ++i)
        if (sun[2] >= at[i - 1][0] && sun[2] < at[i][0]) {
            const float by = (sun[2] - at[i - 1][0]) / (at[i][0] - at[i - 1][0]);
            return std::round((at[i - 1][1] + (at[i][1] - at[i - 1][1]) * by) * 32.f) / 32.f;
        }
    return 1.f;
}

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
        // How deep the box is, as in the table; and in the colour, which means nothing to the game's shader for hail, how
        // much our flakes glow: 1 by day, more at dusk, when the snow on the ground still has the light of the whole sky.
        float depth = 0, colour[3]{};
        if (rd(at + kCopyDepth, depth) && depth == (snow ? kOwnDepth : kDeeper)) writeRaw(at + kCopyDepth, snow ? &kDeeper : &kOwnDepth, 4);
        const float glow = snow && flakesLit() ? glows() : 1.f, to[3] = {glow, glow, glow};
        if ((g_falling.lit || snow) && rd(at + kCopyColour, colour) && std::memcmp(colour, to, sizeof to) && colour[0] == colour[1] && colour[1] == colour[2] &&
            colour[0] >= 1.f && colour[0] <= 8.f) {
            writeRaw(at + kCopyColour, to, sizeof to);
            g_falling.lit = snow;
        }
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

// The snow's entry in the game's table, or 0 when it is not the known one: one speed and one rate however hard it falls.
uintptr_t kindOf(uintptr_t& speeds, uintptr_t& rates) {
    uint32_t count = 0, name = 0;
    uintptr_t table = 0;
    uint16_t speedKeys = 0, rateKeys = 0;
    if (!rd(g_base + kKindCount, count) || count != kKindsKnown || !rd(g_base + kKinds, table)) return 0;
    const uintptr_t kind = table + kSnowKind * kKindSize;
    if (!rd(kind, name) || name != kSnowName || !rd(kind + kSpeeds, speeds) || !rd(kind + kSpeeds + 8, speedKeys) || speedKeys != 1 ||
        !rd(kind + kRates, rates) || !rd(kind + kRates + 8, rateKeys) || rateKeys != 1) return 0;
    speeds += kKeyValue;
    rates += kKeyValue;
    return kind;
}

// Light snow is slow and thin, a blizzard fast and thick.
void fallOf(float hard, float (&speed)[2], float& times) {
    speed[0] = hard < 0.5f ? 4.5f + hard : 5.f + (hard - 0.5f) * 4.f;
    speed[1] = hard < 0.5f ? 6.f + hard : 6.5f + (hard - 0.5f) * 7.f;
    times = 0.4f + 5.6f * hard;
    if (times > kMostTimes) times = kMostTimes;
}

// How fast they fall, how many and how far around the camera. A table made anew has the game's numbers again.
void numbers() {
    uintptr_t speeds = 0, rates = 0;
    const uintptr_t kind = kindOf(speeds, rates);
    float depth, speed[2], rate;
    if (!kind || !rd(kind + kDepth, depth) || !rd(speeds, speed) || !rd(rates, rate)) return;
    if (depth == kOwnDepth) {
        if (!(speed[0] >= 0.5f && speed[0] < 60.f && speed[1] >= 0.5f && speed[1] < 60.f && rate > 0.f && rate < 4.f)) return;
        std::memcpy(g_falling.speed, speed, sizeof speed);
        g_falling.rate = rate;
        g_falling.kind = kind;
        say("snow: the game's own flakes: %.1f to %.1f m/s, %.2f thousand a second, %.0f m", speed[0], speed[1], rate, depth);
    } else if (depth != kDeeper || g_falling.kind != kind) {
        return;  // somebody else's
    }
    float to[2], times;
    fallOf(g_wantFalling, to, times);
    g_falling.setRate = g_falling.rate * times;
    put(speeds, to);
    put(rates, g_falling.setRate);
    put(kind + kDepth, kDeeper);
}

void numbersBack() {
    uintptr_t speeds = 0, rates = 0;
    float depth;
    if (!g_falling.kind || kindOf(speeds, rates) != g_falling.kind || !rd(g_falling.kind + kDepth, depth) || depth != kDeeper) return;
    writeRaw(speeds, g_falling.speed, sizeof g_falling.speed);
    writeRaw(rates, &g_falling.rate, sizeof g_falling.rate);
    writeRaw(g_falling.kind + kDepth, &kOwnDepth, sizeof kOwnDepth);
}

// What the flakes themselves are goes back when the last are down: until then they would turn into hail in the air.
void flakesOff() {
    landing(false);
    numbersBack();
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
    numbers();
}

// ---- the shaders

struct Bytecode { const uint8_t* code; size_t size; };
using Create = HRESULT(WINAPI*)(void*, void*, const void*, void**);
struct Swap {
    std::once_flag once;
    snow_shader::Bytes made;
    const char* why = nullptr;
    std::atomic<uint32_t> pipelines{0}, refused{0};
} g_swaps[snow_shader::kPatchCount];
std::atomic<Create> g_graphics{nullptr}, g_stream{nullptr}, g_makeDevice{nullptr};
std::atomic<uintptr_t> g_table{0};
uintptr_t g_image = 0;
bool g_shadersSaid = false;

// The rebuilt shader when `code` is one of those: made once, and kept as long as the game runs.
Swap* swapFor(const Bytecode& old, Bytecode& now) {
    if (!old.code || old.size < 36) return nullptr;
    const snow_shader::Patch* patch = nullptr;
    size_t i = 0;
    for (; i < snow_shader::kPatchCount && !patch; ++i)
        if (snow_shader::kPatches[i]->size == old.size) patch = snow_shader::patchFor(old.code, old.size);
    if (!patch) return nullptr;
    for (i = 0; snow_shader::kPatches[i] != patch;) ++i;
    Swap& s = g_swaps[i];
    std::call_once(s.once, [&] {
        try {
            s.why = snow_shader::build(*patch, old.code, old.size, s.made);
        } catch (...) { s.why = "out of memory"; }
    });
    if (s.why) return nullptr;
    now = {s.made.data(), s.made.size()};
    return &s;
}

HRESULT counted(Swap& s, HRESULT hr) {
    (SUCCEEDED(hr) ? s.pipelines : s.refused).fetch_add(1);
    return hr;
}

// How long a part of a pipeline stream is, its type included (the console's D3D12). 0: not known.
size_t streamPart(uint32_t type) {
    switch (type) {
        case 1: case 2: case 3: case 4: case 5: case 6: case 23: case 24: case 12: case 19: return 24;
        case 0: case 17: return 16;
        case 7: case 15: return 40;
        case 8: return 336;
        case 10: return 48;
        case 11: return 56;
        case 21: return 64;
        case 22: return 32;
        case 9: case 13: case 14: case 16: case 18: case 20: return 8;
        default: return 0;
    }
}

// A swapped shader the driver refuses is asked for again as the game has it.
HRESULT WINAPI onStream(void* device, void* desc, const void* iid, void** out) {
    const Create original = g_stream.load();
    struct { size_t size; uint8_t* parts; } d{}, ours{};
    if (desc) std::memcpy(&d, desc, sizeof d);
    if (!d.parts || d.size < 8 || d.size >= 1u << 20) return original(device, desc, iid, out);
    for (size_t at = 0; at + 8 <= d.size;) {
        uint32_t type;
        std::memcpy(&type, d.parts + at, 4);
        const size_t size = streamPart(type);
        if (!size) break;
        if (type == 2 && at + 24 <= d.size) {
            Bytecode old, now;
            std::memcpy(&old, d.parts + at + 8, sizeof old);
            if (Swap* s = swapFor(old, now)) {
                HRESULT hr = E_FAIL;
                if (void* copy = HeapAlloc(GetProcessHeap(), 0, d.size + 16)) {
                    ours = {d.size, reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(copy) + 15) & ~uintptr_t{15})};
                    std::memcpy(ours.parts, d.parts, d.size);
                    std::memcpy(ours.parts + at + 8, &now, sizeof now);
                    hr = counted(*s, original(device, &ours, iid, out));
                    HeapFree(GetProcessHeap(), 0, copy);
                }
                if (SUCCEEDED(hr)) return hr;
            }
            break;
        }
        at += size;
    }
    return original(device, desc, iid, out);
}

HRESULT WINAPI onGraphics(void* device, void* desc, const void* iid, void** out) {
    const Create original = g_graphics.load();
    if (!desc) return original(device, desc, iid, out);
    // D3D12_GRAPHICS_PIPELINE_STATE_DESC: the root signature, then the vertex and the pixel shader.
    uint8_t* at = static_cast<uint8_t*>(desc) + 8 + sizeof(Bytecode);
    Bytecode old, now;
    std::memcpy(&old, at, sizeof old);
    if (Swap* s = swapFor(old, now)) {
        MEMORY_BASIC_INFORMATION mi{};
        if (VirtualQuery(at, &mi, sizeof mi) && (mi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE))) {
            std::memcpy(at, &now, sizeof now);
            const HRESULT hr = counted(*s, original(device, desc, iid, out));
            std::memcpy(at, &old, sizeof old);
            if (SUCCEEDED(hr)) return hr;
        }
    }
    return original(device, desc, iid, out);
}

bool putPointer(uintptr_t slot, uintptr_t value) {
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(slot), 8, PAGE_READWRITE, &old)) return false;
    const bool ok = writeRaw(slot, &value, sizeof value);
    VirtualProtect(reinterpret_cast<void*>(slot), 8, old, &old);
    return ok;
}

void hookDevice(uintptr_t device) {
    uintptr_t table = 0, graphics = 0, stream = 0;
    if (g_table.load() || !rd(device, table) || !rd(table + 8 * kSlotGraphics, graphics) || !rd(table + 8 * kSlotStream, stream) || !graphics || !stream) return;
    g_graphics = reinterpret_cast<Create>(graphics);
    g_stream = reinterpret_cast<Create>(stream);
    g_table = table;
    putPointer(table + 8 * kSlotStream, reinterpret_cast<uintptr_t>(&onStream));
    putPointer(table + 8 * kSlotGraphics, reinterpret_cast<uintptr_t>(&onGraphics));
}

HRESULT WINAPI onMakeDevice(void* adapter, void* parameters, const void* iid, void** out) {
    const HRESULT hr = g_makeDevice.load()(adapter, parameters, iid, out);
    if (SUCCEEDED(hr) && out && *out) hookDevice(reinterpret_cast<uintptr_t>(*out));
    return hr;
}

void sayShaders() {
    if (!g_table.load()) say("snow: the shaders are the game's (its device was not hooked)");
    for (size_t i = 0; i < snow_shader::kPatchCount; ++i) {
        Swap& s = g_swaps[i];
        if (s.why) say("snow: the %s shader is the game's: %s", snow_shader::kPatches[i]->name, s.why);
        else say("snow: the %s shader is ours in %u pipelines, refused %u", snow_shader::kPatches[i]->name, s.pipelines.load(), s.refused.load());
    }
}

}  // namespace

void early(uintptr_t image, uint32_t build) {
    if (g_image || !image || build != kBuild) return;
    uint32_t pe = 0, size = 0;
    if (!rd(image + 0x3C, pe) || !rd(image + pe + 0x50, size) || size < kImageSize) return;
    g_image = image;
    uintptr_t at = 0;
    if (rd(image + kDevice, at) && at) return hookDevice(at);
    if (!rd(image + kMakeDevice, at) || !at) return;
    g_makeDevice = reinterpret_cast<Create>(at);
    putPointer(image + kMakeDevice, reinterpret_cast<uintptr_t>(&onMakeDevice));
}

void unhook() {
    uintptr_t is = 0;
    if (const uintptr_t table = g_table.exchange(0)) {  // only where ours still are
        if (rd(table + 8 * kSlotStream, is) && is == reinterpret_cast<uintptr_t>(&onStream)) putPointer(table + 8 * kSlotStream, reinterpret_cast<uintptr_t>(g_stream.load()));
        if (rd(table + 8 * kSlotGraphics, is) && is == reinterpret_cast<uintptr_t>(&onGraphics)) putPointer(table + 8 * kSlotGraphics, reinterpret_cast<uintptr_t>(g_graphics.load()));
    }
    if (g_makeDevice.load() && rd(g_image + kMakeDevice, is) && is == reinterpret_cast<uintptr_t>(&onMakeDevice))
        putPointer(g_image + kMakeDevice, reinterpret_cast<uintptr_t>(g_makeDevice.load()));
}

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

bool set(bool ground, float falling) {
    if (!g_base) return false;
    falling = falling > 0.f ? (falling < 1.f ? falling : 1.f) : 0.f;  // not a number: none
    if (ground && !g_wantGround && !g_ground.on) g_onCars = falling > 0.f ? 0.5f : 0.f;  // it has snowed before
    if (ground != g_wantGround || falling != g_wantFalling) g_next = 0;
    g_wantGround = ground;
    g_wantFalling = falling;
    return true;
}

void step(uint64_t now) {
    if (!g_base || now < g_next) return;
    g_next = now + kEvery;
    // It gathers on vehicles while it falls and stays as long as it does on the ground.
    const float passed = g_carsAt && now - g_carsAt < 1000 ? (now - g_carsAt) / 1000.f : 0.f;
    g_carsAt = now;
    g_onCars += g_wantFalling > 0.f ? passed / kGathers : g_wantGround ? 0.f : -passed / kMelts;
    g_onCars = g_onCars < 0.f ? 0.f : g_onCars > 1.f ? 1.f : g_onCars;
    if (!g_wantGround) groundOff();
    if (g_wantFalling <= 0.f) fallingOff(now);
    if (!g_wantGround && g_wantFalling <= 0.f) return;
    uintptr_t renderer = 0, drops = 0;
    uint64_t white = 0;
    if (!rd(g_base + kRenderer, renderer) || !renderer || !rd(g_base + kWhiteTex, white) || !white || !rd(g_base + kDrops, drops) || !drops) return;  // no world yet
    if (g_wantGround) groundOn(now, renderer, white);
    if (g_wantFalling > 0.f) fallingOn();
    static uint64_t since = 0;
    if (!since) since = now;
    if (!g_shadersSaid && now - since > 20000) {
        g_shadersSaid = true;
        sayShaders();
    }
}

void off() {
    g_wantGround = false;
    g_wantFalling = 0.f;
    if (!g_base) return;
    groundOff();
    if (g_falling.on || g_falling.endedAt) {
        fallingOff(1);
        flakesOff();
    }
}

// The game makes nearly all of its pipelines while it loads; the flakes' come when snow is first drawn.
bool flakesLit() { return g_swaps[0].pipelines.load() > 0; }
bool carsCovered() { return g_swaps[snow_shader::kPatchCount - 1].pipelines.load() > 0; }

bool built() { return g_ground.on && g_ground.built; }

}  // namespace native_snow
