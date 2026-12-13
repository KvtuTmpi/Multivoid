// coop/world/hyperion_bots.cpp -- see coop/world/hyperion_bots.h.
//
// Reused (template rule): majin_buu (the host's brain and ~10 Hz pose stream, every peer's eased copy, the NavMesh walk
// via engine_nav's FindNavPath with ProjectToNav retries, the footstep contacts of the walk clip on a hero_voice world
// channel, the BUU_* chatter rows played with ChatLoad / ChatPlayAt and subtitled near, BashDoors' door_C list and
// door::CallDoorOpen, the connect replay and the host keeping its event when the last client leaves),
// link_ocarina_host (a slot's body on the host), vegeta_drop's walk-around-the-base waypoints; the Omega Kerfur's
// hold-E radial and its Follow / Idle / Patrol options (VotV's enum, kerfur_command's host-judged relay: any player in
// reach), visitor_body's capsule (Cell, Buu), story_reactions' no-overlap line queue (the Jigsaw rule) and story_once.

#include "coop/world/hyperion_bots.h"

#include "coop/comms/chat_feed.h"
#include "coop/input/input_owner.h"
#include "coop/items/clapfold_item.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/hero_chatter.h"
#include "coop/player/hero_passives.h"
#include "coop/player/jack_calls.h"
#include "coop/player/hero_voice.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/world/jack_actors.h"
#include "coop/world/moonshot.h"
#include "coop/world/story_once.h"
#include "coop/world/story_reactions.h"
#include "coop/world/explosion_sync.h"
#include "coop/world/visitor_body.h"
#include "coop/props/prop_hold.h"
#include "coop/props/prop_key_index.h"
#include "coop/props/remote_prop.h"
#include "ue_wrap/actors/container_inventory.h"
#include "ue_wrap/actors/inventory_item.h"
#include "ue_wrap/actors/prop.h"
#include "ue_wrap/actors/save_record.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/world/world_singleton.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/devices/door.h"
#include "ue_wrap/devices/generator.h"
#include "ue_wrap/devices/lightswitch.h"
#include "ue_wrap/devices/power_control.h"
#include "ue_wrap/devices/serverbox.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_component.h"
#include "ue_wrap/engine/engine_mainplayer.h"
#include "ue_wrap/engine/engine_nav.h"
#include "ue_wrap/engine/scs_rig.h"
#include "ue_wrap/world/daynightcycle.h"
#include "ue_wrap/world/explosion.h"
#include "ue_wrap/world/votv_lib.h"
#include "ue_wrap/engine/engine_pawn.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <random>
#include <string>
#include <vector>

