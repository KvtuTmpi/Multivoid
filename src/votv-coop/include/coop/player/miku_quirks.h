// coop/player/miku_quirks.h -- what the local player gets while wearing a Hatsune Miku skin (Kam 12-10).
//
//  - Asleep (the gamemode's isSleep, not a nightmare): the skin's music box loops quietly (20%) on her body. Woken
//    after one in-game hour or more of sleep, the Miku alarm plays once. A nightmare's wake plays nothing.
//  - Running (sprint held, moving, on her feet): a blue bar charges on screen over 20 s, and PoPiPo plays from its
//    start, fading in faintly to 20% over those 20 s. At 20 s (the song's "WEEE") the song goes to 40%, she runs 2x
//    as fast and glows blue. Stopping ends it all: the song stops, the bar resets, the boost and the glow go off.
//    If she runs the whole song (178.8 s), it can't start again until the next in-game day; stopping before that
//    does not spend the day.
//
// Only the local player's own body; the others get the sounds and the glow as hero cues. Game thread.
#pragma once

namespace coop::miku_quirks {

void Install();  // the script-gate watch on updateSpeed; idempotent, retried from Tick
void Tick();     // every frame, game thread

// The run bar, for ui/hud on the render thread: shown while she runs, filled 0..1 over the 20 s charge, and boosted
// once it is full. Any thread.
struct Hud {
    bool  show = false;
    float frac = 0.f;
    bool  boosted = false;
};
Hud GetHud();

}  // namespace coop::miku_quirks
