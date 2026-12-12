// coop/player/link_sword.h -- Link's Master Sword (Kam 12-11: "give link master sword in his hand like a crowbar? that
// he cant drop and makes all the sounds", "has it unholstered from his back when used", "Dont make it Replace the
// crowbar, just use its stuff").
//
// While the local skin is Link (oot_link_adult_skin), a locked slot left of the ocarina's holds the sword; B draws it
// and puts it away. The sword IS a crowbar to the game: drawing calls the player's own better_holdItem_mainhand with a
// crowbar entry that lives in no hotbar slot (key "linksword_<n>"), so the game spawns a prop_crowbar_C hand actor,
// loads list_weapons["crowbar"] (swing, damage, reach, montage) and every crowbar verb (hits, breaking, the pry) runs
// as for a real one. Only that one instance changes: its prop name is stamped "link_master_sword" (the hand lane
// carries it, so every peer's mirror of it shows the sword), its mesh and the player's `weapon` mesh are the Master
// Sword (/Game/Mods/VOTVCoop/link_sword/SM_MasterSword, link_sword.pak), and its destroy binding is undone so its end
// never takes an item out of the selected hotbar slot. The crowbar class, its defaults and every real crowbar stay
// as they are.
//
// It can't leave Link: the script gate refuses inserthanditemintohotbar_main while it is in the hand (so no put-back,
// save or swap ever writes it into the inventory), and refuses the drop, throw and place verbs and an Add Object to
// Free Hotbar Slot of it. Anything else that empties the hand (a hotbar key, the wheel, a ragdoll, the ATV, sleep)
// puts it away. A pry keeps the crowbar's own flow; the crowbar the pry hands back is destroyed and the sword is
// drawn again. It vanishes when the skin stops being Link. The skin's own back already carries the sheathed sword
// (the OoT rip), so every peer sees it there.
//
// Sounds (hero_voice, appended kinds; heard by every peer at the body): swdraw on draw, swsheathe on put away,
// swswing + swgrunt on each swing (mainPlayer_C.attack), swhit when the swing lands.
#pragma once

#include <cstdint>

namespace coop::link_sword {

void Tick();                                               // game thread, beside link_ocarina::Tick
bool OnKey(unsigned msg, uintptr_t wParam, intptr_t lParam);  // window thread: B, while the skin is Link

struct Hud {
    bool slotShown = false;   // the locked slot (Link only)
    bool drawn = false;       // the sword is in his hand
};
Hud GetHud();   // any thread

// (c) A peer's swing cue (hero_voice kSwSwing): their Link puppet plays OoT's forward slash (link_hold_tp "slash") when
// it holds the drawn sword. Game thread.
void OnPeerSwing(uint8_t slot);

}  // namespace coop::link_sword
