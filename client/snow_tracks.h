// Tracks in the snow: a square picture of how much snow lies around the camera, pressed down where wheels roll and feet
// step, and filled up again with time. The game's snow pass takes it as its ground texture (native_snow.cpp). Only the
// picture is here: no game, no Windows (snow_tracks_test.cpp runs anywhere).
//
// What the snow pass makes of the picture (red: the cover of the ground, blue: of all else) and at which cover snow
// begins to show are after Dynamic Weather & Seasons, src/snow/tracks.rs, commit de89393,
// https://github.com/kGierek/dynamic-weather-seasons, by lagman-kgierek, GPL-3.0-or-later. The drawing is our own.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace snow_tracks {

constexpr int kSide = 2048, kBlocks = kSide / 4;   // points and 4 x 4 blocks on a side
constexpr float kStep = 0.05859375f;               // m a point: 120 m on a side
constexpr float kSpan = kSide * kStep;
constexpr int kMoveBy = 16;                        // blocks: the picture moves on by whole pieces of them
constexpr float kLoose = 12.f;                     // m the camera may be from its middle
constexpr int kEdge = 24;                          // blocks at the edge over which tracks end
constexpr uint64_t kWhite = 0xFFFFFFFFull;         // a block with all the snow (BC1)
// Under a cover of 0.3 there is no snow, from 0.5 on all of it. A wheel leaves thin snow, more of them less.
constexpr uint8_t kRolled = 92, kBare = 45, kStepped = 78;
constexpr float kSoft = 0.14f;                     // m over which a track's side rises

class Sheet {
public:
    // South-west corner (m).
    float x = 0, y = 0;
    bool dirty = false;

    // Around the camera. What is still inside keeps its tracks.
    void around(float cx, float cy) {
        const float grid = kMoveBy * 4 * kStep;
        if (!cover_.empty() && std::fabs(cx - x - kSpan / 2) < kLoose && std::fabs(cy - y - kSpan / 2) < kLoose) return;
        const float nx = std::floor((cx - kSpan / 2) / grid + 0.5f) * grid, ny = std::floor((cy - kSpan / 2) / grid + 0.5f) * grid;
        if (cover_.empty()) {
            cover_.assign(size_t{kSide} * kSide, 255);
            packed_.assign(size_t{kBlocks} * kBlocks, kWhite);
        } else {
            const int dx = static_cast<int>(std::lround((nx - x) / kStep)), dy = static_cast<int>(std::lround((ny - y) / kStep));
            shift(dx, dy);
        }
        x = nx;
        y = ny;
        for (int by = 0; by < kBlocks; ++by)
            for (int bx = 0; bx < kBlocks; ++bx) pack(bx, by);
        dirty = true;
    }

    // From a to b (m), `half` as wide: down to `to`, and where it is that low already a little further, to kBare.
    void line(float ax, float ay, float bx, float by, float half, uint8_t to, uint8_t again) {
        if (cover_.empty()) return;
        ax = (ax - x) / kStep, ay = (ay - y) / kStep, bx = (bx - x) / kStep, by = (by - y) / kStep;
        const float h = half / kStep, soft = kSoft / kStep, out = h + soft / 2;
        if (!(std::fabs(ax) < 1e5f && std::fabs(ay) < 1e5f && std::fabs(bx) < 1e5f && std::fabs(by) < 1e5f)) return;
        const int x0 = std::max(0, static_cast<int>(std::min(ax, bx) - out)), x1 = std::min(kSide - 1, static_cast<int>(std::max(ax, bx) + out));
        const int y0 = std::max(0, static_cast<int>(std::min(ay, by) - out)), y1 = std::min(kSide - 1, static_cast<int>(std::max(ay, by) + out));
        if (x0 > x1 || y0 > y1) return;
        const float dx = bx - ax, dy = by - ay, long2 = dx * dx + dy * dy;
        for (int py = y0; py <= y1; ++py)
            for (int px = x0; px <= x1; ++px) {
                const float qx = px + 0.5f - ax, qy = py + 0.5f - ay;
                const float t = long2 > 0 ? std::clamp((qx * dx + qy * dy) / long2, 0.f, 1.f) : 0.f;
                const float d = std::hypot(qx - t * dx, qy - t * dy);
                const float in = std::clamp((out - d) / soft, 0.f, 1.f);
                if (in <= 0.f) continue;
                uint8_t& c = cover_[size_t(py) * kSide + px];
                const uint8_t low = static_cast<uint8_t>(255 - (255 - to) * in);
                if (c > low) c = low;
                else if (in >= 1.f && again) c = static_cast<uint8_t>(std::max<int>(kBare, c - again));
            }
        for (int by2 = y0 / 4; by2 <= y1 / 4; ++by2)
            for (int bx2 = x0 / 4; bx2 <= x1 / 4; ++bx2) pack(bx2, by2);
        dirty = true;
    }

