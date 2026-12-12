// ue_wrap/world/winter_water.h -- what winter does to the water, and the game's own calls that undo it.
//
// The season is set once per world load, by mainGamemode_C's "Update Season" (called from the gamemode's begin-play
// chain, after setJolly and two frames). It sets isWinter (the season is winter, or it is Christmas) and then, among
// the snow-side work (foliage, snowness, pines, ambience, footsteps, seasonUpdated), does four things to the water:
//   * every waterVolume_C, subclasses included (GetAllActorsOfClass), gets freeze(isWinter): on true the volume's cube
//     and surface plane are hidden, its nav area cleared, and its iceCrust mesh shown with query-and-physics collision;
//     on false the cube and surface follow the volume's own `visible`, the nav area is Null and the crust is hidden
//     with no collision. The volume's Box overlap (swimming, enterWater, buoyancy through waterFloatMaster) is never
//     touched: the crust is what stands in the way. freeze returns at once when the volume's `antifreeze` is set.
//   * every SplineMeshComponent of the Landscape (85 in the main map, all the `river` mesh) gets SetVisibility(!isWinter).
//   * every riverFlow_C's water_river sound gets SetActive(!isWinter, false).
//   * every AmbientSound tagged snd_lake gets its AudioComponent SetActive(!isWinter, true).
// Nothing re-runs it during play: a season change lands at the next load. A volume born later (a spawned pool) is
// never frozen. Read from the 0.10 pak (mainGamemode, waterVolume); docs/events-and-weather.md, Winter.
//
// Engine access only: the policy (whether to thaw) is coop/world/winter_water_thaw. Game thread.
#pragma once

#include <cstdint>

namespace ue_wrap::winter_water {

// The running world's gamemode's isWinter, as its "Update Season" left it. False when there is no gamemode or the
// field did not resolve.
bool ReadIsWinter(bool& winter);

// Every takeable waterVolume_C of the running world, subclasses included (the set the game freezes), into `out` up to
// `cap`; returns the count. Zero before the class loads.
int32_t CollectWaterVolumes(void** out, int32_t cap);

// A volume's `frozen`, as its last freeze left it. False when the field did not resolve.
bool ReadFrozen(void* volume, bool& frozen);

// The volume's own freeze(frozen), the function "Update Season" calls. False when the function did not resolve or the
// call failed.
bool CallFreeze(void* volume, bool frozen);

// SetVisibility(visible, false) on every SplineMeshComponent of the running world's Landscape, the river ribbon; the
// count reached.
int32_t SetRiverVisible(bool visible);

// The water sounds winter stops: each riverFlow_C's water_river SetActive(active, false) and each AmbientSound tagged
// snd_lake SetActive(active, true), as "Update Season" calls them. The count reached.
int32_t SetWaterSoundsActive(bool active);

}  // namespace ue_wrap::winter_water
