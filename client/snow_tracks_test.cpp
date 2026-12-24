// The pictures of the tracks in the snow (snow_tracks.h) and the insides of vehicles (snow_cabin.h): no game, no Windows.
#include "snow_cabin.h"
#include "snow_tracks.h"

#include <cstdio>
#include <memory>

using namespace snow_tracks;
static int g_bad = 0;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); ++g_bad; } } while (0)

// What a card reads of a block's point (red, 0 to 31).
static int red(uint64_t b, int i) {
    const int a = static_cast<int>(b >> 11 & 31), c = static_cast<int>(b >> 27 & 31);
    switch (b >> (32 + i * 2) & 3) {
        case 0: return a;
        case 1: return c;
        case 2: return (a * 2 + c + 1) / 3;
        default: return (a + c * 2 + 1) / 3;
    }
}
static int seen(const Sheet& s, float x, float y) {
    const int i = static_cast<int>((x - s.x) / kStep), j = static_cast<int>((y - s.y) / kStep);
    return red(s.packed()[size_t(kBlocks - 1 - j / 4) * kBlocks + i / 4], (3 - j % 4) * 4 + i % 4);  // its first row is the north edge
}

struct Point { int red, green, blue; };
static Point point(const Near& s, float x, float y, int by = 0) {  // `by` points farther east
    const int i = static_cast<int>((x - s.x) / kStep) + by, j = static_cast<int>((s.y + kSpan - y) / kStep);
    const uint16_t c = s.points()[size_t(j) * kSide + i];
    return {c >> 11, c >> 5 & 63, c & 31};
}

static void pressed() {
    auto own = std::make_unique<Near>();
    Near& s = *own;
    s.line(0, 0, 1, 1, 0.13f, 3.f);
    CHECK(s.empty() && !s.dirty);
    s.around(-2850.f, -6338.f);
    CHECK(s.dirty && s.points().size() == size_t{kSide} * kSide);
    for (uint16_t c : s.points()) if (c != kAllSnow) { CHECK(false); break; }
    // A foot to the north of the middle: a dent there and none to the south, with the ground's height about it.
    s.dirty = false;
    s.line(-2850, -6330, -2849.8f, -6330, 0.06f, 3.f);
    CHECK(s.dirty && point(s, -2849.9f, -6330).red < 20 && point(s, -2849.9f, -6346).red == 31 && point(s, -2849.9f, -6329).red == 31);
    CHECK(point(s, -2849.9f, -6330).blue == 15 && point(s, -2849.9f, -6330).green == static_cast<int>(3 / 0.375f + 6300.5f) % 63);
    // A wheel rolls to the north-east: its points say so, and which side of the tyre they are on.
    const float d = std::sqrt(0.5f);
    Rolls way;
    for (int k = 0; k < 100; ++k) {
        const float ax = -2860 + k * 0.1f * d, ay = -6345 + k * 0.1f * d, bx = ax + 0.1f * d, by = ay + 0.1f * d;
        way.turn(ax, ay, bx, by);
        const Near::Tyre tyre{way.at(ax, ay), way.at(bx, by), 0};
        CHECK(std::fabs(tyre.to - tyre.from - 0.1) < 1e-2);
        s.line(ax, ay, bx, by, 0.13f, 3.f, &tyre);
    }
    int ways = 0, sides = 0;
    for (int j = 0; j < kSide; ++j)
        for (int i = 0; i < kSide; ++i) {
            const uint16_t c = s.points()[size_t(j) * kSide + i];
            const float px = s.x + (i + 0.5f) * kStep, py = s.y + kSpan - (j + 0.5f) * kStep;
            const float on = (px + 2860) * d + (py + 6345) * d, left = (py + 6345) * d - (px + 2860) * d;
            if (on < 1 || on > 9 || std::fabs(left) > 0.27f) continue;
            const bool there = std::fabs(left) < 0.2f;
            if (there) CHECK((c >> 11) < 31);
            if (c >> 11 == 31 || (i % 4 == 0 && j % 4 == 0)) continue;  // the block's first point keeps its height
            const int blue = c & 31;
            CHECK(blue >= 16);
            const int says = (blue - 16) << 6 | (c >> 5 & 63);
            if ((i + j) % 2 == 0) {
                ++ways;
                CHECK(says / 12 == 10);  // an eighth of a turn, of 80
            } else {
                ++sides;
                CHECK(std::fabs((says / 5 / 191.f * 2 - 1) * 0.28f - left) < 0.004f && says % 5 == 2);
            }
        }
    CHECK(ways > 100 && sides > 100);
    // The camera moves on: all stays in its place, and the chessboard too.
    const Point was[2] = {point(s, -2857, -6342), point(s, -2857, -6342, 1)};
    for (float to : {-2830.f, -2870.f, -2850.f}) {
        s.around(to, to - 3488.f);
        const Point is[2] = {point(s, -2857, -6342), point(s, -2857, -6342, 1)};
        for (int k = 0; k < 2; ++k) CHECK(is[k].red == was[k].red && is[k].green == was[k].green && is[k].blue == was[k].blue);
        CHECK(point(s, -2849.9f, -6330).red < 20 && std::fabs(s.x + kSpan / 2 - to) < kNearLoose);
    }
    // Back over it: the pattern goes the other way, along the same line.
    const double before = way.ux;
    way.turn(-2850, -6335, -2850.1, -6335.1);
    CHECK(std::fabs(way.ux - before) < 0.01 && way.at(-2850.1, -6335.1) < way.at(-2850, -6335));
    // Snow fills it up, and nothing is left, not even the heights.
    int calls = 0;
    for (; calls < 20000 && s.dirty; ++calls) { if (calls % 320 == 0) s.dirty = false; s.fill(1); }
    for (int i = 0; i < 64; ++i) s.fill(255);
    for (uint16_t c : s.points()) if (c != kAllSnow) { CHECK(false); break; }
    s.line(NAN, 0, 1, 1, 0.1f, 0);
    s.line(1e30f, 0, 1, 1, 0.1f, 0);
    s.line(-2850, -6338, -2850, -6337, 0.1f, INFINITY);
    s.line(-2850, -6338, -2850, -6338, 0.1f, 0);  // on the spot
    s.around(5000.f, 5000.f);
    for (uint16_t c : s.points()) if (c != kAllSnow) { CHECK(false); break; }
}