namespace coop::hyperion_bots {
namespace {

namespace N = coop::net;
namespace R = ue_wrap::reflection;
namespace E = ue_wrap::engine;
namespace HV = coop::hero_voice;
namespace JA = coop::jack_actors;
using ue_wrap::FVector;

// ---- the copies ----
constexpr const wchar_t* kDir = L"/Game/Mods/VOTVCoop/jack/";
constexpr float kYawOffset = 0.f;   // BL2's rips face +X
struct ClipDef { const wchar_t* name; bool loop; float seconds; };
// Loader: A_Loader_<name> (jack_shop's build_jack.py picks from BL2's Base_BattleDroid).
// Jack's hunter EXP-Loader (12-12) adds A_LoaderEXP_<name> (build_jack.py JK_CHAR=LoaderEXP, on SK_Loader's skeleton):
// Run_F, sprint_F, Signal_Suicide (BL2's Anim_LoaderEXP_SelfDestructLegs: its wind-up, played at 0.75), HardFlinch_L_var1,
// cringe_Suicide (the shake before the blast).
enum : uint8_t { kLIdle = 0, kLWalk, kLTurnL, kLTurnR, kLSignal, kLDeath, kLUnbox,
                 kLRun, kLSprint, kLSuicide, kLFlinch, kLShake, kLClips };
constexpr uint8_t kLFirstExp = kLRun;   // from here on: A_LoaderEXP_<name>
constexpr ClipDef kLoaderClips[kLClips] = {
    {L"Idle", true, 2.0f}, {L"Walk", true, 1.9667f}, {L"TurnL", false, 2.0f}, {L"TurnR", false, 2.0f},
    {L"Signal", true, 1.5667f}, {L"Death", false, 0.6333f}, {L"Unbox", false, 3.3667f},
    {L"Run", true, 1.3f}, {L"Sprint", true, 0.7f}, {L"Suicide", false, 1.1f}, {L"Flinch", false, 1.0f}, {L"Shake", true, 4.0667f}};
// An EXP clip missing from an older jack.pak: the shop Loader's nearest one instead.
constexpr uint8_t kLExpFallback[kLClips] = {kLIdle, kLWalk, kLTurnL, kLTurnR, kLSignal, kLDeath, kLUnbox,
                                            kLWalk, kLWalk, kLSignal, kLIdle, kLSignal};
// The CL4P unit: A_Claptrap_<name> (Anim_Claptrap_Pruned; a generic CL4P, Kam 12-11, not BL2's Claptrap).
// Fold / Folded / Unfold (12-12, Kam: "turns into a box"): BL2's idle_shutdown_start / _loop / _stop (Anim_Claptrap,
// Cove_Dynamic.upk; build_jack.py JK_CHAR=ClapFold): arms, antenna and eye shutter in, the body down onto the wheel.
enum : uint8_t { kCIdle = 0, kCMove, kCRotate, kCDance, kCStumped, kCPanic, kCFold, kCFolded, kCUnfold, kCClips };
constexpr ClipDef kClapClips[kCClips] = {
    {L"Idle", true, 2.0f}, {L"Move", true, 2.0f}, {L"Rotate", false, 0.6667f}, {L"Dance", false, 4.5667f},
    {L"Stumped", false, 2.8f}, {L"Panic", false, 5.0f}, {L"Fold", false, 0.9f}, {L"Folded", true, 0.1667f},
    {L"Unfold", false, 3.5f}};

// ---- the CL4P unit's box (12-12, Kam: "make clappy pickupable when turned off ... a physics object") ----
// Folded, the unit IS an item of his own (12-13, Kam: "I mean it really says hes a cube"): the "clapfold" prop
// (coop/items/clapfold_item: a copy of the cube's list_props row wearing jack.pak's SM_ClapFold, the folded pose baked
// with its origin at the feet, named "CL4P unit", his own icon and a pack-sized volume), spawned through the gamemode's
// own spawn verb on the host, so the game's own grab, hand, pack and save carry it and the mod's prop sync (birth, hold
// stream, release, destroy, join snapshot) shows it carried everywhere. The prop is drawn as itself at scale 1; the
// skeletal copy plays Fold and Unfold and hides while the prop shows him. Fallback (the row refused, or a peer whose
// jack.pak lacks the mesh): the old way, a cube hidden and scaled to the folded block with the copy drawn on it; a
// saved 17d4d1f cube is still adopted, and the host swaps it for a clapfold. Pose while folded: x, y, z / yaw the folded unit's feet and facing, `price` its pitch and roll
// (int16 hundredths of a degree, high / low), `seq` 1 = the host asks whoever carries it to let go (Turn On).
// The cube IS him (Kam 12-12: "He gives infinite cubes" -- no spare box is ever made): pocketed it is him in that
// pack, dropped it is him again, and it keeps its prop key all the way (a pack's or a container's entry carries it,
// and a drop's spawn takes it back). Pose while folded also: `eventMs` the key's hash (a pack's cube is found by it),
// `seq` bit 2 = in a pack or a container (the folded copy hidden), `result` whose pack (kInChest: a container).
// Every CL4P Pose: `seq` bit 4 = a generator is broken (Fix Power lit in the radial).
// Every CL4P Pose since 12-13 (the radial's grey-outs, CantDo): `seq` bit 8 = the bits below are sent (an older host's
// Pose greys nothing new), bit 16 a signal server is broken, bit 64 busy (a dance / unfold clip, or working a fix);
// bits 32 and 128 unused (Patrol falls back to Follow and Unfold to the box's own spot, so neither is ever
// impossible); bits 8..15 the slot he follows / patrols round, bits 16..23 the slot carrying his box (0xFF none).
// The host reads them ~2 Hz.
constexpr uint32_t kAvSent = 8u, kAvServers = 16u, kAvBusy = 64u;
constexpr int64_t kAvailMs = 500;                          // HOST: the per-unit grey-out bits re-read this often
constexpr const wchar_t* kFoldRow = L"clapfold";           // the CL4P item's own row (clapfold_item)
constexpr const wchar_t* kCubeRow = L"cube";               // the fallback / a 17d4d1f save's hidden scaled cube
constexpr float kBoxX = 64.f, kBoxY = 52.f, kBoxZ = 84.f;   // its block, a little inside the folded mesh (67 x 56 x 88)
constexpr float kFoldCx = -2.f, kFoldCz = 44.f;            // the folded mesh's middle over its feet (mesh space, cm)
constexpr int64_t kBoxRetryMs = 2000;                      // the FIRST cube did not spawn: tried again (never a second one)
constexpr int64_t kDropWaitMs = 4000;                      // Turn On while carried: the hand has this long to let go
constexpr int64_t kBoxLookMs = 400;                        // CLIENT: the mirror cube looked for this often
constexpr float kBoxFindCm = 250.f;
constexpr int64_t kAdoptAfterMs = 15000;                   // HOST: a loaded world's leftover CL4P cubes, looked for once
constexpr uint8_t kNoPack = 0xFF, kInChest = 0xFE;         // whose pack holds the cube: none known / a container
constexpr int64_t kAwayCheckMs = 1000;                     // HOST: the cube out of the world -- where it is, this often
constexpr int64_t kClaimFreshMs = 3000;                    // HOST: a client's "it is in my pack" holds this long
constexpr int64_t kLostMs = 8000;                          // HOST: nowhere (no world, pack, container) this long: lost
constexpr int64_t kPackSweepMs = 1000;                     // every peer: its own pack looked through for the cube
constexpr int64_t kDropFindMs = 6000;                      // HOST: a carrier's keyless drop is looked for this long
constexpr float kDropFindCm = 400.f;

// ---- the sounds (bl2_loader.<kind><N>.wav: jack_shop/scripts/make_jack_clips.py) ----
constexpr const char* kSfx = "bl2_loader";
constexpr int kClapChannel = 10, kStepChannel = 11, kVoiceChannel = 12, kWheelChannel = 13;   // hero_voice world channels
// The CL4P unit's mechanical sounds (Kam 12-11: wheel, servo; never BL2 Claptrap's voice): bl2_clap.<kind><N>.wav from
// BL2's own Claptrap run foley (jack_shop/scripts/make_clap_clips.py): ssjloop1 the wheel loop, rage1 the roll's start,
// burst1 its stop. The loop plays on the nearest rolling unit only (one channel), low and placed.
constexpr const char* kClapSfx = "bl2_clap";
constexpr float kWheelGain = 0.22f, kWheelRangeCm = 1500.f, kWheelHearCm = 2000.f, kClapRollGain = 0.3f;
enum : uint8_t { kCueNone = 0, kCueServoUp, kCueServoDown, kCueBark, kCueSignal, kCueDigi, kCueReply, kCueAck, kCueWarn,
                 kCueWork, kCueExpSpawn, kCueExpSpot, kCueExpArm, kCueExpCount, kCueExpPre, kCueExpHurt, kCueExpDie };
// The hunter EXP-Loader's own sounds (12-12): bl2_exp.<kind><N>.wav, BL2's EXP-Loader banks (jack_shop/scripts/
// make_exp_clips.py): intro spawn bark (Start_Aggro), wake spotting bark (vox_aggro), rage the wind-up (Suicide_Start),
// ssjloop the beeping countdown (Suicide_Loop), hum the countdown bark ("Firing in three, two, one" / "Target death
// imminent"), rumble the last second (Suicide_PreCharge), burst the blast (Suicide_Explode), powerdown its tail
// (Mon_Loader_Explosion), swhit a hit (EXP pain), swgrunt killed (react_death). All placed, the mod effects level.
constexpr const char* kExpSfx = "bl2_exp";
constexpr float kExpBarkGain = 1.0f, kExpBeepGain = 0.75f, kExpBlastGain = 1.0f;
constexpr float kExpBarkRangeCm = 4000.f, kExpBeepRangeCm = 3000.f, kExpBlastRangeCm = 9000.f;
// Kam 12-11: "light response from the Loader if Jack talks to it nearby" and "ALWAYS makes a sound when its 10 secs from
// leaving" (jack_shop/scripts/make_loader_extra.py): bl2_loader.wake<N> replies (BL2's idle Loader chatter, no threat
// lines), glowon<N> command acknowledges (eye power-up beeps: Patrol 1, Follow 2, Stay 3), hum<N> the leave warning
// (a siege charge-up), loud and far.
constexpr float kReplyGain = 0.9f, kAckGain = 0.8f, kWarnGain = 1.0f, kWarnRangeCm = 6000.f;
constexpr float kReplyNearCm = 1500.f;       // Jack within this of his Loader: it answers
constexpr int64_t kReplyMinMs = 800, kReplyMaxMs = 1500, kReplyLenMs = 1600;
constexpr int64_t kWarnBeforeMs = 10000;     // the warning, this long before the Loader's time runs out
constexpr int64_t kWarnHoldMs = 3000;        // no other Loader sound may cut it
constexpr float kStepGain = 0.45f, kServoGain = 0.5f, kBarkGain = 0.9f, kClapServoGain = 0.3f;
constexpr float kSfxRangeCm = 2500.f;
constexpr float kStepContact[] = {0.12f, 0.62f};   // GUESS: Patrol_Walk_F's two foot falls, as a fraction of the clip
constexpr float kStepMinMoveCm = 10.f;

// ---- CL4P-TP's brain ----
constexpr float kClapFollowCm = 320.f;      // further than this from its buyer: it rolls after him
constexpr float kClapStopCm = 220.f;
constexpr float kClapBehindCm = 180.f;
constexpr float kClapSpeed = 300.f, kClapRunSpeed = 520.f, kClapRunCm = 900.f;   // cm/s
constexpr float kClapTeleportCm = 3500.f;   // left this far behind (or a floor apart): it digistructs beside him
// Kam 12-11 ("uses instant transmission to follow me"): a digistruct back only when left more than kCatchUpCm behind for
// kCatchUpFarMs, or with no NavMesh path for kCatchUpNoPathMs, and at most once per kCatchUpGapMs.
constexpr float kCatchUpCm = 4000.f;
constexpr int64_t kCatchUpFarMs = 8000, kCatchUpNoPathMs = 5000, kCatchUpGapMs = 30000;
// The movement guards (Kam 12-11: "flew 1000mph into the sky"): a step may change the feet's height by at most this,
// must land on ground and on the NavMesh, or it is refused.
constexpr float kMaxStepZCm = 45.f;
constexpr float kPinCm = 60.f;              // every tick, any mode: the feet held to the ground within this
constexpr float kTaskRangeCm = 8000.f;      // a task target further than this from the bot: not taken
constexpr float kDoorReachCm = 220.f;
constexpr int64_t kDoorLookMs = 400;
constexpr int64_t kIdleLineMinMs = 180000, kIdleLineMaxMs = 330000;   // "every few minutes while following"
constexpr int64_t kDoorLineGapMs = 30000;
constexpr int64_t kOwnerGoneMs = 60000;     // its buyer gone (left or down) this long: the unit says bye and leaves

// ---- the lines (Fish project "Hero: Jack" -> chatter.tsv) ----
const char* const kScenes[] = {"HJ_LOADER_FIRST",   "HJ_LOADER_CALL",       "HJ_LOADER_LAND",     "HJ_LOADER_GONE",
                               "HJ_LOADER_CMD_PATROL", "HJ_LOADER_CMD_FOLLOW", "HJ_LOADER_CMD_STAY", "HJ_CLAP_FIRST",
                               "HJ_CLAP_CALL",      "HJ_CLAP_LAND",         "HJ_CLAP_IDLE",       "HJ_CLAP_CMD_FOLLOW",
                               "HJ_CLAP_CMD_STAY",  "HJ_CLAP_DOOR",         "HJ_CLAP_BYE",        "HJ_CLAP_REPAIR_START",
                               "HJ_CLAP_REPAIR_DONE", "HJ_CLAP_ORDER_GOOD",   "HJ_CLAP_ORDER_BAD",  "HJ_CLAP_WANDER_BACK",
                               // the Omega's actions (Kam 12-12, Fish project "Hero: Jack 2")
                               "HJ_CLAP_CMD_PATROL", "HJ_CLAP_SERVERS_START", "HJ_CLAP_SERVERS_DONE", "HJ_CLAP_TRANSF_START",
                               "HJ_CLAP_TRANSF_DONE", "HJ_CLAP_OFF",          "HJ_CLAP_ON",         "HJ_CLAP_WANDER_OFF"};
enum : uint8_t {
    kSLFirst = 0, kSLCall, kSLLand, kSLGone, kSLPatrol, kSLFollow, kSLStay,
    kSCFirst, kSCCall, kSCLand, kSCIdle, kSCFollow, kSCStay, kSCDoor, kSCBye, kSCRepairStart, kSCRepairDone,
    kSCOrderGood, kSCOrderBad, kSCWanderBack,
    kSCPatrol, kSCServersStart, kSCServersDone, kSCTransfStart, kSCTransfDone, kSCOff, kSCOn, kSCWanderOff, kSceneCount
};
constexpr float kHearCm = 3000.f;           // hero_chatter's: a subtitle within 30 m of the speaker
constexpr int64_t kLineGapMinMs = 600, kLineGapMaxMs = 1000;   // story_reactions' gap after a line
constexpr int64_t kLineMaxWaitMs = 30000;   // a line that must play (Kam 12-12: "need to que"): held up to this, then dropped
constexpr int64_t kChatWaitMs = 8000;       // a casual line (a door, an idle exchange): dropped sooner
constexpr float   kSelfLineGain    = 0.8f;      // the speaker's own line on his machine: hero chatter's own level
constexpr int64_t kCmdWaitMs = 4000;        // a Follow / Stay / Patrol line
constexpr int kCmdLinePct = 40;             // Kam 12-12: "its okay if Follow and Stay are like 40% chance to make a sound"
constexpr int64_t kRantLeadMs = 500;        // BAD: it drives off this long after its rant begins
constexpr int kLineMinMs = 1200;            // a row with no length

// ---- the menu (the Omega Kerfur's hold-E radial) ----
constexpr float kUseReachCm = 350.f;        // the camera to the bot, along the crosshair
constexpr float kCmdReachCm = 600.f;        // HOST: the commander's body to the bot
constexpr float kPickDeadDeg = 2.5f, kPickMaxDeg = 10.f;   // the radial's pick: mouse-look degrees from the centre

// ---- the lamps (visitor_light's night rule + scs_rig's glow light), Hyperion yellow-white, faded ----
constexpr uint32_t kLampColor = 0xFFFFECB0u;   // A, R, G, B bytes high to low (scs_rig's B,G,R,A in memory)
constexpr float kLoaderLamp = 3200.f, kLoaderLampRadius = 900.f, kLoaderLampZ = 185.f, kLoaderLampAhead = 55.f;
constexpr float kClapLamp = 2000.f, kClapLampRadius = 550.f, kClapLampZ = 115.f, kClapLampAhead = 35.f;
constexpr int32_t kNightFromHour = 19, kNightUntilHour = 7;   // visitor_light's
constexpr float kLampFadeS = 1.5f;

// ---- the base keeping (the Loader on Patrol) and the repairs (the CL4P unit) ----
constexpr float kTaskSpeed = 90.f, kTaskCarefulSpeed = 60.f;   // cm/s: slow, slower near doors and steps
constexpr float kCarefulDoorCm = 300.f, kCarefulStepCm = 25.f;
constexpr float kTaskReachCm = 160.f;        // its middle this near the switch / lever / button: it presses
constexpr int64_t kTaskGiveUpMs = 20000;     // not there in this long: skipped
constexpr int64_t kSkipMs = 300000;          // a skipped target, left this long
constexpr int64_t kPlayerOffMs = 600000;     // a switch a player turned off after the Loader lit it, left this long
constexpr int64_t kKeepLookMs = 2000;
constexpr int64_t kPressMs = 1600;           // the Loader's signal while it presses
constexpr int64_t kRepairWorkMs = 4500;      // the CL4P unit's work at a generator
constexpr int64_t kRepairClankMs = 700;
constexpr float kBaseSlackCm = 300.f;        // a switch inside the base's boxes, with this slack
enum : uint8_t { kTaskNone = 0, kTaskSwitch, kTaskBreaker, kTaskGen, kTaskServer };
bool ClapWork(uint8_t task) { return task == kTaskGen || task == kTaskServer; }   // the CL4P unit's fiddle and clanks
constexpr int kMaxOpts = 10;                 // the radial's slices at most (MenuHud's)
constexpr float kClapRingCm = 700.f;         // the CL4P unit's patrol: a ring round the player who asked (the Omega's)
constexpr int64_t kPatMs = 2200;             // its pat: a happy wiggle this long

// ---- the CL4P unit's confusion (Kam 12-11: "50% chance to get confused ... drives off for 3 mins to lolly gag") ----
constexpr int kConfusePct = 50;
constexpr int64_t kWanderMs = 180000;
constexpr float kWanderMinCm = 1500.f, kWanderMaxCm = 4000.f;
constexpr int64_t kWanderLegMs = 15000;      // a spot not reached in this long: another one
constexpr float kWanderSpeed = 380.f;
constexpr float kWobbleDeg = 18.f;           // its weave while it rolls
constexpr float kSpinDegS = 540.f;
constexpr float kBackCm = 400.f;             // home: this near its buyer

// ---- the hitboxes (visitor_body), from the meshes' bounds (SK_Loader 209 cm tall, SK_Claptrap 156 cm) ----
constexpr float kLoaderRadiusCm = 55.f, kLoaderHalfCm = 105.f;   // GUESS radius: BL2's Loader body is ~1.1 m across
constexpr float kClapRadiusCm = 40.f, kClapHalfCm = 78.f;

// ---- the Loader's brain ----
constexpr float kLoaderSpeed = 120.f;       // GUESS: cm/s for Patrol_Walk_F at rate 1
constexpr float kLoaderFollowSpeed = 200.f; // following: it keeps up with a walk
constexpr float kLoaderTurnDegS = 55.f;     // Patrol_Turn_*_90 turns 90 degrees in its 2 s
constexpr float kLoaderTurnStartDeg = 50.f; // a corner sharper than this: it stops and turns in place
constexpr int64_t kPauseMinMs = 2000, kPauseMaxMs = 4500;
constexpr int kSignalPct = 30;              // of the pauses, this many are BL2's system-link signal
constexpr int64_t kSignalMs = 3133;         // two Signal loops
constexpr int64_t kBarkMinMs = 50000, kBarkMaxMs = 100000;
constexpr int64_t kServoMinMs = 7000, kServoMaxMs = 15000;
// The base (majin_buu's boxes: the lobby + corridor, the signal room), its perimeter kRingOutCm out.
constexpr float kBaseX0 = -1380.f, kBaseX1 = 460.f, kBaseY0 = 420.f, kBaseY1 = 2300.f, kBaseZ = 6245.f;
constexpr float kRingOutCm = 700.f;
constexpr float kNearBaseCm = 6000.f;       // a pod further from the base than this: the Loader rings its pod
constexpr float kPodRingCm = 900.f;

// ---- the hunter EXP-Loader (Kam 12-12, "Real Jack calls Tim": a missed call; jack_calls) ----
constexpr float kHuntSpeed = 340.f;          // GUESS: cm/s, a jog -- Tim outruns it sprinting
constexpr float kHuntWalkRate = 2.4f;        // its Walk clip's rate at that speed (Patrol_Walk_F is ~120 cm/s at 1)
constexpr float kHuntBlastCm = 230.f;        // armed, its feet this near his: it stops sprinting, shakes and blows
constexpr int   kHuntHp = 5;                 // left clicks on it in reach (any player)
constexpr int64_t kHuntMaxMs = 150000;       // not at him in this long: it digistructs away (he lived: DEAD)
constexpr float kHuntMinCm = 4000.f, kHuntMaxCm = 6000.f;   // its pod lands this far from him (Kam: 40-60 m)
constexpr float kHuntBlastDamage = 70.f, kHuntBlastRadius = 500.f, kHuntBlastForce = 9000.f;   // GUESS: explosion_C's
constexpr int64_t kHuntDieMs = 650;          // killed: its Death clip, then a blast without damage
constexpr int64_t kHitGapMs = 350;           // one hit per swing
constexpr float kHuntCatchCm = 1500.f;       // stuck: it digistructs this far from him
constexpr int64_t kHuntStuckMs = 6000, kHuntCatchGapMs = 20000;
constexpr int64_t kHuntNoTargetMs = 60000;   // its target gone this long: it leaves
// 12-12 (Kam: "the EXP loader sounds, model and animations from BL2"): BL2's EXP self-destruct. Within kHuntArmCm it stops
// for its wind-up (Signal_Suicide at 0.75, Suicide_Start, the beeping starts), barks the countdown and sprints at him;
// on him (kHuntBlastCm) or after kHuntDashMs it shakes with the PreCharge and goes off kHuntPreMs later. The blast is the
// old one (kHuntBlast*): WIN when he is inside kHuntBlastRadius as it goes off. Killed while armed: harmless, as before.
constexpr float kHuntArmCm = 400.f;          // the 12-12 ask: "within ~4 m"
constexpr float kHuntRunRate = 1.0f;         // GUESS: Run_F's rate at kHuntSpeed
constexpr float kHuntNearCm = 1000.f;        // closer than this: it stalks at a walk
constexpr float kHuntNearSpeed = 240.f, kHuntNearRate = 2.0f;   // GUESS: Patrol_Walk_F is ~120 cm/s at 1
constexpr float kHuntSuicideRate = 0.75f;    // BL2's Anim_LoaderEXP_SelfDestructLegs PlayRate
constexpr int64_t kHuntWindMs = 1467;        // Signal_Suicide's 1.1 s at 0.75
constexpr int64_t kHuntCountMs = 2350;       // the countdown bark, once Suicide_Start (2.35 s) is over
constexpr int64_t kHuntDashMs = 3000;        // the armed sprint at most this long
constexpr int64_t kHuntPreMs = 1300;         // Suicide_PreCharge's peak, then the blast
constexpr int64_t kHuntFlinchMs = 600;       // a hit: HardFlinch, standing this long (not while armed)
constexpr float kHuntSpotCm = 2500.f, kHuntLoseCm = 4500.f;   // the spotting bark: in sight this near; again once lost
constexpr float kFuseLamp = 2600.f, kFuseLampRadius = 700.f, kFuseLampZ = 175.f, kFuseLampAhead = 45.f;
constexpr uint32_t kFuseLampColor = 0xFFFF2A10u;   // A, R, G, B: the EXP's red eye glow (Switch_EyeGlow) while armed
constexpr float kFusePulseHz = 2.8f;         // Suicide_Loop's beeps a second

// ---- the wire ----
constexpr int64_t kPoseEveryMs = 100;
constexpr float kSnapCm = 600.f;            // a client's copy this far off: placed, not eased

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::mt19937 g_rng{std::random_device{}()};
int64_t Roll(int64_t lo, int64_t hi) { return lo + static_cast<int64_t>(g_rng() % static_cast<uint32_t>(hi - lo + 1)); }

float Dist2D(const FVector& a, const FVector& b) { return std::hypot(a.X - b.X, a.Y - b.Y); }
float YawTo(const FVector& a, const FVector& b) { return std::atan2(b.Y - a.Y, b.X - a.X) * 180.f / 3.14159265f; }
float WrapDeg(float d) {
    while (d > 180.f) d -= 360.f;
    while (d < -180.f) d += 360.f;
    return d;
}
FVector Fwd(float yawDeg) {
    const float r = yawDeg * 3.14159265f / 180.f;
    return FVector{std::cos(r), std::sin(r), 0.f};
}

std::atomic<N::Session*> g_session{nullptr};
N::Session* Sess() { return g_session.load(std::memory_order_acquire); }
bool IsHost() {
    N::Session* s = Sess();
    return !s || !s->running() || s->role() == N::Role::Host;
}

struct Nav {
    std::vector<FVector> pts;
    size_t idx = 1;
    FVector goal{};
    int64_t at = 0;
    bool ok = false;
};

struct Bot {
    uint32_t id = 0;
    uint8_t item = 0;
    uint8_t owner = 0;
    int64_t t0 = 0;            // the pod's fall began (local clock)
    FVector land{};            // the pod's place and facing
    float landYaw = 0.f;
    bool revealed = false;
    FVector pos{};             // HOST: its place; CLIENT: the shown place
    float yaw = 0.f;
    FVector target{};          // CLIENT: the host's newest pose
    float targetYaw = 0.f;
    uint8_t clip = 0;
    int64_t clipAt = 0;        // the clip began (local clock)
    uint8_t cue = 0, cueArg = 0;
    uint32_t cueSeq = 0, cueSeqPlayed = 0;
    int64_t dieAt = 0;         // HOST: 0 never
    JA::Actor copy;
    bool spawnTried = false;
    coop::visitor_body::Body body;   // the hitbox
    uint8_t mode = 0;          // kJackCmd* (every peer: from the pose)
    uint8_t leader = 0;        // HOST: who it follows (its buyer, or whoever said Follow)
    int64_t ownerGoneAt = 0;   // HOST: its buyer has been missing since
    bool wasRolling = false;   // every peer: the CL4P unit's roll start / stop sounds
    // HOST brain
    Nav nav;
    bool walking = false;
    int64_t nextPose = 0, nextDoorLook = 0, nextLine = 0, lastDoorLine = 0, lastFollowLine = 0;
    int64_t pauseUntil = 0, nextBark = 0, nextServo = 0, busyUntil = 0;
    bool warned = false;       // HOST: the leave warning played
    // HOST: the task in hand (the Loader's keeping, the CL4P unit's repairs)
    uint8_t task = kTaskNone;
    void* taskObj = nullptr;
    int32_t taskIdx = -1;
    int taskBit = -1;
    FVector taskAt{};          // the switch / lever / button
    FVector taskStand{};       // where it stands to press it (on the NavMesh)
    int64_t taskSince = 0, workUntil = 0, nextClank = 0, nextKeepLook = 0;
    int repaired = 0;
    // HOST: the confusion
    uint8_t prevMode = 0;
    int64_t wanderUntil = 0, legUntil = 0, stareUntil = 0, spinUntil = 0;
    FVector wanderGoal{};
    bool wanderLeg = false;
    int64_t wanderGo = 0;      // HOST: >0 the wander waits for its rant (INT64_MAX: not begun yet), 0 under way
    // HOST: the movement guards
    bool blocked = false;      // the last step was refused (off the NavMesh, no ground, a ledge)
    int64_t farSince = 0, noPathSince = 0, lastTeleport = 0, nextPosLog = 0;
    // every peer: the lamp
    void* lamp = nullptr;
    int32_t lampIdx = -1;
    bool lampTried = false;
    float lampLevel = 0.f;
    int64_t warnUntil = 0;     // HOST: other cues held off it
    std::vector<FVector> ring;
    size_t wp = 0;
    int ringLeft = 0;                // the CL4P unit's patrol: waypoints left in this lap
    bool turning = false;
    // every peer: the steps
    float lastPhase = 0.f;
    FVector lastStepAt{};
    // the hunter EXP-Loader (every peer: from Drop / Pose flags; the rest HOST)
    bool hunter = false;
    uint8_t prey = 0;          // HOST: the slot it hunts
    int hp = 0;
    int64_t huntUntil = 0, blowAt = 0, lastHit = 0, targetGoneAt = 0;
    bool blowWin = false;      // HOST: the blast at blowAt is on its target (damage), else it was killed (the look)
    int64_t armAt = 0, flinchUntil = 0;   // HOST: the self-destruct began (0: not armed); a hit's flinch
    bool counted = false, precharged = false, spotted = false;   // HOST: the countdown bark, the PreCharge, the spotting bark
    // every peer: the armed EXP's red eye light, pulsing with the beeps
    void* fuseLamp = nullptr;
    int32_t fuseLampIdx = -1;
    bool fuseLampTried = false;
    // every peer: the game's event state during the hunt (Kam 12-12), set on its copy
    void* eventCtx = nullptr;
    int32_t eventCtxIdx = -1;
    // the CL4P unit's box (every peer: its own cube; HOST: the cube it spawned)
    void* box = nullptr;
    int32_t boxIdx = -1;
    float pitch = 0.f, roll = 0.f;   // folded: its tilt (the cube's); pos / yaw are the folded feet and facing
    float targetPitch = 0.f, targetRoll = 0.f;
    bool dropAsk = false;      // every peer: the host asks the carrier to let go (Turn On)
    int64_t foldDoneAt = 0, boxRetryAt = 0, boxLookAt = 0;
    int64_t onAt = 0;          // HOST: Turn On asked while folded (0: no); it unfolds once the cube is let go
    uint8_t onBy = 0;          // HOST: who asked
    int64_t freeAt = 0;        // HOST: Turn On: the cube was first seen let go (0: still in a hand)
    int boxFails = 0;          // HOST: cube spawns that failed in a row (5: it stays folded where it is, no box)
    FVector lastRest{};        // HOST: the cube's last place at rest on the ground
    bool haveRest = false;
    std::wstring boxKey;       // HOST: the cube's prop key (kept in a pack, a container, and back in the world)
    uint32_t boxHash = 0;      // every peer: its hash (HOST from the key, CLIENT from the Pose); kept after it unfolds
    bool pocketed = false;     // every peer: the cube is in a pack or a container (the folded copy hidden)
    uint8_t packSlot = kNoPack;   // every peer: whose pack (kInChest: a container)
    uint8_t claimSlot = kNoPack;  // HOST: the client whose pack last said it holds the cube
    int64_t claimAt = 0, awaySince = 0, awayCheckAt = 0, packSweepAt = 0;
    bool copyHidden = false;   // every peer: the copy hidden (pocketed)
    // the radial's grey-outs (CantDo): every peer (HOST: read ~2 Hz in RefreshAvail; CLIENT: from the Pose)
    uint8_t avail = 0;         // kAv* bits
    uint8_t shownLeader = kNoPack;   // the slot it follows / patrols round
    uint8_t holder = kNoPack;  // the slot carrying its box (folded)
    int64_t availAt = 0;       // HOST: next read
};
std::vector<Bot> g_bots;
uint32_t g_nextId = 1;
std::vector<std::pair<void*, int32_t>> g_doors;
int64_t g_doorsAt = 0;
int g_sceneRows[kSceneCount];
bool g_sceneSaid[kSceneCount] = {};
bool g_rowsInit = false;
uint32_t g_wheelBot = 0;   // the unit the wheel loop follows (0: none)
bool g_powerBroken = false;   // every peer: a generator is broken (HOST reads it; CLIENT from a CL4P Pose's seq bit 4)
bool g_serverBroken = true;   // every peer: a signal server is broken (HOST reads it; CLIENT from a CL4P Pose's seq bit 16)
int64_t g_powerAt = 0;        // HOST: next read
int64_t g_lastTick = 0;

// ---- the sanity debuff and buff (Kam 12-12 "3 debuffs": "Jack loses sanity when claptrap disobeys and gains when
// Loader is on the map (all players do)"). VotV's sanity is 0..1 (hero_passives::AddSanity). HOST decides; each owner
// applies to its own player (JackShop Sanity). Both follow the host's net.hero_passives rule.
constexpr float kBadOrderSanity = 0.10f;       // a CL4P unit's BAD roll: its order's giver loses this
constexpr float kLoaderSanity = 0.01f;         // every player gains this ...
constexpr int64_t kLoaderSanityEveryMs = 10000;   // ... this often while a shop Loader is out on the map
int64_t g_loaderSanityAt = 0;                  // HOST: the next Loader gain

const ClipDef& Clip(const Bot& b, uint8_t c) {
    if (b.item == N::kJackItemLoader) return kLoaderClips[c < kLClips ? c : 0];
    return kClapClips[c < kCClips ? c : 0];
}
const wchar_t* MeshOf(uint8_t item) {
    return item == N::kJackItemLoader ? L"/Game/Mods/VOTVCoop/jack/SK_Loader.SK_Loader"
                                      : L"/Game/Mods/VOTVCoop/jack/SK_Claptrap.SK_Claptrap";
}
constexpr const wchar_t* kExpMesh = L"/Game/Mods/VOTVCoop/jack/SK_LoaderEXP.SK_LoaderEXP";   // BL2's Mati_Loader_EXP tint
std::wstring AnimPath(const Bot& b, uint8_t c) {
    const bool loader = b.item == N::kJackItemLoader;
    const std::wstring n = std::wstring(!loader ? L"A_Claptrap_" : c >= kLFirstExp && c < kLClips ? L"A_LoaderEXP_" : L"A_Loader_") +
                           Clip(b, c).name;
    return std::wstring(kDir) + n + L"." + n;
}
// The hunter's armed clips (every peer, from the pose): the wind-up, the sprint, the shake.
bool Armed(const Bot& b) {
    return b.hunter && b.item == N::kJackItemLoader && (b.clip == kLSuicide || b.clip == kLSprint || b.clip == kLShake);
}
uint32_t g_fuseBot = 0;   // every peer: the hunter whose beeping countdown plays on kStepChannel (0: none)
const char* ItemName(uint8_t item) { return item == N::kJackItemLoader ? "Hyperion Loader" : "CL4P unit"; }

Bot* Find(uint32_t id) {
    for (Bot& b : g_bots)
        if (b.id == id) return &b;
    return nullptr;
}

void* BodyOf(int slot) {
    auto& reg = coop::players::Registry::Get();
    if (slot == reg.LocalPeerId()) {
        void* me = reg.Local();
        return me && R::IsLive(me) ? me : nullptr;
    }
    if (slot < 0 || slot >= coop::players::kMaxPeers) return nullptr;
    if (reg.LifeOf(static_cast<uint8_t>(slot)) != coop::players::PuppetLife::Alive) return nullptr;
    coop::RemotePlayer* rp = reg.Puppet(static_cast<uint8_t>(slot));
    void* a = rp ? rp->GetActor() : nullptr;
    return a && R::IsLive(a) ? a : nullptr;
}

void Send(const N::JackShopPayload& p, int onlySlot = -1) {
    N::Session* s = Sess();
    if (!s || !s->connected() || s->role() != N::Role::Host) return;
    if (onlySlot >= 0) s->SendReliableToSlot(onlySlot, N::ReliableKind::JackShop, &p, sizeof(p));
    else s->SendReliable(N::ReliableKind::JackShop, &p, sizeof(p));
}

// HOST: `slot`'s player (kJackSanityAll: every player) moves its sanity by `amount`: the host's own here, a client's
// through its JackShop Sanity.
void HostSanity(int slot, float amount) {
    auto& reg = coop::players::Registry::Get();
    const bool all = slot == N::kJackSanityAll;
    if (all || slot == reg.LocalPeerId()) coop::hero_passives::AddSanity(amount);
    if (!all && slot == reg.LocalPeerId()) return;
    N::JackShopPayload p{};
    p.op = N::kJackOpSanity;
    p.slot = static_cast<uint8_t>(slot);
    p.amount = amount;
    Send(p, all ? -1 : slot);
}

// HOST: a shop Loader (not Jack's hunter) stands on the map.
bool LoaderOut() {
    for (const Bot& b : g_bots)
        if (b.item == N::kJackItemLoader && !b.hunter && b.revealed && b.dieAt == 0) return true;
    return false;
}

N::JackShopPayload PoseOf(const Bot& b, uint8_t op) {
    N::JackShopPayload p{};
    p.op = op;
    p.item = b.item;
    p.slot = b.owner;
    p.id = b.id;
    p.clip = b.clip;
    p.cue = b.cue;
    p.cueArg = b.cueArg;
    p.cueSeq = b.cueSeq;
    p.x = b.pos.X; p.y = b.pos.Y; p.z = b.pos.Z;
    p.yaw = b.yaw;
    p.amount = b.dieAt ? static_cast<float>(std::max<int64_t>(0, b.dieAt - NowMs())) / 1000.f : 0.f;
    p.flags = b.hunter ? N::kJackModeHunt : b.mode;
    if (b.item == N::kJackItemClaptrap && b.mode == N::kJackCmdOff) {   // folded: its tilt, and a let-go ask
        const auto h = [](float d) { return static_cast<uint16_t>(static_cast<int16_t>(std::clamp(d, -180.f, 180.f) * 100.f)); };
        p.price = static_cast<int32_t>((static_cast<uint32_t>(h(b.pitch)) << 16) | h(b.roll));
        p.seq = b.onAt ? 1u : 0u;
        p.eventMs = b.boxHash;
        if (b.pocketed) p.seq |= 2u;
        p.result = b.pocketed ? b.packSlot : kNoPack;
    }
    if (b.item == N::kJackItemClaptrap && g_powerBroken) p.seq |= 4u;
    if (b.item == N::kJackItemClaptrap) {   // the radial's grey-outs (CantDo)
        p.seq |= kAvSent | (b.avail & kAvBusy) | (g_serverBroken ? kAvServers : 0u);
        p.seq |= static_cast<uint32_t>(b.shownLeader) << 8 | static_cast<uint32_t>(b.holder) << 16;
    }
    return p;
}

N::JackShopPayload DropOf(const Bot& b, const FVector& land, float yaw) {
    N::JackShopPayload p{};
    p.op = N::kJackOpDrop;
    p.item = b.item;
    p.slot = b.owner;
    p.id = b.id;
    p.eventMs = static_cast<uint32_t>(std::max<int64_t>(0, NowMs() - b.t0));
    p.x = land.X; p.y = land.Y; p.z = land.Z;
    p.yaw = yaw;
    p.flags = b.hunter ? N::kJackModeHunt : 0;
    return p;
}

// ---- the CL4P unit's box: the hidden cube under its folded copy (every peer its own) ----

// `v` turned by `r` (UE's FRotationMatrix: its rows are the turned X, Y, Z axes).
FVector Turn(const ue_wrap::FRotator& r, const FVector& v) {
    const float d = 3.14159265f / 180.f;
    const float sp = std::sin(r.Pitch * d), cp = std::cos(r.Pitch * d), sy = std::sin(r.Yaw * d), cy = std::cos(r.Yaw * d);
    const float sr = std::sin(r.Roll * d), cr = std::cos(r.Roll * d);
    const FVector x{cp * cy, cp * sy, sp};
    const FVector y{sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, -sr * cp};
    const FVector z{-(cr * sp * cy + sr * sy), cy * sr - cr * sp * sy, cr * cp};
    return FVector{x.X * v.X + y.X * v.Y + z.X * v.Z, x.Y * v.X + y.Y * v.Y + z.Y * v.Z, x.Z * v.X + y.Z * v.Y + z.Z * v.Z};
}

bool BoxLive(const Bot& b) { return b.box && R::IsLiveByIndex(b.box, b.boxIdx); }

// The row a new box is spawned from: the CL4P item, else (its row refused on this peer) the old cube.
const wchar_t* BoxRow() { return coop::clapfold_item::RowsAdded() ? kFoldRow : kCubeRow; }
// A clapfold prop: its origin is the folded unit's feet and its turn is his (SK_Claptrap's own space).
bool IsFold(void* box) { return coop::clapfold_item::IsClapFold(box); }
// ... and on this peer it wears the folded mesh: the prop is what is seen, the copy hides.
bool Drawn(void* box) { return IsFold(box) && coop::clapfold_item::MeshIn(); }
// How far the copy stands above the feet (its mesh origin): the clapfold prop stands where the copy would.
float FeetUp(const Bot& b) { return b.copy.Live() ? b.copy.feetOffset : 0.f; }

// The cube's mesh box in its own space, unscaled: UStaticMesh::GetBoundingBox (GetBounds when it is missing).
bool BoxRaw(void* box, FVector& mn, FVector& mx) {
    void* comp = ue_wrap::prop::GetStaticMesh(box);
    if (!comp || !R::IsLive(comp)) return false;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(comp), L"StaticMesh");
    void* sm = off >= 0 ? *reinterpret_cast<void**>(static_cast<uint8_t*>(comp) + off) : nullptr;
    if (!sm || !R::IsLive(sm)) return false;
    if (void* fn = R::FindFunction(R::ClassOf(sm), L"GetBoundingBox")) {
        ue_wrap::ParamFrame f(fn);
        FVector v[2]{};
        if (f.valid() && ue_wrap::Call(sm, f) && f.GetRaw(L"ReturnValue", v, sizeof(v)) && v[1].X > v[0].X) {
            mn = v[0];
            mx = v[1];
            return true;
        }
    }
    if (void* fn = R::FindFunction(R::ClassOf(sm), L"GetBounds")) {   // FBoxSphereBounds: Origin, BoxExtent, SphereRadius
        ue_wrap::ParamFrame f(fn);
        FVector v[2]{};
        if (f.valid() && ue_wrap::Call(sm, f) && f.GetRaw(L"ReturnValue", v, sizeof(v)) && v[1].X > 0.f) {
            mn = FVector{v[0].X - v[1].X, v[0].Y - v[1].Y, v[0].Z - v[1].Z};
            mx = FVector{v[0].X + v[1].X, v[0].Y + v[1].Y, v[0].Z + v[1].Z};
            return true;
        }
    }
    return false;
}

// The cube's scale for the folded block and its middle in its own (scaled) space. False when its mesh box is unread.
bool BoxFit(void* box, FVector& scale, FVector& mid) {
    FVector mn{}, mx{};
    if (!BoxRaw(box, mn, mx) || mx.Y <= mn.Y || mx.Z <= mn.Z) return false;
    scale = FVector{kBoxX / (mx.X - mn.X), kBoxY / (mx.Y - mn.Y), kBoxZ / (mx.Z - mn.Z)};
    mid = FVector{(mn.X + mx.X) * 0.5f * scale.X, (mn.Y + mx.Y) * 0.5f * scale.Y, (mn.Z + mx.Z) * 0.5f * scale.Z};
    return true;
}

// A prop made a CL4P box on this peer. A clapfold wearing its mesh: shown at scale 1 (it is him); one without it (an
// old jack.pak here): hidden, the copy drawn on it. A legacy cube: hidden (the folded copy is what is seen) and scaled
// to the block. Idempotent.
void DressBox(void* box) {
    if (IsFold(box)) {
        const bool drawn = coop::clapfold_item::MeshIn();
        E::SetActorHiddenInGame(box, !drawn);
        const FVector now = E::GetActorScale3D(box);
        if (std::fabs(now.X - 1.f) > 0.005f || std::fabs(now.Y - 1.f) > 0.005f || std::fabs(now.Z - 1.f) > 0.005f)
            E::SetActorScale3D(box, FVector{1.f, 1.f, 1.f});
        return;
    }
    E::SetActorHiddenInGame(box, true);
    FVector s{}, mid{};
    if (!BoxFit(box, s, mid)) return;
    const FVector now = E::GetActorScale3D(box);
    if (std::fabs(now.X - s.X) > 0.005f || std::fabs(now.Y - s.Y) > 0.005f || std::fabs(now.Z - s.Z) > 0.005f)
        E::SetActorScale3D(box, s);
}

// A prop that is a CL4P box (a leftover one in a loaded save): a clapfold always; a cube when its scaled block matches.
bool IsClapBox(void* box) {
    if (IsFold(box)) return true;
    FVector mn{}, mx{};
    if (!BoxRaw(box, mn, mx)) return false;
    const FVector s = E::GetActorScale3D(box);
    return std::fabs((mx.X - mn.X) * s.X - kBoxX) < 1.5f && std::fabs((mx.Y - mn.Y) * s.Y - kBoxY) < 1.5f &&
           std::fabs((mx.Z - mn.Z) * s.Z - kBoxZ) < 1.5f;
}

// The cube's identity: its prop key (None / empty: not keyed yet) and that key's hash (never 0).
std::wstring KeyOf(void* box) {
    std::wstring k = box && R::IsLive(box) ? ue_wrap::prop::GetInteractableKeyString(box) : std::wstring{};
    if (k == L"None") k.clear();
    return k;
}
uint32_t KeyHash(const std::wstring& k) {
    if (k.empty()) return 0;
    uint32_t h = 2166136261u;
    for (wchar_t c : k) { h ^= static_cast<uint32_t>(c); h *= 16777619u; }
    return h ? h : 1u;
}

// ---- the local player's pack (hotbar slotArray_A, bag canvasInventory): the cube found by its key's hash ----
namespace II = ue_wrap::inventory_item;
namespace CI = ue_wrap::container_inventory;
void* PackComp() {
    void* me = coop::players::Registry::Get().Local();
    if (!me || !R::IsLive(me)) return nullptr;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(me), L"inventoryComponent_player");
    void* c = off >= 0 ? *reinterpret_cast<void**>(static_cast<uint8_t*>(me) + off) : nullptr;
    return c && ue_wrap::save_record::PlausibleObjPtr(c) && R::IsLive(c) ? c : nullptr;
}
struct PackHit { bool hotbar = false; int32_t index = -1; };
bool PackFind(uint32_t hash, PackHit& out) {
    void* comp = PackComp();
    if (!hash || !comp || !II::Resolve()) return false;
    const int32_t stride = II::Stride();
    const wchar_t* arrs[2] = {L"slotArray_A", L"canvasInventory"};
    for (int k = 0; k < 2; ++k) {
        const int32_t off = R::FindPropertyOffset(R::ClassOf(comp), arrs[k]);
        if (off < 0 || stride <= 0) continue;
        const ue_wrap::save_record::Arr a = ue_wrap::save_record::ReadArr(comp, off);
        if (!a.data || a.num < 0 || a.num > 4096) continue;
        for (int32_t i = 0; i < a.num; ++i) {
            II::Item it;
            if (II::Read(a.data + static_cast<size_t>(i) * stride, it) && !II::IsEmpty(it) && KeyHash(it.key) == hash) {
                out.hotbar = k == 0;
                out.index = i;
                return true;
            }
        }
    }
    return false;
}
// VotV's own removal, the one the inventory screen and a container take call: removeInventoryItem(indexToRemove,
// slotbar) on the component (slotbar: the hotbar's array).
bool RemoveAt(void* comp, int32_t index, bool slotbar) {
    void* fn = comp ? R::FindDispatchFunctionCached(R::ClassOf(comp), L"removeInventoryItem") : nullptr;
    ue_wrap::ParamFrame f(fn);
    return fn && f.valid() && f.Set<int32_t>(L"indexToRemove", index) && f.Set<bool>(L"slotbar", slotbar) && ue_wrap::Call(comp, f);
}
bool PackRemove(const PackHit& h) { return RemoveAt(PackComp(), h.index, h.hotbar); }

// HOST: a container holding the cube by its key: the world containers (cheap), or every container component (`all`:
// a drone's cargo, an ATV's trunk; a whole object walk, so only before a loss is called). `inv` / `idx` its entry.
bool ChestFind(const std::wstring& key, bool all, void** inv = nullptr, int32_t* idx = nullptr) {
    if (key.empty()) return false;
    std::vector<void*> invs;
    if (all) {
        invs = R::FindObjectsByClass(L"inventoryComponent_C");
    } else if (void* gm = ue_wrap::world_singleton::Gamemode()) {
        static void* buf[2048];
        const size_t n = CI::AllContainers(gm, buf, 2048);
        for (size_t i = 0; i < n; ++i)
            if (void* v = CI::InventoryOf(buf[i])) invs.push_back(v);
    }
    std::vector<II::Item> items;
    for (void* v : invs) {
        if (!v || !R::IsLive(v) || !CI::ReadContents(v, items, 4096)) continue;
        for (size_t i = 0; i < items.size(); ++i)
            if (!II::IsEmpty(items[i]) && items[i].key == key) {
                if (inv) *inv = v;
                if (idx) *idx = static_cast<int32_t>(i);
                return true;
            }
    }
    return false;
}

