// coop/world/moonshot.h -- a Hyperion Moonshot delivery (Handsome Jack's ECHO shop, Kam 12-11: "Loader Bot and
// Claptrap with Moonshot sounds and effects"). Every peer draws its own copy of one pod's fall from the host's Drop
// (coop/world/hyperion_bots relays it): the pod (BL2's Hyperion weapon locker) wrapped in BL2's moonshot fire with its
// trail drops from the sky at the landing place, brakes, hits the ground (a flash, VotV's own dust), springs open, and
// a digistruct column shows where the bot steps out; the empty pod digistructs away later.
//
// Sounds, in BL2's order (BL2Helios' moonshot sequence), from bl2_moonshot.<kind><N>.wav beside the paks on hero_voice's
// world channels kChanA / kChanB: rage = MoonShot_Start, hum = the distant fall, burst = the whoosh, rumble = the air
// brake, punch = the ground impact, powerdown = the Helios drop pod's settle, step1 = the box spawn (the door), wake =
// the New-U digistruct.
//
// Game thread only. Nothing here goes on the wire.

#pragma once

#include "ue_wrap/core/types.h"

#include <cstdint>

namespace coop::moonshot {

inline constexpr int kChanA = 8;       // hero_voice world channels (7 is the ECHO menu's, 10-12 the bots')
inline constexpr int kChanB = 9;
inline constexpr int64_t kFallMs = 2800;            // the fall, start to impact
inline constexpr int64_t kRevealMs = kFallMs + 3000; // the bot stands beside the open pod
inline constexpr int64_t kPodLifeMs = kFallMs + 25000;

// HOST: an open-sky landing place near `feet` (a player facing `yawDeg`): flat ground with nothing over it for the
// fall, tried in rings in front first. `outYaw` faces the pod's door at the player. False when none.
bool FindSpot(const ue_wrap::FVector& feet, float yawDeg, ue_wrap::FVector* out, float* outYaw);

// Every peer: pod `id`'s fall to `land` (facing `yaw`) began `eventMs` ago. A second Begin for a known id does nothing.
void Begin(uint32_t id, const ue_wrap::FVector& land, float yaw, uint32_t eventMs);
// The pod's age in ms (-1: not known here).
int64_t AgeMs(uint32_t id);
// The place the bot steps out at (beside the pod's door); false when the pod is not known.
bool ExitPlace(uint32_t id, ue_wrap::FVector* out, float* yaw);
// A digistruct flash at `at` (a bot leaving): the column and the New-U sound.
void Digistruct(const ue_wrap::FVector& at);

void Tick();
void Clear();   // every pod gone (the session or the world ended)

}  // namespace coop::moonshot
