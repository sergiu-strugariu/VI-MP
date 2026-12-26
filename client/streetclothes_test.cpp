// streetclothes_test: which garments the people of the street get, and whose they are (streetclothes.h), no game.
#include <cstdio>

#include "streetclothes.h"

static int checks = 0, failed = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failed; std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

int main() {
    using namespace streetclothes;
    CHECK(placeOf("outer") == OUTER && placeOf("hat") == HAT && placeOf("legs") == LEGS && placeOf("nose") == -1 && placeOf("") == -1);

    Wardrobe w;
    CHECK(!w.wanted() && w.pick(false, 1, {}).empty());
    CHECK(w.set("winter", false, -1, {1}) && w.set("winter", false, kPlaces, {1}) && w.set("winter", false, OUTER, std::vector<uint32_t>(kMostItems + 1, 1)));
    CHECK(!w.wanted());
    CHECK(!w.set("winter", false, OUTER, {10, 11, 12}) && !w.set("winter", false, HAT, {20, 21}) && !w.set("winter", false, LEGS, {30}) && w.wanted());

    // The same person gets the same everywhere; most have a coat, some a hat, and only who is in shorts gets trousers.
    int coats = 0, hats = 0, kinds[3] = {};
    for (uint32_t id = 1; id <= 2000; ++id) {
        const auto a = w.pick(false, id, {}), b = w.pick(false, id, {});
        bool same = a.size() == b.size();
        for (size_t i = 0; same && i < a.size(); ++i) same = a[i].place == b[i].place && a[i].item == b[i].item;
        CHECK(same);
        for (const Pick& p : a) {
            coats += p.place == OUTER, hats += p.place == HAT;
            const bool coat = p.place == OUTER && p.item >= 10 && p.item <= 12;
            CHECK(coat || (p.place == HAT && (p.item == 20 || p.item == 21)));
            if (coat) ++kinds[p.item - 10];
        }
    }
    CHECK(coats > 1650 && coats < 1870 && hats > 780 && hats < 1020);
    for (int n : kinds) CHECK(n > coats / 5);
    Wears shorts;
    shorts.bareLegs = shorts.outer = shorts.hat = true;
    const auto legs = w.pick(false, 5, shorts);
    CHECK(legs.size() == 1 && legs[0].place == LEGS && legs[0].item == 30);
    shorts.atWork = true;
    CHECK(w.pick(false, 5, shorts).empty());
    CHECK(w.pick(true, 5, {}).empty());  // nothing was given for women

    // One resource at a time, until it has nothing left or stops.
    CHECK(w.set("other", true, HAT, {1}) && !w.stopped("other") && w.wanted());
    for (int place : {OUTER, HAT, LEGS}) CHECK(!w.set("winter", false, place, {}));
    CHECK(!w.wanted() && !w.set("other", true, HAT, {1}) && w.stopped("other") && !w.wanted() && !w.stopped(""));
    CHECK(w.pick(true, 5, {}).empty());

    std::printf("streetclothes_test: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