// The folded unit's feet / facing / tilt from where its box is. False when the box's place does not read.
bool FromBox(Bot& b) {
    FVector at{}, s{}, mid{};
    ue_wrap::FRotator r{};
    if (!E::TryGetActorLocation(b.box, at) || !E::TryGetActorRotation(b.box, r)) return false;
    if (IsFold(b.box)) {   // its origin is the copy's: the feet (plus the copy's own lift), its turn the copy's
        b.pos = FVector{at.X, at.Y, at.Z - FeetUp(b)};
        b.yaw = r.Yaw - kYawOffset;
        b.pitch = r.Pitch;
        b.roll = r.Roll;
        return true;
    }
    if (!BoxFit(b.box, s, mid)) mid = FVector{};
    const FVector c = Turn(r, mid), m = Turn(r, FVector{kFoldCx, 0.f, kFoldCz});
    b.pos = FVector{at.X + c.X - m.X, at.Y + c.Y - m.Y, at.Z + c.Z - m.Z};
    b.yaw = r.Yaw;
    b.pitch = r.Pitch;
    b.roll = r.Roll;
    return true;
}

// The folded copy: on this peer's own cube when it has one, else where the host's pose puts it.
void PlaceFolded(Bot& b) {
    if (!b.copy.Live()) return;
    if (BoxLive(b)) FromBox(b);
    E::SetActorLocation(b.copy.actor, FVector{b.pos.X, b.pos.Y, b.pos.Z + b.copy.feetOffset});
    E::SetActorRotation(b.copy.actor, ue_wrap::FRotator{b.pitch, b.yaw + kYawOffset, b.roll});
}

// HOST: a cube for the folded unit through the gamemode's own spawn verb (the spawn menu's), so the prop sync carries
// its birth to every peer. Its block's middle where the folded mesh's is, facing the unit's way.
bool SpawnBox(Bot& b) {
    void* gm = ue_wrap::world_singleton::Gamemode();
    void* fn = gm ? R::FindFunction(R::ClassOf(gm), L"spawnPropThroughGamemode") : nullptr;
    if (!fn) return false;
    const wchar_t* const rowName = BoxRow();
    const bool fold = rowName == kFoldRow;
    const ue_wrap::FRotator r{0.f, b.yaw, 0.f};
    const FVector m = Turn(r, FVector{kFoldCx, 0.f, kFoldCz + 2.f});
    const FVector mid{b.pos.X + m.X, b.pos.Y + m.Y, b.pos.Z + m.Z};
    // the CL4P item stands where the copy stands (2 cm up, so it never starts in the floor); a cube at the block's middle
    ue_wrap::FTransform xf = ue_wrap::MakeTransform(fold ? FVector{b.pos.X, b.pos.Y, b.pos.Z + FeetUp(b) + 2.f} : mid);
    const float h = (b.yaw + (fold ? kYawOffset : 0.f)) * 3.14159265f / 360.f;
    xf.RotZ = std::sin(h);
    xf.RotW = std::cos(h);
    ue_wrap::ParamFrame f(fn);
    const R::FName row = ue_wrap::fname_utils::StringToFName(rowName);
    void* box = nullptr;
    if (f.valid() && f.SetRaw(L"prop", &row, sizeof(row)) && f.SetRaw(L"InputPin", &xf, sizeof(xf)) &&
        f.Set<int32_t>(L"Amount", 1) && ue_wrap::Call(gm, f))
        box = f.Get<void*>(L"actor ");
    if (!box || !R::IsLive(box)) {
        UE_LOGW("hyperion_bots: HOST the CL4P unit %u's box did not spawn (spawnPropThroughGamemode %s)", b.id, box ? "dead" : "none");
        return false;
    }
    b.box = box;
    b.boxIdx = R::InternalIndexOf(box);
    DressBox(box);
    FVector s{}, bm{};
    if (IsFold(box)) {
        UE_LOGI("hyperion_bots: HOST the CL4P unit %u folds into his item (%p, clapfold, mesh %s) at (%.0f, %.0f, %.0f)", b.id,
                box, coop::clapfold_item::MeshIn() ? "SM_ClapFold" : "the cube's", b.pos.X, b.pos.Y, b.pos.Z);
        return true;
    }
    if (!IsFold(box) && rowName == kFoldRow)
        UE_LOGW("hyperion_bots: the CL4P unit %u's clapfold spawned without its name -- treated as a cube", b.id);
    if (BoxFit(box, s, bm)) {   // its own middle on the block's
        const FVector c = Turn(r, bm);
        E::SetActorLocation(box, FVector{mid.X - c.X, mid.Y - c.Y, mid.Z - c.Z});
    } else {
        UE_LOGW("hyperion_bots: the cube's mesh box did not read -- the CL4P unit %u's box keeps the cube's own size", b.id);
    }
    UE_LOGI("hyperion_bots: HOST the CL4P unit %u folds into a box (%p) at (%.0f, %.0f, %.0f)", b.id, box, mid.X, mid.Y, mid.Z);
    return true;
}

// The unit leaves: the HOST's cube goes with it (the prop sync takes it off every peer); a client never destroys a
// keyed prop (that crosses as a destroy), it just forgets its mirror.
void DropBox(Bot& b) {
    if (BoxLive(b) && IsHost()) {
        JA::TraceIgnore(b.box, false);
        E::DestroyActor(b.box);
    }
    b.box = nullptr;
    b.boxIdx = -1;
}

// HOST: a legacy cube (a 17d4d1f save's, or one pocketed then) swapped for the CL4P item at the same place and turn,
// once the clapfold row is in. Its key changes (BrainOff reads the new one); a pack still holding the old cube keeps it
// until it is dropped, and then this swaps it. False (the cube kept, as before) when the item did not spawn.
bool ConvertLegacy(Bot& b, const char* why) {
    if (!BoxLive(b) || IsFold(b.box) || !coop::clapfold_item::RowsAdded() || !IsHost()) return false;
    void* const old = b.box;
    const int32_t oldIdx = b.boxIdx;
    if (!FromBox(b) || !SpawnBox(b) || !IsFold(b.box)) {
        if (BoxLive(b) && b.box != old) {   // a wrong prop came: not his
            JA::TraceIgnore(b.box, false);
            E::DestroyActor(b.box);
        }
        b.box = old;
        b.boxIdx = oldIdx;
        UE_LOGW("hyperion_bots: HOST the CL4P unit %u's legacy cube stays a cube (the item did not spawn)", b.id);
        return false;
    }
    if (R::IsLiveByIndex(old, oldIdx)) {
        JA::TraceIgnore(old, false);
        E::DestroyActor(old);   // the prop sync's destroy seam takes it off every peer
    }
    JA::TraceIgnore(b.box, true);
    b.boxKey.clear();   // the new key is read in BrainOff; boxHash stays until then
    b.nextPose = 0;
    UE_LOGI("hyperion_bots: HOST the CL4P unit %u's legacy cube became his item (%s) %p", b.id, why, b.box);
    return true;
}

// HOST: a box that is his again (back in the world under its key, or a carrier's fresh drop): he rides it.
void AdoptBox(Bot& b, void* a, const char* why) {
    b.box = a;
    b.boxIdx = R::InternalIndexOf(a);
    DressBox(a);
    JA::TraceIgnore(a, true);
    if (const std::wstring k = KeyOf(a); !k.empty()) { b.boxKey = k; b.boxHash = KeyHash(k); }
    b.pocketed = false;
    b.packSlot = b.claimSlot = kNoPack;
    b.awaySince = 0;
    FromBox(b);
    b.nextPose = 0;
    UE_LOGI("hyperion_bots: HOST the CL4P unit %u rides its box again (%s) %p at (%.0f, %.0f, %.0f)", b.id, why, a, b.pos.X,
            b.pos.Y, b.pos.Z);
    ConvertLegacy(b, why);
}

// A CL4P box near `at` by its row: the item first, then a legacy cube. `taken` grows by every candidate turned down.
void* FindBoxNear(const FVector& at, float radius, std::vector<void*>& taken, uint32_t hash, bool freshCube) {
    for (const wchar_t* row : {kFoldRow, kCubeRow}) {
        for (int tries = 0; tries < 8; ++tries) {
            const ue_wrap::prop::NearbyExclusion ex{taken.data(), taken.size()};
            void* c = ue_wrap::prop::FindNearbySameClass(L"prop_C", at, radius, row, ex);
            if (!c) break;
            // a carrier's fresh drop of a cube is an unscaled one (a scaled one is another unit's); a clapfold is
            // always a box, and other units' boxes are in `taken` already
            const bool shape = !freshCube || IsFold(c) || !IsClapBox(c);
            if (shape && (!hash || KeyHash(KeyOf(c)) == hash)) return c;
            taken.push_back(c);
        }
    }
    return nullptr;
}

// CLIENT, folded: its own mirror of the host's cube (the prop sync's, found by its row near the host's pose and by its
// key's hash -- never a hand's display cube or a plain cube lying by), hidden and scaled here too; the host's let-go
// ask drops it from this peer's hand. In a pack or a container there is no mirror to ride.
void ClientBox(Bot& b, int64_t now) {
    if (b.item != N::kJackItemClaptrap || b.mode != N::kJackCmdOff || b.clip != kCFolded || b.pocketed) {
        b.box = nullptr;   // the host's destroy takes the mirror away
        return;
    }
    if (!BoxLive(b)) b.box = nullptr;
    if (now >= b.boxLookAt) {
        b.boxLookAt = now + kBoxLookMs;
        if (b.box && b.boxHash && KeyHash(KeyOf(b.box)) != b.boxHash) {
            UE_LOGI("hyperion_bots: the CL4P unit %u's cube %p is not his (its key differs) -- let go", b.id, b.box);
            if (BoxLive(b)) E::SetActorHiddenInGame(b.box, false);
            b.box = nullptr;
        }
        if (!b.box) {
            const FVector m = Turn(ue_wrap::FRotator{b.targetPitch, b.targetYaw, b.targetRoll}, FVector{kFoldCx, 0.f, kFoldCz});
            std::vector<void*> taken;
            for (const Bot& o : g_bots)
                if (o.box && &o != &b) taken.push_back(o.box);
            if (void* c = FindBoxNear(FVector{b.target.X + m.X, b.target.Y + m.Y, b.target.Z + m.Z}, kBoxFindCm, taken,
                                      b.boxHash, false)) {
                b.box = c;
                b.boxIdx = R::InternalIndexOf(c);
                UE_LOGI("hyperion_bots: the CL4P unit %u rides this peer's %s %p", b.id, IsFold(c) ? "item" : "cube", c);
            }
        }
        if (BoxLive(b)) DressBox(b.box);   // shown (the item) or hidden and scaled (a cube), again: the mirror may be remade
    }
    if (BoxLive(b) && b.dropAsk)
        if (void* me = coop::players::Registry::Get().Local(); me && E::ReleaseMainPlayerGrabIfHolding(me, b.box))
            UE_LOGI("hyperion_bots: Turn On -- this peer's hand lets the CL4P unit %u's box go", b.id);
}

// HOST: a loaded world's CL4P boxes (saved folded: a hidden cube at the block's scale) come back as folded units, the
// host's own. Once per world, a while after it starts.
void* g_adoptWorld = nullptr;
int64_t g_adoptAt = 0;
void TickAdopt(int64_t now) {
    void* w = JA::WorldCtx();
    if (!w) { g_adoptWorld = nullptr; return; }
    if (w != g_adoptWorld) {
        g_adoptWorld = w;
        g_adoptAt = now + kAdoptAfterMs;
        return;
    }
    if (!g_adoptAt || now < g_adoptAt) return;
    g_adoptAt = 0;
    const uint8_t me = static_cast<uint8_t>(coop::players::Registry::Get().LocalPeerId());
    for (void* a : R::FindObjectsByClass(L"prop_C")) {
        if (!a || !R::IsLive(a)) continue;
        // a clapfold, or a "cube" row prop at the block's scale (never another row that happens to match its size)
        if (!IsFold(a) && (ue_wrap::prop::GetPropNameString(a) != kCubeRow || !IsClapBox(a))) continue;
        bool ours = false;
        for (const Bot& o : g_bots) ours = ours || o.box == a;
        if (ours) continue;
        Bot b;
        b.id = g_nextId++;
        b.item = N::kJackItemClaptrap;
        b.owner = b.leader = me;
        b.t0 = now - coop::moonshot::kRevealMs;
        b.revealed = true;
        b.box = a;
        b.boxIdx = R::InternalIndexOf(a);
        if (!FromBox(b)) continue;
        b.land = b.lastRest = b.target = b.pos;
        b.haveRest = true;
        b.landYaw = b.targetYaw = b.yaw;
        b.mode = N::kJackCmdOff;
        b.clip = kCFolded;
        b.clipAt = now;
        DressBox(a);
        JA::TraceIgnore(a, true);
        HV::WorldWarm(kClapSfx);
        UE_LOGI("hyperion_bots: HOST a saved CL4P box (%p, %s) is a folded CL4P unit %u again at (%.0f, %.0f, %.0f), slot %u's",
                a, IsFold(a) ? "item" : "legacy cube", b.id, b.pos.X, b.pos.Y, b.pos.Z, static_cast<unsigned>(me));
        ConvertLegacy(b, "a saved legacy cube");
        g_bots.push_back(b);
    }
}

// ---- every peer: the copy, its clip, its sounds ----

void SetClip(Bot& b, uint8_t c) {
    if (b.clip == c) return;
    b.clip = c;
    b.clipAt = NowMs();
}

void ShowCopy(Bot& b) {
    if (!b.revealed) return;
    if (!b.copy.Live()) {
        if (b.spawnTried) return;
        b.spawnTried = true;
        const bool exp = b.hunter && b.item == N::kJackItemLoader;
        if (!(exp && JA::SpawnSkel(b.copy, kExpMesh, b.pos, b.yaw, kYawOffset))) {
            if (exp) UE_LOGW("hyperion_bots: SK_LoaderEXP did not load (an old jack.pak?) -- the hunter %u wears the shop Loader", b.id);
            if (!JA::SpawnSkel(b.copy, MeshOf(b.item), b.pos, b.yaw, kYawOffset)) return;
        }
        const bool loader = b.item == N::kJackItemLoader;
        JA::TraceIgnore(b.copy.actor, true);   // its own capsule is never its ground (the climb into the sky)
        b.body = coop::visitor_body::Add(b.copy.actor, b.copy.comp, loader ? kLoaderRadiusCm : kClapRadiusCm,
                                         loader ? kLoaderHalfCm : kClapHalfCm, b.copy.feetOffset, 1.f, IsHost());
        UE_LOGI("hyperion_bots: %s %u hitbox %s", ItemName(b.item), b.id, b.body.comp ? "on" : "NOT made");
        b.copyHidden = false;
    }
    const bool folded = b.item == N::kJackItemClaptrap && b.mode == N::kJackCmdOff;
    coop::visitor_body::Set(b.body, !folded);   // folded: no capsule, the cube is what the hand and the world touch
    // in a pack or a container: not drawn anywhere; resting folded on this peer's CL4P item: the item is him
    const bool hide = folded && (b.pocketed || (b.clip == kCFolded && BoxLive(b) && Drawn(b.box)));
    if (hide != b.copyHidden) {
        E::SetActorHiddenInGame(b.copy.actor, hide);
        b.copyHidden = hide;
    }
    if (hide) {
    } else if (folded) PlaceFolded(b);
    else JA::Place(b.copy, b.pos, b.yaw, kYawOffset);
    if (b.copy.shownClip != b.clip) {
        const float rate = b.item == N::kJackItemClaptrap && b.clip == kCMove && b.walking ? 1.3f
                           : b.hunter && b.clip == kLWalk                                 ? kHuntNearRate
                           : b.hunter && b.clip == kLRun                                  ? kHuntRunRate
                           : b.hunter && b.clip == kLSuicide                              ? kHuntSuicideRate
                                                                                          : 1.f;
        const bool shown = JA::PlayAnim(b.copy, AnimPath(b, b.clip).c_str(), Clip(b, b.clip).loop, rate, b.clip);
        if (!shown && b.item == N::kJackItemClaptrap && b.clip >= kCFold && b.clip < kCClips) {   // a jack.pak from before 12-12's fold
            UE_LOGW("hyperion_bots: A_Claptrap_%ls did not load (an old jack.pak?) -- the CL4P unit %u stands idle", Clip(b, b.clip).name, b.id);
            JA::PlayAnim(b.copy, AnimPath(b, kCIdle).c_str(), true, 1.f, b.clip);
        }
        if (!shown && b.item == N::kJackItemLoader && b.clip >= kLFirstExp && b.clip < kLClips) {   // an old jack.pak: once, not every tick
            const uint8_t f = kLExpFallback[b.clip];
            UE_LOGW("hyperion_bots: A_LoaderEXP_%ls did not load -- the hunter %u plays A_Loader_%ls", Clip(b, b.clip).name, b.id,
                    kLoaderClips[f].name);
            JA::PlayAnim(b.copy, AnimPath(b, f).c_str(), kLoaderClips[f].loop, f == kLWalk ? kHuntWalkRate : 1.f, b.clip);
        }
    }
}

void PlayCue(Bot& b) {
    if (b.cueSeq == b.cueSeqPlayed) return;
    b.cueSeqPlayed = b.cueSeq;
    if (!b.revealed) return;
    const bool loader = b.item == N::kJackItemLoader;
    const int ch = loader ? kVoiceChannel : kClapChannel;
    const float servo = loader ? kServoGain : kClapServoGain;
    const FVector at{b.pos.X, b.pos.Y, b.pos.Z + (loader ? 150.f : 80.f)};
    int played = -1;
    switch (b.cue) {
    case kCueServoUp:   played = HV::WorldPlay(ch, loader ? kSfx : kClapSfx, HV::Event::Rage, -1, false, at.X, at.Y, at.Z, servo, 0); break;
    case kCueServoDown: played = HV::WorldPlay(ch, loader ? kSfx : kClapSfx, HV::Event::Burst, -1, false, at.X, at.Y, at.Z, servo, 0); break;
    case kCueBark:      played = HV::WorldPlay(ch, kSfx, HV::Event::Punch, b.cueArg, false, at.X, at.Y, at.Z, kBarkGain, 0); break;
    case kCueSignal:    played = HV::WorldPlay(ch, kSfx, HV::Event::Rumble, -1, false, at.X, at.Y, at.Z, servo, 0); break;
    case kCueDigi:      coop::moonshot::Digistruct(b.pos); break;
    case kCueReply:     played = HV::WorldPlay(ch, kSfx, HV::Event::Wake, b.cueArg, false, at.X, at.Y, at.Z, kReplyGain, 0); break;
    case kCueWork:      played = HV::WorldPlay(kClapChannel, kClapSfx, HV::Event::Step, b.cueArg, false, at.X, at.Y, at.Z, kClapRollGain, 0);
                        if (played >= 0) HV::WorldRange(kClapChannel, kSfxRangeCm);
                        return;
    case kCueAck:       played = HV::WorldPlay(ch, kSfx, HV::Event::GlowOn, b.cueArg, false, at.X, at.Y, at.Z, kAckGain, 0); break;
    case kCueWarn:
        if (HV::WorldPlay(ch, kSfx, HV::Event::Hum, b.cueArg, false, at.X, at.Y, at.Z, kWarnGain, 0) >= 0)
            HV::WorldRange(ch, kWarnRangeCm);
        UE_LOGI("hyperion_bots: %s %u leave warning", ItemName(b.item), b.id);
        return;
    // the hunter EXP-Loader (bl2_exp): barks and the self-destruct on the voice channel, the beeps on the step channel
    case kCueExpSpawn: case kCueExpSpot: case kCueExpCount: case kCueExpArm: case kCueExpPre: case kCueExpHurt: case kCueExpDie: {
        const HV::Event e = b.cue == kCueExpSpawn ? HV::Event::Intro : b.cue == kCueExpSpot ? HV::Event::Wake
                            : b.cue == kCueExpCount ? HV::Event::Hum : b.cue == kCueExpArm ? HV::Event::Rage
                            : b.cue == kCueExpPre ? HV::Event::Rumble : b.cue == kCueExpHurt ? HV::Event::SwHit : HV::Event::SwGrunt;
        if (HV::WorldPlay(kVoiceChannel, kExpSfx, e, b.cueArg, false, at.X, at.Y, at.Z, kExpBarkGain, 0) >= 0)
            HV::WorldRange(kVoiceChannel, kExpBarkRangeCm);
        if (b.cue == kCueExpArm) {   // the beeping countdown, following it until it goes off
            if (HV::WorldPlay(kStepChannel, kExpSfx, HV::Event::SsjLoop, 0, false, at.X, at.Y, at.Z, kExpBeepGain, 0) >= 0) {
                HV::WorldRange(kStepChannel, kExpBeepRangeCm);
                g_fuseBot = b.id;
            }
        } else if (b.cue == kCueExpDie && g_fuseBot == b.id) {   // killed: the countdown stops
            HV::WorldStop(kStepChannel);
            g_fuseBot = 0;
        }
        UE_LOGI("hyperion_bots: the hunter %u cue %u (take %u)", b.id, static_cast<unsigned>(b.cue), static_cast<unsigned>(b.cueArg));
        return;
    }
    default: break;
    }
    if (played >= 0) HV::WorldRange(ch, kSfxRangeCm);
}

void TickSteps(Bot& b, int64_t now) {
    const bool stepClip = b.clip == kLWalk || b.clip == kLRun || b.clip == kLSprint;
    if (b.item != N::kJackItemLoader || !b.copy.Live() || !stepClip || g_fuseBot == b.id) { b.lastPhase = 0.f; return; }
    const float rate = b.hunter && b.clip == kLWalk ? kHuntNearRate : b.hunter && b.clip == kLRun ? kHuntRunRate : 1.f;
    const float len = kLoaderClips[b.clip].seconds * 1000.f / rate;   // GUESS: Run_F / sprint_F step at Walk's fractions
    const float phase = std::fmod(static_cast<float>(now - b.clipAt), len) / len;
    for (float c : kStepContact) {
        const bool crossed = b.lastPhase <= phase ? (b.lastPhase < c && phase >= c) : (b.lastPhase < c || phase >= c);
        if (!crossed || Dist2D(b.pos, b.lastStepAt) < kStepMinMoveCm) continue;
        b.lastStepAt = b.pos;
        if (HV::WorldPlay(kStepChannel, kSfx, HV::Event::Step, -1, false, b.pos.X, b.pos.Y, b.pos.Z, kStepGain, 0) >= 0)
            HV::WorldRange(kStepChannel, kSfxRangeCm);
    }
    b.lastPhase = phase;
}

void HostCue(Bot& b, uint8_t cue, uint8_t arg = 0);

int SceneRows(uint8_t scene) {
    if (scene >= kSceneCount) return 0;
    if (!g_rowsInit) {
        g_rowsInit = true;
        for (int& n : g_sceneRows) n = -1;
    }
    if (g_sceneRows[scene] < 0) {
        int n = 0;
        coop::hero_chatter::EventLine row;
        while (n < 64 && coop::hero_chatter::FindEventLine(kScenes[scene], n + 1, row)) ++n;
        g_sceneRows[scene] = n;
    }
    if (g_sceneRows[scene] == 0 && !g_sceneSaid[scene]) {
        g_sceneSaid[scene] = true;
        UE_LOGI("hyperion_bots: chatter.tsv has no %s rows yet -- that line stays silent", kScenes[scene]);
    }
    return g_sceneRows[scene];
}

bool IsJackRole(const std::string& role) {
    if (role.size() != 4) return false;
    std::string u = role;
    for (char& c : u) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return u == "JACK";
}
const char* SpeakerName(const std::string& role, uint8_t scene) {
    if (IsJackRole(role)) return "Handsome Jack";
    return scene < kSCFirst ? "Hyperion Loader" : "CL4P unit";
}

// Every peer: row `order` of `scene`, a JACK row from buyer `owner`'s body, any other at `at` (the bot). Returns the
// row's length in ms (0: no row).
// Jack's own row. Other peers hear it from his body (hero_voice's chatter line, 3D). On the speaker's own machine it
// plays in both ears on the placed line's voice, the one the bots' own lines take (Kam 12-12: the host heard none of his
// own FIRST rows through his body's line, and every CL4P row).
bool PlayJack(const std::string& file, uint8_t owner, bool local) {
    if (!local) return HV::ChatPlay(file, owner, false);
    return HV::ChatPlaySelf(file, kSelfLineGain) || HV::ChatPlay(file, owner, true);
}

int PlayLine(uint8_t scene, int order, uint8_t owner, const FVector& at, bool* jackOut = nullptr, FVector* fromOut = nullptr) {
    if (scene >= kSceneCount) return 0;
    coop::hero_chatter::EventLine row;
    if (!coop::hero_chatter::FindEventLine(kScenes[scene], order, row)) {
        if (!g_sceneSaid[scene]) {
            g_sceneSaid[scene] = true;
            UE_LOGI("hyperion_bots: chatter.tsv has no %s row %d here -- the line is silent", kScenes[scene], order);
        }
        return 0;
    }
    const bool jack = IsJackRole(row.role);
    auto& reg = coop::players::Registry::Get();
    const bool local = owner == reg.LocalPeerId();
    FVector from{at.X, at.Y, at.Z + 100.f};
    if (jack) {
        void* body = BodyOf(owner);
        if (!body || !E::TryGetActorLocation(body, from)) from = at;
    }
    if (jackOut) *jackOut = jack;
    if (fromOut) *fromOut = from;
    bool voiced = false;
    if (row.hasClip && HV::ChatLoad(row.file, row.path) > 0)
        voiced = jack ? PlayJack(row.file, owner, local) : HV::ChatPlayAt(row.file, from.X, from.Y, from.Z);
    void* me = JA::WorldCtx();
    FVector mine{};
    const bool near = (jack && local) || (me && E::TryGetActorLocation(me, mine) &&
                                          std::hypot(Dist2D(mine, from), mine.Z - from.Z) <= kHearCm);
    if (near && !row.text.empty())
        coop::chat_feed::Push(std::string(SpeakerName(row.role, scene)) + ": " + row.text, coop::chat_feed::Keep::Transient);
    UE_LOGI("hyperion_bots: %s row %d (%s)%s", kScenes[scene], order, row.role.c_str(),
            voiced ? " voiced" : " subtitle only");
    return std::max(kLineMinMs, row.durMs);
}

