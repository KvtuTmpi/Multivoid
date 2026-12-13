// coop/interactables/radio_songs.h -- the pack's songs put where the game's music radio finds them.
//
// The game's music radio (prop_radio_internet_C) lists every .mp3 in <asset folder>\radio when a world starts
// (maingamemode_C.import_radio) and plays one through UMediaPlayer::OpenFile; next, random, shuffle and repeat work
// on those files alone. The friend pack ships its songs in Content\Paks\LogicMods\multivoid\radio_music\ (any
// LogicMods subfolder's radio_music\ is read, the managed lane's included). At boot each one is copied into the
// game's radio folder when it is not there or, when it is one of ours, its size changed: nothing there is ever
// deleted or overwritten that this mod did not put there, and online.txt is never touched. The names this mod put
// there are kept in that folder's multivoid_radio_songs.txt, so they can be updated, and removed by hand. When a
// world started before the copy was done (or uses its own asset folder), the gamemode's list is rebuilt, at most once
// a world and only when a copy wrote a file since the last rebuild.
// The walkie talkie never opens the radio's list, so it never plays them. `radio_links=0` turns the copy off.
// Every radio (music, ATV, walkie) shares one media player and Closes it in its ReceiveBeginPlay: Tick also watches
// that BeginPlay so a radio beginning play mid-song (a spawn, a peer's copy) no longer cuts the song on another.
// Game thread, except where said.

#pragma once

#include <string>
#include <vector>

namespace coop::radio_songs {

// The copy at first call, on a worker thread; the list rebuild once a world is up. Cheap when done. Game thread.
void Tick();

// A track file name another peer may send (and this peer may open): ASCII, no folder, no path characters, ending
// in ".mp3", at most coop::net::kRadioLinkMax characters. Any thread.
bool ValidName(const std::wstring& name);

// The full path, in the form the game's own list uses (forward slashes), of the track `name` in this peer's
// radio folder, or empty when it is not there or the name is not valid.
std::wstring PathOf(const std::wstring& name);

// The .mp3 file names in this peer's radio folder, sorted without case: the local list the game's radio steps
// through.
std::vector<std::wstring> List();

// The pack's songs alone (the names in the radio folder's multivoid_radio_songs.txt that are there), sorted without
// case: what a radio's next track is picked from when every peer must have it. Reads the folder.
std::vector<std::wstring> PackList();

}  // namespace coop::radio_songs
