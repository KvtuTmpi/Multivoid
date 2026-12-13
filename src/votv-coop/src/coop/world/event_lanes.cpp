// coop/world/event_lanes.cpp -- see coop/world/event_lanes.h.

#include "coop/world/event_lanes.h"

#include "coop/creatures/boar_sync.h"
#include "coop/dev/perf_probe.h"
#include "coop/interactables/atv_fleet.h"
#include "coop/interactables/radio_link_sync.h"
#include "coop/interactables/tv_link_sync.h"
#include "coop/net/build_share.h"
#include "coop/player/hero_passives.h"
#include "coop/player/hunger_share.h"
#include "coop/net/session.h"
#include "coop/props/fireext_thrust_sync.h"
#include "coop/props/starter_suitcase.h"
#include "coop/world/agrav_sync.h"
#include "coop/world/copy_graph_gate.h"
#include "coop/world/custom_content_force.h"
#include "coop/world/winter_water_thaw.h"
#include "coop/world/basalt_pillar.h"
#include "coop/world/easter_hunt.h"
#include "coop/world/evil_ending.h"
#include "coop/world/level_fixture_sync.h"
#include "coop/world/vending_sync.h"
#include "coop/world/door_jam_sync.h"
#include "coop/world/erie_sync.h"
#include "coop/world/event_world_sync.h"
#include "coop/world/obelisk_copy.h"
#include "coop/world/perfect_cell.h"
#include "coop/world/solto_sync.h"
#include "coop/world/trash_fling_sync.h"
#include "coop/world/vegeta_drop.h"
#include "coop/world/majin_buu.h"
#include "coop/world/teto_visit.h"
#include "coop/world/yamcha_visit.h"
#include "coop/world/flight23_entity.h"
#include "coop/world/roach_entity.h"
#include "coop/world/ls_entity.h"
#include "coop/player/link_ocarina.h"
#include "coop/player/jack_echo_shop.h"
#include "ue_wrap/core/walk_timer.h"  // per-sync [WALK-TIME] attribution (diagnostic)