    // Snow comes back: a 32nd of the picture at a call, `by` at each point.
    void fill(int by) {
        if (cover_.empty()) return;
        const int rows = kBlocks / 32;
        for (int by2 = row_; by2 < row_ + rows; ++by2)
            for (int bx = 0; bx < kBlocks; ++bx) {
                bool any = false;
                for (int k = 0; k < 4; ++k) {
                    uint8_t* p = &cover_[size_t(by2 * 4 + k) * kSide + bx * 4];
                    uint32_t v;
                    std::memcpy(&v, p, 4);
                    if (v == 0xFFFFFFFFu) continue;
                    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(std::min(255, p[i] + by));
                    any = true;
                }
                if (!any) continue;
                const uint64_t was = packed_[size_t(by2) * kBlocks + bx];
                pack(bx, by2);
                dirty |= packed_[size_t(by2) * kBlocks + bx] != was;
            }
        row_ = (row_ + rows) % kBlocks;
    }

    void clear() {
        cover_.clear();
        packed_.clear();
        dirty = false;
    }
    bool empty() const { return cover_.empty(); }
    const std::vector<uint64_t>& packed() const { return packed_; }
    uint8_t at(float px, float py) const {  // for the test
        const int i = static_cast<int>((px - x) / kStep), j = static_cast<int>((py - y) / kStep);
        return i < 0 || j < 0 || i >= kSide || j >= kSide || cover_.empty() ? 255 : cover_[size_t(j) * kSide + i];
    }

private:
    void shift(int dx, int dy) {
        if (std::abs(dx) >= kSide || std::abs(dy) >= kSide) {
            std::fill(cover_.begin(), cover_.end(), uint8_t{255});
            return;
        }
        for (int n = 0; n < kSide; ++n) {
            const int to = dy >= 0 ? n : kSide - 1 - n, from = to + dy;  // from the side it comes from
            uint8_t* row = &cover_[size_t(to) * kSide];
            if (from < 0 || from >= kSide) {
                std::memset(row, 255, kSide);
                continue;
            }
            const uint8_t* old = &cover_[size_t(from) * kSide];
            const int keep = kSide - std::abs(dx);
            std::memmove(row + std::max(0, -dx), old + std::max(0, dx), keep);
            std::memset(dx >= 0 ? row + keep : row, 255, kSide - keep);
        }
    }
    // Two reds and the two between them; all the green and all the blue: snow on what is not ground stays.
    void pack(int bx, int by) {
        uint8_t p[16], most = 0, least = 255;
        const int edge = std::min({bx, by, kBlocks - 1 - bx, kBlocks - 1 - by});
        const int thin = edge < kEdge ? 255 * (kEdge - edge) / kEdge : 0;
        for (int j = 0; j < 4; ++j)
            for (int i = 0; i < 4; ++i) {
                const int c = cover_[size_t(by * 4 + j) * kSide + bx * 4 + i];
                const uint8_t v = static_cast<uint8_t>(std::max(c, thin));
                p[j * 4 + i] = v;
                most = std::max(most, v);
                least = std::min(least, v);
            }
        const auto colour = [](uint8_t v) { return static_cast<uint64_t>((v * 31 + 127) / 255) << 11 | 0x7FF; };
        const uint64_t a = colour(most), b = colour(least);
        uint64_t out = a | b << 16;
        if (a != b) {
            const int wide = most - least;
            for (int i = 0; i < 16; ++i) {
                const int v = (p[i] - least) * 3 + wide / 2, step = (v >= wide) + (v >= wide * 2) + (v >= wide * 3);
                static const uint64_t which[4] = {1, 3, 2, 0};
                out |= which[step] << (32 + i * 2);
            }
        }
        packed_[size_t(by) * kBlocks + bx] = out;
    }

    std::vector<uint8_t> cover_;     // 255: all the snow
    std::vector<uint64_t> packed_;
    int row_ = 0;
};

// One who walks: a print to one side and the other of the way, as far apart as he is fast.
struct Walker {
    float x = 0, y = 0, way = 0;
    bool known = false, left = false;
    // He is at (nx, ny) after `passed` s. True when a foot came down: from (ax, ay) to (bx, by).
    bool step(float nx, float ny, float passed, float (&print)[4]) {
        const float dx = nx - x, dy = ny - y, d = std::hypot(dx, dy), speed = passed > 0 ? d / passed : 0;
        const bool goes = known && d < 2.f && speed < 9.f;
        x = nx;
        y = ny;
        known = true;
        if (!goes) {
            way = 0;
            return false;
        }
        if (d < 1e-4f) return false;
        way += d;
        const float stride = std::clamp(0.45f + speed * 0.17f, 0.55f, 1.4f);
        if (way < stride) return false;
        way = 0;
        left = !left;
        const float ux = dx / d, uy = dy / d, aside = left ? 0.1f : -0.1f;
        const float cx = nx - uy * aside, cy = ny + ux * aside;
        print[0] = cx - ux * 0.09f, print[1] = cy - uy * 0.09f, print[2] = cx + ux * 0.09f, print[3] = cy + uy * 0.09f;
        return true;
    }
};

}  // namespace snow_tracks
