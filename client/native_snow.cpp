// Turns the game's own snow on. All of it stands in the game: a renderer for snow on the ground with its look, and a
// kind of particle that falls in place of the rain. No weather of build 1.0.2.1 asks for either.
//
// Ported from Dynamic Weather & Seasons, src/snow/native.rs, drops.rs, flakes.rs and kinds.rs, commit de89393
// (0.9.1), https://github.com/kGierek/dynamic-weather-seasons, by lagman-kgierek, GPL-3.0-or-later. Changed: C++, on the
// game's script thread, tracks that only press the snow (snow_tracks.h), the same snow on all vehicles, and one box of
// flakes that fits the game's own list of particles.
#include "native_snow.h"
#include "snow_shader.h"
#include "snow_tracks.h"

#include <windows.h>
#include <intrin.h>
#include <MinHook.h>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <unordered_map>
#include <vector>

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
constexpr uintptr_t kCityArea   = 0x06176240;  // 4 floats, read-only: the corners of the city, and of the ground texture
constexpr uintptr_t kFarGrass   = 0x068BA328;  // 2 floats: from where the ground is lit as grass
constexpr uintptr_t kBufLock    = 0x05121690;  // bool (lock*): the game's lock for writing a buffer
constexpr uintptr_t kBufUnlock  = 0x04E8ABE0;  // void (lock*)
constexpr uintptr_t kTexDescribe = 0x0501F4A0;  // fills a texture's description
constexpr uintptr_t kTexMake    = 0x05204E60;  // a texture from a picture in memory
constexpr uintptr_t kTexFree    = 0x04FB0380;  // lets go of a texture
constexpr uintptr_t kTexMemory  = 0x071C2808;  // the memory for them: all at +0x30, given out +0x58
constexpr uintptr_t kBindNear   = 0x025E4610;  // binds the snow pass's near tiles: (renderer, slot, slot, which)
constexpr uintptr_t kConstants  = 0x04E3D460;  // a copy of a shader's numbers for the card: (context, slot, from, bytes)
constexpr uintptr_t kUse        = 0x04DA8E20;  // what is drawn takes them: (context, slot, copy)
constexpr uintptr_t kOwn        = 0x025E4674;  // in the binding: how it comes to the thread's own values, 9 bytes, and 10 more
constexpr uintptr_t kClose      = 0x00511AD0;  // closes a frame, 18 bytes
constexpr uintptr_t kDraws      = 0x03A0796B;  // in the snow pass: reads the drawn frame's number, 7 bytes
constexpr uintptr_t kFrameMade  = 0x0A210D10, kFrameDrawn = 0x0A210D14;  // uint32: 0 or 1, of the frame being made and the one being drawn
constexpr uint64_t kOwnNext = 0x4543B010D1136C0Full, kCloseIs = 0x092AC2C795ADCD3Full, kDrawsIs = 0x3C4D1B6883F35C8Aull;  // what those bytes come to
constexpr uintptr_t kContext = 0x12A8, kMarks = 0x70C0;  // in the thread's own values; in the context
constexpr uintptr_t kVehicles   = 0x0ABBDFE0;  // uint32: how many vehicles the slots are for
constexpr uintptr_t kSlotsPer   = 0x0ABBDFE4;  // uint32: component slots of one
constexpr uintptr_t kSlots      = 0x0ABBDFF0;  // pointer: their table (uint16)
constexpr uintptr_t kWheelSets  = 0x0ABBE000;  // pointer: the wheel sets' pool, the first at +0x320, their size +0x328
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
constexpr uintptr_t kCamera = 0x2E0;  // 3 floats, in the renderer
constexpr uintptr_t kNearTex = 0x160, kNearWords = 0x168, kNearSet = 0x1F8;  // in the renderer: the near tiles' texture, their numbers (3 x 12), which of them
constexpr uint32_t kCabinsFollow = 0x100;     // and in the twelfth: the insides of vehicles follow
constexpr uint32_t kOurPictures = 0x534E4F57;  // what our snow pass looks for in the ninth of these numbers
constexpr float kNowhere[4] = {1.0e9f, 1.0e9f, 4608.f, 4096.f}, kCity[4] = {-3584.f, -4096.f, 4608.f, 4096.f}, kNoGrass[2] = {1.0e6f, 1.0e6f + 1.0e6f / 104.5f};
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
bool writeConst(uintptr_t at, const float (&v)[4]) {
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

bool tracksLie();
void tracksOff();
std::atomic<bool> g_nearLies{false};  // our own picture is there in place of the game's cover tiles

// The game's look leaves everything bare that is not almost level: 13 numbers for the terrain, then 13 for the rest.
void fuller(const float (&own)[kLookCount], float (&to)[kLookCount], bool pressed) {
    std::memcpy(to, own, sizeof to);
    to[5] = -0.25f;          // less cover from the start, with more lean and strength for it
    to[6] = 2.f / 0.75f;     // how far a surface may lean before no snow stays on it
    to[10] = 4.f / 0.75f;    // how strongly it covers
    to[12] = to[25] = 0.075f;  // from which strength on it is drawn
    to[19] = own[19] > 0.9f ? own[19] : 0.9f;
    to[23] = own[23] > 4.f ? own[23] : 4.f;
    // How near the camera the cover tiles count: the game ships none, so nowhere, or as far as our own picture goes.
    constexpr float over = snow_tracks::kNearEnd - snow_tracks::kNearFull;
    to[1] = to[14] = pressed ? 1.f / over : 0.f;
    to[2] = to[15] = pressed ? 1.f - snow_tracks::kNearEnd / over : 1.f;
}

void look(bool on) {
    float own[kLookCount], ours[2][kLookCount], is[kLookCount];
    if (!rd(g_base + kLook, own)) return;
    for (float f : own) if (!std::isfinite(f) || std::fabs(f) > 1.0e6f) return;
    fuller(own, ours[0], false);
    fuller(own, ours[1], true);
    uintptr_t buffer = 0;
    uint32_t shape[2]{};
    if (!rd(g_ground.renderer + kLookBuf, buffer) || !rd(buffer + 8, shape) || shape[0] != 2 || (shape[1] & 0xFFF) != 0x34) return;
    BufferLock lock;
    const uintptr_t at = lockBuffer(buffer, lock);
    if (!at) return;
    float to[kLookCount];
    std::memcpy(to, on ? ours[g_nearLies.load()] : own, sizeof to);
    // A number the game's shaders never read: ours reads there how much snow is on vehicles.
    if (on && carsCovered() && g_onCars > 0.f) to[21] = kCarsNone + (kCarsAll - kCarsNone) * std::round(g_onCars * 32.f) / 32.f;
    auto known = [](const float (&a)[kLookCount], const float (&b)[kLookCount]) {
        return !std::memcmp(a, b, 21 * sizeof(float)) && !std::memcmp(a + 22, b + 22, 4 * sizeof(float));
    };
    // Only over the one or the other of these.
    if (rd(at, is) && std::memcmp(is, to, sizeof is) && (known(is, own) || known(is, ours[0]) || known(is, ours[1])))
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
    tracksOff();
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
    if (!tracksLie()) put(g_base + kGroundTex, white);
    float is[2], area[4];
    if (!g_ground.city && rd(g_base + kCityArea, area) && !std::memcmp(area, kCity, sizeof area)) g_ground.city = writeConst(g_base + kCityArea, kNowhere);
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

// ---- tracks

struct Tracks {
    snow_tracks::Sheet sheet;
    uintptr_t texture = 0;  // the one that lies on the ground now
    struct Old { uintptr_t texture; uint64_t at; uint32_t frame; };
    std::vector<Old> old;
    snow_tracks::Near close;
    uintptr_t nearTexture = 0;
    std::vector<Old> oldNear;
    uint64_t nearMade = 0, movedAt = 0;
    int nearFailed = 0;
    bool nearHooked = false, nearAsked = false;
    uint64_t made = 0, filled = 0, found = 0, wheelsAt = 0;
    uint32_t next = 0;      // the vehicle to look at next
    std::vector<uintptr_t> sets, finding;
    struct Wheel { float x, y; uint64_t at; double come; };
    std::unordered_map<uintptr_t, std::pair<snow_tracks::Rolls, uint64_t>> rolls;  // of each wheel set
    std::unordered_map<uintptr_t, Wheel> wheels;
    int failed = 0;
    bool said = false;
} g_tracks;

bool tracksLie() { return g_tracks.texture != 0; }

// What the snow pass is given for its near tiles. The thread that records the pass reads it.
struct Tile { uintptr_t texture = 0, renderer = 0; float x = 0, north = 0; } g_tile;
std::mutex g_tileLock;
std::atomic<uint32_t> g_frames{0};  // the pass asks once a frame
using BindNear = void (*)(uintptr_t, uint32_t, uint32_t, uint32_t);
BindNear g_bindNear = nullptr;

// Our picture stands in the renderer only for this one call.
// The insides of the nearest vehicles with a roof, for the snow pass. A frame shows its vehicles as they are when it is
// closed, and is drawn while the next one is made: so they are looked at there, for each of the two numbers frames have.
struct Told { float rows[kCabins][12]; };
std::mutex g_cabinLock;
std::vector<Cabin> g_cabins;
Told g_told[2];
bool g_haveCabins = false, g_closeHooked = false;
using CloseFrame = void (*)();
CloseFrame g_closeFrame = nullptr;

void tell(Told& to) {
    for (size_t n = 0; n < kCabins; ++n) {
        float (&row)[12] = to.rows[n];
        std::memset(row, 0, sizeof row);
        row[3] = 2.f;  // nothing is in there
        if (n >= g_cabins.size()) continue;
        const Cabin& c = g_cabins[n];
        uint32_t id = 0, cell = 0;
        float m[4][4];
        if (!rd(c.entity + 0x9C, id) || id != c.id || !rd(c.entity + 0x40, m)) continue;
        std::memcpy(&cell, &m[3][3], 4);
        const float at[3] = {m[3][0] + static_cast<int16_t>(cell & 0xFFFF) * 32.f, m[3][1] + static_cast<int16_t>(cell >> 16) * 32.f, m[3][2]};
        const float right[3] = {m[0][0], m[0][1], m[0][2]}, ahead[3] = {m[1][0], m[1][1], m[1][2]}, up[3] = {m[2][0], m[2][1], m[2][2]};
        float is[12];
        snow_cabin::rows(c.box, right, ahead, up, at, is);
        bool good = true;
        for (float v : is) good &= std::isfinite(v);
        if (good) std::memcpy(row, is, sizeof is);
    }
}

void onCloseFrame() {
    uint32_t made = 0;
    if (rd(g_base + kFrameMade, made) && made < 2) {
        std::lock_guard<std::mutex> lock(g_cabinLock);
        tell(g_told[made]);
    }
    g_closeFrame();
}

// The thread's own values, as the game's binding comes to them: straight, or by a call the layer under it has put there.
uintptr_t threadsOwn() {
    static const uintptr_t by = [] {  // 0: not known, 1: straight, else what is called
        const uint8_t own[9] = {0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0, 0, 0};
        uint8_t is[9], next[10];
        if (!rd(g_base + kOwn, is) || !rd(g_base + kOwn + 9, next) || snow_shader::fnv1a(next, sizeof next) != kOwnNext) return uintptr_t{0};
        if (!std::memcmp(is, own, sizeof is)) return uintptr_t{1};
        if (is[0] != 0xE8 || is[5] != 0x0F || is[6] != 0x1F || is[7] != 0x40 || is[8]) return uintptr_t{0};
        int32_t off;
        std::memcpy(&off, is + 1, 4);
        return g_base + kOwn + 5 + off;
    }();
    if (!by) return 0;
    return by == 1 ? static_cast<uintptr_t>(__readgsqword(0x58)) : reinterpret_cast<uintptr_t (*)()>(by)();
}

// The near tiles' numbers once more, as the game's binding has just done it, with what is told of the vehicles behind them.
bool bindMore(uint32_t slot, const uint32_t* words, size_t bytes) {
    uintptr_t own = 0, context = 0;
    __try {
        if (!(slot & 0xFFFF) || !rd(threadsOwn(), own) || !rd(own + kContext, context) || !context) return false;
        const uintptr_t copy = reinterpret_cast<uintptr_t (*)(uintptr_t, uint32_t, const uint32_t*, size_t)>(g_base + kConstants)(context, slot, words, bytes);
        reinterpret_cast<void (*)(uintptr_t, uint32_t, uintptr_t)>(g_base + kUse)(context, slot, copy);
        const uint16_t none = 0;
        writeRaw(context + kMarks + (slot & 0xFFFF) / 4 * 2, &none, sizeof none);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
std::atomic<int> g_cabinsTold{0};  // 1: went through, -1: did not

void tellCabins(uint32_t slot, const uint32_t (&words)[12]) {
    uint32_t all[12 + kCabins * 12];
    static_assert(sizeof(Told) == kCabins * 12 * 4, "");
    if (g_cabinsTold.load() < 0) return;
    {
        std::lock_guard<std::mutex> lock(g_cabinLock);
        if (!g_haveCabins) return;
        uint32_t drawn = 2;
        if (!g_closeHooked || !rd(g_base + kFrameDrawn, drawn) || drawn > 1) {
            drawn = 0;
            tell(g_told[0]);
        }
        std::memcpy(all + 12, &g_told[drawn], sizeof(Told));
    }
    std::memcpy(all, words, sizeof words);
    all[11] = kCabinsFollow;
    g_cabinsTold = bindMore(slot, all, sizeof all) ? 1 : -1;
}

void onBindNear(uintptr_t renderer, uint32_t texture, uint32_t numbers, uint32_t which) {
    g_frames.fetch_add(1);
    Tile t;
    {
        std::lock_guard<std::mutex> lock(g_tileLock);
        t = g_tile;
    }
    uint8_t set = 0;
    if (!t.texture || t.renderer != renderer || which != 0 || !rd(renderer + kNearSet, set) || set > 2) return g_bindNear(renderer, texture, numbers, which);
    const uintptr_t at = renderer + kNearTex, words = renderer + kNearWords + set * 0x30u;
    // One tile as large as the picture, everywhere the same, and where it lies.
    uint32_t to[12]{}, had[12];
    uintptr_t hadTexture = 0;
    const float half = snow_tracks::kSpan / 2, own[4] = {snow_tracks::kSpan, snow_tracks::kSpan, t.x + half, -(t.north - half)}, corner[2] = {t.x, t.north};
    std::memcpy(to, own, sizeof own);
    to[6] = 0xFF000000u;
    to[7] = static_cast<uint32_t>(snow_tracks::kSpan) << 16 | snow_tracks::kSide;
    to[8] = kOurPictures;
    std::memcpy(to + 9, corner, sizeof corner);
    if (!rd(at, hadTexture) || !rd(words, had)) return g_bindNear(renderer, texture, numbers, which);
    put(at, t.texture);
    put(words, to);
    g_bindNear(renderer, texture, numbers, which);
    tellCabins(numbers, to);
    put(at, hadTexture);
    put(words, had);
}

// Without our snow pass the picture would mean nothing: then there are the tracks farther off alone.
bool hookNear() {
    Tracks& t = g_tracks;
    if (t.nearAsked) return t.nearHooked;
    if (!carsCovered()) return false;
    t.nearAsked = true;
    const auto status = MH_Initialize();
    void* target = reinterpret_cast<void*>(g_base + kBindNear);
    if ((status == MH_OK || status == MH_ERROR_ALREADY_INITIALIZED) &&
        MH_CreateHook(target, reinterpret_cast<void*>(&onBindNear), reinterpret_cast<void**>(&g_bindNear)) == MH_OK) {
        if (MH_EnableHook(target) == MH_OK) t.nearHooked = true;
        else MH_RemoveHook(target);
    }
    uint8_t close[18], draws[7];
    if (t.nearHooked && rd(g_base + kClose, close) && snow_shader::fnv1a(close, sizeof close) == kCloseIs && rd(g_base + kDraws, draws) &&
        snow_shader::fnv1a(draws, sizeof draws) == kDrawsIs) {
        target = reinterpret_cast<void*>(g_base + kClose);
        if (MH_CreateHook(target, reinterpret_cast<void*>(&onCloseFrame), reinterpret_cast<void**>(&g_closeFrame)) == MH_OK) {
            if (MH_EnableHook(target) == MH_OK) g_closeHooked = true;
            else MH_RemoveHook(target);
        }
    }
    say("snow: vehicles are looked at %s", g_closeHooked ? "where each frame is closed" : "as they are drawn: the inside may slip a little at speed");
    say("snow: pressed tracks near the camera: %s", t.nearHooked ? "ready" : "the game's function cannot be taken");
    return t.nearHooked;
}

struct TextureFill { alignas(16) const void* from; size_t bytes; uint64_t rest[4]; };
struct TextureWords { alignas(16) uint8_t bytes[32]; };

// A texture of the game's from blocks of BC1, or with a colour for each point to be read as an array of one, or 0. The picture is copied before it returns.
uintptr_t makeTexture(const void* blocks, size_t bytes, uint32_t side, bool pressed) {
    uint64_t all = 0, out = 0;
    if (!rd(g_base + kTexMemory + 0x30, all) || !rd(g_base + kTexMemory + 0x58, out) || (all >= out && all - out < bytes + (96ull << 20))) return 0;
    TextureFill fill{blocks, bytes, {}};
    TextureWords words{}, none{};
    using Describe = void (*)(uint8_t*, uint8_t, uint32_t, uint32_t, uint32_t, uint8_t, uint8_t, uint32_t, uint8_t);
    using Make = uintptr_t (*)(uint64_t, const uint8_t*, uint32_t, uint32_t, const TextureFill*, uint32_t, uint8_t, const TextureWords*, size_t, size_t);
    __try {
        reinterpret_cast<Describe>(g_base + kTexDescribe)(words.bytes, pressed ? 85 : 71, side, side, 1, 0, 0xFF, 1, 1);  // 71: BC1, 85: B5G6R5
        if (pressed) words.bytes[0xD] |= 0x80;
        return reinterpret_cast<Make>(g_base + kTexMake)(0x3EB2F795D1A81BC6ull, words.bytes, 0, 2, &fill, 8, 0, &none, 0, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
void freeTexture(uintptr_t texture) {
    __try { reinterpret_cast<uint32_t (*)(uintptr_t)>(g_base + kTexFree)(texture); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void nearOff() {
    Tracks& t = g_tracks;
    g_nearLies = false;
    {
        std::lock_guard<std::mutex> lock(g_tileLock);
        g_tile = Tile{};
    }
    if (t.nearTexture) t.oldNear.push_back({t.nearTexture, GetTickCount64(), g_frames.load()});
    t.nearTexture = 0;
}

// Off the ground at once. The textures are let go of a while later: a frame on its way may still use them.
void tracksOff() {
    Tracks& t = g_tracks;
    if (t.texture) t.old.push_back({t.texture, GetTickCount64(), g_frames.load()});
    t.texture = 0;
    t.sheet.clear();
    nearOff();
    t.close.clear();
    t.wheels.clear();
    t.rolls.clear();
    t.sets.clear();
}

// Not before some more frames were drawn: one may be held up. After 5 s none is on its way.
void letGo(uint64_t now, std::vector<Tracks::Old>& old) {
    size_t n = 0;
    const uint32_t frame = g_frames.load();
    const uint64_t least = g_tracks.nearHooked ? 600 : 1500;
    while (n < old.size() && now - old[n].at > least && (!g_tracks.nearHooked || frame - old[n].frame > 8 || now - old[n].at > 5000)) freeTexture(old[n++].texture);
    old.erase(old.begin(), old.begin() + static_cast<ptrdiff_t>(n));
}

struct WheelSet { uint32_t other, count; uintptr_t list; };
struct Contact { uint32_t touch, other[3]; float at[3]; };

// The wheel sets of vehicles near the camera: some of the vehicles there can be at each look.
void findSets(const float (&camera)[3]) {
    Tracks& t = g_tracks;
    uint32_t rows = 0, per = 0;
    uintptr_t slots = 0, pool = 0, first = 0, size = 0;
    if (!rd(g_base + kVehicles, rows) || !rd(g_base + kSlotsPer, per) || !rd(g_base + kSlots, slots) || !rd(g_base + kWheelSets, pool) ||
        !rd(pool + 0x320, first) || !rd(pool + 0x328, size) || !rows || rows > 0x4000 || !per || per > 4096 || !slots || !first || !size || size > 1u << 20) return;
    const uint32_t end = t.next + 1024 < rows ? t.next + 1024 : rows;
    for (uint32_t n = t.next; n < end; ++n) {
        uint16_t i;
        if (!rd(slots + (uintptr_t{n} * per + 0x32) * 2, i) || i == 0xFFFF) continue;
        const uintptr_t set = first + i * size;
        WheelSet head;
        uintptr_t wheel = 0;
        float at[3];
        if (!rd(set + 0x90, head) || !head.count || head.count > 16 || !rd(head.list, wheel) || !rd(wheel + 0xB0, at)) continue;
        if (!(std::hypot(at[0] - camera[0], at[1] - camera[1]) < 90.f) || !(std::fabs(at[2] - camera[2]) < 100.f)) continue;
        bool there = false;
        for (uintptr_t s : t.finding) there |= s == set;
        if (!there && t.finding.size() < 96) t.finding.push_back(set);
    }
    t.next = end;
    if (end < rows) return;
    t.next = 0;
    t.sets.swap(t.finding);
    t.finding.clear();
}

void followWheels(uint64_t now, const float (&camera)[3]) {
    Tracks& t = g_tracks;
    for (uintptr_t set : t.sets) {
        WheelSet head;
        uintptr_t list[16];
        if (!rd(set + 0x90, head) || !head.count || head.count > 16 || !readRaw(head.list, list, head.count * sizeof list[0])) continue;
        struct On { uintptr_t wheel; Tracks::Wheel* was; float x, y, z, moved; } on[16];
        uint32_t n = 0;
        double from[2]{}, to[2]{};
        uint32_t went = 0;
        for (uint32_t i = 0; i < head.count; ++i) {
            Contact c;
            if (list[i] < 0x10000 || !rd(list[i] + 0xA0, c)) continue;
            if (!c.touch || !std::isfinite(c.at[0]) || !std::isfinite(c.at[1]) || !std::isfinite(c.at[2])) {
                t.wheels.erase(list[i]);  // in the air: its track ends
                continue;
            }
            auto [w, begins] = t.wheels.try_emplace(list[i], Tracks::Wheel{c.at[0], c.at[1], now, 0});
            w->second.at = now;
            const float moved = std::hypot(c.at[0] - w->second.x, c.at[1] - w->second.y);
            on[n++] = {list[i], &w->second, c.at[0], c.at[1], c.at[2], moved};  // these stay where they are as others come
            if (moved < 0.06f || moved >= 8.f) continue;
            from[0] += w->second.x, from[1] += w->second.y, to[0] += c.at[0], to[1] += c.at[1];
            ++went;
        }
        if (!went) continue;  // it stands
        auto& [way, seen] = t.rolls[set];
        seen = now;
        way.turn(from[0] / went, from[1] / went, to[0] / went, to[1] / went);
        const double goes = (to[0] - from[0]) * way.ux + (to[1] - from[1]) * way.uy < 0 ? -1 : 1;
        const float half = head.count == 2 ? 0.075f : 0.13f;
        for (uint32_t i = 0; i < n; ++i) {
            Tracks::Wheel& w = *on[i].was;
            if (on[i].moved < 0.06f) continue;
            if (on[i].moved < 8.f) {
                t.sheet.line(w.x, w.y, on[i].x, on[i].y, half, snow_tracks::kRolled);
                int behind = 0;
                for (uint32_t k = 0; k < n; ++k)
                    behind += ((on[k].x - on[i].x) * way.ux + (on[k].y - on[i].y) * way.uy) * goes > 0.5;
                const snow_tracks::Near::Tyre tyre{way.at(w.x, w.y), way.at(on[i].x, on[i].y), behind};
                t.close.line(w.x, w.y, on[i].x, on[i].y, half, on[i].z, &tyre);
                if (std::hypot(on[i].x - camera[0], on[i].y - camera[1]) < snow_tracks::kNearFull) t.movedAt = now;
            }
            w.x = on[i].x, w.y = on[i].y;
        }
    }
    for (auto w = t.wheels.begin(); w != t.wheels.end();) w = now - w->second.at > 1000 ? t.wheels.erase(w) : std::next(w);
    for (auto r = t.rolls.begin(); r != t.rolls.end();) r = now - r->second.second > 60000 ? t.rolls.erase(r) : std::next(r);
}

// The picture for near the camera: often while something rolls there, so that a track ends under its wheel.
void layNear(uint64_t now) {
    Tracks& t = g_tracks;
    if (t.close.empty() || !t.close.dirty || t.nearFailed >= 10 || t.oldNear.size() > 48 || !hookNear()) return;
    if (now - t.nearMade < (now - t.movedAt < 200 ? 30u : 100u)) return;
    t.nearMade = now;
    const auto& points = t.close.points();
    const uintptr_t texture = makeTexture(points.data(), points.size() * sizeof points[0], snow_tracks::kSide, true);
    if (!texture) {
        if (++t.nearFailed == 10) {
            nearOff();
            g_next = 0;
            say("snow: no pressed tracks: the game makes no texture for them");
        }
        return;
    }
    t.nearFailed = 0;
    t.close.dirty = false;
    {
        std::lock_guard<std::mutex> lock(g_tileLock);
        g_tile = Tile{texture, g_ground.renderer, t.close.x, t.close.y + snow_tracks::kSpan};
    }
    if (t.nearTexture) t.oldNear.push_back({t.nearTexture, now, g_frames.load()});
    else say("snow: pressed tracks lie near the camera");
    t.nearTexture = texture;
    if (!g_nearLies.exchange(true)) g_next = 0;  // the look says from now on how far it counts
}

void layTracks(uint64_t now) {
    Tracks& t = g_tracks;
    if (!t.sheet.dirty || now - t.made < 250 || t.old.size() > 24 || t.failed >= 10) return;
    t.made = now;
    const auto& blocks = t.sheet.packed();
    const uintptr_t texture = makeTexture(blocks.data(), blocks.size() * sizeof blocks[0], snow_tracks::kSide, false);
    if (!texture) {
        if (++t.failed == 10) say("snow: no tracks: the game makes no texture for them");
        return;
    }
    t.failed = 0;
    t.sheet.dirty = false;
    const float area[4] = {t.sheet.x, t.sheet.y, t.sheet.x + snow_tracks::kSpan, t.sheet.y + snow_tracks::kSpan};
    float is[4];
    if (!rd(g_base + kCityArea, is) || (std::memcmp(is, area, sizeof is) && !writeConst(g_base + kCityArea, area))) {
        t.old.push_back({texture, now, g_frames.load()});
        return;
    }
    put(g_base + kGroundTex, texture);
    if (t.texture) t.old.push_back({t.texture, now, g_frames.load()});
    t.texture = texture;
    if (!t.said) say("snow: tracks lie on the ground (%zu vehicles near)", t.sets.size());
    t.said = true;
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
    if (g_tracks.nearHooked) {
        MH_DisableHook(reinterpret_cast<void*>(g_base + kBindNear));
        MH_RemoveHook(reinterpret_cast<void*>(g_base + kBindNear));
        g_tracks.nearHooked = g_tracks.nearAsked = false;
        if (g_closeHooked) {
            MH_DisableHook(reinterpret_cast<void*>(g_base + kClose));
            MH_RemoveHook(reinterpret_cast<void*>(g_base + kClose));
            g_closeHooked = false;
        }
    }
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
    float look[kLookCount], city[4];
    if (!rd(image + kLook, look) || !rd(image + kCityArea, city) || std::memcmp(city, kCity, sizeof city)) return "city_area";
    for (uintptr_t fn : {kBufLock, kBufUnlock, kTexDescribe, kTexMake, kTexFree, kBindNear, kConstants, kUse}) {
        MEMORY_BASIC_INFORMATION mi{};
        if (!VirtualQuery(reinterpret_cast<const void*>(image + fn), &mi, sizeof mi) ||
            !(mi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) return "game_function";
    }
    g_base = image;
    return nullptr;
}

bool tracksOn(float (&camera)[3]) {
    if (!g_base || !g_ground.on || !g_ground.built || !g_ground.city || g_tracks.failed >= 10) return false;
    return rd(g_ground.renderer + kCamera, camera) && std::isfinite(camera[0]) && std::isfinite(camera[1]) && std::isfinite(camera[2]) &&
           std::fabs(camera[0]) < 1.0e5f && std::fabs(camera[1]) < 1.0e5f;
}

void tracks(uint64_t now) {
    if (!g_base) return;
    letGo(now, g_tracks.old);
    letGo(now, g_tracks.oldNear);
    float camera[3];
    if (!tracksOn(camera)) return;
    Tracks& t = g_tracks;
    t.sheet.around(camera[0], camera[1]);
    t.close.around(camera[0], camera[1]);
    if (now - t.found >= 50) {
        t.found = now;
        findSets(camera);
    }
    if (now - t.wheelsAt >= 12) {
        t.wheelsAt = now;
        followWheels(now, camera);
    }
    // All of it once in 32 looks: full again in some 10 minutes, or in 3 while it snows hard.
    const uint64_t every = g_wantFalling > 0.f ? static_cast<uint64_t>(70 - 40 * g_wantFalling) : 90;
    if (now - t.filled >= every) {
        t.filled = now;
        t.sheet.fill(1);
        t.close.fill(1);
    }
    layTracks(now);
    layNear(now);
}

void print(float ax, float ay, float bx, float by, float half, float z) { g_tracks.close.line(ax, ay, bx, by, half, z); }

void cabins(const std::vector<Cabin>& all) {
    std::lock_guard<std::mutex> lock(g_cabinLock);
    g_cabins = all;
    if (!g_haveCabins) for (Told& t : g_told) tell(t);
    g_haveCabins = true;
}
int cabinsTold() { return g_cabinsTold.load(); }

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
