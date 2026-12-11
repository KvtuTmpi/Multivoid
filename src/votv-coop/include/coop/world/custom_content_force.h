// coop/world/custom_content_force.h -- the host's switch that holds the world rule Custom Content on.
//
// While the rule is off the game's radio and television refuse a player's own files and web addresses
// ("Custom Content is disabled!"): lib_C::isCustom reads mainGameInstance.gameRules.customContent, the
// process copy of the rules. With `net.force_custom_content` on (the host's rule, replicated to every
// peer, so a client's own radio and the link lanes' checks pass too) each peer writes that byte on, once
// a second, so a world load that copies the save's rules back over it is undone within a second. Only
// the process copy is written: the game writes the save's copy (save_metadata_C.rules) from its rules
// panes and new-slot menu alone, never from gameRules, so a save keeps the rule as it was. Turning the
// switch off, or the session ending, puts the rule back off where this module turned it on.

#pragma once

namespace coop::custom_content_force {

// Each peer, once a second. Game thread.
void Tick();

// The session ended: a rule this module turned on is off again.
void OnDisconnect();

}  // namespace coop::custom_content_force
