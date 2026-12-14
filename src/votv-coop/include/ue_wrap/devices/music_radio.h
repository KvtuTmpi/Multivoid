// ue_wrap/devices/music_radio.h -- the game's music radio (prop_radio_internet_C): the engine-wrapper layer. No
// network or coop state.
//
// The radio plays through its own UMediaPlayer (`mediaPlayer`, bound to its MediaSoundComponent) and opens a
// track through its own openLink, the television's struct_tv {name, link, isUrl}: a web address (OpenUrl) or a
// file of the custom-content folder (OpenFile). The list its interface (ui_radioInterface_C, the gamemode's
// `onlineRadio`) shows is the gamemode's `radiolinks`, which import_radio fills from every .mp3 in
// <asset folder>\radio and from that folder's online.txt. When a local track ends, the radio's `fin` picks the next
// one by its `playmode` (0 repeat, 1 next, 2 random, 3 shuffle) and plays it through the interface's radio -- the
// one this peer opened last, not necessarily the one that ended. openLink does nothing while the game's Custom
// Content setting is off. The player verbs (play, pause, seek, time) are ue_wrap/devices/tv's, which read the
// object's `MediaPlayer` member. The walkie talkie is this class under another prop name; telling the two apart is
// the coop layer's (coop/items/radio_item). Game thread only.

#pragma once

#include <string>
#include <vector>

namespace ue_wrap::music_radio {

// `obj` is a live prop_radio_internet_C or a child of it.
bool IsRadio(void* obj);

// The radios of the current world (walkies included).
std::vector<void*> FindAll();

// The radio an interface (ui_radioInterface_C) serves, or null.
void* RemoteRadio(void* ui);

// The radio the gamemode's own radio interface serves now (the one this peer opened last), or null.
void* InterfaceRadio();

// The radio's play mode (enum_playlist: 0 repeat, 1 next, 2 random, 3 shuffle), or -1 when unreadable.
int PlayMode(void* radio);

// The game's asset folder as lib_C.getAssetFolder names it: the gamemode's `assetFolder` when it is set, else
// C:\Users\<user>\AppData\Local\VotV\Assets. No trailing slash. Game thread (it reads the gamemode).
std::wstring AssetFolder();

// The default of the above, with no gamemode: the folder the game uses unless a world sets its own. Empty when
// the user name cannot be read and %LOCALAPPDATA% is unset. Any thread.
std::wstring DefaultAssetFolder();

// The gamemode's own import_radio: the radio list rebuilt from the asset folder. False with no gamemode or when
// the call does not run.
bool ImportRadio();

// The radio's `mediaPlayer` member, or null. Every radio (the music radio, the ATV's, the walkie) holds the one
// shared /Game/test/mediaPlayer_radio there, and its ReceiveBeginPlay binds its MediaSound to it, then Closes it.
void* Player(void* radio);

// Write the radio's `mediaPlayer` member raw (null allowed). False when the member is not found.
bool SetPlayerMember(void* radio, void* player);

// The radio's MediaSound component handed `player` (MediaSoundComponent::SetMediaPlayer), as its BeginPlay does.
bool BindSound(void* radio, void* player);

// The radio's MediaSound let go of the shared player and switched off (SetMediaPlayer(None), Deactivate), so it never
// adds itself as the player's audio sink. The player feeds one sink: the last radio sound to bind takes the music from
// every other radio (the walkie in a hand did, and the music fell silent when it left the hand). False when the
// component or its verbs are not found.
bool UnbindSound(void* radio);

}  // namespace ue_wrap::music_radio
