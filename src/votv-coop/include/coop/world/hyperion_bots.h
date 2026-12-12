// coop/world/hyperion_bots.h -- the bots Handsome Jack buys from his ECHO shop (coop/player/jack_echo_shop, Kam
// 12-11), each delivered by a Moonshot pod (coop/world/moonshot):
//
//   CL4P-TP ("a cheaper Omega Kerfur"): follows its buyer on the NavMesh, opens the unlocked doors in its way, catches
//   up by digistruct when left far behind, and talks: chatter.tsv's CLAPTRAP_ARRIVE / _IDLE / _DOOR / _FOLLOW / _BYE
//   rows (hero_chatter's table, Fish voice af83facc90a04e02bf102faec774724b), logged once per scene when it has none.
//   It stays until the session ends. Not a reskinned kerfurOmega_C: the Omega's coop machinery (kerfur_entity,
//   kerfur_convert, kerfur_command) is keyed on the game's own Kerfur identity, so CL4P-TP is its own host-driven copy.
//
//   Hyperion Loader ("an actual Loader bot that patrols with no guns"): walks the base's perimeter on the NavMesh
//   between waypoints (or a ring round its pod away from the base), turns in place with BL2's turn clips, stops to
//   signal, with its footsteps, servo whirrs and barks. It never attacks. It lasts kLoaderLifeMin minutes, then
//   digistructs away.
//
// The HOST runs every bot's brain and sends each peer its pose about ten times a second (JackShop Pose: place, facing,
// clip, newest sound cue), CL4P-TP's lines (Line) and a bot's end (End). Every peer shows its own copy, eased toward
// the host's pose, and plays its sounds from it. A joiner is sent the pods and bots in progress.
// Game thread only.

#pragma once

#include "ue_wrap/core/types.h"

#include <cstdint>

namespace coop::net { class Session; struct JackShopPayload; }

namespace coop::hyperion_bots {

inline constexpr int kLoaderLifeMin = 20;

void SetSession(coop::net::Session* s);

// HOST: a bought `item` for peer `owner`: its pod falls at `land` facing `yaw` (every peer told). Returns its id.
uint32_t HostDrop(uint8_t item, uint8_t owner, const ue_wrap::FVector& land, float yaw);
// HOST: how many of `item` peer `owner` has out (falling or standing).
int CountOwned(uint8_t item, uint8_t owner);

// Every peer: a JackShop Drop / Pose / Line / End from the host.
void OnWire(const coop::net::JackShopPayload& p);

void Tick();
void OnDisconnect();
void QueueConnectBroadcastForSlot(int slot);

}  // namespace coop::hyperion_bots
