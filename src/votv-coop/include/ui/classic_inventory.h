// ui/classic_inventory.h -- the classic inventory list: an opaque ImGui window drawn over the game's inventory screen
// while that screen is open and the player's ui.classic_inventory preference is on. It lists what the player carries
// and what the open container holds; a click moves an entry to the other side (coop/items/classic_inventory). It is a
// pointer-only surface: it takes the mouse buttons and the wheel inside its own rectangle and nothing else, so the
// keys that close the game's screen still reach the game.
#pragma once

#include <cstdint>

namespace ui::classic_inventory {

// Whether the list is to be drawn. Any thread.
bool IsShown();

// Draw it. Render thread, inside the ImGui frame.
void Render();

// One mouse message, on the window's thread: 0 the message is not the list's, 1 ImGui is to see it and the game too,
// 2 ImGui is to see it and the game is not. `shown` is IsShown() as the caller holds it; a button the list took down
// is taken up whatever `shown` says.
int RouteMouse(void* hwnd, unsigned msg, intptr_t lParam, bool shown);

// Whether a button the list took down is still down.
bool MouseHeld();

// Forget the held buttons (another surface took the input).
void DropMouse();

// A fault in the overlay's frame: the list stays off for the run.
void DisableAfterFault();

}  // namespace ui::classic_inventory
