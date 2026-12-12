// ui/jack_echo_hud.h -- Handsome Jack's ECHO shop menu (coop/player/jack_echo_shop), drawn by ui/hud's Render: BL2's
// own vending panel and tab bar (jack_shop's rip of bl2vendui, tinted Hyperion yellow), Jack's ECHO portrait, the
// Hyperion logo and the stock's ECHO portraits, from LogicMods\...\jack_echo\*.png; plain shapes where one is missing.
// Render thread.

#pragma once

namespace ui::jack_echo_hud {

bool Active();   // the menu shows, or its last answer is still on screen
void Draw();

}  // namespace ui::jack_echo_hud
