// coop/player/local_body.h -- the LOCAL player's body skin (first-person immersion).
//
// The local pawn's visible body -- torso and legs when looking down, and the mirror reflection
// -- must wear the SAME skin the player's puppet wears on other peers; otherwise a player sees
// the stock scientist's torso under their own camera while everyone else sees their chosen
// skin. This module is the single owner of the LOCAL skin choice:

#pragma once

#include <string>

namespace coop::net { class Session; }

namespace coop::local_body {

// Boot wiring (harness bring-up thread, before the net pump sends a Join):
// the persisted choice from multivoid.ini player_skin=.
void SetInitialSkin(const std::string& name);

// The local skin name (game thread -- the Join builder / puppet baseline path).
const std::string& LocalSkinName();

// Render-thread-safe snapshot for the F1 browser highlight.
std::string LocalSkinNameCopy();

// The pristine kel USkeletalMesh of the CURRENT pawn generation (captured
// before any swap). Null until the local pawn is dressed. Game thread.
void* NativeBodyMesh();

// F1 browser pick (render thread): validate, persist to ini, post the local
// apply to the game thread, announce SkinChange to the session (if connected).
// persist=false still applies and announces but leaves the ini alone: a skin that is
// only a passing state (Goku's Super Saiyan form) must not be what the next launch wears.
// A hero another player already wears (player_handshake::HeroHolderSlot) is refused here with a chat line:
// one of each hero per server. A deliberate pick (persist) that makes this player a hero for the first time
// on this install plays that hero's intro to everyone (hero_voice::PlayIntro).
void RequestSkin(const std::string& name, bool persist = true);

// The host's hero correction (game thread): `refused` was a hero another player has, so wear `name` instead
// -- not persisted, not announced (the host already holds `name` for us). Ignored when the local choice has
// already moved off `refused`.
void ApplyHostCorrection(const std::string& name, const std::string& refused);

// net_pump wiring (subsystems tick site). Install stores the session pointer
// (cheap per-tick re-store, the chat_sync shape); Tick applies/converges.
void Install(coop::net::Session* session);
void Tick();

}  // namespace coop::local_body