// HOST: the line queue (story_reactions' Jigsaw rule): one line at a time, after the last one's end plus a gap, only
// while hero_chatter, story_reactions and the story events are quiet; a line held kLineMaxWaitMs past its time is
// dropped with the rest of its exchange.
struct Say {
    uint8_t scene = 0;
    uint8_t order = 1;
    uint32_t bot = 0;
    uint8_t owner = 0;
    FVector at{};
    int64_t due = 0;
    uint32_t group = 0;   // an exchange's lines share it
    bool reply = false;   // the Loader's answer (a sound, not a row)
    int64_t maxWait = kLineMaxWaitMs;
};
std::deque<Say> g_says;
int64_t g_freeAt = 0;
uint32_t g_group = 0;

void QueueRow(const Bot& b, uint8_t scene, int order, int64_t due, uint32_t group, int64_t maxWait = kLineMaxWaitMs) {
    if (g_says.size() >= 24) return;
    Say y;
    y.scene = scene;
    y.order = static_cast<uint8_t>(order);
    y.bot = b.id;
    y.owner = b.owner;
    y.at = b.pos;
    y.due = due;
    y.group = group;
    y.maxWait = maxWait;
    g_says.push_back(y);
}
// One random row of `scene` (pair: a random two-row exchange, rows 2k-1 and 2k). False when it has no rows.
bool QueueScene(const Bot& b, uint8_t scene, bool pair, int64_t due, int64_t maxWait = kLineMaxWaitMs) {
    const int n = SceneRows(scene);
    if (n <= 0) return false;
    const uint32_t g = ++g_group;
    if (!pair) {
        QueueRow(b, scene, static_cast<int>(Roll(1, n)), due, g, maxWait);
        return true;
    }
    const int k = static_cast<int>(Roll(0, (n + 1) / 2 - 1));
    QueueRow(b, scene, 2 * k + 1, due, g, maxWait);
    if (2 * k + 2 <= n) QueueRow(b, scene, 2 * k + 2, due, g, maxWait);
    return true;
}
bool QueueIdle(int64_t now) {
    return g_says.empty() && now >= g_freeAt && !coop::hero_chatter::Busy() && !coop::story_reactions::Busy() &&
           !HV::StoryActive();
}
// A command's own line (HJ_*_CMD_*): 40% of the time, and only when nothing else is waiting to be said.
void QueueCmdLine(const Bot& b, uint8_t scene, bool pair, int64_t now) {
    if (Roll(1, 100) > kCmdLinePct) return;
    if (!QueueIdle(now)) {
        UE_LOGI("hyperion_bots: %s skipped -- the line queue is busy", kScenes[scene]);
        return;
    }
    QueueScene(b, scene, pair, now, kCmdWaitMs);
}
// Jack's WANDER_OFF one-liner, picked at random among the rows that fit the botched order: row 4 ("I said the
// GENERATORS!") only when the order was Fix Power (Kam 12-12; the old Fix Transformers id is taken as it).
bool WanderOffRowFits(int row, uint8_t cmd) {
    if (row == 4) return cmd == N::kJackCmdRepair;
    return true;
}
bool QueueWanderOff(const Bot& b, uint8_t cmd, int64_t now) {
    std::vector<int> rows;
    for (int r = 1, n = SceneRows(kSCWanderOff); r <= n; ++r)
        if (WanderOffRowFits(r, cmd)) rows.push_back(r);
    if (rows.empty()) return false;
    QueueRow(b, kSCWanderOff, rows[static_cast<size_t>(Roll(0, static_cast<int>(rows.size()) - 1))], now, ++g_group);
    return true;
}
void ReleaseWander(uint32_t bot, int64_t at) {
    if (Bot* b = Find(bot); b && b->mode == N::kJackModeWander && b->wanderGo > at) b->wanderGo = at;
}
// The rows of `scene` in order, all of them (a FIRST scene's lines at their moments are queued one by one instead).
void QueueOrder(const Bot& b, uint8_t scene, int order, int64_t due, uint32_t group) {
    if (SceneRows(scene) >= order) QueueRow(b, scene, order, due, group);
}

void TickSays(int64_t now) {
    if (g_says.empty()) return;
    Say& y = g_says.front();
    if (now < y.due) return;
    // Kam 12-12: a Loader bought mid-call talked over Jack's call. While any Tim's call rings or runs, every queued
    // line waits (its wait clock held, so a long call never drops it).
    if (coop::jack_calls::HostCallBusy()) {
        for (Say& s : g_says)
            if (s.due < now) s.due = now;
        return;
    }
    if (now - y.due > y.maxWait) {
        const uint32_t g = y.group;
        if (y.scene == kSCOrderBad || y.scene == kSCWanderOff) ReleaseWander(y.bot, now);   // never got a turn: it goes anyway
        UE_LOGI("hyperion_bots: %s row %u held %lld s -- dropped with its exchange", kScenes[y.scene],
                static_cast<unsigned>(y.order), static_cast<long long>((now - y.due) / 1000));
        while (!g_says.empty() && g_says.front().group == g) g_says.pop_front();
        return;
    }
    if (now < g_freeAt || coop::hero_chatter::Busy() || coop::story_reactions::Busy() || HV::StoryActive()) return;
    Say say = y;
    g_says.pop_front();
    Bot* sb = Find(say.bot);
    if (say.reply) {   // the Loader answers Jack: one of its barks, from its body, for every peer (the pose's cue)
        if (sb && sb->revealed) {
            HostCue(*sb, kCueReply, static_cast<uint8_t>(Roll(0, 3)));
            sb->nextPose = 0;
            g_freeAt = now + kReplyLenMs + Roll(kLineGapMinMs, kLineGapMaxMs);
        }
        return;
    }
    if (sb) say.at = sb->pos;
    bool jack = false;
    FVector from = say.at;
    const int ms = PlayLine(say.scene, say.order, say.owner, say.at, &jack, &from);
    g_freeAt = now + ms + Roll(kLineGapMinMs, kLineGapMaxMs);
    // it drives off as Jack's WANDER_OFF begins, right after its rant (Kam 12-12); with no such line queued, mid-rant
    const bool offNext = !g_says.empty() && g_says.front().scene == kSCWanderOff && g_says.front().bot == say.bot;
    if (say.scene == kSCOrderBad && !offNext) ReleaseWander(say.bot, now + kRantLeadMs);
    if (say.scene == kSCWanderOff) ReleaseWander(say.bot, now);
    // a Jack HJ_LOADER_* line near his standing Loader: it answers after his line
    if (ms > 0 && jack && say.scene < kSCFirst && sb && sb->revealed && sb->item == N::kJackItemLoader &&
        std::hypot(Dist2D(from, sb->pos), from.Z - sb->pos.Z) <= kReplyNearCm) {
        Say r = say;
        r.reply = true;
        r.due = now + ms + Roll(kReplyMinMs, kReplyMaxMs);
        g_says.push_front(r);
        g_freeAt = r.due;
    }
    N::JackShopPayload p{};
    p.op = N::kJackOpLine;
    p.id = say.bot;
    p.slot = say.owner;
    p.cue = say.scene;
    p.cueArg = say.order;
    p.x = say.at.X; p.y = say.at.Y; p.z = say.at.Z;
    Send(p);
}

void HostCue(Bot& b, uint8_t cue, uint8_t arg) {
    if (cue != kCueWarn && cue != kCueDigi && NowMs() < b.warnUntil) return;   // the warning is never cut
    b.cue = cue;
    b.cueArg = arg;
    ++b.cueSeq;
    PlayCue(b);   // the host's own copy
}

// ---- HOST: the walk ----

void Repath(Bot& b, const FVector& goal, int64_t now) {
    b.nav.at = now;
    b.nav.goal = goal;
    b.nav.idx = 1;
    b.nav.pts.clear();
    void* ctx = JA::WorldCtx();
    std::vector<FVector> pts;
    bool ok = ctx && E::FindNavPath(ctx, b.pos, goal, pts);
    if (ctx && !ok) {
        const FVector ext{150.f, 150.f, 300.f};
        FVector f2 = b.pos, t2 = goal;
        const bool pf = E::ProjectToNav(ctx, b.pos, ext, &f2), pt = E::ProjectToNav(ctx, goal, ext, &t2);
        if (pf || pt) ok = E::FindNavPath(ctx, f2, t2, pts);
    }
    b.nav.ok = ok && pts.size() >= 2;
    if (b.nav.ok) b.nav.pts = std::move(pts);
}

// Moves `b` toward `goal` along the NavMesh (straight at it when there is no path), feet kept on the ground. True once
// there.
bool Walk(Bot& b, const FVector& goal, float speed, float dt, int64_t now, bool turnInPlace) {
    if (Dist2D(b.pos, goal) < 60.f) return true;
    if (b.nav.at == 0 || now - b.nav.at > 1500 || Dist2D(goal, b.nav.goal) > 150.f) Repath(b, goal, now);
    FVector next = goal;
    if (b.nav.ok) {
        while (b.nav.idx < b.nav.pts.size() && Dist2D(b.pos, b.nav.pts[b.nav.idx]) < 40.f) ++b.nav.idx;
        if (b.nav.idx < b.nav.pts.size()) next = b.nav.pts[b.nav.idx];
    }
    const float want = YawTo(b.pos, next);
    const float diff = WrapDeg(want - b.yaw);
    if (turnInPlace && std::fabs(diff) > kLoaderTurnStartDeg) {   // the Loader stops and turns in place
        if (!b.turning) {
            b.turning = true;
            HostCue(b, kCueServoUp);
        }
        SetClip(b, diff > 0.f ? kLTurnL : kLTurnR);
        const float step = kLoaderTurnDegS * dt;
        b.yaw = WrapDeg(b.yaw + std::clamp(diff, -step, step));
        return false;
    }
    if (b.turning) {
        b.turning = false;
        HostCue(b, kCueServoDown);
    }
    const float turnRate = turnInPlace ? 90.f : 360.f;
    b.yaw = WrapDeg(b.yaw + std::clamp(diff, -turnRate * dt, turnRate * dt));
    const float d = Dist2D(b.pos, next);
    const float move = std::min(d, speed * dt);   // never more than its speed this tick
    FVector to = b.pos;
    if (d > 0.1f) {
        to.X += (next.X - b.pos.X) / d * move;
        to.Y += (next.Y - b.pos.Y) / d * move;
    }
    // the step's guards: ground under it within a step's height, and the NavMesh there
    float gz = 0.f;
    void* ctx = JA::WorldCtx();
    FVector onNav{};
    const bool ground = JA::Ground(to, kMaxStepZCm + 20.f, 250.f, &gz, nullptr) && std::fabs(gz - b.pos.Z) <= kMaxStepZCm;
    const bool nav = ctx && E::ProjectToNav(ctx, to, FVector{60.f, 60.f, 200.f}, &onNav);
    if (!ground || !nav) {
        b.blocked = true;
        return false;
    }
    b.blocked = false;
    to.Z = gz;
    b.pos = to;
    return false;
}

void OpenDoors(Bot& b, int64_t now) {
    if (now < b.nextDoorLook) return;
    b.nextDoorLook = now + kDoorLookMs;
    if (g_doorsAt == 0 || now - g_doorsAt > 30000) {
        g_doorsAt = now;
        g_doors.clear();
        for (void* d : R::FindObjectsByClass(L"door_C"))
            if (d && R::IsLive(d) && !R::NameStartsWith(R::NameOf(d), L"Default__"))
                g_doors.emplace_back(d, R::InternalIndexOf(d));
    }
    for (auto& [door, idx] : g_doors) {
        if (!R::IsLiveByIndex(door, idx)) continue;
        FVector at{};
        if (!E::TryGetActorLocation(door, at) || Dist2D(at, b.pos) > kDoorReachCm || std::fabs(at.Z - b.pos.Z) > 250.f)
            continue;
        bool open = true;
        if (!ue_wrap::door::TryReadOpenIntent(door, open) || open) continue;
        const bool ok = ue_wrap::door::CallDoorOpen(door, /*bypass*/ false);   // a locked door stays shut
        UE_LOGI("hyperion_bots: %s opens a door (%s)", ItemName(b.item), ok ? "ok" : "refused");
        if (ok && b.item == N::kJackItemClaptrap && now - b.lastDoorLine > kDoorLineGapMs) {
            b.lastDoorLine = now;
            QueueScene(b, kSCDoor, false, now, kChatWaitMs);
        }
        return;
    }
}

// The Loader with nowhere to walk (Stay, or a patrol with no waypoints): it stands guard and signals now and then.
void StandGuard(Bot& b, int64_t now) {
    if (b.item != N::kJackItemLoader) {
        SetClip(b, kCIdle);
        return;
    }
    if (b.walking || b.turning || b.clip == kLWalk || b.clip == kLTurnL || b.clip == kLTurnR) {
        b.walking = false;
        if (b.turning) { b.turning = false; HostCue(b, kCueServoDown); }
        SetClip(b, kLIdle);
        b.pauseUntil = now + Roll(kPauseMinMs, kPauseMaxMs);
    }
    if (now >= b.pauseUntil) {
        const bool sig = Roll(1, 100) <= kSignalPct;
        SetClip(b, sig ? kLSignal : kLIdle);
        if (sig) HostCue(b, kCueSignal);
        b.pauseUntil = now + (sig ? kSignalMs : Roll(kPauseMinMs * 3, kPauseMaxMs * 3));
    }
}

// Follow peer b.leader (the CL4P unit's default; the Loader's when told): it rolls / walks after him on the NavMesh,
// opens doors, digistructs beside him when left far behind, and faces him while it waits.
void Follow(Bot& b, float dt, int64_t now) {
    const bool loader = b.item == N::kJackItemLoader;
    void* body = BodyOf(b.leader);
    FVector him{};
    ue_wrap::FRotator face{};
    if (!body || !E::TryGetActorLocation(body, him)) {   // its leader is gone or down: it waits
        StandGuard(b, now);
        b.walking = false;
        return;
    }
    E::TryGetActorRotation(body, face);
    float gz = 0.f;
    FVector himFeet = him;
    if (JA::Ground(him, 50.f, 250.f, &gz, nullptr)) himFeet.Z = gz;
    const float d = Dist2D(b.pos, himFeet);
    const FVector back = Fwd(face.Yaw);
    const float behind = kClapBehindCm + (loader ? 60.f : 0.f);
    // left far behind, or with no path to him: only past the waits, and once per kCatchUpGapMs
    const bool far = d > kCatchUpCm;
    const bool noPath = (b.walking && b.nav.at != 0 && !b.nav.ok) || b.blocked;
    b.farSince = far ? (b.farSince ? b.farSince : now) : 0;
    b.noPathSince = noPath ? (b.noPathSince ? b.noPathSince : now) : 0;
    const bool catchUp = (b.farSince && now - b.farSince > kCatchUpFarMs) ||
                         (b.noPathSince && now - b.noPathSince > kCatchUpNoPathMs);
    if (catchUp && (b.lastTeleport == 0 || now - b.lastTeleport > kCatchUpGapMs)) {
        b.lastTeleport = now;
        b.farSince = b.noPathSince = 0;
        b.blocked = false;
        FVector to{himFeet.X - back.X * behind, himFeet.Y - back.Y * behind, himFeet.Z};
        FVector nav = to;
        if (void* ctx = JA::WorldCtx(); ctx && E::ProjectToNav(ctx, to, FVector{200.f, 200.f, 300.f}, &nav)) to = nav;
        HostCue(b, kCueDigi);   // gone from here...
        b.pos = to;
        b.yaw = YawTo(b.pos, himFeet);
        b.nav = Nav{};
        HostCue(b, kCueDigi);   // ...and digistructed beside him
        UE_LOGI("hyperion_bots: %s digistructs after slot %u (%.0f m behind, %s)", ItemName(b.item),
                static_cast<unsigned>(b.leader), d / 100.f, far ? "left far behind" : "no path");
        return;
    }
    const float startCm = kClapFollowCm + (loader ? 80.f : 0.f), stopCm = kClapStopCm + (loader ? 80.f : 0.f);
    if (!b.walking && d > startCm) b.walking = true;
    if (b.walking && d < stopCm) b.walking = false;
    if (b.walking) {
        const FVector goal{himFeet.X - back.X * behind, himFeet.Y - back.Y * behind, himFeet.Z};
        if (loader) {
            Walk(b, goal, kLoaderFollowSpeed, dt, now, true);
            if (!b.turning) SetClip(b, kLWalk);
        } else {
            Walk(b, goal, d > kClapRunCm ? kClapRunSpeed : kClapSpeed, dt, now, false);
            SetClip(b, kCMove);
        }
        OpenDoors(b, now);
        return;
    }
    if (loader) {
        if (b.turning) { b.turning = false; HostCue(b, kCueServoDown); }
        if (b.clip != kLSignal) SetClip(b, kLIdle);
    } else {
        SetClip(b, kCIdle);
    }
    const float diff = WrapDeg(YawTo(b.pos, himFeet) - b.yaw);
    b.yaw = WrapDeg(b.yaw + std::clamp(diff, -(loader ? 60.f : 180.f) * dt, (loader ? 60.f : 180.f) * dt));
    // the CL4P unit's Jack / CL4P exchanges, every few minutes while it follows its buyer
    if (!loader && b.leader == b.owner && d < 1000.f) {
        if (b.nextLine == 0) b.nextLine = now + Roll(kIdleLineMinMs, kIdleLineMaxMs);
        if (now >= b.nextLine) {
            b.nextLine = now + Roll(kIdleLineMinMs, kIdleLineMaxMs);
            QueueScene(b, kSCIdle, true, now, kChatWaitMs);
        }
    }
}

void BuildRing(Bot& b) {
    b.ring.clear();
    void* ctx = JA::WorldCtx();
    const float cx = (kBaseX0 + kBaseX1) * 0.5f, cy = (kBaseY0 + kBaseY1) * 0.5f;
    std::vector<FVector> want;
    if (std::hypot(b.pos.X - cx, b.pos.Y - cy) < kNearBaseCm) {
        const float x0 = kBaseX0 - kRingOutCm, x1 = kBaseX1 + kRingOutCm, y0 = kBaseY0 - kRingOutCm,
                    y1 = kBaseY1 + kRingOutCm;
        want = {{x0, y0, kBaseZ}, {cx, y0, kBaseZ}, {x1, y0, kBaseZ}, {x1, cy, kBaseZ},
                {x1, y1, kBaseZ}, {cx, y1, kBaseZ}, {x0, y1, kBaseZ}, {x0, cy, kBaseZ}};
    } else {
        for (int i = 0; i < 8; ++i) {
            const FVector f = Fwd(i * 45.f);
            want.push_back(FVector{b.pos.X + f.X * kPodRingCm, b.pos.Y + f.Y * kPodRingCm, b.pos.Z});
        }
    }
    for (const FVector& w : want) {
        FVector on = w;
        if (ctx && E::ProjectToNav(ctx, w, FVector{400.f, 400.f, 900.f}, &on)) b.ring.push_back(on);
    }
    // start at the waypoint nearest the pod
    size_t best = 0;
    float bestD = 1e30f;
    for (size_t i = 0; i < b.ring.size(); ++i)
        if (const float d = Dist2D(b.ring[i], b.pos); d < bestD) { bestD = d; best = i; }
    b.wp = best;
    UE_LOGI("hyperion_bots: the Loader's patrol has %zu of %zu waypoints on the NavMesh (%s)", b.ring.size(),
            want.size(), want.size() == 8 && std::hypot(b.pos.X - cx, b.pos.Y - cy) < kNearBaseCm ? "the base's perimeter"
                                                                                                   : "a ring round its pod");
}

// ---- every peer: the lamp ----

bool NightNow() {   // visitor_light's rule: the game's hour; on when the clock does not read
    int32_t h = 0, m = 0, d = 0;
    if (!ue_wrap::daynightcycle::ReadTimeZ(h, m, d)) return true;
    return h >= kNightFromHour || h < kNightUntilHour;
}
bool DarkNow() {
    if (NightNow()) return true;
    ue_wrap::power_control::UnitPower u;   // the base lights unpowered (a blackout): dark indoors by day too
    return ue_wrap::power_control::ReadUnitPower(u) && !u.light;
}

void TickLamp(Bot& b, bool dark, float dt) {
    if (!b.copy.Live()) return;
    const bool loader = b.item == N::kJackItemLoader;
    if (!b.lampTried || (b.lamp && !R::IsLiveByIndex(b.lamp, b.lampIdx))) {
        if (b.lampTried) return;   // the lamp died with a copy that lives: not made twice
        b.lampTried = true;
        b.lamp = ue_wrap::scs_rig::AddGlowLightAt(b.copy.actor, b.copy.comp, kLampColor, loader ? kLoaderLamp : kClapLamp,
                                                  loader ? kLoaderLampRadius : kClapLampRadius,
                                                  loader ? kLoaderLampAhead : kClapLampAhead, 0.f,
                                                  (loader ? kLoaderLampZ : kClapLampZ) - b.copy.feetOffset);
        b.lampIdx = b.lamp ? R::InternalIndexOf(b.lamp) : -1;
        b.lampLevel = 0.f;
        if (b.lamp) E::SetSceneComponentVisibility(b.lamp, false, false);
        UE_LOGI("hyperion_bots: %s %u lamp %s", ItemName(b.item), b.id, b.lamp ? "made" : "NOT made");
        return;
    }
    if (!b.lamp) return;
    const float want = dark ? 1.f : 0.f;
    if (b.lampLevel == want) return;
    const float step = dt / kLampFadeS;
    const float was = b.lampLevel;
    b.lampLevel = want > was ? std::min(want, was + step) : std::max(want, was - step);
    E::SetLightIntensity(b.lamp, (loader ? kLoaderLamp : kClapLamp) * b.lampLevel);
    if ((was <= 0.f) != (b.lampLevel <= 0.f)) E::SetSceneComponentVisibility(b.lamp, b.lampLevel > 0.f, false);
}

// Every peer: the armed hunter (its clip off the pose) glows red at the eye, pulsing with the beeps, and its beeping
// countdown follows it. BL2's Anim_LoaderEXP_SelfDestructLegs turns Switch_EyeGlow / Switch_PowerCore on; our copy has
// one material, so a light stands in for that glow.
void TickFuse(Bot& b, int64_t now) {
    if (!b.hunter || !b.copy.Live()) return;
    const bool armed = Armed(b);
    if (g_fuseBot == b.id && HV::WorldPlaying(kStepChannel)) HV::WorldMove(kStepChannel, b.pos.X, b.pos.Y, b.pos.Z + 120.f);
    if (!b.fuseLampTried) {
        if (!armed) return;
        b.fuseLampTried = true;
        b.fuseLamp = ue_wrap::scs_rig::AddGlowLightAt(b.copy.actor, b.copy.comp, kFuseLampColor, kFuseLamp, kFuseLampRadius,
                                                      kFuseLampAhead, 0.f, kFuseLampZ - b.copy.feetOffset);
        b.fuseLampIdx = b.fuseLamp ? R::InternalIndexOf(b.fuseLamp) : -1;
        UE_LOGI("hyperion_bots: the hunter %u armed -- red eye light %s", b.id, b.fuseLamp ? "made" : "NOT made");
    }
    if (!b.fuseLamp || !R::IsLiveByIndex(b.fuseLamp, b.fuseLampIdx)) return;
    if (!armed) {
        E::SetSceneComponentVisibility(b.fuseLamp, false, false);
        return;
    }
    const float t = static_cast<float>(now % 100000) / 1000.f;
    const float pulse = 0.35f + 0.65f * (0.5f + 0.5f * std::sin(t * kFusePulseHz * 6.2831853f));
    E::SetSceneComponentVisibility(b.fuseLamp, true, false);
    E::SetLightIntensity(b.fuseLamp, kFuseLamp * (b.clip == kLShake ? 1.f : pulse));
}

// Every peer (Kam 12-12, "basically all new events"): the hunter's hunt is a game event, as Perfect Cell's visit is --
// lib_C::setEvent on its copy from the hunt's start (it stands unboxed) to its end (Remove: the blast, a kill's blast,
// its digistruct). It brings no music of its own, so the game's event track is left on. A copy gone under us (a level
// change) took the state with its world; the new copy sets it again.
constexpr bool kHuntEventTrackOff = false;
void HuntEventOff(Bot& b) {
    if (!b.eventCtx) return;
    const bool live = R::IsLiveByIndex(b.eventCtx, b.eventCtxIdx);
    const bool ok = live && ue_wrap::votv_lib::SetEvent(false, kHuntEventTrackOff, b.eventCtx);
    UE_LOGI("hyperion_bots: the hunter %u's event state %s", b.id, ok ? "cleared" : "gone with its copy");
    b.eventCtx = nullptr;
    b.eventCtxIdx = -1;
}
void TickHuntEvent(Bot& b) {
    if (b.eventCtx && !R::IsLiveByIndex(b.eventCtx, b.eventCtxIdx)) {
        b.eventCtx = nullptr;
        b.eventCtxIdx = -1;
    }
    if (b.eventCtx || !b.hunter || !b.revealed || !b.copy.Live()) return;
    if (!ue_wrap::votv_lib::SetEvent(true, kHuntEventTrackOff, b.copy.actor)) return;
    b.eventCtx = b.copy.actor;
    b.eventCtxIdx = R::InternalIndexOf(b.copy.actor);
    UE_LOGI("hyperion_bots: the hunter %u's hunt -- event state set", b.id);
}

