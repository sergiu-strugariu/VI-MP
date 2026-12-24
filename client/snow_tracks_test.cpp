// The picture of the tracks in the snow (snow_tracks.h): no game, no Windows.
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
    return red(s.packed()[size_t(j / 4) * kBlocks + i / 4], j % 4 * 4 + i % 4);
}

int main() {
    auto own = std::make_unique<Sheet>();
    Sheet& s = *own;
    s.line(0, 0, 1, 1, 0.13f, kRolled, 0);  // before there is a picture: nothing
    CHECK(s.empty() && !s.dirty);
    s.around(-2850.f, -6338.f);
    CHECK(s.dirty && s.packed().size() == size_t{kBlocks} * kBlocks);
    CHECK(s.x < -2850 - kSpan / 2 + 3 && s.x > -2850 - kSpan / 2 - 3);
    for (uint64_t b : s.packed()) if (b != kWhite) { CHECK(false); break; }
    // A wheel: bare in its line, all the snow beside it, no more blue or green gone.
    s.dirty = false;
    s.line(-2860, -6340, -2840, -6335, 0.13f, kRolled, 0);
    CHECK(s.dirty && s.at(-2850, -6337.5f) == kRolled && s.at(-2850, -6337.1f) == 255 && s.at(-2850, -6338.f) == 255);
    CHECK(seen(s, -2850, -6337.5f) <= 13 && seen(s, -2850, -6336.5f) == 31);
    for (uint64_t b : s.packed()) if ((b & 0x7FF) != 0x7FF || (b >> 16 & 0x7FF) != 0x7FF) { CHECK(false); break; }
    // Many of them bare the ground, and no further than that.
    for (int i = 0; i < 40; ++i) s.line(-2860, -6340, -2840, -6335, 0.13f, kRolled, 6);
    CHECK(s.at(-2850, -6337.5f) == kBare);
    // The camera moves on: the track stays where it is, a little to all sides, and a new one far off.
    for (float to : {-2830.f, -2870.f, -2850.f}) {
        s.around(to, to - 3488.f);
        CHECK(std::fabs(s.x + kSpan / 2 - to) < kLoose && s.at(-2850, -6337.5f) == kBare && s.at(-2850, -6336.5f) == 255);
        CHECK(seen(s, -2850, -6337.5f) <= 6);
    }
    s.line(s.x, s.y + 60, s.x + 0.5f, s.y + 60, 0.2f, kRolled, 0);
    CHECK(seen(s, s.x + 0.2f, s.y + 60) == 31);  // ends at the edge, or the game would draw it on for ever
    // Snow fills it up.
    int calls = 0;
    while (s.at(-2850, -6337.5f) < 255 && calls < 100000) s.fill(1), ++calls;
    CHECK(calls >= 200 * 32 && calls <= 212 * 32);
    for (int i = 0; i < 32; ++i) s.fill(255);
    for (uint64_t b : s.packed()) if (b != kWhite) { CHECK(false); break; }
    s.dirty = false;
    for (int i = 0; i < 32; ++i) s.fill(5);
    CHECK(!s.dirty);
    s.around(5000.f, 5000.f);
    CHECK(s.at(5000, 5000) == 255);
    s.line(NAN, 0, 1, 1, 0.1f, 0, 0);
    s.line(1e30f, 0, 1, 1, 0.1f, 0, 0);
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
