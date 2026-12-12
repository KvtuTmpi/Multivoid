// coop/world/scare_fights.h -- Goku beats the scares (Kam 12-12: "Each one BEATABLE by Goku ... Kam really wants to beat
// the Krampus").
//
// Three of the game's scares get an HP pool that only a Goku's swings take down: the Krampus (npc_krampus_C) 30, the
// Shadow Figura (figura_C) 3, the Insomniac (insomniac_C) 15 -- one per punch, two per Super Saiyan punch. The game has
// no damage path for any of them (their addDamage / damageByPlayer entries are empty), so the swing is judged here:
// the local player's attack() (perfect_cell's shared watch) with a Goku skin, a scare within reach (its capsule, about
// 3-4 m) and in front of him. Later blows (the Kamehameha) come in through OnLocalKiHit.
//
// The HOST keeps every HP pool (a client's swing is a request: VegetaEvent kVegOpScareHit, the creature's place as the
// client sees it; the host matches its own nearest one of that class and checks the slot wears a Goku). At zero the
// creature ends the game's own way, K2_DestroyActor on the peer that owns it:
//   - the Krampus (the host's): its ReceiveDestroyed calls lib.setEvent(false), the game's own end of its event, so
//     the event count drops and sleep is allowed again; the client copies go with the host's (creature_event_relay
//     takes their count back);
//   - the Insomniac (the host's, mirrored to clients): destroyed, as its own graph does when it is done;
//   - a Shadow Figura (each peer's own): the host's own is destroyed there; a client's is ordered destroyed on that
//     client (kVegOpScareKill), and owner_entity_sync's death watch takes the copies away everywhere.
// The fight lines (GOKU_KRAMPUS_FIGHT / GOKU_FIGURA_FIGHT / GOKU_INSOMNIAC_FIGHT) go through story_reactions' queue:
// a start line when a Goku first lands a hit on that creature, the Krampus's mid lines now and then on later hits, a
// win line on the kill by the Goku who landed it, and the Krampus's slow clap by a Handsome Jack within 50 m.
// A game with no session runs the HP alone (no lines: those are the host's chatter). Game thread.
#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct VegetaEventPayload;
}  // namespace coop::net

namespace coop::scare_fights {

void Install(coop::net::Session* s);   // the install fanout, every pump tick
// The local player's swing (perfect_cell's attack() post watch, every peer).
void OnLocalSwing(void* player);
// VegetaEvent's scare ops: a client's kVegOpScareHit on the host, the host's kVegOpScareKill on a client.
void OnWire(const coop::net::VegetaEventPayload& p, uint8_t senderSlot);
// A ki blow by the local Goku (a later Kamehameha): every scare within `radiusCm` of (x, y, z) takes `damage` punches.
void OnLocalKiHit(float x, float y, float z, float radiusCm, float damage);
// A ki beam by the local Goku (goku_kit's Kamehameha, Kam 12-12 Update 7): every scare within `radiusCm` of the segment
// from (ax, ay, az) to (bx, by, bz) takes `damage` punches, once each.
void OnLocalKiBeam(float ax, float ay, float az, float bx, float by, float bz, float radiusCm, float damage);

}  // namespace coop::scare_fights