// ---- HOST: the tasks ----

struct Skip { void* obj; int64_t until; };
std::vector<Skip> g_skips;
std::vector<std::pair<void*, int32_t>> g_switches;
int64_t g_switchesAt = 0;
std::vector<std::pair<void*, int64_t>> g_lit;   // light groups the Loader turned on, and when
uint8_t g_lastMask = 0, g_tripped = 0;
bool g_maskKnown = false;

bool Skipped(void* obj, int64_t now) {
    for (const Skip& k : g_skips)
        if (k.obj == obj && now < k.until) return true;
    return false;
}
void SkipFor(void* obj, int64_t now, int64_t ms) {
    for (Skip& k : g_skips)
        if (k.obj == obj) { k.until = now + ms; return; }
    g_skips.push_back({obj, now + ms});
}
bool InBase(const FVector& p) {
    return p.X > kBaseX0 - kBaseSlackCm && p.X < kBaseX1 + kBaseSlackCm && p.Y > kBaseY0 - kBaseSlackCm &&
           p.Y < kBaseY1 + kBaseSlackCm;
}

void EndTask(Bot& b) {
    b.task = kTaskNone;
    b.taskObj = nullptr;
    b.taskIdx = -1;
    b.taskBit = -1;
    b.workUntil = 0;
    b.nav = Nav{};
}

bool StartTask(Bot& b, uint8_t task, void* obj, int bit, const FVector& at, int64_t now) {
    FVector stand = at;
    void* ctx = JA::WorldCtx();
    const float ext = task == kTaskServer ? 220.f : 120.f;   // a server stands in a rack: its floor is further out
    if (!ctx || !E::ProjectToNav(ctx, at, FVector{ext, ext, 250.f}, &stand)) {
        SkipFor(obj, now, kSkipMs);
        UE_LOGI("hyperion_bots: %s skips a target with no NavMesh beside it", ItemName(b.item));
        return false;
    }
    if (Dist2D(stand, b.pos) > kTaskRangeCm) {
        SkipFor(obj, now, kSkipMs);
        UE_LOGI("hyperion_bots: %s skips a target %.0f m away (too far)", ItemName(b.item), Dist2D(stand, b.pos) / 100.f);
        return false;
    }
    std::vector<FVector> path;
    if (!E::FindNavPath(ctx, b.pos, stand, path) || path.size() < 2) {
        SkipFor(obj, now, kSkipMs);
        UE_LOGI("hyperion_bots: %s skips a target with no NavMesh path to it", ItemName(b.item));
        return false;
    }
    b.task = task;
    b.taskObj = obj;
    b.taskIdx = R::InternalIndexOf(obj);
    b.taskBit = bit;
    b.taskAt = at;
    b.taskStand = stand;
    b.taskSince = now;
    b.workUntil = 0;
    b.nav = Nav{};
    b.pauseUntil = 0;
    UE_LOGI("hyperion_bots: %s %u heads for a %s at (%.0f, %.0f, %.0f)", ItemName(b.item), b.id,
            task == kTaskSwitch ? "light switch" : task == kTaskBreaker ? "tripped breaker"
                                 : task == kTaskServer ? "broken server" : "broken generator", at.X,
            at.Y, at.Z);
    return true;
}

// HOST, the Loader on Patrol: watches the panel for a trip and the base's switches for a dark group.
bool FindKeepTask(Bot& b, int64_t now) {
    namespace PC = ue_wrap::power_control;
    {   // only a Loader patrolling the base keeps it (majin_buu's base boxes, plus the patrol ring's margin)
        const float cx = (kBaseX0 + kBaseX1) * 0.5f, cy = (kBaseY0 + kBaseY1) * 0.5f;
        if (std::hypot(b.pos.X - cx, b.pos.Y - cy) > kNearBaseCm) return false;
    }
    if (void* panel = PC::EnsureResolved() ? PC::Panel() : nullptr) {
        uint8_t mask = 0;
        bool disabled = false;
        if (PC::ReadPress(panel, mask)) {
            if (g_maskKnown) {
                const uint8_t dropped = static_cast<uint8_t>(g_lastMask & ~mask & 0x1F);
                int n = 0;
                for (int i = 0; i < 5; ++i) n += (dropped >> i) & 1;
                if (n >= 2) {   // two or more at once: a trip (a blackout, a solar), not a player's choice
                    g_tripped |= dropped;
                    UE_LOGI("hyperion_bots: the panel tripped (0x%02X -> 0x%02X)", g_lastMask, mask);
                }
            }
            g_tripped &= static_cast<uint8_t>(~mask);   // back on, by anyone
            g_lastMask = mask;
            g_maskKnown = true;
            PC::ReadDisabled(panel, disabled);
            if (g_tripped && !disabled && !Skipped(panel, now)) {
                for (int bit = 0; bit < 5; ++bit) {
                    if (!(g_tripped & (1u << bit))) continue;
                    FVector at{};
                    void* lever = PC::Lever(panel, bit);
                    if (lever && E::TryGetComponentLocation(lever, at)) return StartTask(b, kTaskBreaker, panel, bit, at, now);
                }
            }
        }
    }
    if (!NightNow()) return false;
    namespace LS = ue_wrap::lightswitch;
    if (!LS::EnsureSwitchResolved() || !LS::EnsureResolved()) return false;
    if (g_switchesAt == 0 || now - g_switchesAt > 30000) {
        g_switchesAt = now;
        g_switches.clear();
        for (void* sw : R::FindObjectsByClass(L"lightswitch_C"))
            if (sw && R::IsLive(sw) && !R::NameStartsWith(R::NameOf(sw), L"Default__"))
                g_switches.emplace_back(sw, R::InternalIndexOf(sw));
    }
    // a group the Loader lit that is dark again: a player's choice, left alone a while
    for (size_t i = 0; i < g_lit.size();) {
        bool on = true;
        if (now - g_lit[i].second > 5000 && LS::TryReadActive(g_lit[i].first, on) && !on) {
            SkipFor(g_lit[i].first, now, kPlayerOffMs);
            g_lit[i] = g_lit.back();
            g_lit.pop_back();
            continue;
        }
        ++i;
    }
    void* best = nullptr;
    FVector bestAt{};
    float bestD = 1e30f;
    for (auto& [sw, idx] : g_switches) {
        if (!R::IsLiveByIndex(sw, idx) || Skipped(sw, now)) continue;
        void* root = LS::SwitchRoot(sw);
        bool on = true, gate = false;
        if (!root || Skipped(root, now) || !LS::TryReadActive(root, on) || on) continue;
        if (!LS::TryReadBreaker(root, gate) || !gate) continue;   // its breaker is off: a press moves nothing
        FVector at{};
        if (!E::TryGetActorLocation(sw, at) || !InBase(at)) continue;
        const float d = Dist2D(at, b.pos);
        if (d < bestD) { bestD = d; best = sw; bestAt = at; }
    }
    return best && StartTask(b, kTaskSwitch, best, -1, bestAt, now);
}

// Walks to the task's stand point with care. True when it is at the target.
bool WalkToTask(Bot& b, float dt, int64_t now) {
    float speed = b.item == N::kJackItemLoader ? kTaskSpeed : kClapSpeed;
    for (auto& [door, idx] : g_doors) {
        FVector at{};
        if (R::IsLiveByIndex(door, idx) && E::TryGetActorLocation(door, at) && Dist2D(at, b.pos) < kCarefulDoorCm) {
            speed = std::min(speed, kTaskCarefulSpeed);
            break;
        }
    }
    if (b.nav.ok && b.nav.idx < b.nav.pts.size() && std::fabs(b.nav.pts[b.nav.idx].Z - b.pos.Z) > kCarefulStepCm)
        speed = std::min(speed, kTaskCarefulSpeed);   // steps or a ramp ahead
    const float d = std::hypot(Dist2D(b.pos, b.taskAt), (b.pos.Z + 90.f) - b.taskAt.Z);
    if (Dist2D(b.pos, b.taskAt) < kTaskReachCm && std::fabs(b.taskAt.Z - b.pos.Z) < 250.f) return true;
    if (Walk(b, b.taskStand, speed, dt, now, b.item == N::kJackItemLoader)) {
        if (d < kTaskReachCm + 120.f) return true;   // as near as the NavMesh lets it stand
    }
    b.walking = true;
    if (b.item == N::kJackItemLoader) { if (!b.turning) SetClip(b, kLWalk); }
    else SetClip(b, kCMove);
    OpenDoors(b, now);
    return false;
}

void FaceTask(Bot& b) { b.yaw = YawTo(b.pos, b.taskAt); }

// HOST: the task in hand, one step. True while it has one.
bool RunTask(Bot& b, float dt, int64_t now) {
    if (b.task == kTaskNone) return false;
    if (!R::IsLiveByIndex(b.taskObj, b.taskIdx)) { EndTask(b); return false; }
    if (b.workUntil == 0) {
        if (now - b.taskSince > (b.item == N::kJackItemLoader ? kTaskGiveUpMs : kTaskGiveUpMs * 3)) {   // a generator can be far
            UE_LOGI("hyperion_bots: %s %u gives up on a target it could not reach in time", ItemName(b.item), b.id);
            SkipFor(b.taskObj, now, kSkipMs);
            EndTask(b);
            return false;
        }
        if (!WalkToTask(b, dt, now)) {
            if (b.blocked) {   // its next step left the NavMesh or the ground: the target is dropped
                UE_LOGI("hyperion_bots: %s %u stops: the way to its target leaves the NavMesh", ItemName(b.item), b.id);
                SkipFor(b.taskObj, now, kSkipMs);
                b.blocked = false;
                EndTask(b);
                SetClip(b, b.item == N::kJackItemLoader ? kLIdle : kCIdle);
                return false;
            }
            return true;
        }
        b.walking = false;
        if (b.turning) { b.turning = false; HostCue(b, kCueServoDown); }
        FaceTask(b);
        if (ClapWork(b.task)) {
            b.workUntil = now + kRepairWorkMs;
            SetClip(b, kCStumped);   // GUESS: BL2's "stumped" fiddle reads as tinkering
            b.nextClank = now;
        } else {
            b.workUntil = now + kPressMs;
            SetClip(b, kLSignal);
            HostCue(b, kCueSignal);
        }
        return true;
    }
    if (ClapWork(b.task) && now >= b.nextClank) {   // the work's clanks: BL2's CL4P foley, on every peer
        b.nextClank = now + kRepairClankMs;
        HostCue(b, kCueWork, static_cast<uint8_t>(Roll(0, 3)));
        b.nextPose = 0;
    }
    if (now < b.workUntil) return true;
    // the press, through the game's own verb (the lanes' host seams send it on)
    bool ok = false;
    void* player = coop::players::Registry::Get().Local();
    switch (b.task) {
    case kTaskSwitch: {
        void* root = ue_wrap::lightswitch::SwitchRoot(b.taskObj);
        ok = ue_wrap::lightswitch::CallUse(b.taskObj);
        bool on = false;
        if (root && ue_wrap::lightswitch::TryReadActive(root, on) && on) g_lit.emplace_back(root, now);
        else if (root) SkipFor(root, now, kSkipMs);   // pressed and still dark (a gate, a lamp out): not again soon
        break;
    }
    case kTaskBreaker:
        ok = player && ue_wrap::power_control::PressLever(b.taskObj, player, b.taskBit);
        if (!ok) SkipFor(b.taskObj, now, 30000);
        break;
    case kTaskGen: {
        ue_wrap::generator::Row r{};
        if (ue_wrap::generator::ReadRow(b.taskObj, r) && r.broken) ok = ue_wrap::generator::Repair(b.taskObj);
        if (ok) ++b.repaired;
        else SkipFor(b.taskObj, now, kSkipMs);
        break;
    }
    case kTaskServer: {   // the box's own fix(), the verb the Omega's fix_servers and the repair puzzle's end call
        namespace S = ue_wrap::serverbox;
        if (S::EnsureBreakResolved() && S::EnsureRepairResolved() && S::ReadIsBroken(b.taskObj)) ok = S::CallFix(b.taskObj);
        if (ok) ++b.repaired;
        else SkipFor(b.taskObj, now, kSkipMs);
        break;
    }
    default: break;
    }
    UE_LOGI("hyperion_bots: %s %u %s (%s)", ItemName(b.item), b.id,
            b.task == kTaskSwitch ? "presses a light switch" : b.task == kTaskBreaker ? "flips a breaker back on"
                                  : b.task == kTaskServer ? "fixes a server" : "repairs a generator",
            ok ? "ok" : "refused");
    if (ok && b.item == N::kJackItemLoader) HostCue(b, kCueAck, 0);
    EndTask(b);
    SetClip(b, b.item == N::kJackItemLoader ? kLIdle : kCIdle);
    b.pauseUntil = now + 800;
    return true;
}

// HOST: whether any generator is broken (Fix Power has work). The generator rows, as BrainRepair reads them.
bool AnyGenBroken() {
    namespace G = ue_wrap::generator;
    std::vector<void*> gens;
    if (!G::EnsureResolved()) return false;
    G::ReadGenerators(gens);
    for (void* g : gens) {
        G::Row r{};
        if (g && G::ReadRow(g, r) && r.broken) return true;
    }
    return false;
}

// HOST, the CL4P unit on Repair: the next broken generator, or done and back to following.
void BrainRepair(Bot& b, float dt, int64_t now) {
    if (RunTask(b, dt, now)) return;
    if (now < b.pauseUntil) return;
    namespace G = ue_wrap::generator;
    std::vector<void*> gens;
    if (G::EnsureResolved()) G::ReadGenerators(gens);
    void* best = nullptr;
    FVector bestAt{};
    float bestD = 1e30f;
    for (void* g : gens) {
        G::Row r{};
        if (!g || Skipped(g, now) || !G::ReadRow(g, r) || !r.broken) continue;
        FVector at{};
        void* btn = G::ActivateButton(g);
        if (!(btn && E::TryGetComponentLocation(btn, at)) && !E::TryGetActorLocation(g, at)) continue;
        const float d = Dist2D(at, b.pos);
        if (d < bestD) { bestD = d; best = g; bestAt = at; }
    }
    if (best && StartTask(b, kTaskGen, best, -1, bestAt, now)) return;
    UE_LOGI("hyperion_bots: %s %u repairs done (%d mended) -- following again", ItemName(b.item), b.id, b.repaired);
    if (b.repaired > 0) QueueScene(b, Roll(0, 1) ? kSCTransfDone : kSCRepairDone, false, now);   // Fix Power: one pool
    b.repaired = 0;
    b.mode = N::kJackCmdFollow;
    b.nextPose = 0;
}

// HOST, the CL4P unit on Fix Servers (the Omega's fix_servers): the next broken signal server, or done and following.
void BrainServers(Bot& b, float dt, int64_t now) {
    if (RunTask(b, dt, now)) return;
    if (now < b.pauseUntil) return;
    namespace S = ue_wrap::serverbox;
    std::vector<void*> boxes;
    if (S::EnsureBreakResolved()) S::ReadServers(boxes);
    void* best = nullptr;
    FVector bestAt{};
    float bestD = 1e30f;
    for (void* box : boxes) {
        FVector at{};
        if (!box || Skipped(box, now) || !S::ReadIsBroken(box) || !E::TryGetActorLocation(box, at)) continue;
        const float d = Dist2D(at, b.pos);
        if (d < bestD) { bestD = d; best = box; bestAt = at; }
    }
    if (best && StartTask(b, kTaskServer, best, -1, bestAt, now)) return;
    UE_LOGI("hyperion_bots: %s %u server fixes done (%d mended) -- following again", ItemName(b.item), b.id, b.repaired);
    if (b.repaired > 0) QueueScene(b, kSCServersDone, false, now);
    b.repaired = 0;
    b.mode = N::kJackCmdFollow;
    b.nextPose = 0;
}

// HOST, the CL4P unit on Patrol: the Omega's patrol circles the player who asked. A ring of waypoints round where he
// stands, walked once, then laid again round where he is now; one it cannot step to is passed by.
void ClapRing(Bot& b) {
    b.ring.clear();
    void* ctx = JA::WorldCtx();
    FVector c = b.pos;
    if (void* body = BodyOf(b.leader)) E::TryGetActorLocation(body, c);
    for (int i = 0; i < 8; ++i) {
        const FVector f = Fwd(i * 45.f);
        const FVector w{c.X + f.X * kClapRingCm, c.Y + f.Y * kClapRingCm, c.Z};
        FVector on = w;
        if (ctx && E::ProjectToNav(ctx, w, FVector{300.f, 300.f, 400.f}, &on)) b.ring.push_back(on);
    }
    size_t best = 0;
    float bestD = 1e30f;
    for (size_t i = 0; i < b.ring.size(); ++i)
        if (const float d = Dist2D(b.ring[i], b.pos); d < bestD) { bestD = d; best = i; }
    b.wp = best;
    b.ringLeft = static_cast<int>(b.ring.size());
}
void ClapPatrol(Bot& b, float dt, int64_t now) {
    if (b.ring.size() < 2 || b.ringLeft <= 0) {
        ClapRing(b);
        if (b.ring.size() < 2) { Follow(b, dt, now); return; }   // no ground round him: it keeps by him instead
    }
    if (now < b.pauseUntil) return;
    const bool there = Walk(b, b.ring[b.wp], kClapSpeed, dt, now, false);
    b.walking = true;
    SetClip(b, kCMove);
    if (there || b.blocked) {
        b.blocked = false;
        b.wp = (b.wp + 1) % b.ring.size();
        --b.ringLeft;
        b.nav = Nav{};
        b.walking = false;
        SetClip(b, kCIdle);
        b.pauseUntil = now + Roll(600, 1800);
    }
}

void Patrol(Bot& b, float dt, int64_t now) {
    if (RunTask(b, dt, now)) return;   // keeping the base first
    if (now >= b.nextKeepLook && now >= b.pauseUntil) {
        b.nextKeepLook = now + kKeepLookMs;
        if (FindKeepTask(b, now)) return;
    }
    if (b.ring.size() < 2) {   // nowhere to walk
        StandGuard(b, now);
        return;
    }
    if (now < b.pauseUntil) return;
    if (b.clip == kLIdle || b.clip == kLSignal || b.clip == kLUnbox) SetClip(b, kLWalk);
    const bool there = Walk(b, b.ring[b.wp], kLoaderSpeed, dt, now, true);
    b.walking = true;
    if (!b.turning) SetClip(b, kLWalk);
    if (b.clip == kLWalk && now >= b.nextServo) {
        b.nextServo = now + Roll(kServoMinMs, kServoMaxMs);
        HostCue(b, (g_rng() & 1) ? kCueServoUp : kCueServoDown);
    }
    if (there) {
        b.wp = (b.wp + 1) % b.ring.size();
        b.nav = Nav{};
        b.walking = false;
        const bool sig = Roll(1, 100) <= kSignalPct;
        SetClip(b, sig ? kLSignal : kLIdle);
        if (sig) HostCue(b, kCueSignal);
        b.pauseUntil = now + (sig ? kSignalMs : Roll(kPauseMinMs, kPauseMaxMs));
    }
}

// HOST: whether any signal server is broken (Fix Servers has work). The boxes, as BrainServers reads them.
bool AnyServerBroken() {
    namespace S = ue_wrap::serverbox;
    std::vector<void*> boxes;
    if (!S::EnsureBreakResolved()) return true;   // unread: nothing greyed
    S::ReadServers(boxes);
    for (void* box : boxes)
        if (box && S::ReadIsBroken(box)) return true;
    return false;
}

// HOST: the world's half of the radial's grey-outs (Fix Power, Fix Servers); a change goes out with the next Poses.
void RefreshWorldAvail() {
    const bool power = AnyGenBroken(), servers = AnyServerBroken();
    if (power == g_powerBroken && servers == g_serverBroken) return;
    g_powerBroken = power;
    g_serverBroken = servers;
    for (Bot& b : g_bots)
        if (b.item == N::kJackItemClaptrap) b.nextPose = 0;
}

// HOST: the unit's own half of the radial's grey-outs (CantDo), read ~2 Hz and again for a command. Cheap: no
// NavMesh reads (Patrol and Turn On always have a fallback), the box's holder from the prop sync's tables.
void RefreshAvail(Bot& b, int64_t now) {
    if (b.item != N::kJackItemClaptrap || b.hunter) return;
    b.availAt = now + kAvailMs;
    uint8_t av = 0;
    uint8_t holder = kNoPack;
    const bool folded = b.mode == N::kJackCmdOff;
    if (now < b.busyUntil || b.task != kTaskNone) av |= kAvBusy;
    if (folded) {   // Turn On: who carries the box
        if (BoxLive(b)) {
            if (coop::prop_hold::HostHolds(b.box)) holder = static_cast<uint8_t>(coop::players::Registry::Get().LocalPeerId());
            else if (const int d = coop::remote_prop::DrivingSlotOf(b.box); d >= 0 && d < coop::players::kMaxPeers)
                holder = static_cast<uint8_t>(d);
        }
    }
    const uint8_t leader = folded ? kNoPack : b.leader;
    if (av != b.avail || leader != b.shownLeader || holder != b.holder) b.nextPose = 0;
    b.avail = av;
    b.shownLeader = leader;
    b.holder = holder;
}

// HOST: a hunter cue, on the wire with the very next pose (a later cue in the same 100 ms would replace it there).
void HuntCue(Bot& b, uint8_t cue, uint8_t arg = 0) {
    HostCue(b, cue, arg);
    b.nextPose = 0;
}

// HOST: the hunter's self-destruct (BL2's EXP: Anim_LoaderEXP_SelfDestructLegs, then Anim_LoaderEXP_Explode): the wind-up
// where it stands, the countdown bark and a sprint at him, then the PreCharge shake and the blast (the Tick sets it off).
void HuntArmed(Bot& b, const FVector* feet, float dt, int64_t now) {
    const int64_t t = now - b.armAt;
    if (t < kHuntWindMs) {   // the wind-up
        b.walking = false;
        if (feet) b.yaw = WrapDeg(b.yaw + std::clamp(WrapDeg(YawTo(b.pos, *feet) - b.yaw), -120.f * dt, 120.f * dt));
        SetClip(b, kLSuicide);
        return;
    }
    if (!b.counted && !b.precharged && t >= kHuntCountMs) {   // after Suicide_Start has played out on the voice channel
        b.counted = true;
        HuntCue(b, kCueExpCount, static_cast<uint8_t>(Roll(0, 1)));
    }
    const bool onHim = feet && std::hypot(Dist2D(b.pos, *feet), b.pos.Z - feet->Z) <= kHuntBlastCm;
    if (!b.precharged && (onHim || !feet || t >= kHuntWindMs + kHuntDashMs)) {
        b.precharged = true;
        b.walking = false;
        b.nav = Nav{};
        SetClip(b, kLShake);
        HuntCue(b, kCueExpPre);
        b.blowAt = now + kHuntPreMs;
        b.blowWin = true;
        UE_LOGI("hyperion_bots: HOST the hunter %u shakes -- %s, it goes off in %lld ms", b.id,
                onHim ? "on its target" : feet ? "its sprint ran out" : "its target is gone", static_cast<long long>(kHuntPreMs));
        return;
    }
    if (b.precharged || !feet) return;
    Walk(b, *feet, kHuntSpeed, dt, now, false);
    b.walking = true;
    SetClip(b, kLSprint);
    OpenDoors(b, now);
}

// HOST: the hunter EXP-Loader runs at its target (his feet) on the NavMesh, opening doors; stuck for a while, it
// digistructs closer (Follow's catch-up); within kHuntArmCm its self-destruct starts (HuntArmed). Hit: it flinches.
void Hunt(Bot& b, float dt, int64_t now) {
    if (b.blowAt && !b.armAt) return;   // killed: it falls
    void* body = BodyOf(b.prey);
    FVector him{};
    const bool haveHim = body && E::TryGetActorLocation(body, him);
    FVector feet{him.X, him.Y, him.Z - 90.f};
    float gz = 0.f;
    if (haveHim && JA::Ground(him, 50.f, 250.f, &gz, nullptr)) feet.Z = gz;
    if (b.armAt) {   // armed: nothing stops it now but its death
        HuntArmed(b, haveHim ? &feet : nullptr, dt, now);
        return;
    }
    if (!haveHim) {   // down or gone: it waits (the Tick sends it off after a minute)
        if (!b.targetGoneAt) b.targetGoneAt = now;
        StandGuard(b, now);
        b.walking = false;
        return;
    }
    b.targetGoneAt = 0;
    if (now < b.flinchUntil) {   // a hit: HardFlinch where it stands
        b.walking = false;
        return;
    }
    const float d3 = std::hypot(Dist2D(b.pos, feet), b.pos.Z - feet.Z);
    // the spotting bark: him in sight within kHuntSpotCm; once more after losing him past kHuntLoseCm
    if (b.spotted && d3 > kHuntLoseCm) b.spotted = false;
    if (!b.spotted && d3 <= kHuntSpotCm && d3 > kHuntArmCm &&
        JA::Clear(FVector{b.pos.X, b.pos.Y, b.pos.Z + 180.f}, FVector{him.X, him.Y, him.Z + 40.f})) {
        b.spotted = true;
        b.nextBark = now + Roll(kBarkMinMs / 5, kBarkMaxMs / 5);
        HuntCue(b, kCueExpSpot, static_cast<uint8_t>(Roll(0, 5)));
        UE_LOGI("hyperion_bots: HOST the hunter %u spots slot %u %.0f m out", b.id, static_cast<unsigned>(b.prey), d3 / 100.f);
    }
    if (d3 <= kHuntArmCm) {
        b.armAt = now;
        b.walking = false;
        b.nav = Nav{};
        SetClip(b, kLSuicide);
        HuntCue(b, kCueExpArm);
        UE_LOGI("hyperion_bots: HOST the hunter %u is %.1f m from slot %u -- self-destruct sequence", b.id, d3 / 100.f,
                static_cast<unsigned>(b.prey));
        return;
    }
    const bool stuck = b.blocked || (b.nav.at != 0 && !b.nav.ok);
    b.noPathSince = stuck ? (b.noPathSince ? b.noPathSince : now) : 0;
    const float d = Dist2D(b.pos, feet);
    if (b.noPathSince && now - b.noPathSince > kHuntStuckMs && d > kHuntCatchCm + 300.f &&
        (b.lastTeleport == 0 || now - b.lastTeleport > kHuntCatchGapMs)) {
        FVector to{feet.X + (b.pos.X - feet.X) / d * kHuntCatchCm, feet.Y + (b.pos.Y - feet.Y) / d * kHuntCatchCm, feet.Z};
        FVector nav = to;
        if (void* ctx = JA::WorldCtx(); ctx && E::ProjectToNav(ctx, to, FVector{300.f, 300.f, 400.f}, &nav)) to = nav;
        HostCue(b, kCueDigi);
        b.pos = to;
        b.yaw = YawTo(b.pos, feet);
        b.nav = Nav{};
        b.blocked = false;
        b.noPathSince = 0;
        b.lastTeleport = now;
        HostCue(b, kCueDigi);
        UE_LOGI("hyperion_bots: HOST the hunter %u was stuck %.0f m from slot %u -- digistructs %.0f m from him", b.id,
                d / 100.f, static_cast<unsigned>(b.prey), kHuntCatchCm / 100.f);
        return;
    }
    const bool near = d3 <= kHuntNearCm;
    Walk(b, feet, near ? kHuntNearSpeed : kHuntSpeed, dt, now, false);
    b.walking = true;
    SetClip(b, near ? kLWalk : kLRun);
    OpenDoors(b, now);
    if (now >= b.nextServo) {
        b.nextServo = now + Roll(kServoMinMs / 2, kServoMaxMs / 2);
        HostCue(b, (g_rng() & 1) ? kCueServoUp : kCueServoDown);
    }
}

