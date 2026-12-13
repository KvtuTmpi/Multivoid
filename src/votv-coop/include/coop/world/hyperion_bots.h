// coop/world/hyperion_bots.h -- the bots Handsome Jack buys from his ECHO shop (coop/player/jack_echo_shop, Kam
// 12-11), each delivered by a Moonshot pod (coop/world/moonshot):
//
//   CL4P unit (Kam 12-11: "a cheaper Omega Kerfur"; "a Generic CL4P Model with its own retarded personality", not BL2's
//   Claptrap): follows on the NavMesh, opens the unlocked doors in its way, catches up by digistruct when left far
//   behind. BL2's own CL4P wheel foley loops while it rolls (bl2_clap.*). It stays until the session ends, or leaves
//   when its buyer has been gone a minute. Not a reskinned kerfurOmega_C: the Omega's coop machinery (kerfur_entity,
//   kerfur_convert, kerfur_command) is keyed on the game's own Kerfur identity, so it is its own host-driven copy.
//
//   Hyperion Loader ("an actual Loader bot that patrols with no guns"): walks the base's perimeter on the NavMesh
//   between waypoints (or a ring round where it was told to patrol, away from the base), turns in place with BL2's turn
//   clips, stops to signal, with its footsteps, servo whirrs and barks. It never attacks. It lasts kLoaderLifeMin
//   minutes, then digistructs away.
//
// THE MENU (Kam 12-11: "Loader for Patrol (Around Base), Follow, Stay / Clap, Follow, Stay (Just like Omega Kurfur
// Options)"). Looking at a bot within reach and holding E opens a radial of its commands, as the Omega Kerfur's hold-E
// radial does: the camera holds still and the mouse picks a slice, releasing E gives the command, Esc drops it. The
// bot is not a VotV object (no int_objects interface), so the radial is the mod's own, drawn by ui/jack_echo_hud.
// Any player may command a bot, as with the Omega; Follow follows whoever gave it. The host judges (in reach, a
// command the bot has) and the mode rides the pose.
//
// KEEPING (Kam 12-11): on Patrol the Loader also keeps the base -- at night it walks (slowly, on the NavMesh, opening
// doors) to each base light switch whose group is off and presses it (lightswitch use(), the switch lane's own edge),
// and when two or more of the power panel's breakers drop at once (a blackout, a solar) it walks to the panel and
// presses each tripped lever (power_control PressLever, the panel lane's host seam). A target it cannot reach in 20 s
// is skipped for a while; a switch a player turns back off is left alone for 10 minutes. The CL4P unit's Repair
// rolls to each broken generator and mends it as the host mends a player's repair (generator::Repair, the grid
// lane's host seam), then follows again. Every bot carries a Hyperion yellow-white lamp, faded on in the dark (the
// game's night hours, or the base lights unpowered), drawn on every peer.
//
// CONFUSION (Kam 12-11): each order to the CL4P unit rolls 50/50 on the host. GOOD: HJ_CLAP_ORDER_GOOD, then the order.
// BAD: HJ_CLAP_ORDER_BAD, then it wanders off for 3 minutes (random NavMesh spots 15-40 m out, wobbling, spinning,
// stopping to stare), deaf to the radial; then it rolls back to its buyer, HJ_CLAP_WANDER_BACK (its line, Jack's angry
// one), and goes back to what it did before. The order is dropped.
//
// HITBOXES: each copy carries a visitor_body capsule sized to its mesh (players bump it everywhere, props on the host).
//
// LINES (Fish project "Hero: Jack", chatter.tsv): HJ_LOADER_* and HJ_CLAP_* scenes, kept out of hero_chatter's own picks
// (one player role each). A JACK row speaks from the buyer's body, any other row (CLAPTRAP, LOADER) from the bot.
// FIRST scenes play once per save (story_once). One host queue, no overlap: a line waits for the last to end and for
// hero_chatter / story_reactions / a story event to be quiet, and is dropped when held too long. A scene with no rows is
// logged once.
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
// HOST: how many of `item` peer `owner` has out (falling or standing). The hunter EXP-Loader is not counted.
int CountOwned(uint8_t item, uint8_t owner);

// THE HUNTER (Kam 12-12, "Real Jack calls Tim", coop/player/jack_calls): a missed call sends a Loader by Moonshot 40-60 m
// from peer `target`. It walks at him on the NavMesh (opening doors, digistructing closer when stuck) and blows up when it
// reaches him -- explosion_C spawned in explosion_sync's lane scope (vegeta_drop's blast), so every peer sees the game's
// own explosion and takes its damage. Any player can kill it first: left click while aiming at it in reach (each peer
// sends a JackShop Hit; the host counts kHuntHp of them), and it falls (its Death clip) and goes off without damage.
// Not there in 2.5 minutes: it digistructs away. Its end goes to jack_calls::HostLoaderEnded (kJackCallLead* WIN: it
// blew up on him; DEAD: killed or gave up). Every peer sees it (Drop / Pose flags kJackModeHunt; a joiner by the replay).
// HOST: its id, 0 when no place was found. HunterOut: one is out for `target`.
uint32_t HostSendHunter(uint8_t target);
bool HunterOut(uint8_t target);
// Every peer, game thread: the local player's left click (jack_echo_shop polls it): a hit on the hunter it aims at.
void OnAttackClick();

// Every peer: a JackShop Drop / Pose / Line / End from the host.
void OnWire(const coop::net::JackShopPayload& p);

// CLIENT: the host's JackShop Sanity: this player's sanity moves by `amount` when `slot` is this peer's or all.
void OnSanity(const coop::net::JackShopPayload& p);

// HOST: a Command from peer `senderSlot` (or the host's own).
void OnCommand(const coop::net::JackShopPayload& p, int senderSlot);

void Tick();
void OnDisconnect();
void QueueConnectBroadcastForSlot(int slot);

// The window thread's key hook (via jack_echo_shop::OnKey): E while a bot is aimed at, and Esc while the radial shows.
// True swallows the key. Any thread.
bool OnKey(unsigned msg, uintptr_t wParam, intptr_t lParam);

// For ui/jack_echo_hud (render thread; a copy under a lock).
struct MenuHud {
    bool aim = false;           // a bot is in reach under the crosshair
    bool open = false;          // the radial shows
    char name[32] = {};         // the bot aimed at
    int  count = 0;             // its commands
    char opts[10][20] = {};     // a label may break in two at '\n'
    int  cmd[10] = {};          // kJackCmd* of each slice
    bool off[10] = {};          // greyed: shown, not pickable (it cannot be done now: hyperion_bots CantDo)
    int  sel = -1;              // the slice picked (-1: none yet)
    int  mode = 0;              // the bot's mode now (kJackCmd*)
    bool busy = false;          // the CL4P unit wanders off (kJackModeWander): no menu
    bool hunt = false;          // the hunter EXP-Loader is aimed at: no menu, a left click hits it
    float cx = 0.f, cy = 0.f;   // the pick's direction, -1..1
};
MenuHud GetMenuHud();

}  // namespace coop::hyperion_bots
