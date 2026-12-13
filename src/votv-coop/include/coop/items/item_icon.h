// coop/items/item_icon.h -- a mod item's icon in the game's prop renderer, shared by every custom item (the walkie,
// the CL4P unit; Kam 12-12: "Thats not his icon... thats the doll placeholder" -- the second item to miss what the
// first had already solved, so the solution lives here once).
//
// The game draws no icon from a props row: the hotbar and the inventory ask the gamemode's propRenderer
// (propProcessor_C) for the row name's index in `propsnames` and draw `totex[index]` inside
// `itemiconbounds[index]`; the shop finds the name in `names` and draws `totex` at that index. The renderer builds
// those lists from list_props as the world starts, and a later world copies `totex` from the game instance's
// `texs_GAMEINST`. A row added after that build is in none of the lists or only in some (the host that loads a save
// straight away adds its rows seconds into the world: `propsnames` had them, `names`/`totex` stopped two short, the
// index ran past `totex`'s end, the texture read null, and the slot showed the material's placeholder doll). A row
// that was in before the build gets the renderer's own capture of the row's mesh, not the item's drawn icon.
//
// PatchRendererIcon puts the item at its index in every one of those lists -- appending the name when the renderer
// never read it, padding a list that stops short, REPLACING whatever texture sits at the item's index with the item's
// own icon, giving an empty bounds entry the fallback row's -- and keeps it there: every look re-checks the slot, so
// a rebuild of the lists or a new world's renderer is patched again. Every outcome is logged, waiting included.
// The icon is GC-pinned (a pack texture loaded by path is otherwise collected at the next level change).
// Game thread.
#pragma once

namespace coop::item_icon {

struct Spec {
    const wchar_t* key;           // the props row name ("walkie", "clapfold")
    const wchar_t* iconPath;      // the icon texture's object path in the mod pak
    const wchar_t* fallbackRow;   // a vanilla row whose icon stands in if the pak has none, and whose bounds are lent
    const wchar_t* displayName;   // for the renderer's display lists when they must be extended
    const wchar_t* description;
    const char* tag;              // the log prefix ("radio_item")
};

// Call every tick once the item's props row is in; it looks about once a second.
void PatchRendererIcon(const Spec& spec);

}  // namespace coop::item_icon
