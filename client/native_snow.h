// native_snow: the game's own snow on the ground and falling, which build 1.0.2.1 has but never turns on.
// Switches only: numbers of the game's snow renderer and weather are set while a resource asks for snow, and the game's
// own come back after. No shader and no code of the game is changed.
#pragma once

#include <cstdint>

namespace native_snow {

// `log` takes one line. nullptr when ready, or why snow is not available on this game.
const char* init(uintptr_t image, uint32_t build, void (*log)(const char*));
// What there is to be from now on. False when not available.
bool set(bool ground, bool falling);
// Game script thread, every frame: works twice a second.
void step(uint64_t now);
// Everything as the game had it, at once (a resource stopped, the client is unloaded).
void off();
// Whether the game has built the ground's cover (some seconds after it was asked for).
bool built();

}  // namespace native_snow
