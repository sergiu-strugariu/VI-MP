// The garments a resource gives the people of the street (SetStreetClothes), and which of them each person gets. No game
// here: streetclothessync.h puts them on, streetclothes_test.cpp checks this.
//
// The pick goes by the person's id on the server, so every player sees the same person in the same garments.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace streetclothes {

enum Place { OUTER, HAT, LEGS, kPlaces };
constexpr size_t kMostItems = 64;
constexpr uint32_t kOuterPercent = 88, kHatPercent = 45;  // not everybody has a coat or a hat on

inline int placeOf(const char* name) {
    return !std::strcmp(name, "outer") ? OUTER : !std::strcmp(name, "hat") ? HAT : !std::strcmp(name, "legs") ? LEGS : -1;
}

inline uint32_t mix(uint32_t v) {
    v ^= v >> 16;
    v *= 0x7FEB352Du;
    v ^= v >> 15;
    v *= 0x846CA68Bu;
    return v ^ v >> 16;
}

// What somebody wears already. atWork: the gear of a uniform, or something whole (a dress, a costume).
struct Wears { bool outer = false, hat = false, bareLegs = false, atWork = false; };
struct Pick { Place place; uint32_t item; };

class Wardrobe {
public:
    // One resource at a time, until it has given only empty lists or stops. nullptr, or why not.
    const char* set(const std::string& resource, bool female, int place, std::vector<uint32_t> items) {
        if (place < 0 || place >= kPlaces) return "unknown place";
        if (items.size() > kMostItems) return "too many items";
        if (!owner_.empty() && owner_ != resource) return "another resource dresses them";
        items_[female][place] = std::move(items);
        owner_ = empty() ? std::string() : resource;
        return nullptr;
    }
    // True when they were that resource's.
    bool stopped(const std::string& resource) {
        if (owner_.empty() || owner_ != resource) return false;
        for (auto& sex : items_) for (auto& place : sex) place.clear();
        owner_.clear();
        return true;
    }
    bool wanted() const { return !owner_.empty(); }
    // For whoever wears shorts or a skirt there is something for the legs in their place.
    std::vector<Pick> pick(bool female, uint32_t id, const Wears& w) const {
        std::vector<Pick> out;
        if (w.atWork) return out;
        const uint32_t roll = mix(id * 2654435761u + 77);
        const auto add = [&](Place place, uint32_t with) {
            const auto& items = items_[female][place];
            if (!items.empty()) out.push_back({place, items[with % items.size()]});
        };
        if (!w.outer && roll % 100 < kOuterPercent) add(OUTER, roll >> 7);
        if (!w.hat && (roll >> 3) % 100 < kHatPercent) add(HAT, roll >> 11);
        if (w.bareLegs) add(LEGS, roll >> 15);
        return out;
    }

private:
    bool empty() const {
        for (const auto& sex : items_) for (const auto& place : sex) if (!place.empty()) return false;
        return true;
    }
    std::vector<uint32_t> items_[2][kPlaces];  // [0 men, 1 women]
    std::string owner_;
};

}  // namespace streetclothes