// A vehicle 4.6 m long from its back to its front, as high as this at each part of a metre.
template <class High> static bool cabin(High high, snow_cabin::Box& c) {
    const snow_cabin::Box b{{-0.9f, -2.3f, -0.6f}, {0.9f, 2.3f, 0.9f}};
    float top[snow_cabin::kProbes];
    for (int i = 0; i < snow_cabin::kProbes; ++i) top[i] = high(snow_cabin::along(b, i));
    return snow_cabin::cabinOf(b, top, c);
}

static void cabins() {
    using namespace snow_cabin;
    Box c;
    // A saloon: trunk to -1.5, rear window to -0.9, roof to 0.4, windscreen to 1.0, hood.
    const auto ramp = [](float y, float a, float b, float from, float to) { return from + (to - from) * std::clamp((y - a) / (b - a), 0.f, 1.f); };
    const auto saloon = [&](float y) { return y < 0 ? ramp(y, -1.5f, -0.9f, 0.4f, 0.8f) : ramp(y, 0.4f, 1.f, 0.8f, 0.35f); };
    CHECK(cabin(saloon, c) && std::fabs(c.lo[1] + 1.5f) < 0.25f && std::fabs(c.hi[1] - 1.f) < 0.25f && std::fabs(c.hi[2] - 0.64f) < 0.02f);
    // A van and a hatchback: up to the very end where that is as high as the roof.
    CHECK(cabin([](float) { return 0.85f; }, c) && c.lo[1] < -2.2f && c.hi[1] > 2.2f);
    CHECK(cabin([&](float y) { return ramp(y, 0.4f, 1.f, 0.8f, 0.35f); }, c) && c.lo[1] < -2.2f && std::fabs(c.hi[1] - 1.f) < 0.25f);
    // A pickup: the bed behind the cab is outside.
    CHECK(cabin([&](float y) { return y < -0.6f ? 0.f : ramp(y, 0.4f, 1.f, 0.8f, 0.35f); }, c) && std::fabs(c.lo[1] + 0.6f) < 0.25f);
    // Open: only the frame of the windscreen is up there; a bike; nothing was hit.
    CHECK(!cabin([](float y) { return y > 0.5f && y < 0.9f ? 0.7f : y > 0.9f ? 0.3f : 0.1f; }, c));
    CHECK(!cabin([](float) { return kNothing; }, c));
    float top[kProbes];
    std::fill(top, top + kProbes, 0.8f);
    CHECK(!cabinOf(Box{{-0.4f, -1.f, -0.5f}, {0.4f, 1.f, 0.9f}}, top, c));
    // Its rows, for one that stands turned and leans far from the middle of the map.
    c = Box{{-0.8f, -1.5f, -1.f}, {0.8f, 1.f, 0.6f}};
    const float a = 0.7f, l = 0.2f, ca = std::cos(a), sa = std::sin(a), cl = std::cos(l), sl = std::sin(l);
    const float right[3] = {ca, sa, 0}, ahead[3] = {-sa * cl, ca * cl, sl}, up[3] = {sa * sl, -ca * sl, cl}, at[3] = {-2850, -6338, 3};
    float r[12];
    rows(c, right, ahead, up, at, r);
    const auto inside = [&](float x, float y, float z) {
        float most = 0;
        const float p[3] = {at[0] + right[0] * x + ahead[0] * y + up[0] * z, at[1] + right[1] * x + ahead[1] * y + up[1] * z, at[2] + right[2] * x + ahead[2] * y + up[2] * z};
        for (int i = 0; i < 3; ++i) most = std::max(most, std::fabs(r[i * 4] * p[0] + r[i * 4 + 1] * p[1] + r[i * 4 + 2] * p[2] + r[i * 4 + 3]));
        return most <= 1.f;
    };
    CHECK(inside(0.78f, 0.98f, 0.58f) && inside(-0.78f, -1.48f, -0.9f) && !inside(0, 0, 0.62f) && !inside(0, 1.02f, 0) && !inside(-0.82f, 0, 0) && !inside(0, -1.52f, 0));
}

