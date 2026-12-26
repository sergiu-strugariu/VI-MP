// The vehicles whose tyres hold less, for SetVehicleTyreGrip: what each wheel had, what it is to have, and which resource
// asked. No game here: tyregripread.h finds the wheels, tyregrip_test.cpp checks this.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace tyregrip {

constexpr int kMostWheels = 16;
constexpr float kLeast = 0.1f;

// `Game` has two functions:
//   int wheels(uintptr_t entity, uint32_t id, float* (&at)[kMostWheels])  where each wheel keeps its grip; 0: not to be had
//   bool put(float* at, float grip)
// The wheels are asked for again at each use, as one may be gone.
class Held {
public:
    // The last resource to ask for a vehicle holds it. nullptr, or why not.
    template <class Game> const char* set(Game& game, const std::string& owner, uintptr_t entity, uint32_t id, float part) {
        if (!(part >= kLeast && part <= 1.f)) return "the grip goes from 0.1 to 1";
        auto it = std::find_if(all_.begin(), all_.end(), [&](const One& o) { return o.entity == entity && o.id == id; });
        if (it == all_.end()) {
            One one{entity, id, owner, part, 0, {}};
            float* at[kMostWheels];
            one.count = game.wheels(entity, id, at);
            if (one.count <= 0 || one.count > kMostWheels) return "the wheels cannot be read";
            if (part >= 1.f) return nullptr;  // it has its own already
            for (int i = 0; i < one.count; ++i) one.own[i] = *at[i];
            all_.push_back(std::move(one));
            it = all_.end() - 1;
        }
        it->owner = owner;
        it->part = part;
        const bool ok = apply(game, *it, part);
        if (part >= 1.f || !ok) all_.erase(it);
        return ok ? nullptr : "the wheels cannot be read";
    }
    // Every frame: the game may have put its own back. A vehicle that is gone, or that lost a wheel, is forgotten.
    template <class Game> void step(Game& game) {
        for (size_t i = 0; i < all_.size();) {
            if (apply(game, all_[i], all_[i].part)) ++i;
            else all_.erase(all_.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }
    // The vehicles this resource holds get their own back.
    template <class Game> void stopped(Game& game, const std::string& owner) {
        for (size_t i = 0; i < all_.size();) {
            if (all_[i].owner != owner) { ++i; continue; }
            apply(game, all_[i], 1.f);
            all_.erase(all_.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }
    // All of them do.
    template <class Game> void back(Game& game) {
        for (const One& one : all_) apply(game, one, 1.f);
        all_.clear();
    }
    size_t size() const { return all_.size(); }

private:
    struct One {
        uintptr_t entity;
        uint32_t id;
        std::string owner;
        float part;
        int count;
        float own[kMostWheels];
    };
    template <class Game> static bool apply(Game& game, const One& one, float part) {
        float* at[kMostWheels];
        if (game.wheels(one.entity, one.id, at) != one.count) return false;
        for (int i = 0; i < one.count; ++i)
            if (!game.put(at[i], one.own[i] * part)) return false;
        return true;
    }
    std::vector<One> all_;
};

}  // namespace tyregrip