void BrainLoader(Bot& b, float dt, int64_t now) {
    if (now < b.busyUntil) return;   // unboxing
    if (b.nextBark == 0) b.nextBark = now + Roll(kBarkMinMs, kBarkMaxMs);
    if (b.nextServo == 0) b.nextServo = now + Roll(kServoMinMs, kServoMaxMs);
    if (now >= b.nextBark) {
        b.nextBark = now + (b.hunter ? Roll(kBarkMinMs / 5, kBarkMaxMs / 5) : Roll(kBarkMinMs, kBarkMaxMs));
        if (b.hunter) {   // its aggro chatter (vox_aggro), never over the self-destruct
            if (!b.blowAt && !b.armAt) HostCue(b, kCueExpSpot, static_cast<uint8_t>(Roll(0, 5)));
        } else {
            HostCue(b, kCueBark, static_cast<uint8_t>(Roll(0, 3)));
        }
    }
    if (b.hunter) {
        Hunt(b, dt, now);
        return;
    }
    if (b.mode != N::kJackCmdPatrol && b.task != kTaskNone) EndTask(b);
    switch (b.mode) {
    case N::kJackCmdFollow: Follow(b, dt, now); break;
    case N::kJackCmdStay:   StandGuard(b, now); break;
    default:                Patrol(b, dt, now); break;
    }
}

// HOST: the CL4P unit lolly-gags: legs to random NavMesh spots, wobbling; at each a stare, a dance or a spin. Then home
// to its buyer, the pair of lines, and back to its old mode.
void BrainWander(Bot& b, float dt, int64_t now) {
    void* ctx = JA::WorldCtx();
    if (b.wanderGo != 0) {   // ranting: it stands and fidgets until its line is under way
        if (now < b.wanderGo) {
            b.walking = false;
            SetClip(b, kCStumped);
            return;
        }
        b.wanderGo = 0;
        b.wanderUntil = now + kWanderMs;
        b.spinUntil = now + 1000;   // a confused spin, then off it goes
        UE_LOGI("hyperion_bots: %s %u drives off to lolly-gag", ItemName(b.item), b.id);
    }
    if (now >= b.wanderUntil) {   // home
        void* body = BodyOf(b.owner);
        FVector him{};
        float gz = 0.f;
        if (!body || !E::TryGetActorLocation(body, him)) {   // nobody to come home to: just stop
            b.mode = b.prevMode ? b.prevMode : N::kJackCmdFollow;
            b.nextPose = 0;
            return;
        }
        if (JA::Ground(him, 50.f, 250.f, &gz, nullptr)) him.Z = gz;
        if (Dist2D(b.pos, him) > kClapTeleportCm) {   // far: digistruct closer, as its follow does
            b.leader = b.owner;
            Follow(b, dt, now);
            return;
        }
        if (Dist2D(b.pos, him) > kBackCm) {
            Walk(b, him, kClapSpeed, dt, now, false);
            SetClip(b, kCMove);
            OpenDoors(b, now);
            return;
        }
        QueueScene(b, kSCWanderBack, true, now);
        b.mode = b.prevMode ? b.prevMode : N::kJackCmdFollow;
        b.leader = b.owner;
        b.walking = false;
        b.nav = Nav{};
        b.nextPose = 0;
        SetClip(b, kCIdle);
        UE_LOGI("hyperion_bots: %s %u is back from its wander -> %s", ItemName(b.item), b.id,
                b.mode == N::kJackCmdStay ? "Stay" : b.mode == N::kJackCmdRepair ? "Repair" : "Follow");
        return;
    }
    if (now < b.spinUntil) {   // a spin on the spot
        b.yaw = WrapDeg(b.yaw + kSpinDegS * dt);
        SetClip(b, kCRotate);
        return;
    }
    if (now < b.stareUntil) return;   // staring at something (a dance or a panic now and then)
    if (!b.wanderLeg || now >= b.legUntil) {
        for (int tries = 0; tries < 6; ++tries) {
            const float a = static_cast<float>(Roll(0, 359));
            const float d = static_cast<float>(Roll(static_cast<int64_t>(kWanderMinCm), static_cast<int64_t>(kWanderMaxCm)));
            const FVector f = Fwd(a);
            const FVector want{b.pos.X + f.X * d, b.pos.Y + f.Y * d, b.pos.Z};
            FVector on{};
            if (ctx && E::ProjectToNav(ctx, want, FVector{400.f, 400.f, 600.f}, &on)) {
                b.wanderGoal = on;
                b.wanderLeg = true;
                b.legUntil = now + kWanderLegMs;
                b.nav = Nav{};
                break;
            }
        }
        if (!b.wanderLeg) { b.stareUntil = now + 2000; return; }
    }
    const bool there = Walk(b, b.wanderGoal, kWanderSpeed, dt, now, false);
    if (b.blocked) {   // off the NavMesh: another spot
        b.blocked = false;
        b.wanderLeg = false;
        b.stareUntil = now + 1000;
        SetClip(b, kCIdle);
        return;
    }
    if (there) {   // there: something to do
        b.wanderLeg = false;
        const int64_t r = Roll(1, 100);
        if (r <= 30) {
            b.spinUntil = now + Roll(800, 1600);
            HostCue(b, kCueServoUp);
        } else if (r <= 50) {
            SetClip(b, Roll(0, 1) ? kCDance : kCPanic);
            b.stareUntil = now + static_cast<int64_t>(kClapClips[b.clip].seconds * 1000.f);
        } else {
            SetClip(b, kCIdle);
            b.stareUntil = now + Roll(2000, 6000);
        }
        return;
    }
    b.yaw = WrapDeg(b.yaw + std::sin(static_cast<float>(now % 100000) * 0.006f) * kWobbleDeg * dt * 6.f);   // the weave
    SetClip(b, kCMove);
    OpenDoors(b, now);
}

// HOST: Turn On, the box let go: it unfolds where the box came to rest -- on the NavMesh by it (in water or over a
// ledge: the nearest walkable spot, else the box's last rest on the ground, else a digistruct beside who asked) --
// the cube goes, Unfold plays, then it follows who asked from that spot with a fresh path. `beside` >= 0: it
// digistructs beside that player instead (Turn On in a pack; a lost cube, beside the host), `why` said in the log.
void Unfold(Bot& b, int64_t now, int beside = -1, const char* why = nullptr) {
    void* ctx = JA::WorldCtx();
    FVector at = b.pos, on{};
    const char* how = "where the box lies (no NavMesh near)";
    bool digi = false;
    if (beside >= 0) {
        void* body = BodyOf(beside);
        if (!body) body = BodyOf(coop::players::Registry::Get().LocalPeerId());   // gone: beside the host
        FVector him{};
        if (body && E::TryGetActorLocation(body, him)) {
            at = FVector{him.X, him.Y, him.Z - 90.f};
            if (ctx && E::ProjectToNav(ctx, at, FVector{400.f, 400.f, 600.f}, &on)) at = on;
        }
        how = why ? why : "beside a player";
        digi = true;
    } else if (ctx && E::ProjectToNav(ctx, b.pos, FVector{300.f, 300.f, 600.f}, &on)) {
        at = on;
        how = "by the box";
    } else if (ctx && b.haveRest && E::ProjectToNav(ctx, b.lastRest, FVector{400.f, 400.f, 600.f}, &on)) {
        at = on;
        how = "at the box's last rest";
        digi = true;
    } else if (void* body = BodyOf(b.onBy); ctx && body) {
        FVector him{};
        if (E::TryGetActorLocation(body, him) &&
            E::ProjectToNav(ctx, FVector{him.X, him.Y, him.Z - 90.f}, FVector{400.f, 400.f, 600.f}, &on)) {
            at = on;
            how = "beside who asked (the box is off the NavMesh)";
            digi = true;
        }
    }
    float gz = 0.f;
    if (JA::Ground(at, 100.f, 300.f, &gz, nullptr)) at.Z = gz;
    if (BoxLive(b)) {
        JA::TraceIgnore(b.box, false);
        E::DestroyActor(b.box);   // the prop sync's destroy seam takes it off every peer
    }
    b.box = nullptr;
    b.boxIdx = -1;
    b.boxKey.clear();   // boxHash stays: a pack still holding that cube gives it up (TickPack)
    b.pocketed = false;
    b.packSlot = b.claimSlot = kNoPack;
    b.awaySince = 0;
    b.pos = at;
    b.pitch = b.roll = 0.f;
    b.mode = N::kJackCmdFollow;
    b.leader = b.onBy;
    b.onAt = b.freeAt = 0;
    b.walking = false;
    b.blocked = false;
    b.nav = Nav{};
    b.farSince = b.noPathSince = 0;
    b.lastTeleport = now;   // the feet may rise to the new spot this tick
    b.ring.clear();
    b.ringLeft = 0;
    SetClip(b, kCUnfold);
    b.busyUntil = now + static_cast<int64_t>(kClapClips[kCUnfold].seconds * 1000.f);
    HostCue(b, digi ? kCueDigi : kCueServoUp);
    b.nextPose = 0;
    UE_LOGI("hyperion_bots: HOST the CL4P unit %u unfolds %s at (%.0f, %.0f, %.0f) -- following slot %u", b.id, how, at.X,
            at.Y, at.Z, static_cast<unsigned>(b.leader));
}

// HOST: the cube is out of the world. Back under its key (dropped, taken out of a container): him again. In a pack
// (the host's own, read here; a client's, by its claim) or a container: he is in there, hidden, nothing spawned.
// Nowhere for kLostMs (destroyed, sold, its carrier gone with it): a true loss, he digistructs back beside the host.
// He never comes back while his cube exists anywhere, and no second cube is ever made.
void BoxAway(Bot& b, int64_t now) {
    if (now < b.boxLookAt) return;
    b.boxLookAt = now + 250;   // the key read a few times a second (a miss catches the object index up)
    if (void* a = coop::prop_key_index::Find(b.boxKey)) {
        AdoptBox(b, a, b.pocketed ? (b.packSlot == kInChest ? "taken out of a container" : "dropped from a pack") : "found again");
        return;
    }
    if (now < b.awayCheckAt) return;
    b.awayCheckAt = now + kAwayCheckMs;
    const uint8_t me = static_cast<uint8_t>(coop::players::Registry::Get().LocalPeerId());
    uint8_t where = kNoPack;
    PackHit h;
    void* chest = nullptr;
    int32_t chestIdx = -1;
    if (PackFind(b.boxHash, h)) where = me;
    else if (b.claimSlot < coop::players::kMaxPeers && now - b.claimAt < kClaimFreshMs && BodyOf(b.claimSlot)) where = b.claimSlot;
    else if (ChestFind(b.boxKey, false, &chest, &chestIdx)) where = kInChest;
    // a client's drop whose spawn did not keep the key: a fresh cube at that carrier's feet, just after
    if (where == kNoPack && b.pocketed && b.packSlot < coop::players::kMaxPeers && b.packSlot != me &&
        now - b.claimAt < kClaimFreshMs + kDropFindMs) {
        FVector feet{};
        if (void* body = BodyOf(b.packSlot); body && E::TryGetActorLocation(body, feet)) {
            std::vector<void*> taken;
            for (const Bot& o : g_bots)
                if (o.box && &o != &b) taken.push_back(o.box);
            if (void* c = FindBoxNear(feet, kDropFindCm, taken, 0, true)) {
                AdoptBox(b, c, "a fresh drop at its carrier's feet");
                return;
            }
        }
    }
    if (where == kInChest) b.awayCheckAt = now + 3 * kAwayCheckMs;   // the containers' read is the dear one
    if (where != kNoPack) {
        if (!b.pocketed || b.packSlot != where) {
            if (where == kInChest) UE_LOGI("hyperion_bots: HOST the CL4P unit %u is in a container (its cube, key kept)", b.id);
            else UE_LOGI("hyperion_bots: HOST the CL4P unit %u is in slot %u's pack (its cube, key kept)", b.id, static_cast<unsigned>(where));
            b.nextPose = 0;
        }
        b.pocketed = true;
        b.packSlot = where;
        b.awaySince = 0;
        FVector feet{};
        if (where < coop::players::kMaxPeers)
            if (void* body = BodyOf(where); body && E::TryGetActorLocation(body, feet)) b.pos = FVector{feet.X, feet.Y, feet.Z - 90.f};
        if (b.onAt) {   // Turn On in a pack: up beside its carrier, the pack's cube gone (a client's own sweep takes its)
            if (where == me && !PackRemove(h)) UE_LOGW("hyperion_bots: HOST the host's pack kept the CL4P unit %u's cube", b.id);
            if (where == kInChest && !RemoveAt(chest, chestIdx, false))
                UE_LOGW("hyperion_bots: HOST the container kept the CL4P unit %u's cube", b.id);
            Unfold(b, now, where < coop::players::kMaxPeers ? where : b.onBy, "beside its carrier (Turn On in a pack)");
        }
        return;
    }
    if (!b.awaySince) {
        b.awaySince = now;
        UE_LOGI("hyperion_bots: HOST the CL4P unit %u's cube is in no pack, container or world -- %lld s before it counts as lost",
                b.id, static_cast<long long>(kLostMs / 1000));
    }
    if (now - b.awaySince < kLostMs) return;
    if (ChestFind(b.boxKey, true)) {   // a drone's cargo, an ATV's trunk
        b.pocketed = true;
        b.packSlot = kInChest;
        b.awaySince = 0;
        b.nextPose = 0;
        return;
    }
    b.onBy = me;
    Unfold(b, now, me, "beside the host (its cube is gone: destroyed, sold, or its carrier left)");
}

// HOST, mode Off: the fold, then its one cube. The cube's place is the unit's (the hand and the world move it); out of
// the world, BoxAway. Turn On waits for the hand to let go (asked to).
void BrainOff(Bot& b, int64_t now) {
    b.walking = false;
    if (b.clip != kCFold && b.clip != kCFolded) {
        SetClip(b, kCFold);
        b.foldDoneAt = now + static_cast<int64_t>(kClapClips[kCFold].seconds * 1000.f);
    }
    if (b.clip == kCFold) {
        if (now < b.foldDoneAt) return;
        SetClip(b, kCFolded);
        b.nextPose = 0;
        b.lastRest = b.pos;
        b.haveRest = true;
        if (b.onAt) { Unfold(b, now); return; }   // Turn On while it folded: straight back up
        b.boxFails = 0;
        b.boxKey.clear();
        b.pocketed = false;
        b.packSlot = b.claimSlot = kNoPack;
        b.awaySince = 0;
        if (SpawnBox(b)) JA::TraceIgnore(b.box, true);   // the bots' ground traces never stand on it
        else { b.boxRetryAt = now + kBoxRetryMs; ++b.boxFails; }
        return;
    }
    if (!BoxLive(b)) {
        b.box = nullptr;
        if (!b.boxKey.empty()) { BoxAway(b, now); return; }
        // its cube never came (the spawn failed, or went before its key was read): its first one, a few tries
        if (b.onAt) { Unfold(b, now); return; }
        if (now < b.boxRetryAt || b.boxFails >= 5) return;
        b.boxRetryAt = now + kBoxRetryMs;
        if (SpawnBox(b)) { JA::TraceIgnore(b.box, true); b.boxFails = 0; }
        else ++b.boxFails;
        b.nextPose = 0;
        return;
    }
    if (b.boxKey.empty()) {   // the key is written in the cube's init, after the spawn returns
        if (const std::wstring k = KeyOf(b.box); !k.empty()) {
            b.boxKey = k;
            b.boxHash = KeyHash(k);
            b.nextPose = 0;
            UE_LOGI("hyperion_bots: HOST the CL4P unit %u's cube is key %ls", b.id, k.c_str());
        }
    }
    if (b.pocketed) { b.pocketed = false; b.packSlot = kNoPack; b.nextPose = 0; }
    const FVector was = b.pos;
    if (!FromBox(b)) return;
    const FVector mid = [&] { const FVector m = Turn(ue_wrap::FRotator{b.pitch, b.yaw, b.roll}, FVector{kFoldCx, 0.f, kFoldCz});
                              return FVector{b.pos.X + m.X, b.pos.Y + m.Y, b.pos.Z + m.Z}; }();
    const bool still = std::hypot(Dist2D(was, b.pos), b.pos.Z - was.Z) < 0.5f;
    float gz = 0.f;
    if (still && JA::Ground(mid, 10.f, kBoxZ * 0.5f + 60.f, &gz, nullptr)) {
        b.lastRest = FVector{mid.X, mid.Y, gz};
        b.haveRest = true;
    }
    if (!b.onAt) return;
    void* me = coop::players::Registry::Get().Local();
    if (me) E::ReleaseMainPlayerGrabIfHolding(me, b.box);   // the host's own hand lets go here; a client's on the ask
    const bool held = coop::prop_hold::HostHolds(b.box) || coop::remote_prop::IsActorDrivenByOtherThan(b.box, -1);
    if (held && now - b.onAt < kDropWaitMs) return;
    if (!b.freeAt) b.freeAt = now;
    if (still || now - b.freeAt >= 1500 || now - b.onAt >= kDropWaitMs + 1500) Unfold(b, now);   // landed, or long enough
}

void BrainClaptrap(Bot& b, float dt, int64_t now) {
    if (now < b.busyUntil) return;   // the arrival dance
    // its buyer gone a minute (left the game, or down): it says bye and digistructs away
    if (!BodyOf(b.owner)) {
        if (b.ownerGoneAt == 0) b.ownerGoneAt = now;
    } else {
        b.ownerGoneAt = 0;
    }
    if (b.mode == N::kJackModeWander) {
        BrainWander(b, dt, now);
        return;
    }
    if (b.mode == N::kJackCmdRepair || b.mode == N::kJackCmdTransf) {
        BrainRepair(b, dt, now);
        return;
    }
    if (b.mode == N::kJackCmdServers) {
        BrainServers(b, dt, now);
        return;
    }
    if (b.task != kTaskNone) EndTask(b);
    if (b.mode == N::kJackCmdOff) {   // powered down and folded into its box: no wheels, no lamp, no chatter
        BrainOff(b, now);
        return;
    }
    if (b.mode == N::kJackCmdPatrol) {
        ClapPatrol(b, dt, now);
        return;
    }
    if (b.mode == N::kJackCmdStay) {
        b.walking = false;
        SetClip(b, kCIdle);
        return;
    }
    Follow(b, dt, now);
}

// Every peer, the CL4P unit: its cube in this peer's own pack. Folded: a client tells the host it holds him (the
// host reads its own pack in BoxAway). Up (Turn On, or back after a loss): the pack's cube is not him any more, so it
// goes -- a second CL4P cube never stays.
void TickPack(Bot& b, int64_t now, bool host) {
    if (b.item != N::kJackItemClaptrap || !b.boxHash || now < b.packSweepAt) return;
    b.packSweepAt = now + kPackSweepMs;
    PackHit h;
    if (!PackFind(b.boxHash, h)) return;
    if (b.mode == N::kJackCmdOff) {
        if (host) return;
        N::JackShopPayload p{};
        p.op = N::kJackOpBoxHeld;
        p.item = b.item;
        p.id = b.id;
        p.seq = b.boxHash;
        p.result = 1;
        auto& reg = coop::players::Registry::Get();
        p.slot = static_cast<uint8_t>(reg.LocalPeerId());
        N::Session* s = Sess();
        if (s && s->connected()) s->SendReliable(N::ReliableKind::JackShop, &p, sizeof(p));
        return;
    }
    if (PackRemove(h)) UE_LOGI("hyperion_bots: the CL4P unit %u is up -- his cube leaves this peer's pack", b.id);
    else UE_LOGW("hyperion_bots: the CL4P unit %u is up but this peer's pack kept his cube (removeInventoryItem refused)", b.id);
}

void Reveal(Bot& b, int64_t now, bool host) {
    if (b.revealed) return;
    b.revealed = true;
    if (host) {
        FVector at{};
        float yaw = 0.f;
        if (coop::moonshot::ExitPlace(b.id, &at, &yaw)) { b.pos = at; b.yaw = yaw; }
        b.leader = b.owner;
        if (b.hunter) {   // Jack's EXP-Loader: out of its box and at him
            b.mode = N::kJackModeHunt;
            SetClip(b, kLUnbox);
            b.busyUntil = now + static_cast<int64_t>(kLoaderClips[kLUnbox].seconds * 1000.f);
            b.huntUntil = b.busyUntil + kHuntMaxMs;
            b.hp = kHuntHp;
            HuntCue(b, kCueExpSpawn, static_cast<uint8_t>(Roll(0, 3)));   // its spawn bark (Start_Aggro) as it unboxes
        } else if (b.item == N::kJackItemLoader) {
            b.mode = N::kJackCmdPatrol;
            SetClip(b, kLUnbox);
            b.busyUntil = now + static_cast<int64_t>(kLoaderClips[kLUnbox].seconds * 1000.f);
            b.dieAt = now + static_cast<int64_t>(kLoaderLifeMin) * 60000;
            BuildRing(b);
        } else {
            b.mode = N::kJackCmdFollow;
            SetClip(b, kCDance);
            b.busyUntil = now + static_cast<int64_t>(kClapClips[kCDance].seconds * 1000.f);
        }
    }
    b.target = b.pos;
    b.targetYaw = b.yaw;
    UE_LOGI("hyperion_bots: %s %u steps out at (%.0f, %.0f, %.0f)", ItemName(b.item), b.id, b.pos.X, b.pos.Y, b.pos.Z);
}

void Remove(uint32_t id, bool destroyed) {
    for (auto it = g_bots.begin(); it != g_bots.end(); ++it) {
        if (it->id != id) continue;
        if (it->revealed && !(destroyed && it->hunter)) coop::moonshot::Digistruct(it->pos);   // a blown hunter: no flash
        if (g_fuseBot == id) {
            HV::WorldStop(kStepChannel);
            g_fuseBot = 0;
        }
        if (it->revealed && destroyed && it->hunter) {   // every peer: BL2's EXP blast (Suicide_Explode) and its tail
            const FVector at{it->pos.X, it->pos.Y, it->pos.Z + 100.f};
            if (HV::WorldPlay(kStepChannel, kExpSfx, HV::Event::Burst, -1, false, at.X, at.Y, at.Z, kExpBlastGain, 0) >= 0)
                HV::WorldRange(kStepChannel, kExpBlastRangeCm);
            const int tail = g_wheelBot == 0 ? kWheelChannel : kVoiceChannel;   // the wheel channel when no CL4P rolls
            if (HV::WorldPlay(tail, kExpSfx, HV::Event::PowerDown, -1, false, at.X, at.Y, at.Z, kExpBlastGain, 0) >= 0)
                HV::WorldRange(tail, kExpBlastRangeCm);
        }
        if (g_wheelBot == id) {
            HV::WorldStop(kWheelChannel);
            g_wheelBot = 0;
        }
        HuntEventOff(*it);
        DropBox(*it);
        if (PackHit h; it->boxHash && PackFind(it->boxHash, h) && PackRemove(h))   // he left: his cube is not a spare
            UE_LOGI("hyperion_bots: the CL4P unit %u's cube leaves this peer's pack with him", id);
        JA::Kill(it->copy);
        UE_LOGI("hyperion_bots: %s %u %s", ItemName(it->item), id, destroyed ? "destroyed" : "gone");
        g_bots.erase(it);
        return;
    }
}

void ClearAll(const char* why) {
    if (!g_bots.empty()) UE_LOGI("hyperion_bots: %zu bots gone (%s)", g_bots.size(), why);
    for (Bot& b : g_bots) {
        HuntEventOff(b);
        DropBox(b);
        JA::Kill(b.copy);
    }
    g_bots.clear();
    g_says.clear();
    if (g_wheelBot) HV::WorldStop(kWheelChannel);
    g_wheelBot = 0;
    coop::moonshot::Clear();
}

// HOST: a bot leaves (End to every peer), after its farewell line is queued.
void HostEnd(Bot& b) {
    N::JackShopPayload p = PoseOf(b, N::kJackOpEnd);
    p.result = 0;
    Send(p);
    Remove(b.id, false);
}

