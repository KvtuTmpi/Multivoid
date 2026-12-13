// coop/items/clapfold_item.h -- the folded CL4P unit as a game item of his own (Kam 12-13: "I mean it really says hes
// a cube"): a "clapfold" row in the props table, added once per process on every peer (a copy of the cube's row: the
// game's own prop_C and its handling) with the folded mesh (jack.pak SM_ClapFold), the name "CL4P unit", his own
// description, his own icon in the renderer's lists, and a pack-sized volume in the game instance's volume tables. The
// game's own spawn, grab, hand, pack, container, drop and save then carry him as that item; hyperion_bots rides it.
// The walkie's row (coop/items/radio_item) is the template. Game thread.
#pragma once

namespace coop::clapfold_item {

void Tick();                    // adds the row once, then keeps the icon and the volume in each world's lists
bool RowsAdded();               // the "clapfold" row is in the props table on this peer
bool MeshIn();                  // ... and wears the folded mesh (this peer's jack.pak carries SM_ClapFold)
bool IsClapFold(void* actor);   // a live prop named "clapfold"

}  // namespace coop::clapfold_item
