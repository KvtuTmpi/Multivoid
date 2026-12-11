// coop/player/link_ocarina.h -- Link's Ocarina of Time (Kam 12-11), for the local player while they wear an
// oot_link_ skin (skins::HeroFamily "link").
//
//  - A locked slot the mod draws beside the game's toolbelt holds the ocarina: it is no game item, so it can't be
//    moved, dropped, sold, binned, saved or duped. It shows only while the skin is Link, goes the moment the player
//    swaps to another hero, and comes back on Link.
//  - Q takes the ocarina out (and puts it away; Esc puts it away too). While it is out the player stands still (the
//    walk speed is held at 0 in an updateSpeed post), OoT's note staff shows at the bottom of the screen, and
//    Space = A, Down = C-down, Right = C-right, Left = C-left, Up = C-up play the real OoT ocarina notes.
//  - The last six notes matching a song plays its fanfare and asks the host for the song's effect (link_ocarina_host),
//    which answers every peer; a refusal plays the error jingle and says why in the chat feed, an accepted song the
//    sparkle (and Saria's Song a short Lost Woods burst after its fanfare).
//  - Every sound is a hero_voice cue at Link's body, so the players nearby hear it.
// Link's bag (link_bag) and the Song of Time's prop history (link_time_rewind) are ticked from here.
// Game thread unless said otherwise.
#pragma once

#include <cstdint>
#include <string>

namespace coop::net { class Session; struct LinkOcarinaPayload; }

namespace coop::link_ocarina {

enum class Note : uint8_t { A = 0, CDown, CRight, CLeft, CUp, None = 0xFF };

bool IsLinkSkin(const std::string& skin);   // skins::HeroFamily(skin) == "link". Any thread.

void Install(coop::net::Session* s);   // the session (event_lanes::Install)
void Tick();                           // every frame (interactable_ticks)
void OnDisconnect();                   // the ocarina put away, the host's tables cleared

// The game window's messages (ui::imgui_overlay::HandleWindowMessage, before the chat hotkeys, only while no ImGui
// surface owns input): Q, and while the ocarina is out Esc, Space and the arrow keys. True = swallowed. The window
// thread: the presses are queued for Tick.
bool OnKey(unsigned msg, uintptr_t wParam, intptr_t lParam);

// A LinkOcarina message from the wire (event_dispatch_signal): a client's SongRequest on the host, the host's
// SongResult and Heal on a client. `senderSlot` the sender's peer slot.
void OnReliable(const coop::net::LinkOcarinaPayload& p, int senderSlot);
// The host's answer to a song, on the host itself (link_ocarina_host calls it beside the broadcast).
void OnResult(const coop::net::LinkOcarinaPayload& p);

// The HUD (ui/hud.cpp, render thread): what the slot and the staff show this frame. Any thread.
struct Hud {
    bool  slotShown = false;   // the locked slot (Link only)
    bool  playing = false;     // the ocarina is out: the staff is up
    Note  notes[8] = {Note::None, Note::None, Note::None, Note::None, Note::None, Note::None, Note::None, Note::None};
    int   count = 0;           // notes on the staff, oldest first
    float flash = 0.f;         // 1..0 while a matched song's notes flash
    int   song = -1;           // the matched song (kLinkSong*) while its name shows, else -1
};
Hud GetHud();
const char* SongName(int song);   // "Sun's Song", ...; "" out of range

// The folder that holds the staff's pictures (LogicMods\<dir>\link_ocarina\), "" when none was found. Any thread.
std::wstring UiDir();

}  // namespace coop::link_ocarina