// HOST: the hunter's end. `blast`: it goes off where it stands -- on its target (`hurts`: the damage and the force) or
// killed (the look and a push); else it digistructs away (Remove's flash). Every peer is told (End); jack_calls hears
// how it went: WIN when it blew up on him, DEAD otherwise.
namespace X = ue_wrap::explosion;
void HunterEnd(Bot& b, bool blast, bool hurts) {
    const uint8_t target = b.prey;
    const uint32_t id = b.id;
    bool caught = false;   // WIN: he is inside the blast as it goes off
    if (blast && hurts) {
        FVector him{};
        if (void* body = BodyOf(target); body && E::TryGetActorLocation(body, him))
            caught = std::hypot(Dist2D(him, b.pos), him.Z - (b.pos.Z + 100.f)) <= kHuntBlastRadius;
    }
    if (blast) {
        if (X::ResolveNow(X::Cls::Explosion)) {
            const float loc[3] = {b.pos.X, b.pos.Y, b.pos.Z + 100.f}, rot[3] = {0.f, 0.f, 0.f}, scale[3] = {1.f, 1.f, 1.f};
            const X::Params p{hurts ? kHuntBlastDamage : 0.f, kHuntBlastRadius, hurts ? kHuntBlastForce : kHuntBlastForce * 0.3f,
                              0.f, 0.f, false, false};
            void* e = nullptr;
            {
                coop::explosion_sync::LaneSpawnScope scope;
                e = X::SpawnDeferred(X::Cls::Explosion, loc, rot, scale, p, nullptr);
            }
            UE_LOGI("hyperion_bots: HOST the hunter %u goes off at (%.0f, %.0f, %.0f) -- %s, blast %p", id, b.pos.X, b.pos.Y,
                    b.pos.Z, hurts ? "on its target (damage + force)" : "killed (the look alone)", e);
        } else {
            UE_LOGW("hyperion_bots: the explosion class did not resolve -- the hunter %u just ends", id);
        }
    } else {
        UE_LOGI("hyperion_bots: HOST the hunter %u gives up on slot %u and digistructs away", id, static_cast<unsigned>(target));
    }
    N::JackShopPayload p = PoseOf(b, N::kJackOpEnd);
    p.result = blast ? 1 : 0;
    Send(p);
    Remove(id, blast);
    UE_LOGI("hyperion_bots: HOST the hunter %u ended -- %s", id, caught ? "slot in the blast (WIN)" : "he lived (DEAD)");
    coop::jack_calls::HostLoaderEnded(target, caught ? N::kJackCallLeadWin : N::kJackCallLeadDead);
}

// HOST: peer `senderSlot` hit hunter `id` (a left click in reach). kHuntHp hits: it falls and goes off harmlessly.
void HostHit(uint32_t id, int senderSlot) {
    Bot* b = Find(id);
    if (!b || !b->hunter || !b->revealed || b->blowAt) return;
    void* body = BodyOf(senderSlot);
    FVector at{};
    if (!body || !E::TryGetActorLocation(body, at) ||
        std::hypot(Dist2D(at, b->pos), at.Z - (b->pos.Z + 90.f)) > kCmdReachCm) {
        UE_LOGI("hyperion_bots: HOST refuses slot %d's hit on the hunter %u (out of reach)", senderSlot, id);
        return;
    }
    const int64_t now = NowMs();
    if (now - b->lastHit < kHitGapMs) return;
    b->lastHit = now;
    --b->hp;
    UE_LOGI("hyperion_bots: HOST slot %d hits the hunter %u (%d left)", senderSlot, id, std::max(0, b->hp));
    if (b->hp > 0) {
        HuntCue(*b, kCueExpHurt, static_cast<uint8_t>(Roll(0, 5)));
        if (!b->armAt && now >= b->busyUntil) {   // not while armed or unboxing
            b->flinchUntil = now + kHuntFlinchMs;
            b->walking = false;
            SetClip(*b, kLFlinch);
        }
        return;
    }
    HuntCue(*b, kCueExpDie, static_cast<uint8_t>(Roll(0, 5)));
    b->blowAt = now + kHuntDieMs;
    b->blowWin = false;
    b->armAt = 0;   // a dead fuse: Hunt leaves it lying
    b->walking = false;
    b->busyUntil = 0;
    SetClip(*b, kLDeath);
}

// ---- every peer: the CL4P unit's wheel loop and roll sounds ----

void TickWheels() {
    FVector me{};
    const bool haveMe = E::TryGetActorLocation(JA::WorldCtx(), me);
    const Bot* best = nullptr;
    float bestD = kWheelHearCm;
    for (Bot& b : g_bots) {
        if (b.item != N::kJackItemClaptrap || !b.revealed) continue;
        const bool rolling = b.clip == kCMove && b.copy.Live();
        if (rolling != b.wasRolling) {   // the roll's start and stop servos, on every peer from the pose's clip
            b.wasRolling = rolling;
            const FVector at{b.pos.X, b.pos.Y, b.pos.Z + 40.f};
            if (HV::WorldPlay(kClapChannel, kClapSfx, rolling ? HV::Event::Rage : HV::Event::Burst, -1, false, at.X, at.Y,
                              at.Z, kClapRollGain, 0) >= 0)
                HV::WorldRange(kClapChannel, kWheelRangeCm);
        }
        if (!rolling || !haveMe) continue;
        const float d = std::hypot(Dist2D(me, b.pos), me.Z - b.pos.Z);
        if (d < bestD) { bestD = d; best = &b; }
    }
    if (!best) {
        if (g_wheelBot) {
            HV::WorldStop(kWheelChannel);
            g_wheelBot = 0;
        }
        return;
    }
    const FVector at{best->pos.X, best->pos.Y, best->pos.Z + 20.f};
    if (g_wheelBot != best->id || !HV::WorldPlaying(kWheelChannel)) {
        if (HV::WorldPlay(kWheelChannel, kClapSfx, HV::Event::SsjLoop, 0, false, at.X, at.Y, at.Z, kWheelGain,
                          static_cast<uint32_t>(Roll(0, 9000))) >= 0) {
            HV::WorldRange(kWheelChannel, kWheelRangeCm);
            g_wheelBot = best->id;
        }
        return;
    }
    HV::WorldMove(kWheelChannel, at.X, at.Y, at.Z);
}

// ---- every peer: the hold-E radial (the Omega Kerfur's) ----

constexpr uint32_t kVkE = 0x45, kVkEscape = 0x1B;
constexpr unsigned kWmKeyDown = 0x0100, kWmKeyUp = 0x0101;
enum : int { kKeyDown = 1, kKeyUp, kKeyEsc, kKeyFoldDown, kKeyFoldUp };
constexpr int64_t kFoldHoldMs = 450;   // E held this long on a folded CL4P box: the radial (a tap is the game's grab)
std::atomic<bool> g_aimFoldA{false};   // the aimed bot is a folded CL4P box
std::atomic<bool> g_eFold{false};      // E went down on one (passed to the game)
uint32_t g_foldBot = 0;                // game thread: that box, until the hold opens the radial or E comes up
int64_t g_foldAt = 0;
std::mutex g_keyMu;
std::vector<int> g_keys;
std::atomic<uint32_t> g_aimA{0};
std::atomic<bool> g_openA{false};
std::atomic<bool> g_eHeld{false};
uint32_t g_menuBot = 0;
bool g_menuOpen = false;
ue_wrap::FRotator g_menuBase{};
float g_curX = 0.f, g_curY = 0.f;
int g_menuSel = -1;
std::mutex g_hudMu;
MenuHud g_hud;
uint32_t g_cmdSeq = 0;
uint32_t g_huntAim = 0;   // the hunter under the crosshair in reach (game thread)

// The radial's slices, clockwise from the top. The CL4P unit has the Omega's (kerfurOmega's getActionOptions: turn off,
// follow, idle, patrol, fix the servers, fix the transformers, pat) and its own Repair Generators; switched off, only
// Turn On. The Omega's get_reports, take_object and equipment are not here (DROP.txt says why).
int Options(const Bot& b, int cmd[kMaxOpts], const char* name[kMaxOpts]) {
    int n = 0;
    auto add = [&](uint8_t c, const char* label) { cmd[n] = c; name[n] = label; ++n; };
    if (b.item == N::kJackItemLoader) {
        add(N::kJackCmdPatrol, "Patrol");
        add(N::kJackCmdFollow, "Follow");
        add(N::kJackCmdStay, "Stay");
        return n;
    }
    if (b.mode == N::kJackCmdOff) {
        add(N::kJackCmdOn, "Turn On");
        return n;
    }
    add(N::kJackCmdFollow, "Follow");
    add(N::kJackCmdStay, "Stay");
    add(N::kJackCmdPatrol, "Patrol");
    add(N::kJackCmdServers, "Fix\nServers");
    add(N::kJackCmdRepair, "Fix\nPower");   // Kam 12-12: Repair Generators + Fix Transformers, one order
    add(N::kJackCmdPat, "Pat");
    add(N::kJackCmdOff, "Turn Off");
    return n;
}
// The CL4P unit's radial: when each option cannot be done right now (Kam 12-12: "he wont do it if its not needed";
// 12-13: "for clap, grey out any option that cannot be done"). Greyed = drawn dim and unpickable on every peer that
// draws the radial (jack_echo_hud); one picked anyway (a race) is refused by the host, his mode kept (OnCommand).
// `slot` is who would give the order (the viewer; on the host, the sender). The host reads its half ~2 Hz
// (RefreshWorldAvail, RefreshAvail) and sends it in every CL4P Pose's `seq`; the rest is the Pose's mode.
//
//   option        greyed when
//   ------------  ---------------------------------------------------------------------------------------------------
//   (every one)   he wanders off after a BAD roll (kJackModeWander: the radial does not open either, "busy being
//                 stupid"); folded (Off): every option but Turn On (the folded radial lists only Turn On)
//   Follow        he already follows this player (mode Follow, leader = slot)
//   Stay          he already stays (mode Stay: the Omega's idle)
//   Patrol        he already patrols round this player (mode Patrol, leader = slot); never for the ground (no ring
//                 round the asker: he follows instead)
//   Fix Servers   no signal server is broken, or he is already on Fix Servers
//   Fix Power     no generator is broken, or he is already on Fix Power
//   Pat           busy: a dance / unfold / arrival clip still plays (busyUntil), or he is at a fix (a task)
//   Turn Off      never while up (already off: the folded radial has only Turn On)
//   Turn On       not off; Turn On already asked (unfolding once let go); in a pack or a container; carried by
//                 another player (the one holding him may: E held on the box is the game's grab, and the host asks
//                 him to let go); never for the ground (Unfold falls back to the box's rest / the asker / the box)
//   Get Reports   not offered: the Omega's get_reports is not in his radial (DROP.txt)
//
// The BAD roll itself forbids nothing up front: it is rolled when an order lands (Pat, Turn Off, Turn On and the
// refusals above are exempt from it). The Loader's radial greys nothing.
bool CantDo(const Bot& b, int cmd, int slot) {
    if (b.item != N::kJackItemClaptrap || b.hunter) return false;
    if (b.mode == N::kJackModeWander) return true;
    const bool sent = IsHost() || (b.avail & kAvSent) != 0;   // an older host's Pose: only the mode's own grey-outs
    if (b.mode == N::kJackCmdOff) {
        if (cmd != N::kJackCmdOn) return true;
        const bool asked = IsHost() ? b.onAt != 0 : b.dropAsk;
        if (asked || b.pocketed) return true;
        if (!sent) return false;
        return b.holder != kNoPack && b.holder != slot;   // no NavMesh check: Unfold always finds a spot
    }
    const bool mine = slot >= 0 && b.shownLeader == static_cast<uint8_t>(slot);
    switch (cmd) {
    case N::kJackCmdOn:      return true;   // not off
    case N::kJackCmdFollow:  return b.mode == N::kJackCmdFollow && mine;
    case N::kJackCmdStay:    return b.mode == N::kJackCmdStay;
    case N::kJackCmdPatrol:  return b.mode == N::kJackCmdPatrol && mine;   // no ring round the asker: Follow
    case N::kJackCmdServers: return b.mode == N::kJackCmdServers || (sent && !g_serverBroken);
    case N::kJackCmdRepair:
    case N::kJackCmdTransf:  return b.mode == N::kJackCmdRepair || b.mode == N::kJackCmdTransf || !g_powerBroken;
    case N::kJackCmdPat:     return sent && (b.avail & kAvBusy) != 0;
    case N::kJackCmdOff:     return false;
    default:                 return false;
    }
}
// A slice shown but not pickable on this peer.
bool Greyed(const Bot& b, int cmd) { return CantDo(b, cmd, coop::players::Registry::Get().LocalPeerId()); }
const char* CmdName(uint8_t c) {
    switch (c) {
    case N::kJackCmdPatrol: return "Patrol";
    case N::kJackCmdFollow: return "Follow";
    case N::kJackCmdStay: return "Stay";
    case N::kJackCmdRepair: return "Fix Power";
    case N::kJackModeWander: return "Wander";
    case N::kJackCmdServers: return "Fix Servers";
    case N::kJackCmdTransf: return "Fix Power (old id)";
    case N::kJackCmdOff: return "Turn Off";
    case N::kJackCmdOn: return "Turn On";
    case N::kJackCmdPat: return "Pat";
    default: return "?";
    }
}

// The bot under the crosshair within reach (0: none): the camera's ray past the bot's middle within its radius.
uint32_t AimedBot() {
    const FVector cam = E::GetCameraLocation();
    const ue_wrap::FRotator r = E::GetCameraRotation();
    const float cp = std::cos(r.Pitch * 3.14159265f / 180.f), sp = std::sin(r.Pitch * 3.14159265f / 180.f);
    const FVector f{std::cos(r.Yaw * 3.14159265f / 180.f) * cp, std::sin(r.Yaw * 3.14159265f / 180.f) * cp, sp};
    if (!std::isfinite(cam.X) || (cam.X == 0.f && cam.Y == 0.f && cam.Z == 0.f)) return 0;
    uint32_t best = 0;
    float bestT = kUseReachCm;
    for (const Bot& b : g_bots) {
        if (!b.revealed || !b.copy.Live() || b.mode == 0) continue;   // a wandering unit is aimed at, for its busy hint
        if (b.pocketed) continue;                                       // in a pack: nothing to aim at
        const bool loader = b.item == N::kJackItemLoader;
        const bool folded = !loader && b.mode == N::kJackCmdOff;   // its box: the folded block's middle
        const float half = folded ? kBoxZ * 0.5f : loader ? kLoaderHalfCm : kClapHalfCm;
        const float rad = folded ? kBoxX * 0.5f : loader ? kLoaderRadiusCm : kClapRadiusCm;
        const FVector fm = folded ? Turn(ue_wrap::FRotator{b.pitch, b.yaw, b.roll}, FVector{kFoldCx, 0.f, kFoldCz}) : FVector{0.f, 0.f, half};
        const FVector c{b.pos.X + fm.X, b.pos.Y + fm.Y, b.pos.Z + fm.Z};
        const FVector v{c.X - cam.X, c.Y - cam.Y, c.Z - cam.Z};
        const float t = v.X * f.X + v.Y * f.Y + v.Z * f.Z;
        if (t <= 0.f || t > bestT + rad) continue;
        const FVector q{v.X - f.X * t, v.Y - f.Y * t, v.Z - f.Z * t};
        const float horiz = std::hypot(q.X, q.Y);
        if (horiz > rad + 20.f || std::fabs(q.Z) > half + 10.f) continue;
        bestT = t;
        best = b.id;
    }
    return best;
}

void CloseRadial() {
    g_menuOpen = false;
    g_menuBot = 0;
    g_menuSel = -1;
    g_openA.store(false, std::memory_order_release);
}

void SendCommand(const Bot& b, uint8_t cmd) {
    N::JackShopPayload p{};
    p.op = N::kJackOpCommand;
    p.id = b.id;
    p.item = b.item;
    p.cue = cmd;
    p.seq = ++g_cmdSeq;
    auto& reg = coop::players::Registry::Get();
    p.slot = reg.LocalPeerId();
    if (void* me = reg.Local(); me && R::IsLive(me)) {
        FVector at{};
        if (E::TryGetActorLocation(me, at)) { p.x = at.X; p.y = at.Y; p.z = at.Z; }
    }
    UE_LOGI("hyperion_bots: asks %s %u to %s", ItemName(b.item), b.id, CmdName(cmd));
    if (IsHost()) {
        OnCommand(p, reg.LocalPeerId());
        return;
    }
    N::Session* s = Sess();
    if (s && s->connected()) s->SendReliable(N::ReliableKind::JackShop, &p, sizeof(p));
}

void SendHit(const Bot& b) {
    N::JackShopPayload p{};
    p.op = N::kJackOpHit;
    p.id = b.id;
    p.item = b.item;
    p.seq = ++g_cmdSeq;
    auto& reg = coop::players::Registry::Get();
    p.slot = reg.LocalPeerId();
    if (void* me = reg.Local(); me && R::IsLive(me)) {
        FVector at{};
        if (E::TryGetActorLocation(me, at)) { p.x = at.X; p.y = at.Y; p.z = at.Z; }
    }
    if (IsHost()) {
        HostHit(b.id, reg.LocalPeerId());
        return;
    }
    N::Session* s = Sess();
    if (s && s->connected()) s->SendReliable(N::ReliableKind::JackShop, &p, sizeof(p));
}

void TickMenu() {
    std::vector<int> keys;
    {
        std::lock_guard<std::mutex> lk(g_keyMu);
        keys.swap(g_keys);
    }
    const bool alive = coop::players::Registry::Get().Local() != nullptr;
    const uint32_t aimAny = alive && !g_menuOpen ? AimedBot() : 0;
    const Bot* aimBot = aimAny ? Find(aimAny) : nullptr;
    const bool aimHunt = aimBot && aimBot->hunter;   // the hunter has no radial: E stays the game's, a left click hits it
    g_huntAim = aimHunt ? aimAny : 0;
    const uint32_t aim = aimHunt ? 0 : aimAny;
    g_aimA.store(aim, std::memory_order_release);
    const auto foldedBox = [](const Bot* b) { return b && b->item == N::kJackItemClaptrap && b->mode == N::kJackCmdOff; };
    g_aimFoldA.store(foldedBox(aim ? Find(aim) : nullptr), std::memory_order_release);
    void* ctrl = alive ? E::GetController(coop::players::Registry::Get().Local()) : nullptr;
    const int64_t tnow = NowMs();
    for (int k : keys) {
        if (k == kKeyFoldDown) { g_foldBot = aim; g_foldAt = tnow; continue; }
        if (k == kKeyFoldUp) { g_foldBot = 0; continue; }
    }
    // E held on a folded box (the game took the press, so it may be in the hand now): the radial, Turn On in it
    if (g_foldBot && !g_menuOpen && tnow - g_foldAt >= kFoldHoldMs) {
        const Bot* fb = Find(g_foldBot);
        if (foldedBox(fb) && fb->copy.Live() && ctrl) {
            g_menuOpen = true;
            g_menuBot = g_foldBot;
            g_menuBase = E::GetControlRotation(ctrl);
            g_curX = g_curY = 0.f;
            g_menuSel = -1;
            g_openA.store(true, std::memory_order_release);
        }
        g_foldBot = 0;
    }
    for (int k : keys) {
        if (k == kKeyFoldDown || k == kKeyFoldUp) continue;
        const Bot* ab = aim ? Find(aim) : nullptr;
        if (k == kKeyDown && !g_menuOpen && ab && ab->mode != N::kJackModeWander && ctrl) {
            g_menuOpen = true;
            g_menuBot = aim;
            g_menuBase = E::GetControlRotation(ctrl);
            g_curX = g_curY = 0.f;
            g_menuSel = -1;
            g_openA.store(true, std::memory_order_release);
        } else if (k == kKeyUp && g_menuOpen) {
            const Bot* b = Find(g_menuBot);
            int cmd[kMaxOpts] = {};
            const char* nm[kMaxOpts] = {};
            if (b && g_menuSel >= 0 && g_menuSel < Options(*b, cmd, nm) && !Greyed(*b, cmd[g_menuSel]))
                SendCommand(*b, static_cast<uint8_t>(cmd[g_menuSel]));
            CloseRadial();
        } else if (k == kKeyEsc && g_menuOpen) {
            CloseRadial();
        }
    }
    const Bot* mb = g_menuOpen ? Find(g_menuBot) : nullptr;
    if (g_menuOpen && (!mb || !alive || !ctrl || !mb->copy.Live())) {
        CloseRadial();
        mb = nullptr;
    }
    int cmd[kMaxOpts] = {};
    const char* nm[kMaxOpts] = {};
    int n = 0;
    if (mb) {   // the mouse picks a slice while the view holds still (VotV's radial)
        n = Options(*mb, cmd, nm);
        const ue_wrap::FRotator now = E::GetControlRotation(ctrl);
        g_curX += WrapDeg(now.Yaw - g_menuBase.Yaw);
        g_curY -= WrapDeg(now.Pitch - g_menuBase.Pitch);
        const float len = std::hypot(g_curX, g_curY);
        if (len > kPickMaxDeg) { g_curX *= kPickMaxDeg / len; g_curY *= kPickMaxDeg / len; }
        E::SetControlRotation(ctrl, g_menuBase);
        if (std::hypot(g_curX, g_curY) > kPickDeadDeg) {
            float ang = std::atan2(g_curX, -g_curY) * 180.f / 3.14159265f;   // 0 up, clockwise
            if (ang < 0.f) ang += 360.f;
            const float slice = 360.f / static_cast<float>(n);
            g_menuSel = static_cast<int>(std::floor((ang + slice * 0.5f) / slice)) % n;
        }
    }
    MenuHud h;
    const Bot* show = mb ? mb : (aim ? Find(aim) : nullptr);
    h.aim = aim != 0 || aimHunt;
    h.open = mb != nullptr;
    if (!show && aimHunt) {
        std::snprintf(h.name, sizeof(h.name), "EXP-Loader");
        h.hunt = true;
    } else if (show) {
        std::snprintf(h.name, sizeof(h.name), "%s%s", ItemName(show->item), show->mode == N::kJackCmdOff ? " (off)" : "");
        n = Options(*show, cmd, nm);
        h.count = n;
        for (int i = 0; i < n; ++i) {
            std::snprintf(h.opts[i], sizeof(h.opts[i]), "%s", nm[i]);
            h.cmd[i] = cmd[i];
            h.off[i] = Greyed(*show, cmd[i]);
        }
        h.mode = show->mode;
        h.busy = show->mode == N::kJackModeWander;
    }
    h.sel = mb ? g_menuSel : -1;
    h.cx = g_curX / kPickMaxDeg;
    h.cy = g_curY / kPickMaxDeg;
    std::lock_guard<std::mutex> lk(g_hudMu);
    g_hud = h;
}

}  // namespace

void SetSession(N::Session* s) { g_session.store(s, std::memory_order_release); }

uint32_t HostDrop(uint8_t item, uint8_t owner, const FVector& land, float yaw) {
    Bot b;
    b.id = g_nextId++;
    b.item = item;
    b.owner = owner;
    b.leader = owner;
    b.t0 = NowMs();
    b.pos = b.land = land;
    b.yaw = b.landYaw = yaw;
    HV::WorldWarm(kSfx);
    HV::WorldWarm(kClapSfx);
    coop::moonshot::Begin(b.id, land, yaw, 0);
    Send(DropOf(b, land, yaw));
    // Jack's call-down now and his landing line at the impact; the first ever of each (per save) has its own scene.
    const bool loader = item == N::kJackItemLoader;
    const uint8_t first = loader ? kSLFirst : kSCFirst;
    const char* key = loader ? "hj_loader_first" : "hj_clap_first";
    const int64_t land_at = b.t0 + coop::moonshot::kFallMs;
    if (!coop::story_once::Done(key) && SceneRows(first) > 0) {
        coop::story_once::Mark(key);
        const uint32_t g = ++g_group;
        QueueOrder(b, first, 1, b.t0, g);         // the call-down
        QueueOrder(b, first, 2, land_at, g);      // on landing
        for (int o = 3; o <= SceneRows(first); ++o) QueueOrder(b, first, o, land_at, g);   // the rest of the exchange
        UE_LOGI("hyperion_bots: %s -- the first-ever lines (%s)", ItemName(item), kScenes[first]);
    } else {
        QueueScene(b, loader ? kSLCall : kSCCall, false, b.t0);
        QueueScene(b, loader ? kSLLand : kSCLand, false, land_at);
    }
    g_bots.push_back(b);
    UE_LOGI("hyperion_bots: %s %u for slot %u by Moonshot to (%.0f, %.0f, %.0f)", ItemName(item), b.id,
            static_cast<unsigned>(owner), land.X, land.Y, land.Z);
    return b.id;
}

int CountOwned(uint8_t item, uint8_t owner) {
    int n = 0;
    for (const Bot& b : g_bots)
        if (b.item == item && b.owner == owner && !b.hunter) ++n;
    return n;
}