int main() {
    auto own = std::make_unique<Sheet>();
    Sheet& s = *own;
    s.line(0, 0, 1, 1, 0.13f, kRolled);  // before there is a picture: nothing
    CHECK(s.empty() && !s.dirty);
    s.around(-2850.f, -6338.f);
    CHECK(s.dirty && s.packed().size() == size_t{kBlocks} * kBlocks);
    CHECK(s.x < -2850 - kSpan / 2 + 3 && s.x > -2850 - kSpan / 2 - 3);
    for (uint64_t b : s.packed()) if (b != kWhite) { CHECK(false); break; }
    // A wheel: bare in its line, all the snow beside it, no more blue or green gone.
    s.dirty = false;
    s.line(-2860, -6340, -2840, -6335, 0.13f, kRolled);
    CHECK(s.dirty && s.at(-2850, -6337.5f) == kRolled && s.at(-2850, -6336.9f) == 255 && s.at(-2850, -6338.1f) == 255);
    CHECK(seen(s, -2850, -6337.5f) <= 17 && seen(s, -2850, -6336.5f) == 31);
    for (uint64_t b : s.packed()) if ((b & 0x7FF) != 0x7FF || (b >> 16 & 0x7FF) != 0x7FF) { CHECK(false); break; }
    // However many roll there, the snow stays.
    for (int i = 0; i < 40; ++i) s.line(-2860, -6340, -2840, -6335, 0.13f, kRolled);
    CHECK(s.at(-2850, -6337.5f) == kRolled);
    // The camera moves on: the track stays where it is, a little to all sides, and a new one far off.
    for (float to : {-2830.f, -2870.f, -2850.f}) {
        s.around(to, to - 3488.f);
        CHECK(std::fabs(s.x + kSpan / 2 - to) < kLoose && s.at(-2850, -6337.5f) == kRolled && s.at(-2850, -6336.5f) == 255);
        CHECK(seen(s, -2850, -6337.5f) <= 17);
    }
    s.line(s.x, s.y + 60, s.x + 0.5f, s.y + 60, 0.2f, kRolled);
    CHECK(seen(s, s.x + 0.2f, s.y + 60) == 31);  // ends at the edge, or the game would draw it on for ever
    // Snow fills it up.
    int calls = 0;
    while (s.at(-2850, -6337.5f) < 255 && calls < 100000) s.fill(1), ++calls;
    CHECK(calls >= 126 * 32 && calls <= 129 * 32);
    for (int i = 0; i < 32; ++i) s.fill(255);
    for (uint64_t b : s.packed()) if (b != kWhite) { CHECK(false); break; }
    s.dirty = false;
    for (int i = 0; i < 32; ++i) s.fill(5);
    CHECK(!s.dirty);
    s.around(5000.f, 5000.f);
    CHECK(s.at(5000, 5000) == 255);
    s.line(NAN, 0, 1, 1, 0.1f, 0);
    s.line(1e30f, 0, 1, 1, 0.1f, 0);
    pressed();
    cabins();
    // Somebody walks: prints in turns to the left and the right, and none when he stands, is put elsewhere or rides.
    Walker w;
    float p[4];
    int prints = 0;
    float sides = 0;
    for (int i = 0; i < 300; ++i)
        if (w.step(100 + i * 0.05f, 50, 0.033f, p)) {
            ++prints;
            sides += p[1] - 50;
            CHECK(p[2] > p[0] && std::fabs(std::fabs(p[1] - 50) - 0.1f) < 1e-3f);
        }
    CHECK(prints >= 18 && prints <= 24 && std::fabs(sides) < 0.11f);
    w.step(115, 50, 0.033f, p);
    for (int i = 0; i < 100; ++i) CHECK(!w.step(115, 50, 0.033f, p));
    CHECK(!w.step(300, 50, 0.033f, p));
    for (int i = 0; i < 50; ++i) CHECK(!w.step(300 + i * 0.6f, 50, 0.033f, p));
    if (g_bad) std::printf("snow_tracks_test: %d FAILED\n", g_bad);
    else std::printf("snow_tracks_test: ok\n");
    return g_bad ? 1 : 0;
}
