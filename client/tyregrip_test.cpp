// tyregrip_test: which vehicles' tyres hold less, and that each gets its own back (tyregrip.h), no game.
#include <cmath>
#include <cstdio>
#include <map>

#include "tyregrip.h"

static int checks = 0, failed = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failed; std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

struct Game {
    struct Car { uint32_t id; int count; float grip[4]; };
    std::map<uintptr_t, Car> cars;
    bool writes = true;
    int wheels(uintptr_t entity, uint32_t id, float* (&at)[tyregrip::kMostWheels]) {
        const auto it = cars.find(entity);
        if (it == cars.end() || it->second.id != id) return 0;
        for (int i = 0; i < it->second.count; ++i) at[i] = &it->second.grip[i];
        return it->second.count;
    }
    bool put(float* at, float grip) {
        if (writes) *at = grip;
        return writes;
    }
};
static bool near(float a, float b) { return std::fabs(a - b) < 1e-5f; }

int main() {
    Game game;
    tyregrip::Held held;
    game.cars[1] = {11, 4, {1.f, 1.f, 1.2f, 1.2f}};
    game.cars[2] = {22, 2, {1.f, 0.9f}};
    float (&one)[4] = game.cars[1].grip, (&two)[4] = game.cars[2].grip;

    // A part of each wheel's own, however often it is asked for.
    CHECK(!held.set(game, "ice", 1, 11, 0.5f) && near(one[0], 0.5f) && near(one[2], 0.6f));
    CHECK(!held.set(game, "ice", 1, 11, 0.8f) && near(one[0], 0.8f) && near(one[2], 0.96f) && held.size() == 1);
    // The game puts its own back: ours again in the next frame.
    one[0] = 1.f;
    held.step(game);
    CHECK(near(one[0], 0.8f));
    CHECK(!held.set(game, "ice", 1, 11, 1.f) && one[0] == 1.f && one[2] == 1.2f && held.size() == 0);
    // Nothing to hold for a vehicle that is to have its own.
    CHECK(!held.set(game, "ice", 2, 22, 1.f) && two[1] == 0.9f && held.size() == 0);

    // Refused, and nothing written.
    for (float bad : {0.f, 0.05f, 1.1f, -1.f, static_cast<float>(NAN)}) CHECK(held.set(game, "ice", 1, 11, bad));
    CHECK(held.set(game, "ice", 3, 33, 0.5f) && held.set(game, "ice", 1, 12, 0.5f) && one[0] == 1.f && held.size() == 0);
    game.writes = false;
    CHECK(held.set(game, "ice", 1, 11, 0.5f) && held.size() == 0);
    game.writes = true;

    // Each resource gives back only what it holds; the last to ask for a vehicle holds it.
    held.set(game, "ice", 1, 11, 0.5f);
    held.set(game, "oil", 2, 22, 0.5f);
    held.stopped(game, "ice");
    CHECK(one[0] == 1.f && near(two[0], 0.5f) && held.size() == 1);
    held.set(game, "ice", 2, 22, 0.7f);
    held.stopped(game, "oil");
    CHECK(near(two[0], 0.7f) && held.size() == 1);
    held.stopped(game, "ice");
    CHECK(two[0] == 1.f && two[1] == 0.9f && held.size() == 0);

    // A vehicle that is gone, another in its place, or one that lost a wheel is forgotten and not written to.
    held.set(game, "ice", 1, 11, 0.5f);
    held.set(game, "ice", 2, 22, 0.5f);
    game.cars[1] = {99, 4, {1.f, 1.f, 1.f, 1.f}};
    game.cars[2].count = 1;
    held.step(game);
    CHECK(held.size() == 0 && one[0] == 1.f);

    // All back at once.
    game.cars[2] = {22, 2, {1.f, 0.9f}};
    held.set(game, "ice", 1, 99, 0.5f);
    held.set(game, "oil", 2, 22, 0.5f);
    held.back(game);
    CHECK(one[0] == 1.f && two[1] == 0.9f && held.size() == 0);

    std::printf("tyregrip_test: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
