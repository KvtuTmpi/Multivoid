// coop/world/visitor_light.h -- a soft warm light that follows each Dragon Ball visitor copy (Perfect Cell, Vegeta,
// Piccolo + Krillin, Fat Buu) so he can be seen at night. Kam 12-11: "test a Light on the DBZ People when they
// appear, really hard to see them at night".
//
// Each peer spawns its own copy of a visitor, so the light is added locally where the copy is made: no wire change.
// The light is a PointLightComponent on the copy's own actor (scs_rig::AddGlowLightAt, the Super Saiyan glow's
// deferred add), about 1 m in front of his chest and a little above it, so it lights his face and body. It dies with
// the actor. It shows at night only (the cycle's own hour, timeZ.X); when the clock does not read, it stays on.
// All the numbers live in visitor_light.cpp's constants block: one place to tune brightness.

#pragma once

namespace coop::visitor_light {

// Adds the light to a just-spawned visitor copy. `rootComp` is the copy's skeletal mesh component (the actor's root),
// `chestAboveFeetCm` his chest's height over his feet in world cm, `feetUnderOriginCm` how far his feet sit under the
// actor's origin (world cm), `scale` the actor's uniform scale, `yawOffsetDeg` the actor's turn from his forward (the
// visitors' kYawOffset: -90 for a mesh facing +Y). Safe to call twice on one actor (the second does nothing).
// Game thread.
void Attach(void* actor, void* rootComp, float chestAboveFeetCm, float feetUnderOriginCm, float scale,
            float yawOffsetDeg);

// Switches every live visitor light for day or night (at most once a second; cheap to call every frame) and forgets
// the lights whose actor is gone. Game thread.
void Tick();

// Dims `actor`'s light to `share` (0..1) of its brightness: Teto's run-off fade (Kam 12-12). Nothing when the actor has
// no light. Game thread.
void SetShare(void* actor, float share);

}  // namespace coop::visitor_light