namespace coop::event_lanes {

void Install(coop::net::Session& session) {
    coop::trash_fling_sync::Install(&session);  // the trash prank's fling: a post watch on the trasher
    coop::tv_link_sync::Install(&session);  // a web video on a television: watches on the set and its remote
    coop::radio_link_sync::Install(&session);  // a song on a music radio: watches on the radio and its interface
    coop::evil_ending::Install(&session);  // the Evil's ending, shown to every player
    coop::door_jam_sync::Install(&session);  // the jammed doors
    coop::erie_sync::Install(&session);  // the Erie plush: a client's hit on its copy asked of the host, the morph's achievement sent
    coop::vending_sync::Install(&session);  // the vending machines: a use asked of the host, its stock sent
    coop::level_fixture_sync::Install(&session);  // the church, the booth, the siren pole and the white door, where the host's stand
    coop::easter_hunt::Install(&session);  // the Easter hunt: the well, the bunny's talk and eggs, the host's for everyone
    coop::basalt_pillar::Install(&session);  // the Basalt Pillars: a client's dig asked of the host, each pillar's height sent
    coop::solto_sync::Install(&session);  // the Soltomia craft's start and leave, for a client's copy
    coop::perfect_cell::Install(&session);  // Perfect Cell's visit: a player's swing at him
    coop::vegeta_drop::Install(&session);  // Vegeta's weekly food drop for Goku
    coop::majin_buu::Install(&session);    // Majin Buu's visit: he eats the base's food
    coop::teto_visit::Install(&session);   // Kasane Teto's visit to Miku at the front door
    coop::yamcha_visit::Install(&session);   // Yamcha's night visit for Goku at the front door
    coop::flight23_entity::Install(&session);   // Flight23, the dancing night entity
    coop::roach_entity::Install(&session);      // the Big Roach, the dirt's own visitor
    coop::ls_entity::Install(&session);         // LIGHT SWITCH, the basement crate's menace
    coop::link_ocarina::Install(&session);  // Link's ocarina: a song asked of the host, its answer and heal
    coop::jack_echo_shop::Install(&session);  // Jack's ECHO shop: a buy asked of the host, its Moonshot and bots
    coop::event_world_sync::Install(&session);  // the lake, the ship tower, the radio-tower vanish, the red phone, the locker roll, the meat rain
}

void Tick(coop::net::Session& session, bool isHost) {
    coop::tv_link_sync::Tick();  // a link that waits for its set (returns at once when none does)
    coop::radio_link_sync::Tick();  // a track that waits for its radio, a catch-up seek (returns at once when none does)
    coop::evil_ending::Tick();  // HOST: its Evil's ending seen (one class lookup when none was ever minted); CLIENT: a held cue
    coop::easter_hunt::Tick();  // HOST: the bunny's state twice a second; CLIENT: a state waiting for its copy (returns at once when no bunny stands)
    coop::basalt_pillar::Tick();  // HOST: every two seconds, the pillars that rose; CLIENT: a height waiting for its copy
    coop::door_jam_sync::Tick();  // HOST: a door whose jam changed, once a second; CLIENT: a jam waiting for its door
    coop::erie_sync::Tick();  // HOST: a plush whose paper or pencil changed, once a second; CLIENT: a state waiting for its plush
    coop::vending_sync::Tick();  // HOST: each machine's stock once a second; CLIENT: a stock waiting for its machine
    coop::level_fixture_sync::Tick();  // HOST: a look at its fixtures once a second; CLIENT: a copy waiting to be unseen
    coop::solto_sync::Tick();  // a craft cue that waits for its copy (returns at once when none does)
    coop::event_world_sync::Tick();  // a cue that waits for its target on a client; the host's sound seam and a client's rain refusal armed
    coop::perfect_cell::Tick();  // Perfect Cell's visit: HOST the radio watch and his run; every peer its copy and the music
    coop::vegeta_drop::Tick();  // Vegeta's food drop: HOST the weekly watch and his run; every peer its copy and the lines
    coop::majin_buu::Tick();    // Majin Buu's visit: HOST the daily roll and his run; every peer its copy and the lines
    coop::teto_visit::Tick();   // Teto's visit: HOST the night roll and her run; every peer her copy, the lines and the song
    coop::yamcha_visit::Tick();   // Yamcha's visit: HOST the night roll and his run; every peer his copy, the lines, the wake-up
    coop::flight23_entity::Tick();   // Flight23: HOST the night roll and his hunt; every peer his copy, the song, the wake-up, the Kaboom
    coop::roach_entity::Tick();      // the Big Roach: HOST the dirt check and his visit; every peer his copy and sounds
    coop::ls_entity::Tick();         // LIGHT SWITCH: HOST her crate, nights and attack; every peer her copy, sounds, flashlight
    coop::hunger_share::Tick(&session);  // the host's hunger rule on this peer's own player, once a second
    coop::hero_passives::Tick(&session);  // the worn hero's debuff on this peer's own player (Miku's hum, Jack's sanity); Jack's sale watch
    coop::custom_content_force::Tick();  // the host's Custom Content switch on this peer's rules, once a second
    coop::winter_water_thaw::Tick();  // the host's winter water switch on this peer's world, once a second
    if (!isHost) return;
    namespace PP = coop::dev::perf_probe;
    { PP::Scope _s{PP::Bucket::Interactable}; ue_wrap::ScopedWalkTimer _w{"sync:trash_fling"}; coop::trash_fling_sync::Tick(&session); }  // the props the trash prank flung
    { PP::Scope _s{PP::Bucket::Interactable}; ue_wrap::ScopedWalkTimer _w{"sync:agrav"}; coop::agrav_sync::Tick(&session); }  // the props the anti-gravity event lifts
    { PP::Scope _s{PP::Bucket::Interactable}; ue_wrap::ScopedWalkTimer _w{"sync:boar"}; coop::boar_sync::Tick(&session); }  // the gray boars the gamemode lists
    coop::fireext_thrust_sync::Tick(&session);  // an extinguisher in runaway thrust (returns at once when none is)
    coop::starter_suitcase::Tick(&session);  // a first joiner's own suitcase (returns at once when none is owed)
    coop::atv_fleet::Tick(&session);  // a second ATV for a large session (one check every five seconds)
}

void OnDisconnect() {
    coop::agrav_sync::OnDisconnect();  // the lifted props it held
    coop::trash_fling_sync::OnDisconnect();  // the fling it had noted
    coop::boar_sync::OnDisconnect();  // the counts it logged
    coop::fireext_thrust_sync::OnDisconnect();  // the thrusting extinguishers it held
    coop::copy_graph_gate::OnDisconnect();  // what a client's copies were refused
    coop::obelisk_copy::OnDisconnect();  // the spawn hook disarmed
    coop::tv_link_sync::OnDisconnect();  // the parked links and each set's last address
    coop::radio_link_sync::OnDisconnect();  // the parked tracks and each radio's sequence number
    coop::evil_ending::OnDisconnect();  // an ending in progress here, and a held cue
    coop::easter_hunt::OnDisconnect();  // the bunny's state sent and waiting
    coop::basalt_pillar::OnDisconnect();  // the heights sent and the ones waiting
    coop::door_jam_sync::OnDisconnect();
    coop::erie_sync::OnDisconnect();
    coop::vending_sync::OnDisconnect();
    coop::level_fixture_sync::OnDisconnect();  // what the host named, and the stand-ins
    coop::solto_sync::OnDisconnect();  // a held craft cue and the sponge hook
    coop::perfect_cell::OnDisconnect();  // his copy, the music and the event state
    coop::vegeta_drop::OnDisconnect();  // Vegeta's copy and the visit
    coop::majin_buu::OnDisconnect();    // Buu's copy and the visit
    coop::teto_visit::OnDisconnect();   // Teto's copy and the visit
    coop::yamcha_visit::OnDisconnect();   // Yamcha's copy and the visit
    coop::flight23_entity::OnDisconnect();   // Flight23's copy and the hunt
    coop::roach_entity::OnDisconnect();      // the Big Roach's copy and visit
    coop::ls_entity::OnDisconnect();         // LIGHT SWITCH's copy
    coop::link_ocarina::OnDisconnect();  // the ocarina put away, the song cooldowns and the Song of Time history
    coop::jack_echo_shop::OnDisconnect();  // the ECHO closed, the pods and the Hyperion bots gone
    coop::event_world_sync::OnDisconnect();  // the held cues, the announced lockers and the two seams
    coop::starter_suitcase::OnDisconnect();  // the suitcases still owed
    coop::atv_fleet::OnDisconnect();  // the session's ATV check starts over
    coop::net::build_share::OnDisconnect();  // a build exchange in flight is over
    coop::hunger_share::OnDisconnect();  // this player's hunger rate is the game's again
    coop::hero_passives::OnDisconnect();  // and its sanity rate
    coop::custom_content_force::OnDisconnect();  // a Custom Content rule it turned on is off again
    coop::winter_water_thaw::OnDisconnect();  // the next tick judges the world afresh
}

}  // namespace coop::event_lanes