uint32_t HostSendHunter(uint8_t target) {
    if (!IsHost()) return 0;
    void* body = BodyOf(target);
    void* ctx = JA::WorldCtx();
    FVector him{};
    if (!body || !ctx || !E::TryGetActorLocation(body, him)) {
        UE_LOGW("hyperion_bots: HOST no body for slot %u -- no hunter sent", static_cast<unsigned>(target));
        return 0;
    }
    FVector feet{him.X, him.Y, him.Z - 90.f};
    float gz = 0.f;
    if (JA::Ground(him, 50.f, 250.f, &gz, nullptr)) feet.Z = gz;
    // a Moonshot landing 40-60 m out: a NavMesh point in a random direction, then moonshot's open-sky spot near it
    FVector land{}, navOnly{};
    float yaw = 0.f;
    bool found = false, haveNav = false;
    for (int t = 0; t < 20 && !found; ++t) {
        const float r = static_cast<float>(Roll(static_cast<int64_t>(kHuntMinCm), static_cast<int64_t>(kHuntMaxCm)));
        const FVector f = Fwd(static_cast<float>(Roll(0, 359)));
        const FVector c{feet.X + f.X * r, feet.Y + f.Y * r, feet.Z};
        FVector on{};
        if (!E::ProjectToNav(ctx, c, FVector{400.f, 400.f, 3000.f}, &on)) continue;
        if (!haveNav) { haveNav = true; navOnly = on; }
        FVector spot{};
        float sy = 0.f;
        if (coop::moonshot::FindSpot(on, YawTo(on, feet), &spot, &sy)) {
            const float d = Dist2D(spot, feet);
            if (d >= kHuntMinCm - 800.f && d <= kHuntMaxCm + 1200.f) { land = spot; yaw = sy; found = true; }
        }
    }
    if (!found && haveNav) {   // no open sky out there: the pod falls on the NavMesh point anyway
        land = navOnly;
        yaw = YawTo(navOnly, feet);
        found = true;
        UE_LOGW("hyperion_bots: HOST no open-sky spot 40-60 m from slot %u -- the hunter's pod falls on a NavMesh point",
                static_cast<unsigned>(target));
    }
    if (!found) {
        UE_LOGW("hyperion_bots: HOST no NavMesh 40-60 m from slot %u -- no hunter sent", static_cast<unsigned>(target));
        return 0;
    }
    Bot b;
    b.id = g_nextId++;
    b.item = N::kJackItemLoader;
    b.owner = b.leader = b.prey = target;
    b.hunter = true;
    b.t0 = NowMs();
    b.pos = b.land = land;
    b.yaw = b.landYaw = yaw;
    HV::WorldWarm(kSfx);
    HV::WorldWarm(kExpSfx);
    coop::moonshot::Begin(b.id, land, yaw, 0);
    Send(DropOf(b, land, yaw));
    g_bots.push_back(b);
    UE_LOGI("hyperion_bots: HOST the hunter EXP-Loader %u for slot %u by Moonshot to (%.0f, %.0f, %.0f), %.0f m from him",
            b.id, static_cast<unsigned>(target), land.X, land.Y, land.Z, Dist2D(land, feet) / 100.f);
    return b.id;
}

bool HunterOut(uint8_t target) {
    for (const Bot& b : g_bots)
        if (b.hunter && b.prey == target) return true;
    return false;
}

void OnAttackClick() {
    if (g_menuOpen || g_huntAim == 0) return;
    if (const Bot* b = Find(g_huntAim); b && b->hunter && b->revealed && b->copy.Live()) SendHit(*b);
}

void OnCommand(const N::JackShopPayload& in, int senderSlot) {
    if (!IsHost() || senderSlot < 0 || senderSlot >= coop::players::kMaxPeers) return;
    N::JackShopPayload p = in;
    if (p.op == N::kJackOpCommand && p.cue == N::kJackCmdTransf) p.cue = N::kJackCmdRepair;   // an older peer's Fix Transformers
    if (p.op == N::kJackOpHit) {
        HostHit(p.id, senderSlot);
        return;
    }
    if (p.op == N::kJackOpBoxHeld) {   // a client's pack holds the folded CL4P unit's cube (its key's hash in `seq`)
        Bot* hb = Find(p.id);
        if (hb && hb->item == N::kJackItemClaptrap && hb->mode == N::kJackCmdOff && hb->boxHash && p.seq == hb->boxHash) {
            hb->claimSlot = static_cast<uint8_t>(senderSlot);
            hb->claimAt = NowMs();
        }
        return;
    }
    Bot* b = Find(p.id);
    if (b && b->hunter) return;   // no commands for Jack's hunter
    const char* why = nullptr;
    void* body = BodyOf(senderSlot);
    FVector at{};
    int cmd[kMaxOpts] = {};
    const char* nm[kMaxOpts] = {};
    bool has = false;
    if (b)
        for (int i = 0, n = Options(*b, cmd, nm); i < n; ++i) has = has || cmd[i] == p.cue;
    if (!b || !b->revealed) why = "no such bot";
    else if (b->mode == N::kJackModeWander) why = "it is busy being stupid";
    else if (!has) why = "not a command it has";
    if (!why && (!body || !E::TryGetActorLocation(body, at) ||
                 std::hypot(Dist2D(at, b->pos), at.Z - (b->pos.Z + 90.f)) > kCmdReachCm))
        why = "out of reach";
    if (why) {
        UE_LOGI("hyperion_bots: HOST refuses slot %d's command %s (%s)", senderSlot, CmdName(p.cue), why);
        return;
    }
    const int64_t now = NowMs();
    const uint8_t was = b->mode;
    const bool clap = b->item == N::kJackItemClaptrap;
    if (clap) {   // the radial's grey-outs (CantDo), read fresh: one picked anyway (a race) is refused, his mode kept
        RefreshWorldAvail();
        RefreshAvail(*b, now);
        if (CantDo(*b, p.cue, senderSlot)) {
            // nothing to fix: his short "done" line (nothing needed it), as before; any other refusal: no line
            if (p.cue == N::kJackCmdRepair && !g_powerBroken && b->mode != N::kJackCmdRepair)
                QueueScene(*b, Roll(0, 1) ? kSCTransfDone : kSCRepairDone, false, now);
            else if (p.cue == N::kJackCmdServers && !g_serverBroken && b->mode != N::kJackCmdServers)
                QueueScene(*b, kSCServersDone, false, now);
            UE_LOGI("hyperion_bots: HOST refuses slot %d's command %s (it cannot be done right now: %s)", senderSlot,
                    CmdName(p.cue), CmdName(was));
            return;
        }
    }
    if (clap && p.cue == N::kJackCmdPat) {   // the Omega's pat: no order, so no roll; a happy wiggle, its mode kept
        b->walking = false;
        b->nav = Nav{};
        SetClip(*b, kCDance);
        b->busyUntil = now + kPatMs;
        HostCue(*b, kCueServoUp);
        b->nextPose = 0;
        UE_LOGI("hyperion_bots: HOST %s %u is patted by slot %d", ItemName(b->item), b->id, senderSlot);
        return;
    }
    if (clap && p.cue == N::kJackCmdOff) {   // Turn Off: exempt from the roll (Kam 12-12); parked and dark, not gone
        if (b->task != kTaskNone) EndTask(*b);
        b->mode = N::kJackCmdOff;
        b->walking = false;
        b->nav = Nav{};
        b->busyUntil = 0;
        b->repaired = 0;
        b->onAt = b->freeAt = 0;
        SetClip(*b, kCFold);   // BL2's shutdown fold; BrainOff makes it a box once it is down
        b->foldDoneAt = now + static_cast<int64_t>(kClapClips[kCFold].seconds * 1000.f);
        HostCue(*b, kCueServoDown);
        b->nextPose = 0;
        QueueScene(*b, kSCOff, true, now);
        UE_LOGI("hyperion_bots: HOST %s %u: %s -> Turn Off by slot %d", ItemName(b->item), b->id, CmdName(was), senderSlot);
        return;
    }
    if (clap && p.cue == N::kJackCmdOn && b->mode == N::kJackCmdOff && (b->clip == kCFold || b->clip == kCFolded)) {
        // Turn On, folded (12-12): whoever carries the box is asked to let go; it unfolds where the box lands (BrainOff)
        if (b->onAt) return;
        b->onAt = now;
        b->onBy = static_cast<uint8_t>(senderSlot);
        b->freeAt = 0;
        b->nextPose = 0;
        QueueScene(*b, kSCOn, false, now);
        UE_LOGI("hyperion_bots: HOST %s %u: Turn On by slot %d -- unfolding once the box is let go", ItemName(b->item), b->id,
                senderSlot);
        return;
    }
    if (clap && p.cue == N::kJackCmdOn) {   // Turn On: no roll either (Kam 12-12); it comes back up following
        b->mode = N::kJackCmdFollow;
        b->leader = static_cast<uint8_t>(senderSlot);
        b->walking = false;
        b->nav = Nav{};
        b->busyUntil = 0;
        HostCue(*b, kCueServoUp);
        b->nextPose = 0;
        QueueScene(*b, kSCOn, false, now);
        UE_LOGI("hyperion_bots: HOST %s %u: Turn On by slot %d -- following", ItemName(b->item), b->id, senderSlot);
        return;
    }
    if (clap && Roll(1, 100) <= kConfusePct) {   // BAD: it got it wrong, and wanders off
        if (b->task != kTaskNone) EndTask(*b);
        b->prevMode = was == N::kJackCmdOff ? N::kJackCmdStay : was;   // turned on wrong: it comes back on, idle
        b->mode = N::kJackModeWander;
        b->wanderUntil = INT64_MAX;   // counted from when it drives off
        b->wanderLeg = false;
        b->stareUntil = b->spinUntil = 0;
        b->busyUntil = 0;
        b->walking = false;
        b->nav = Nav{};
        b->nextPose = 0;
        HostCue(*b, kCueServoUp);
        // its rant first, then Jack's one-liner as it drives off: the wander waits for those (now, when there are none)
        const bool rant = QueueScene(*b, kSCOrderBad, false, now);
        const bool off = QueueWanderOff(*b, p.cue, now);
        b->wanderGo = rant || off ? INT64_MAX : now;
        UE_LOGI("hyperion_bots: HOST %s %u got slot %d's %s wrong -- wandering off for 3 min", ItemName(b->item), b->id,
                senderSlot, CmdName(p.cue));
        if (coop::hero_passives::RuleOn()) HostSanity(senderSlot, -kBadOrderSanity);   // its giver's sanity
        return;
    }
    b->mode = p.cue == N::kJackCmdOn ? N::kJackCmdStay : p.cue;   // turned on, it stands idle (the Omega's)
    if (p.cue == N::kJackCmdFollow || p.cue == N::kJackCmdPatrol) b->leader = static_cast<uint8_t>(senderSlot);
    b->nav = Nav{};
    b->walking = false;
    b->pauseUntil = 0;
    b->busyUntil = 0;
    if (p.cue == N::kJackCmdPatrol && !clap) BuildRing(*b);
    if (clap) { b->ring.clear(); b->ringLeft = 0; }   // its patrol lays its ring round the asker on its first step
    if (b->item == N::kJackItemLoader)   // its acknowledge beep, one per command, always (lines or not)
        HostCue(*b, kCueAck, static_cast<uint8_t>(p.cue == N::kJackCmdPatrol ? 0 : p.cue == N::kJackCmdFollow ? 1 : 2));
    else
        HostCue(*b, kCueServoUp);
    b->nextPose = 0;   // the new mode goes out at once
    const bool loader = b->item == N::kJackItemLoader;
    if (b->task != kTaskNone) EndTask(*b);
    b->repaired = 0;
    if (loader) {   // the Loader's command lines: 40%
        QueueCmdLine(*b, p.cue == N::kJackCmdPatrol ? kSLPatrol : p.cue == N::kJackCmdFollow ? kSLFollow : kSLStay, false, now);
    } else {
        // GOOD (Kam 12-12): its "on it ... be right back" line belongs to an ERRAND only (Fix Power, Fix Servers), then
        // the job's START. Follow / Stay / Patrol play their own exchange (Jack, then the CL4P unit), Turn On its ON line
        // -- never the errand line first (Kam 12-12: "Some clap lines are playing instead of the right ones").
        const bool errand = p.cue == N::kJackCmdRepair || p.cue == N::kJackCmdServers;
        const bool good = errand && QueueScene(*b, kSCOrderGood, false, now);
        uint8_t start = kSceneCount;
        uint8_t cmdLine = kSceneCount;
        switch (p.cue) {
        case N::kJackCmdFollow:  cmdLine = kSCFollow; break;
        case N::kJackCmdStay:    cmdLine = kSCStay; break;
        case N::kJackCmdPatrol:  cmdLine = kSCPatrol; break;
        case N::kJackCmdRepair:  start = Roll(0, 1) ? kSCTransfStart : kSCRepairStart; break;   // Fix Power: one pool
        case N::kJackCmdServers: start = kSCServersStart; break;
        case N::kJackCmdOn:      start = kSCOn; break;
        default: break;
        }
        if (start < kSceneCount) QueueScene(*b, start, false, now);
        else if (cmdLine < kSceneCount) QueueScene(*b, cmdLine, true, now, kCmdWaitMs * 4);
        (void)good;
    }
    UE_LOGI("hyperion_bots: HOST %s %u: %s -> %s by slot %d", ItemName(b->item), b->id, CmdName(was), CmdName(p.cue),
            senderSlot);
}

void OnWire(const N::JackShopPayload& p) {
    if (IsHost()) return;   // the host's own bots are its brain's
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) || !std::isfinite(p.yaw)) return;
    const FVector at{p.x, p.y, p.z};
    if (p.op == N::kJackOpLine) {
        FVector from = at;
        if (const Bot* b = Find(p.id)) from = b->pos;
        PlayLine(p.cue, p.cueArg, p.slot, from);
        return;
    }
    if (p.item != N::kJackItemClaptrap && p.item != N::kJackItemLoader) return;
    switch (p.op) {
    case N::kJackOpDrop: {
        coop::moonshot::Begin(p.id, at, p.yaw, p.eventMs);
        if (Find(p.id)) return;
        Bot b;
        b.id = p.id;
        b.item = p.item;
        b.owner = p.slot;
        b.t0 = NowMs() - static_cast<int64_t>(p.eventMs);
        b.hunter = p.flags == N::kJackModeHunt;
        b.pos = b.target = b.land = at;
        b.yaw = b.targetYaw = b.landYaw = p.yaw;
        HV::WorldWarm(kSfx);
        HV::WorldWarm(kClapSfx);
        if (b.hunter) HV::WorldWarm(kExpSfx);
        g_bots.push_back(b);
        return;
    }
    case N::kJackOpPose: {
        Bot* b = Find(p.id);
        if (!b) {
            Bot nb;
            nb.id = p.id;
            nb.item = p.item;
            nb.owner = p.slot;
            nb.t0 = NowMs() - coop::moonshot::kRevealMs;
            nb.pos = at;
            nb.yaw = p.yaw;
            nb.cueSeqPlayed = p.cueSeq;   // a joiner does not replay the last sound
            nb.hunter = p.flags == N::kJackModeHunt;
            HV::WorldWarm(kSfx);
            HV::WorldWarm(kClapSfx);
            if (nb.hunter) HV::WorldWarm(kExpSfx);
            g_bots.push_back(nb);
            b = &g_bots.back();
        }
        if (!b->revealed) {
            b->pos = at;
            b->yaw = p.yaw;
            Reveal(*b, NowMs(), false);
        }
        b->target = at;
        b->targetYaw = p.yaw;
        if (p.item == N::kJackItemClaptrap && p.flags == N::kJackCmdOff) {   // folded: its tilt and the let-go ask
            const uint32_t t = static_cast<uint32_t>(p.price);
            b->targetPitch = static_cast<float>(static_cast<int16_t>(t >> 16)) / 100.f;
            b->targetRoll = static_cast<float>(static_cast<int16_t>(t & 0xFFFFu)) / 100.f;
            b->dropAsk = (p.seq & 1u) != 0;
            if (p.eventMs) b->boxHash = p.eventMs;   // an older host sends 0: no hash, the nearest cube
            b->pocketed = (p.seq & 2u) != 0;
            b->packSlot = b->pocketed ? p.result : kNoPack;
        } else {
            b->targetPitch = b->targetRoll = 0.f;
            b->dropAsk = false;
            b->pocketed = false;
            b->packSlot = kNoPack;
        }
        if (p.item == N::kJackItemClaptrap) {
            g_powerBroken = (p.seq & 4u) != 0;
            const bool sent = (p.seq & kAvSent) != 0;   // an older host: nothing more greyed
            b->avail = sent ? static_cast<uint8_t>(p.seq & 0xF8u) : 0;
            g_serverBroken = !sent || (p.seq & kAvServers) != 0;
            b->shownLeader = sent ? static_cast<uint8_t>(p.seq >> 8) : kNoPack;
            b->holder = sent ? static_cast<uint8_t>(p.seq >> 16) : kNoPack;
        }
        b->mode = p.flags;
        if (p.flags == N::kJackModeHunt) b->hunter = true;
        SetClip(*b, p.clip);
        b->cue = p.cue;
        b->cueArg = p.cueArg;
        b->cueSeq = p.cueSeq;
        return;
    }
    case N::kJackOpEnd:
        Remove(p.id, p.result == 1);
        return;
    default:
        return;
    }
}

void OnSanity(const N::JackShopPayload& p) {
    if (IsHost() || !std::isfinite(p.amount) || std::fabs(p.amount) > 1.f) return;
    if (p.slot != N::kJackSanityAll && p.slot != coop::players::Registry::Get().LocalPeerId()) return;
    coop::hero_passives::AddSanity(p.amount);
}

void Tick() {
    const int64_t now = NowMs();
    const float dt = g_lastTick ? std::clamp(static_cast<float>(now - g_lastTick) / 1000.f, 0.f, 0.1f) : 0.f;
    g_lastTick = now;
    coop::moonshot::Tick();
    const bool host = IsHost();
    if (host && now >= g_loaderSanityAt) {   // a Loader out: every player's sanity up a little (Kam 12-12)
        g_loaderSanityAt = now + kLoaderSanityEveryMs;
        if (LoaderOut() && coop::hero_passives::RuleOn()) HostSanity(N::kJackSanityAll, kLoaderSanity);
    }
    if (host) TickSays(now);
    if (host) TickAdopt(now);
    if (host && now >= g_powerAt) {   // Fix Power / Fix Servers lit or greyed in every peer's radial (CL4P Poses carry it)
        g_powerAt = now + 2000;
        RefreshWorldAvail();
    }
    if (host)   // each unit's own grey-outs (CantDo), ~2 Hz
        for (Bot& b : g_bots)
            if (b.item == N::kJackItemClaptrap && b.revealed && now >= b.availAt) RefreshAvail(b, now);
    if (g_bots.empty()) {
        if (g_menuOpen) CloseRadial();
        g_aimA.store(0, std::memory_order_release);
        std::lock_guard<std::mutex> lk(g_hudMu);
        g_hud = MenuHud{};
        return;
    }
    if (!JA::WorldCtx()) {
        ClearAll("the world went");
        CloseRadial();
        return;
    }
    std::vector<uint32_t> ended;
    std::vector<std::pair<uint32_t, bool>> hunterEnds;   // HOST: (id, blast)
    const bool dark = DarkNow();
    for (Bot& b : g_bots) {
        if (!b.revealed) {
            if (host && now - b.t0 >= coop::moonshot::kRevealMs) Reveal(b, now, true);
            if (!b.revealed) continue;
        }
        if (host) {
            const FVector before = b.pos;
            if (b.item == N::kJackItemLoader) BrainLoader(b, dt, now);
            else BrainClaptrap(b, dt, now);
            // every mode: the feet held to the ground (Stay pinned where it stands), never a climb -- but a folded
            // box goes where the hand and the world put it
            float gz = 0.f;
            if (b.item == N::kJackItemClaptrap && b.mode == N::kJackCmdOff && b.clip == kCFolded) {
            } else if (JA::Ground(b.pos, kPinCm, kPinCm + 200.f, &gz, nullptr) && std::fabs(gz - b.pos.Z) <= kPinCm) {
                b.pos.Z = gz;
            } else if (b.pos.Z > before.Z + 1.f && b.lastTeleport != now) {
                b.pos.Z = before.Z;   // no ground near: no rise
            }
            if (now >= b.nextPosLog) {
                b.nextPosLog = now + 5000;
                UE_LOGI("hyperion_bots: pos %s %u (%.0f, %.0f, %.0f) mode %u clip %u%s", ItemName(b.item), b.id, b.pos.X,
                        b.pos.Y, b.pos.Z, static_cast<unsigned>(b.mode), static_cast<unsigned>(b.clip),
                        b.blocked ? " blocked" : "");
            }
            if (now >= b.nextPose) {
                b.nextPose = now + kPoseEveryMs;
                Send(PoseOf(b, N::kJackOpPose));
            }
            if (b.dieAt != 0 && !b.warned && now >= b.dieAt - kWarnBeforeMs) {   // ALWAYS, 10 s before it leaves
                b.warned = true;
                HostCue(b, kCueWarn, static_cast<uint8_t>(Roll(0, 1)));
                b.warnUntil = now + kWarnHoldMs;
                b.nextPose = 0;
                Send(PoseOf(b, N::kJackOpPose));   // at once, so no later cue replaces it on the wire
                b.nextPose = now + kPoseEveryMs;
            }
            if (b.dieAt != 0 && now >= b.dieAt) ended.push_back(b.id);
            if (b.hunter) {
                if (b.blowAt && now >= b.blowAt) hunterEnds.emplace_back(b.id, true);
                else if (!b.blowAt && !b.armAt && ((b.huntUntil && now >= b.huntUntil) ||
                                       (b.targetGoneAt && now - b.targetGoneAt >= kHuntNoTargetMs)))
                    hunterEnds.emplace_back(b.id, false);
            }
            if (b.ownerGoneAt != 0 && now - b.ownerGoneAt >= kOwnerGoneMs) ended.push_back(b.id);
        } else {
            const float d = Dist2D(b.pos, b.target);
            if (d > kSnapCm || std::fabs(b.pos.Z - b.target.Z) > kSnapCm) {
                b.pos = b.target;
            } else {
                const float k = std::min(1.f, dt * 8.f);
                b.pos.X += (b.target.X - b.pos.X) * k;
                b.pos.Y += (b.target.Y - b.pos.Y) * k;
                b.pos.Z += (b.target.Z - b.pos.Z) * k;
            }
            b.yaw = WrapDeg(b.yaw + WrapDeg(b.targetYaw - b.yaw) * std::min(1.f, dt * 8.f));
            b.pitch = b.targetPitch;
            b.roll = b.targetRoll;
            b.walking = b.clip == kCMove;
            PlayCue(b);
            ClientBox(b, now);
        }
        TickPack(b, now, host);
        ShowCopy(b);
        TickLamp(b, dark && b.mode != N::kJackCmdOff, dt);
        TickFuse(b, now);
        TickHuntEvent(b);
        TickSteps(b, now);
    }
    for (const auto& [id, blast] : hunterEnds)
        if (Bot* b = Find(id)) HunterEnd(*b, blast, blast && b->blowWin);
    for (uint32_t id : ended) {
        Bot* b = Find(id);
        if (!b || b->hunter) continue;
        QueueScene(*b, b->item == N::kJackItemLoader ? kSLGone : kSCBye, false, now);
        UE_LOGI("hyperion_bots: %s %u leaves (%s)", ItemName(b->item), id,
                b->item == N::kJackItemLoader ? "its 20 minutes ran out" : "its buyer is gone");
        HostEnd(*b);
    }
    TickWheels();
    TickMenu();
}

void OnDisconnect() {
    // A host whose last client left: the session lives on, and so do its bots.
    if (N::Session* s = Sess(); s && s->running() && s->role() == N::Role::Host) return;
    ClearAll("the session ended");
    CloseRadial();
    g_doors.clear();
    g_doorsAt = 0;
    g_freeAt = 0;
    g_rowsInit = false;
    g_skips.clear();
    g_switches.clear();
    g_switchesAt = 0;
    g_lit.clear();
    g_maskKnown = false;
    g_tripped = 0;
    for (bool& b : g_sceneSaid) b = false;
}

void QueueConnectBroadcastForSlot(int slot) {
    if (!IsHost() || g_bots.empty()) return;
    for (const Bot& b : g_bots) {
        const int64_t age = coop::moonshot::AgeMs(b.id);
        if (age >= 0) Send(DropOf(b, b.land, b.landYaw), slot);   // the pod still stands (or falls)
        if (b.revealed) Send(PoseOf(b, N::kJackOpPose), slot);
    }
    UE_LOGI("hyperion_bots: joiner slot %d told of %zu Hyperion bots", slot, g_bots.size());
}

bool OnKey(unsigned msg, uintptr_t wParam, intptr_t lParam) {
    if (msg != kWmKeyDown && msg != kWmKeyUp) return false;
    const bool open = g_openA.load(std::memory_order_acquire);
    int act = 0;
    if (wParam == kVkE) {
        if (msg == kWmKeyDown) {
            const bool repeat = (lParam & (1 << 30)) != 0;
            if (g_eHeld.load(std::memory_order_acquire) || open) return true;   // held: ours until it is let go
            if (repeat || g_aimA.load(std::memory_order_acquire) == 0) return false;
            if (!coop::input::input_owner::MayTakeKey(static_cast<unsigned>(wParam))) return false;
            if (g_aimFoldA.load(std::memory_order_acquire)) {   // a folded CL4P box: the press is the game's (its grab);
                g_eFold.store(true, std::memory_order_release);  // held on, it opens the radial (TickMenu)
                std::lock_guard<std::mutex> lk(g_keyMu);
                if (g_keys.size() < 16) g_keys.push_back(kKeyFoldDown);
                return false;
            }
            g_eHeld.store(true, std::memory_order_release);
            act = kKeyDown;
        } else {
            if (g_eFold.exchange(false, std::memory_order_acq_rel)) {
                if (!open) {   // a tap: the game's grab or drop; the long hold is called off
                    std::lock_guard<std::mutex> lk(g_keyMu);
                    if (g_keys.size() < 16) g_keys.push_back(kKeyFoldUp);
                    return false;
                }
                act = kKeyUp;   // the radial it opened: the slice under the mouse
            } else {
                if (!g_eHeld.exchange(false, std::memory_order_acq_rel)) return false;
                act = kKeyUp;
            }
        }
    } else if (wParam == kVkEscape && open) {
        if (msg == kWmKeyUp) return true;
        act = kKeyEsc;
    }
    if (act == 0) return false;
    std::lock_guard<std::mutex> lk(g_keyMu);
    if (g_keys.size() < 16) g_keys.push_back(act);
    return true;
}

MenuHud GetMenuHud() {
    std::lock_guard<std::mutex> lk(g_hudMu);
    return g_hud;
}

}  // namespace coop::hyperion_bots
