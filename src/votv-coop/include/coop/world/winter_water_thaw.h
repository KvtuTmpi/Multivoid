// coop/world/winter_water_thaw.h -- the host's switch that keeps the lake liquid in winter.
//
// Winter (the season, or Christmas) freezes the water once per world load, inside the gamemode's "Update Season"
// (ue_wrap/world/winter_water.h names every step). With `net.winter_liquid_water` on (the host's rule, replicated to
// every peer, so each peer's own world follows it; on by default), each peer, once a second, sees the gamemode's
// isWinter and runs the game's own non-winter calls on the water only: freeze(false) on each volume still frozen,
// the river ribbon shown, the river and lake sounds started. Snow, the snowy foliage, the winter wind and night
// ambience, the snowy footsteps and the Krampus are the season's and stay. Turning the switch off while winter holds
// runs the winter calls again (freeze(true) on the volumes this module thawed, the ribbon hidden, the sounds stopped),
// which is what "Update Season" would have left. Nothing is written to the save.

#pragma once

namespace coop::winter_water_thaw {

// Each peer, once a second. Game thread.
void Tick();

// The session ended: the next tick judges the world afresh (the switch may now read the install's own value).
void OnDisconnect();

}  // namespace coop::winter_water_thaw
