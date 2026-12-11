// coop/world/link_time_rewind.h -- the Song of Time (Kam 12-11): "resets all items nearby to the state they were in
// 30 sec ago". HOST ONLY.
//
// While any player in the session is a Link the host keeps a rolling history of the keyed props near the Links: once a
// second, 31 deep (0..30 s back), at most 400 props a frame, nearest first. Rewind puts every prop of the oldest frame
// within the radius back:
//   * still alive  -> its old place and rotation, its motion stopped, streamed to every peer (prop_drive_host::Coast).
//                     A prop in a hand is left alone.
//   * gone since   -> spawned again at its old place ONLY if it BROKE (it died inside its own comp_physicsImpact_C
//                     impactDamage or fireDamage). A prop pocketed, sold, eaten or used, binned, put in a container or
//                     removed never comes back: a whitelist, so nothing is duplicated. A respawned container comes back
//                     EMPTY (its loot row cleared before it finishes spawning, so it never rolls loot again), and a
//                     respawned prop is never respawned a second time.
//   * born since   -> left alone (the loot a crate dropped, a bought item).
// Players are never moved; there is no slow motion. The respawn is a host spawn, which the prop lane announces.
#pragma once

#include "ue_wrap/core/types.h"

namespace coop::link_time_rewind {

// Host, game thread, every frame: `linkPresent` = some player in the session wears a Link skin. Without one the history
// is dropped and nothing is read.
void Tick(bool linkPresent);

// Song of Time at `at` within `radiusCm`: how many props were put back (moved or respawned). Host, game thread.
int Rewind(const ue_wrap::FVector& at, float radiusCm);

void OnDisconnect();

}  // namespace coop::link_time_rewind
