// coop/items/radio_walkie.h -- the walkie-talkie's behaviour (Kam 12-10), on each peer for its own player.
//
// Controls, through the game's own hooks on a held or looked-at prop (script gate watches, so they only run in a coop
// session): hold left click to talk, double tap left click to lock the mic open (again to unlock), right click for
// power; set down, hold E: Use steps the channel 1..5, Toggle is power. Heard in the hand, from the hotbar, or from one
// on the ground nearby (fading with distance); a ground set whose mic was locked keeps sending what is said near it.
// Battery: about 30 minutes of talk, listening nearly free; from 20% a low battery beep and growing static until dead.
// Each set has its own power, battery and channel, by its save Key, kept on disk. A held battery clicked on a set
// swaps in (the game's insertBattery); the old battery comes out into the pack with its charge.
// What a walkie IS (shop row, item row, model) is coop/items/radio_item. Game thread.
#pragma once

#include <cstdint>

namespace coop::radio_walkie {

void Tick();   // once the item rows are in

// For the HUD (render thread): the local player's set, packed; `show` false when the player has none in reach.
struct Hud {
    bool show = false, on = false, tx = false, lock = false, low = false, ground = false;
    uint8_t channel = 1, percent = 100;
};
Hud GetHud();

}  // namespace coop::radio_walkie
