// coop/world/ki_crater.h -- the crater Vegeta's rage ki blast leaves (Kam 12-11: "a hole in the ground where he shoots
// at ... make the hole as big as you want it to for a kiblast lol, and smoke for a day or so").
//
// All of it is VotV's own, drawn locally on every peer at the point the host names (vegeta_drop's kVegOpCrater):
//  - the hole: the shovel's dig hole mesh (dirthole2_dirthole_L) grown to ~3.2 m across and turned to the surface,
//    under the explosion scorch decal (nst_decal_scorch, ~7 m) and the hole decal (Inst_holeDecal, ~3 m);
//  - the rubble: six of the forest rocks (forestRocks_rock_000..005) sized 40-90 cm, thrown out in front of the face
//    onto the ground there (no collision);
//  - the smoke: eff_campfireSmoke (x2.5, the plume) and eff_carSmoke (x2, the smoulder) at the hole, for one in-game
//    day from the blast's game time; over the last 3 game hours they shrink, then they are put out (the particles
//    already out fade) and removed.
// The crater (hole, decals, rubble) stays after the smoke, until the next blast replaces it. A world that comes in
// again (a load, a rejoin) draws it again from the state; a dead piece is re-spawned. Templates are loaded by path
// and pinned. Game thread only.
#pragma once

#include <cstdint>

namespace coop::ki_crater {

struct State {
    bool valid = false;
    float x = 0.f, y = 0.f, z = 0.f;      // the hit point (UE cm)
    float nx = 0.f, ny = 0.f, nz = 1.f;   // the surface normal there (unit)
    int32_t startGm = -1;                 // the blast's game time: day * 1440 + hour * 60 + minute; -1 unknown
};

// The game clock as game minutes (day * 1440 + hour * 60 + minute); false while unreadable.
bool GameMinutesNow(int32_t& out);

// Every peer: the crater at `s` (replacing any other). An invalid `s` removes it.
void Set(const State& s);
const State& Get();

// Every peer: remove the crater and forget it (the session or the world ended).
void Clear();

// Every peer, every frame (vegeta_drop's Tick): draw it once the world is in, the smoke's clock and fade.
void Tick();

}  // namespace coop::ki_crater
