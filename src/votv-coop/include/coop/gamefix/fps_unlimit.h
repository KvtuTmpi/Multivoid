// coop/gamefix/fps_unlimit.h -- the settings menu's FPS slider reaches higher and ends in "Unlimited" (Kam 12-12).
//
// The game's frame cap is one settings row, ui_settings_C's setting_FPS: a uicomp_settingsSlot_C of the int kind
// (variable 2, variableIndex 0) whose min_int and max_int, 0 and 120 in the designer, the slot's own `set` copies
// onto its slider. The row writes save_settings_C.fps; lib_C::setSettings applies it as "t.maxfps <fps>" (on Apply
// and at load) and the settings object's own savesettings keeps it in settings.sav. 0 is the engine's "no cap",
// the row's own description says so ("0 - unlimited FPS"). Nothing else caps the frame: the pak's DefaultEngine.ini
// leaves bSmoothFrameRate off and sets no FixedFrameRate, and GameUserSettings' FrameRateLimit is 0, which the game
// never applies. VSync is the player's own row (r.vsync) and is left alone.
//
// This lane raises the row's top to kMaxCap and puts one step above it that means no cap: the slider resting
// there writes fps 0 and the box reads "Unlimited", and a saved 0 opens with the thumb at that top. The slider's
// own floor goes to 1, so a drag never lands on the 0 that means the far end; a typed 0 still works (the row's
// min_int stays 0) and moves to the top. The value, its save and its apply stay the game's. Polled from the frame
// tail on the game thread, solo or in a session: a few field reads a frame, a call only on a change.
#pragma once

namespace coop::gamefix::fps_unlimit {

// One frame's look at the menu's FPS row. Game thread.
void Tick();

}  // namespace coop::gamefix::fps_unlimit
