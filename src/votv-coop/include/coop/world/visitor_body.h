// coop/world/visitor_body.h -- a collision capsule on a story visitor's copy (Perfect Cell, Fat Buu), so props and
// players are pushed aside by him instead of passing through. Kam 12-11.
//
// Every peer adds one to its own copy, at the copy's spawn: no wire change. The HOST's capsule blocks everything
// physical (the props it shoves are the host's own, and VotV's prop sync carries them to the clients); a CLIENT's
// capsule blocks pawns only (its own player is held out of him), so a client never moves a prop on its own. Neither
// blocks WorldStatic (steps and walls never hold him) or the Visibility and Camera traces (aim and use go past
// him), and neither affects the NavMesh (his own path
// queries are not cut by his own body). The copy's skeletal mesh keeps no collision of its own. Off (no collision)
// until Set turns it on: the visitors turn it on while they stand on the ground and off while they fly or hover.

#pragma once

#include <cstdint>

namespace coop::visitor_body {

struct Body {
    void* comp = nullptr;   // the CapsuleComponent (null: none was made)
    int32_t idx = -1;
    int on = -1;            // -1 not set yet, 0 off, 1 on
};

// Adds the capsule to `actor` (a SkeletalMeshActor whose root is `rootComp`): `radiusCm` / `halfHeightCm` in world
// cm, its bottom at his feet (`feetUnderOriginCm` under the actor's origin), `scale` the actor's uniform scale.
// `host`: this peer is the host. Starts off. Game thread.
Body Add(void* actor, void* rootComp, float radiusCm, float halfHeightCm, float feetUnderOriginCm, float scale,
         bool host);

// Turns the capsule's collision on (query + physics) or off; a no-op when unchanged or when the capsule is gone.
// Game thread.
void Set(Body& b, bool on);

}  // namespace coop::visitor_body
