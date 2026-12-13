// coop/world/vegeta_drop.cpp -- see coop/world/vegeta_drop.h.
//
// Reused (template rule): perfect_cell's whole visitor shape -- his copy (a SkeletalMeshActor wearing a pak mesh,
// PlayAnimation one clip at a time, the feet offset from the bounds, collision off), the host's pose stream at ~10 Hz
// and a client's easing toward it, the join replay, the world-unload end, the visit file per save slot
// (save_transfer::HostSlot, atomic_file) and the VOTVCOOP_*_TEST start; its feet trace (trace::LineHitForObjects,
// a walkable face) for his landing and the box; starter_suitcase's container filled through the gamemode's own
// spawnPropThroughGamemode (a host prop that prop sync carries); hero_chatter's chatter.tsv rows and clips
// (FindEventLine) and its subtitle (a transient chat_feed line within 30 m); hero_voice's chatter output.
// The radar blip: the game's own comp_radarPoint_C (as radarSpot_C / fakeRadarWalker_C carry it) added to his copy the
// way goku_quirks adds the Goku arms (AddComponentByClass deferred, FinishAddComponent). The throw: trash_fling_sync's
// shape (a velocity on the host's prop, then prop_drive_host::Coast streams it to every peer until it rests). The note:
// the game's own torn sheet (list_props `paper`) written through ue_wrap::notebook::WritePages, filed in the box.
// The wait and the blast (Kam 12-11 "Make him wait for Goku"): the lines are the same chatter rows (scene VEG_WAIT);
// the ki blast reuses ki_fx (KiAura on a flying copy for the ball, KiAura/KiBurst on him as he fires), goku_quirks'
// ground impact (SpawnFxAt + HardGroundImpactFx), hero_voice's world channels for Goku's own burst/rumble clips, and
// perfect_cell's explosion (explosion_C spawned natively inside explosion_sync's lane scope, so every peer gets it).
// Kam's four Fish scenes (12-10): VEG_ARRIVE, VEG_DROP2, VEG_GOKU, VEG_ANGRY -- the same chatter rows, the same
// Line cue (its scene id widened), the bags kept in the same week file (reused, nothing new).
// The meets (Kam 12-11 "if another player comes to Vegeta"): the same chatter rows (VEG_MEET_*), the same Line cue
// with the met player's slot as the speaker (a hero line plays at that body, as a Goku line does), hero_chatter's
// role -> skin prefixes (goku_kakarot / bl2_handsomejack / hatsune_miku / oot_link) for who is who; the arcs' counts
// kept in the same week file. The edges (Kam 12-11 "this level of thought"): the swing is perfect_cell's attack watch
// (shared) and its client request op (kCellOpHit's shape, kVegOpHit); the shove is perfect_cell's HitPlayer punch
// (player_hit::Deliver for a client's body), with no damage. Story priority: hero_voice::SetStory, every tick.
// The substitute (Kam 12-11, Piccolo + Krillin on his 2nd visit): this whole visit reused -- its phases, flight, sounds,
// radar, box (thrown from Krillin's hand), meets and line player -- with a second copy beside the first; their pak is
// pk_event's (buu_event's Kakarot rip/build pipeline); the cue is majin_buu's StoryEvent (its own event id), the lines
// chatter.tsv's PK_* rows, once per save through majin_buu's story_once, heard map-wide with the wait's kYellWorldCm.

#include "coop/world/vegeta_drop.h"

#include "coop/atomic_file/atomic_file.h"
#include "coop/comms/chat_feed.h"
#include "coop/config/config.h"
#include "coop/element/element.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/goku_quirks.h"
#include "coop/player/hero_chatter.h"
#include "coop/player/hero_voice.h"
#include "coop/player/jack_calls.h"
#include "coop/player/ki_fx.h"
#include "coop/player/local_body.h"
#include "coop/player/player_hit.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/props/prop_drive_host.h"
#include "coop/props/prop_element_tracker.h"
#include "coop/save/save_transfer.h"
#include "coop/session/player_handshake.h"
#include "coop/text/utf8_codec.h"
#include "coop/world/alarm_sync.h"
#include "coop/world/explosion_sync.h"
#include "coop/world/ki_crater.h"
#include "coop/world/perfect_cell.h"
#include "coop/world/majin_buu.h"
#include "coop/world/story_once.h"
#include "coop/world/teto_visit.h"
#include "coop/world/yamcha_visit.h"
#include "coop/world/visitor_light.h"

#include "ue_wrap/actors/container_inventory.h"
#include "ue_wrap/actors/notebook.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/gc_pin.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/paths.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/sdk_profile.h"
#include "ue_wrap/core/trace.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_component.h"
#include "ue_wrap/engine/engine_pawn.h"
#include "ue_wrap/engine/engine_player_verbs.h"
#include "ue_wrap/world/daynightcycle.h"
#include "ue_wrap/world/explosion.h"
#include "ue_wrap/world/votv_lib.h"
#include "ue_wrap/world/world_singleton.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace coop::vegeta_drop {
namespace {

namespace E  = ue_wrap::engine;
namespace R  = ue_wrap::reflection;
namespace N  = coop::net;
namespace HV = coop::hero_voice;
namespace CI = ue_wrap::container_inventory;
namespace CFG = coop::config;
namespace P  = ue_wrap::profile;
namespace PT = coop::prop_element_tracker;
namespace NB = ue_wrap::notebook;
namespace X  = ue_wrap::explosion;

// ---- the assets (the vegeta pak, mounted at /Game/Mods/VOTVCoop/vegeta/) ----
constexpr const wchar_t* kMeshPath = L"/Game/Mods/VOTVCoop/vegeta/SK_Vegeta.SK_Vegeta";
constexpr const wchar_t* kAnimDir = L"/Game/Mods/VOTVCoop/vegeta/";

enum Clip : uint8_t {
    kStand, kFloat, kFloatUp, kFloatDown, kFlyStart, kFlyLoop, kFlyEnd, kTalkLoop, kStandV01Start, kStandV01Loop,
    kPickUp, kTaunt, kScouterLoop, kHand,
    kClips
};
struct ClipDef { const wchar_t* name; float seconds; bool loop; };
// Lengths from the pak's own import (vegeta_event/out/ue_anims.json, 30 fps).
const ClipDef kClipDefs[kClips] = {
    {L"Stand", 2.667f, true},        {L"Float", 2.0f, true},          {L"FloatUp", 1.333f, false},
    {L"FloatDown", 1.333f, false},   {L"FlyStart", 0.533f, false},    {L"FlyLoop", 1.967f, true},
    {L"FlyEnd", 0.5f, false},        {L"TalkLoop", 4.667f, true},     {L"StandV01Start", 1.7f, false},
    {L"StandV01Loop", 1.8f, true},   {L"PickUp", 1.167f, false},      {L"Taunt", 2.8f, false},
    {L"ScouterLoop", 2.4f, true},    {L"Hand", 2.0f, false},
};

// ---- the substitute (Kam 12-11): Piccolo + Krillin do his second visit of a save (the pk pak, mounted at
// /Game/Mods/VOTVCoop/pk/, pk_event's build: the same 14 clip names per character) ----
// The copies' kinds: 0 Vegeta, 1 Piccolo, 2 Krillin (a visit shows Vegeta alone, or Piccolo with Krillin beside him).
enum Kind : uint8_t { kKindVegeta = 0, kKindPiccolo, kKindKrillin, kKinds };
constexpr const wchar_t* kKindMesh[kKinds] = {kMeshPath, L"/Game/Mods/VOTVCoop/pk/SK_Piccolo.SK_Piccolo",
                                              L"/Game/Mods/VOTVCoop/pk/SK_Krillin.SK_Krillin"};
constexpr const wchar_t* kKindAnimDir[kKinds] = {kAnimDir, L"/Game/Mods/VOTVCoop/pk/", L"/Game/Mods/VOTVCoop/pk/"};
constexpr const wchar_t* kKindAnimPrefix[kKinds] = {L"A_Vegeta_", L"A_Piccolo_", L"A_Krillin_"};
// Piccolo's and Krillin's lengths from pk_event/out/ue_anims.json (30 fps), in kClipDefs' order (Vegeta's: kClipDefs).
constexpr float kPkClipSec[2][kClips] = {
    {1.667f, 2.0f, 1.3f, 1.3f, 0.533f, 1.967f, 0.5f, 4.333f, 1.667f, 3.333f, 1.167f, 2.667f, 3.167f, 1.333f},
    {2.667f, 1.933f, 1.3f, 1.3f, 1.0f, 1.933f, 0.5f, 3.667f, 1.933f, 3.067f, 1.167f, 0.433f, 2.667f, 2.0f},
};
constexpr float kKindHeightCm[kKinds] = {187.4f, 231.4f, 128.3f};   // native cm (Vegeta's kHeightCm; pk: turban in)
constexpr float kKindChestCm[kKinds] = {140.f, 170.f, 95.f};        // a line's place over the feet (kChestAboveFeet)
// Each copy's scale (Kam 12-11 "he looks very small next to Piccolo"). Kakarot sets no per-character scale: its
// AT_Character_cpl006_BP (Krillin) / cpl011_BP (Piccolo) leave the mesh at 1.0 and differ only in the capsule
// (half-height 70 / 110 cm), so its own ratio is the meshes' 128.3 / 231.4 = 0.55. Canon instead (Krillin 153 cm,
// Piccolo 226 cm, ratio 0.677): Krillin x1.221 -> 156.7 cm next to Piccolo's 231.4.
constexpr float kKindScale[kKinds] = {1.f, 1.f, (153.f / 226.f) * 231.4f / 128.3f};
constexpr float kPkSideCm = 160.f;        // Krillin stands this far to Piccolo's right (his own frame), flying too
constexpr float kPkBackCm = 40.f;         // ...and this far behind
// Krillin's Hand (C006A_CKG_Hand01) holds both feet 28.5 cm over his stand's (foot_z_min 34.7 vs StandV01Loop 6.2,
// pk_event/out/krillin_clips.json): his copy goes down that much (x his scale) while it plays.
constexpr float kKrillinHandDropCm = 28.5f;
// His own spot once they land (Kam 12-11 "they should be 2 diff entities"): his own ground, no wall between them, room
// over his head; else the other side, closer, or behind.
constexpr float kPkSpotDzCm = 60.f;       // his ground within this of Piccolo's (never the garage roof, never a pit)
constexpr float kPkTurnDegS = 220.f;      // his own turn toward who he faces
static_assert(kClips <= 16, "the PK cue packs two clip ids in one byte");

// ---- the places (UE cm; map_snapshots/actors_all_1117) ----
// The drone bay: droneSellBox_5 (droneSellLocation_C) at (-2200, -695, 6250), the drone's orders land on it (orderLoc
// 500 cm over it), beside garage_2. The live actor is looked up at the start, and the spot follows it.
struct Pt { float x, y, z; };
constexpr Pt kDroneBay = {-2200.f, -695.f, 6250.f};
constexpr float kBayFindCm = 1500.f;
constexpr float kLandOffX = 350.f, kLandOffY = 0.f;    // he lands 3.5 m east of the pad (toward the garage's drive)
constexpr float kChestAboveFeet = 140.f;               // his line's place (a 1.64 m body)
constexpr float kYawOffset = -90.f;                    // Cell's pipeline: the actor turns -90 so his forward is its yaw
constexpr float kHeightCm = 187.4f;                    // native cm, scale 1.0
static_assert(kKindHeightCm[kKindVegeta] == kHeightCm && kKindChestCm[kKindVegeta] == kChestAboveFeet,
              "Vegeta's row of the kinds' tables is his own");

// ---- the timeline ----
// He comes from 300 m out so the base radar (70000 uu reach) tracks him in for a while before he lands, and leaves the
// same way.
constexpr float kFlyInFromCm = 30000.f;    // he comes from this far out (in plan)...
constexpr float kFlyInUpCm = 4000.f;       // ...and this high over the landing spot
constexpr float kHoverUpCm = 300.f;        // the fly-in ends this high over it, then FloatDown
constexpr float kFlySpeed = 2500.f;        // cm/s (~12 s in)
constexpr int64_t kDescendMs = 1600;
constexpr int64_t kSettleMs = 1200;        // standing, before the first line
constexpr int64_t kBoxAtMs = 900;          // into Hand, the box leaves his hand (inferred from the clip's length)
constexpr int64_t kLineGapMs = 400;
constexpr int64_t kAfterMs = 3000;         // after the last line, before he leaves
constexpr int64_t kFloatUpMs = 1333;
constexpr float kFloatUpCm = 150.f;
constexpr int64_t kFlyOutMs = 9000;
constexpr float kFlyOutUpCm = 9000.f, kFlyOutAwayCm = 30000.f;

// ---- the radar (the game's comp_radarPoint_C: its BeginPlay calls the gamemode's addRadar(owner)) ----
constexpr const wchar_t* kRadarPointPath = L"/Game/objects/components/comp_radarPoint.comp_radarPoint_C";

// ---- the throw ----
// Launched from his hand toward a spot short of the Goku he came for (else the pad). Visit 1 a soft lob; each later
// visit faster and flatter, capped. The box is hardened (its physicsImpact resistance) while it flies, so it lands
// whole with its contents.
constexpr float kHandFwdCm = 60.f, kHandUpCm = 120.f;
constexpr float kShortOfGokuCm = 150.f;    // the aim point stops this far short of him: the box lands, then slides
constexpr float kGokuAimMaxCm = 1500.f;    // a Goku farther from Vegeta than this: the pad is the aim
constexpr float kThrowFirstCmS = 600.f;
constexpr float kThrowStepCmS = 220.f;     // added per visit after the first
constexpr float kThrowMaxCmS = 1500.f;     // the cap: never out of the base, never a missile
constexpr float kSpinStepDegS = 90.f, kSpinMaxDegS = 540.f;
constexpr float kGravityCmS2 = 980.f;
constexpr int64_t kHardenMs = 12000;       // the box's impact resistance is raised this long
constexpr int64_t kCoastWaitMs = 3000;     // the box's element id is waited for this long before Coast
constexpr float kHardResistance = 1.0e9f;
constexpr float kGentleCmS = 450.f;        // the hand-over when Goku came to him: a soft lob, whatever the visit
constexpr int64_t kMaxVisitMs = 6 * 60 * 1000;   // a visit never outlives this (the wait is 2 min of it)
constexpr int64_t kPoseEveryMs = 100;

// ---- the rule ----
constexpr const char* kGokuPrefix = "goku_kakarot_";
constexpr float kGokuArriveCm = 400.f;     // a Goku this near him (in plan) came for his food
constexpr float kGokuArriveDzCm = 400.f;
// Kam 12-11 "1200 (Lunch) each 5 days": a visit is due every kVisitEveryDays game days, and starts in the 12:00-13:59
// window once a Goku is in the session; none by then: it stays due for the next day's window.
constexpr int kVisitEveryDays = 5;
constexpr int kDayHourFrom = 12, kDayHourTo = 14;
constexpr int64_t kPollMs = 2000;
constexpr float kHearCm = 3000.f;          // hero_chatter's: a subtitle within 30 m of the speaker
constexpr float kWaitHearCm = 10000.f;     // VEG_WAIT: he yells for Kakarot, so the whole base sees it (100 m)
constexpr int kReplyPercent = 50;
// The meets (Kam 12-11): a live non-Goku player this near him (in plan) while he waits gets a meet scene, once per
// player per visit.
constexpr float kMeetCm = 500.f;
constexpr float kMeetDzCm = 400.f;
constexpr const char* kJackPrefix = "bl2_handsomejack";
constexpr const char* kMikuPrefix = "hatsune_miku";
constexpr const char* kLinkPrefix = "oot_link";
constexpr int64_t kMeetCooldownMs = 10000;  // Kam 12-11: after a meet, 10 s before the next player's
// The arcs (Kam 12-11 "10 progressing dialogues per person"): Jack, Miku and Link each have VEG_MEET_<HERO>_01..10,
// the next one per visit (counted per save, per hero); after 10, one of 06..10 at random.
constexpr int kArcRepeatFrom = 6;
constexpr int kMaxSceneLines = 12;         // a meet scene's lines are looked for up to this order
// The edges (Kam 12-11).
constexpr float kGokuGoneCm = 1500.f;      // the Goku he talks to walked this far off: "I'm not finished with you"
constexpr float kBoxMovedCm = 120.f;       // the box, at rest, moved this far: someone took it
constexpr float kBoxTakerCm = 350.f;       // ...the nearest player this near it is the one who did
constexpr float kBoxStolenCm = 1000.f;     // carried this far from where it lay, by no Goku: he gives up
constexpr int64_t kBoxRestMs = 600;        // still this long: at rest
constexpr float kSwingReachCm = 300.f;     // perfect_cell's kPlayerHitReachCm: a swing this near his chest struck him
constexpr int64_t kSwingGapMs = 700;       // one swing counts once
constexpr float kShoveCmS = 900.f;         // perfect_cell's kShoveSpeed: his knock-back, no damage
constexpr int64_t kEdgeCheckMs = 250;

// ---- the wait (Kam 12-11): he lands and shouts for Kakarot; a Goku within kGokuArriveCm ends it and the normal talk
// runs. Else ~2 min of lines 1-18 (one a slot, lines skipped to keep the time), then 19 (the box thrown hard at the pad)
// and 20 (a ki blast into the ground far behind him), and he flies off. ----
constexpr int64_t kWaitMs = 120000;
constexpr int64_t kTestWaitMs = 20000;     // VOTVCOOP_VEGETA_TEST=3
constexpr int kWaitLastLine = 18;          // lines 1..18 are the wait's; 19 the throw, 20 the blast
constexpr int64_t kWaitLineGapMs = 1500;   // at least this between two wait lines
constexpr int64_t kArriveCheckMs = 250;
constexpr int64_t kAngryGapMs = 600;

// ---- the blast: the ground 30-60 m from him, away from the base; >25 m from every player, >35 m from the pad and
// >40 m from the main building's middle (perfect_cell's base boxes: x -1380..460, y 420..2300) ----
constexpr Pt kBaseMiddle = {-460.f, 1360.f, 6250.f};
constexpr float kBlastFromBaseCm = 4000.f;
constexpr float kBlastFromBayCm = 3500.f;
constexpr float kBlastFromPlayerCm = 2500.f;
constexpr float kBlastDamage = 60.f, kBlastRadius = 1000.f, kBlastForce = 12000.f;   // explosion_C: props within 10 m
constexpr float kBallSpeedCmS = 5000.f;
constexpr int64_t kBallFadeMs = 2000;      // the ball's aura fades this long at the impact before its copy goes
constexpr int64_t kLeaveAfterBlastMs = 2500;
constexpr const char* kGokuSfx = "goku_kakarot_skin01";   // hero_voice world clips: .burst1 (the shot), .rumble1 (impact)
constexpr int kSfxShotChannel = 2, kSfxImpactChannel = 3;  // perfect_cell has 0 and 1; never at the same time
// His own world clips (Kam 12-11 "landing sound, Quake when he flys off, flying sound"), vegeta.*.wav beside the paks
// (vegeta_event/audio_out/multivoid, play_pair): sleeploop1 = Kam's Fast_Flying_DBZ (the flight, looped), rumble1 =
// Kakarot's S_field_fly_dive/fly_landing (the touchdown), burst1 = Kam's dbz_jump_fly (the fly-off). Every peer plays
// them from the phase it already has (host: its own run; client: the pose cues), so nothing new is on the wire.
// Channels 0/1 are perfect_cell's music/lines, free while he visits (PollWeek never starts him during Cell;
// a Cell who comes mid-visit takes them: TickSounds yields).
constexpr const char* kVegSfx = "vegeta";
constexpr int kFlyChannel = 0, kMoveSfxChannel = 1;
constexpr float kFlyGain = 0.85f;          // at speed (fly-in, fly-away)
constexpr float kHoverGain = 0.35f;        // the FloatDown / FloatUp hover over the pad
constexpr float kFlyGainPerS = 1.5f;       // the loop's level eases this much per second (no steps)
constexpr float kFlyRangeCm = 15000.f;     // heard coming from 150 m (the fly-in starts 300 m out)
constexpr float kLandGain = 1.0f, kLandRangeCm = 4000.f;
constexpr float kTakeoffGain = 1.0f, kTakeoffRangeCm = 8000.f;
constexpr float kQuakeRangeCm = 4000.f;    // the fly-off's camera shake: full inside 5 m, none past 40 m
constexpr float kQuakeDust = 1.0f;         // ki_fx's burst debris + ground impact, at KiBurst's size
constexpr int64_t kFlyRetryMs = 400;       // a loop not ready yet (clip warming) is tried again this often
// His waiting yells grow (Kam 12-11 "Volume louder and louder ... but not complete ear rape"): VEG_WAIT 1 plays at
// 1.0 and 30 m, VEG_WAIT 18 (and the no-show's throw/blast lines) at kYellMaxGain and kYellMaxRangeCm; hero_voice
// soft-limits a boosted voice's own peaks under 0.9 full scale. The talk lines stay at 1.0 / 30 m.
constexpr float kYellMaxGain = 1.3f, kYellMaxRangeCm = 10000.f;
constexpr float kYellMidRangeCm = 40000.f;   // 400 m by halfway
constexpr float kYellWorldCm = 3000000.f;    // 30 km: the whole map hears him at near full volume

// ---- the food (the gamemode's item list names; dl/patches_1209/radio_probe_list_props.txt) ----
// Chi-Chi's home cooking, as near as VotV's list comes (it has no rice, noodles, dumplings or soup): three mains and two
// sides a week, drawn at random so the box changes week to week. A trailing _N is the row's FName number.
constexpr const wchar_t* kBoxRows[] = {L"cbox_222", L"cardbbox"};
constexpr const wchar_t* kMainRows[] = {L"steak_c", L"fishsteakC_0", L"egg_c", L"meatball", L"sausage_c"};
constexpr const wchar_t* kSideRows[] = {L"sushi", L"bun_0", L"potato_c", L"ppie"};   // home cooking: no MRE rows
constexpr int kMainCount = 3, kSideCount = 2;
constexpr const wchar_t* kNoteRow = L"paper";   // prop_notebook_paper_C: "A paper sheet. Used to make notes"

// ---- Chi-Chi's note, one a visit (Cell Saga): the first visit's is note 1, then the rest without repeats until all
// were sent (kept per save) ----
const wchar_t* const kNotes[] = {
    L"Goku!\nVegeta said he'd bring this, so I made all your favorites. Eat ALL of it, not just the meat! Gohan says "
    L"hi, he's studying very hard (I checked).\n\nLove, Chi-Chi",
    L"Goku,\nGohan came out of that Time Chamber taller, with his hair all spiky and gold! He says it's 'more "
    L"comfortable'. I say it needs a haircut.\n\nLove, Chi-Chi",
    L"Goku,\nThe Cell Games are coming and I know you. Do NOT go fighting on an empty stomach! Three bowls minimum, I'm "
    L"counting.\n\nLove, Chi-Chi",
    L"Goku,\nKrillin stopped by with flowers. Not for me, for that android girl! Make sure Vegeta isn't eating your "
    L"lunch on the way.\n\nLove, Chi-Chi",
    L"Goku,\nPiccolo stood outside the house for an hour and wouldn't come in. I left him a glass of water. He's strange, "
    L"but he's good to Gohan.\n\nLove, Chi-Chi",
    L"Goku,\nGohan finished his whole math workbook! Then he went 'training'. Tell him a scholar can be a hero too, he "
    L"listens to you.\n\nLove, Chi-Chi",
    L"Goku,\nBulma brought baby Trunks over, he's so chubby and cute! The grown-up Trunks bowed and called me ma'am. Why "
    L"can't Vegeta have manners like that?\n\nLove, Chi-Chi",
    L"Goku,\nFather says he's proud of you and wants to roast a whole ox when you're home. I told him I'm the cook in "
    L"this family. Eat this first.\n\nLove, Chi-Chi",
    L"Goku,\nI washed your gi and sewed up the holes again. How do you get holes pushing buttons? Don't answer that. I "
    L"miss you.\n\nLove, Chi-Chi",
    L"Goku,\nGohan mumbles about Cell in his sleep. Come home soon and tell him everything will be okay. He believes "
    L"you.\n\nLove, Chi-Chi",
    L"Goku,\nMaster Roshi called to ask if you're 'still alive out there in the desert'. I hung up on him. You ARE "
    L"eating, right?\n\nLove, Chi-Chi",
    L"Goku,\nEveryone says you'll save the world again. I know you will. Just save some of that appetite for my cooking "
    L"first, okay?\n\nLove, Chi-Chi",
};
constexpr int kNoteCount = static_cast<int>(sizeof(kNotes) / sizeof(kNotes[0]));
static_assert(kNoteCount <= 31, "the used-note mask is 32 bits");

// ---- the script (VEGETA_DROP_SCRIPT_v1.md, its [directions] stripped as chatter_clips.py strips them): the subtitle
// and the speaker when this peer's chatter.tsv has no row for the line ----
// `role`: a hero line's chatter.tsv role (JACK / MIKU / LINK); null on his lines and on Goku's.
struct ScriptLine { bool vegeta; const char* text; const char* role = nullptr; };
const ScriptLine kFirst[] = {
    {true, "Kakarot. Don't look so happy to see me."},
    {false, "Vegeta! Did you come to spar? I knew you'd come!"},
    {true, "Spar? With you? You're wearing a name tag. Chi-Chi sent me. Apparently her husband forgets to eat when "
           "he's \"working.\""},
    {false, "Heh heh... yeah, the food here isn't great. They've got these little packets of... I don't even know "
            "what."},
    {true, "Here. Chi-Chi packed it. Don't thank me, I'm not your errand boy. ...This is a one-time thing."},
    {false, "Thanks, Vegeta! So... what are you gonna do now?"},
    {true, "Train. Three hundred times gravity, all week, while you sit in this shack staring at a radio dish. By the "
           "time you're done here, I'll have surpassed you."},
    {false, "Aww, come on! That's not fair! I wanna train too... Chi-Chi said if I quit this job she'd take away "
            "dinner. Like, all of it."},
    {true, "Hah! The mighty Kakarot, defeated by a paycheck. Enjoy your signals. I'll see you in a week."},
    {false, "A whole week... Hey, wait! Bring more of those meat buns next time!"},
    {true, "Tch. Eat your food, clown."},
};
constexpr int kFirstBoxLine = 5;   // "Here. Chi-Chi packed it."
const ScriptLine kDrop[] = {
    {true, "Your rations, Kakarot. Chi-Chi insisted. I did not."},
    {true, "Still pushing buttons for a living? Pathetic. Eat."},
    {true, "I broke four training bots this week. How many signals did you catch? Don't answer."},
    {true, "Chi-Chi says you're thinner. I said you're weaker. We're both right."},
    {true, "Food. Don't say I never did anything for you. Because I didn't. Chi-Chi did."},
    {true, "The Prince of all Saiyans, reduced to a delivery boy. If you tell anyone, I'll end you."},
    {true, "I could feel your power level from orbit. It's gone down. Desk work suits you."},
    {true, "Another week, another box. Don't get used to this, Kakarot."},
    {false, "Thanks, Vegeta! You're the best!"},
    {false, "Aww, you trained without me again?"},
    {false, "Next week, let's spar! Just a little! ...Vegeta?"},
};
constexpr int kDropLines = 8;          // orders 1-8: his; 9-11: Goku's replies
constexpr int kReplyFirst = 9, kReplyCount = 3;
// VEG_WAIT: his alone. 1-18 while he waits (odd ones shouted at the base, even ones muttered), 19 the throw, 20 the blast.
const ScriptLine kWait[] = {
    {true, "KAKAROT! GET OUT HERE!"},
    {true, "I know you can hear me, Kakarot. I can sense you."},
    {true, "KAKAROT! Your food is getting cold!"},
    {true, "Tch. The Prince of all Saiyans does not wait."},
    {true, "KAKAROT! Don't make me come in there!"},
    {true, "Standing in a field. Holding a box. Like a common servant."},
    {true, "Kakarot! Stop pressing buttons and come get your lunch!"},
    {true, "I could be training right now. Instead I'm babysitting a lunchbox."},
    {true, "KAKAROT! I'm counting to ten!"},
    {true, "One... two... I'm not actually counting. Get out here!"},
    {true, "If Chi-Chi asks, I delivered it. Whether you ate it is your problem."},
    {true, "KAKAROT! Are you asleep in there?!"},
    {true, "Hiding from me? How very brave, Kakarot."},
    {true, "I flew halfway across the planet for this! MOVE!"},
    {true, "My patience is running out, Kakarot. Fast."},
    {true, "KAKAROT! This box smells like Chi-Chi's cooking and I am starving!"},
    {true, "Don't make me eat this myself. I will."},
    {true, "Last chance, Kakarot! LAST CHANCE!"},
    {true, "That's it! Catch it yourself, you clown!"},
    {true, "Nobody keeps the Prince of all Saiyans waiting! HAAAAH!"},
};
constexpr int kWaitThrowLine = 19, kWaitBlastLine = 20;
static_assert(sizeof(kWait) / sizeof(kWait[0]) == kWaitBlastLine, "VEG_WAIT has 20 lines");
// Kam's four Fish scenes (12-10), their [directions] and <tags> stripped.
// VEG_ARRIVE: his first line when a Goku comes after he waited (at least one VEG_WAIT line said); no repeats across
// visits until all were said (kept per save).
const ScriptLine kArrive[] = {
    {true, "Oh, look who finally decided to show up."},
    {true, "FINALLY. Do you know how long I've been standing here?"},
    {true, "Took you long enough, Kakarot. Were you napping on the job again?"},
    {true, "There you are. I was about to eat it myself."},
    {true, "Don't wave at me. Just take the box."},
    {true, "Hmph. You came running the moment you smelled food. Typical."},
    {true, "You're lucky I didn't blow this place off the map."},
    {true, "Ah, the hero of the radio station emerges."},
};
constexpr int kArriveLines = static_cast<int>(sizeof(kArrive) / sizeof(kArrive[0]));
// VEG_DROP2: more of his snark; one bag with VEG_DROP 1-8 (the used mask's bits 8..19).
const ScriptLine kDrop2[] = {
    {true, "Chi-Chi made this. If it's poisoned, it wasn't me."},
    {true, "Gohan says hello. He's training harder than you are. A child, Kakarot."},
    {true, "Bulma wanted me to check if this shack has a working toilet. I refused."},
    {true, "Cell is out there building a ring, and you're listening to static."},
    {true, "Piccolo asked about you. I told him you'd gone soft. He agreed."},
    {true, "Trunks keeps asking when you're coming back. Stop making my son worry."},
    {true, "Krillin wanted to come. I left before he could finish asking."},
    {true, "Your rations. Chew with your mouth closed this time."},
    {true, "I spent a year in the Time Chamber. You spent a week holding an antenna."},
    {true, "The Ox-King sends meat. Apparently your family thinks you're starving. You look it."},
    {true, "Don't open it in front of me. I've seen how you eat."},
    {true, "One week, Kakarot. Then you and I settle this."},
};
constexpr int kDrop2Lines = static_cast<int>(sizeof(kDrop2) / sizeof(kDrop2[0]));
// VEG_GOKU: more Goku replies; one pool with VEG_DROP 9-11.
const ScriptLine kGoku[] = {
    {false, "Ooh! Is that Chi-Chi's dumplings? I can smell 'em!"},
    {false, "Mmph! Tell Chi-Chi it's the best one yet!"},
    {false, "Man... I really wish I was training with you guys."},
    {false, "Hey, Vegeta! How's Gohan doing? Is he eating enough?"},
    {false, "Ha ha! You came all this way just for me? Thanks, buddy!"},
    {false, "Only one box? I'm gonna be hungry again by tonight..."},
    {false, "Aw, there's a note! Chi-Chi always knows what to say."},
    {false, "Just one quick spar? Five minutes! Nobody's watching the radar anyway!"},
    {false, "See ya next week, Vegeta! Don't train too hard without me!"},
    {false, "Wow, you got stronger, huh? I can feel it from here!"},
};
constexpr int kGokuLines = static_cast<int>(sizeof(kGoku) / sizeof(kGoku[0]));
// VEG_ANGRY: no-show pairs, odd the throw, even the blast; with VEG_WAIT (19, 20) one pool of pairs.
const ScriptLine kAngry[] = {
    {true, "FINE! Eat it off the ground, Kakarot!"},
    {true, "RAAAAAH! Big Bang... ATTACK!"},
    {true, "I am NOT your delivery boy! TAKE IT!"},
    {true, "GALICK... GUN! FIRE!"},
    {true, "Wasting my time! You'll regret this, Kakarot!"},
    {true, "Next time it'll be YOU I aim at! HAAAAH!"},
    {true, "There! Your precious food! Choke on it!"},
    {true, "Consider that a warning shot! HAAAAH!"},
};
constexpr int kAngryLines = static_cast<int>(sizeof(kAngry) / sizeof(kAngry[0]));
static_assert(kAngryLines % 2 == 0, "VEG_ANGRY is throw/blast pairs");
// The meets (Kam 12-11): a non-Goku player comes up to him while he waits. Jack, Miku and Link have arcs of 10 scenes
// (VEG_MEET_<HERO>_01..10); the first is built in here, the rest come from chatter.tsv alone (no fallback text yet:
// a line with neither text nor clip is not said).
const ScriptLine kMeetJack[] = {
    {true, "You're not Kakarot. Who are you supposed to be?"},
    {false, "Handsome Jack. Hero. Visionary. And you are... the lunch guy?", "JACK"},
    {true, "I am the PRINCE of all Saiyans, you masked clown!"},
    {false, "Prince, huh? Cute. I've owned whole moons, buddy. Nice hair, by the way. Very... pointy.", "JACK"},
    {true, "Say one more word about my hair and I'll put you through that moon. Now go get Kakarot."},
};
const ScriptLine kMeetMiku[] = {
    {false, "Hiii! Are you Goku's friend? Your hair is so cool!", "MIKU"},
    {true, "Friend? I am his rival. And what are you... some kind of singing doll?"},
    {false, "I'm Miku! Want me to sing you a song while you wait?", "MIKU"},
    {true, "Absolutely not. ...Just go get Kakarot. And stop smiling at me."},
};
const ScriptLine kMeetLink[] = {
    {true, "You. Pointy ears. Where is Kakarot?"},
    {false, "Hm?", "LINK"},
    {true, "Kakarot. Spiky hair. Orange. Eats everything. Where. Is. He."},
    {false, "Hyah.", "LINK"},
    {true, "Are you mocking me? Say something! ...Tch. Just go get him, you mute elf."},
};
// VEG_MEET_ANY: his alone, one at random to anyone else (no hero skin, or another one).
const ScriptLine kMeetAny[] = {
    {true, "You're not Kakarot. Get out of my sight and bring him here."},
    {true, "Who let you out? Go fetch Kakarot. Now."},
    {true, "Hmph. Your power level is pathetic. Tell Kakarot the Prince is waiting."},
    {true, "Don't touch the box. It's for Kakarot. Go get him before I lose my patience."},
    {true, "A weakling comes to greet me. How touching. Where's Kakarot?"},
    {true, "I didn't fly all this way to talk to you. KAKAROT!"},
};
// VEG_MEET_CUT: a Goku came while he talked to someone else (Kam 12-11: "he simply ends the convo with Silence").
const ScriptLine kMeetCut[] = {
    {true, "Silence."},
};
// VEG_EDGE (Kam 12-11): 1-2 the box taken by someone not Goku, 3-5 struck, 6 the Goku walked off mid-talk, 7 Cell came.
const ScriptLine kEdge[] = {
    {true, "Put that down! That's Kakarot's food, you thief!"},
    {true, "Fine. Starve, Kakarot. See if I care."},
    {true, "Did you just... touch the Prince of all Saiyans?"},
    {true, "Do that again and you won't have arms."},
    {true, "Pathetic."},
    {true, "Hey! I'm not finished with you, Kakarot!"},
    {true, "Cell... Tch. This isn't over, Kakarot."},
};
// CELL_SECRET (Kam 12-11 "if Goku kills Cell before Day 100 ... not to tell Vegeta"): the Goku's two lines, 1-2 the
// first time in a save, 3-4 later; CELL_SECRET_REPLY: Jack (1), Miku (2), Link (3), each that one in the session.
const ScriptLine kCellSecret[] = {
    {false, "Whew! That was a good fight! ...Oh no. Wait. Vegeta was saving himself for the Cell Games."},
    {false, "Okay, everybody listen. Nobody tells Vegeta about this. If he finds out I beat Cell before the Games, he's "
            "gonna be really angry. Like, blow-up-the-planet angry. Deal?"},
    {false, "Heh heh... I did it again, didn't I?"},
    {false, "Same deal as last time, guys. Not one word to Vegeta. He still thinks the Cell Games are gonna be his big "
            "moment."},
};
const ScriptLine kCellSecretReply[] = {
    {false, "Your secret's safe with me, champ. For a small monthly fee.", "JACK"},
    {false, "My lips are sealed! ...But he's gonna find out, you know.", "MIKU"},
    {false, "Hm.", "LINK"},
};
constexpr int kCellSecretLines = static_cast<int>(sizeof(kCellSecret) / sizeof(kCellSecret[0]));
constexpr int kCellSecretReplyLines = static_cast<int>(sizeof(kCellSecretReply) / sizeof(kCellSecretReply[0]));
constexpr int kMeetJackLines = static_cast<int>(sizeof(kMeetJack) / sizeof(kMeetJack[0]));
constexpr int kMeetMikuLines = static_cast<int>(sizeof(kMeetMiku) / sizeof(kMeetMiku[0]));
constexpr int kMeetLinkLines = static_cast<int>(sizeof(kMeetLink) / sizeof(kMeetLink[0]));
constexpr int kMeetAnyLines = static_cast<int>(sizeof(kMeetAny) / sizeof(kMeetAny[0]));
constexpr int kEdgeLines = static_cast<int>(sizeof(kEdge) / sizeof(kEdge[0]));
constexpr uint8_t kEdgeBoxTaken = 1, kEdgeBoxGone = 2, kEdgeHit1 = 3, kEdgeHit2 = 4, kEdgeHit3 = 5, kEdgeGokuLeft = 6,
                  kEdgeCell = 7;
static_assert(kEdgeLines == kEdgeCell, "VEG_EDGE has 7 lines");
constexpr int kSnarkLines = kDropLines + kDrop2Lines;      // the snark bag: VEG_DROP 1-8, then VEG_DROP2 1-12
static_assert(kSnarkLines <= 31, "the used-line mask is 32 bits");
static_assert(kArriveLines <= 31, "the arrive mask is 32 bits");
constexpr int kReplyPool = kReplyCount + kGokuLines;       // VEG_DROP 9-11, then VEG_GOKU 1-10
constexpr int kAngryPairs = 1 + kAngryLines / 2;           // VEG_WAIT (19, 20), then VEG_ANGRY (1, 2) .. (7, 8)
// The meet heroes' scene ids are their families: the line's arc picks VEG_MEET_<HERO>_<NN> (SceneId).
const char* const kSceneIds[] = {"VEG_FIRST",  "VEG_DROP", "VEG_WAIT", "VEG_ARRIVE",
                                 "VEG_DROP2", "VEG_GOKU", "VEG_ANGRY", "VEG_MEET_JACK",
                                 "VEG_MEET_MIKU", "VEG_MEET_LINK", "VEG_MEET_ANY", "VEG_MEET_CUT", "VEG_EDGE",
                                 "CELL_SECRET", "CELL_SECRET_REPLY"};
static_assert(sizeof(kSceneIds) / sizeof(kSceneIds[0]) == N::kVegSceneLast + 1u, "a scene id per kVegScene*");

// ---- the substitute's scenes (Kam 12-11, chatter.tsv's PK_*; hero_chatter_v2 "pk" Fish scenes) ----
// Inside this file a PK scene is kScPkBase + N::kPkScene* (so one Step / PlayLine serves both visits); the wire carries
// N::kPkScene* in the StoryEvent cue. Built-in lines (the subtitle and the speaker when this peer's chatter.tsv has no
// row) by role: PICCOLO at his copy, KRILLIN at his, GOKU / JACK / MIKU / LINK at that player's body.
constexpr uint8_t kScPkBase = 0x40;
bool IsPkScene(uint8_t s) { return s >= kScPkBase && s <= kScPkBase + N::kPkSceneLast; }
constexpr uint8_t PkSc(uint8_t pkScene) { return static_cast<uint8_t>(kScPkBase + pkScene); }
const char* const kPkSceneIds[] = {"PK_ARRIVE",    "PK_MEET_JACK",    "PK_MEET_MIKU",   "PK_MEET_LINK",
                                   "PK_MEET_ANY",  "PK_SUB_GOKU_D10", "PK_SUB_DELIVERY"};
static_assert(sizeof(kPkSceneIds) / sizeof(kPkSceneIds[0]) == N::kPkSceneLast + 1u, "a scene id per kPkScene*");
// coop::story_once keys (Kam 12-11 "first time only"): each PK scene is said once per save.
const char* const kPkOnceKeys[] = {"pk_arrive",   "pk_meet_jack", "pk_meet_miku",   "pk_meet_link",
                                   "pk_meet_any", "pk_goku",      "pk_delivery"};
static_assert(sizeof(kPkOnceKeys) / sizeof(kPkOnceKeys[0]) == N::kPkSceneLast + 1u, "a once key per kPkScene*");
const ScriptLine kPkArrive[] = {
    {false, "Hellooo? Delivery! We've got your food out here!", "KRILLIN"},
    {false, "Supplies are here. Come and get them.", "PICCOLO"},
    {false, "Guys? Anybody? It's getting cold! ...Well, the food is.", "KRILLIN"},
};
const ScriptLine kPkMeetJack[] = {
    {false, "Well, well. You're definitely not Vegeta. Short guy, and... the big green guy. Cute.", "JACK"},
    {false, "Hey! I'm not short, I'm... compact! And who even are you?", "KRILLIN"},
    {false, "It doesn't matter. Go get Goku. The box is for him.", "PICCOLO"},
};
const ScriptLine kPkMeetMiku[] = {
    {false, "Oh! You're not Vegeta! Hi hi! Are you his friends?", "MIKU"},
    {false, "Uh, sort of? Friends is a strong word with Vegeta. Hi!", "KRILLIN"},
    {false, "Could you go find Goku for us? This delivery is for him.", "PICCOLO"},
};
const ScriptLine kPkMeetLink[] = {
    {false, "Hm?!", "LINK"},
    {false, "Uh... hi? You're not Vegeta. Do you, uh... talk?", "KRILLIN"},
    {false, "Hm.", "LINK"},
    {false, "He doesn't need to. Go get Goku, kid. Quickly.", "PICCOLO"},
};
const ScriptLine kPkMeetAny[] = {
    {false, "Oh, hey! You're not Vegeta... and you're definitely not Goku.", "KRILLIN"},
    {false, "Go find Goku for us. Tell him his supplies are here.", "PICCOLO"},
};
const ScriptLine kPkGoku[] = {
    {false, "Krillin! Piccolo! What are you guys doing all the way out here?", "GOKU"},
    {false, "Delivery service! Vegeta was supposed to bring this, but, uh... he bailed.", "KRILLIN"},
    {false, "He said he had more important things to do. Training, probably. Or sulking.", "PICCOLO"},
    {false, "Ha! Yeah, that sounds like Vegeta. Thanks for covering for him!", "GOKU"},
    {false, "So, Goku... is this really where you're training? It's kinda creepy out here.", "KRILLIN"},
    {false, "It's great! Quiet, lots of space, and the food's not bad!", "GOKU"},
    {false, "Of course that's the first thing he mentions.", "PICCOLO"},
    {false, "Wait, did you check what's in it first?! Goku, some of this stuff is glowing!", "KRILLIN"},
    {false, "Well... I mean, it's not Chi-Chi's cooking. But it's food!", "GOKU"},
    {false, "Don't get too comfortable, Goku. The Cell Games are coming. Cell won't wait for anyone.", "PICCOLO"},
    {false, "I know. I'll be ready. Don't worry, Piccolo.", "GOKU"},
    {false, "Easy for you to say. I'm just here to drop off boxes and not die.", "KRILLIN"},
    {false, "Hmph. You're stronger than you think, Krillin. Don't sell yourself short.", "PICCOLO"},
    {false, "Whoa... Piccolo, was that a compliment? Goku, did you hear that?!", "KRILLIN"},
    {false, "Ha! Piccolo's gotten way nicer, huh?", "GOKU"},
    {false, "Don't push it.", "PICCOLO"},
    {false, "Hey, Goku... have you felt anything weird out here? Like, strange power levels or something?", "KRILLIN"},
    {false, "Hmm, kinda! There's some odd stuff in the woods at night. But nothing I can't handle!", "GOKU"},
    {false, "Be careful anyway. Not everything strange is something you can punch.", "PICCOLO"},
    {false, "Hehe, you sound just like Kami.", "GOKU"},
    {false, "...I suppose I do.", "PICCOLO"},
    {false, "The box is by the door. Eat something. Come on, Krillin.", "PICCOLO"},
    {false, "Thanks, guys! Tell Vegeta he still owes me a fight!", "GOKU"},
    {false, "Sure thing, See ya later Goku!", "KRILLIN"},
};
const ScriptLine kPkDelivery[] = {
    {false, "Uh, hi! Special delivery! Heh... yeah, we're not Vegeta.", "KRILLIN"},
    {false, "Vegeta didn't show. Someone had to make sure you got your supplies.", "PICCOLO"},
    {false, "He said something about 'a prince doesn't deliver groceries.' Then he flew off to train. Classic.", "KRILLIN"},
    {false, "His pride won't feed you. Here, take the box. Everything you need should be in there.", "PICCOLO"},
    {false, "Psst, don't tell Vegeta we were nicer about it. He'll get jealous.", "KRILLIN"},
    {false, "Stay safe out here. If anything strange shows up... call for us. Come on, Krillin.", "PICCOLO"},
};
constexpr int kPkArriveLines = static_cast<int>(sizeof(kPkArrive) / sizeof(kPkArrive[0]));
constexpr int kPkGokuBoxLine = 2;       // Krillin's "Delivery service!": he hands the box over
constexpr int kPkDeliveryBoxLine = 4;   // Piccolo's "Here, take the box.": Krillin sets it down

bool IsMeetHero(uint8_t scene) {
    return scene == N::kVegSceneMeetJack || scene == N::kVegSceneMeetMiku || scene == N::kVegSceneMeetLink;
}
int HeroIndex(uint8_t scene) { return static_cast<int>(scene) - static_cast<int>(N::kVegSceneMeetJack); }   // 0..2

// The chatter.tsv scene id of `scene` (a meet hero's: its arc's, VEG_MEET_JACK_03).
std::string SceneId(uint8_t scene, uint8_t arc) {
    if (IsPkScene(scene)) return kPkSceneIds[scene - kScPkBase];
    if (scene > N::kVegSceneLast) return std::string();
    if (!IsMeetHero(scene)) return kSceneIds[scene];
    char id[40];
    std::snprintf(id, sizeof(id), "%s_%02u", kSceneIds[scene], static_cast<unsigned>(arc));
    return id;
}

// This peer's chatter.tsv row of the line: a meet hero's arc 1 also under the first export's title (VEG_MEET_JACK).
bool FindRow(uint8_t scene, uint8_t arc, int order, coop::hero_chatter::EventLine& row) {
    if (IsPkScene(scene)) return coop::hero_chatter::FindEventLine(SceneId(scene, 0), order, row);
    if (scene > N::kVegSceneLast) return false;
    if (coop::hero_chatter::FindEventLine(SceneId(scene, arc), order, row)) return true;
    return IsMeetHero(scene) && arc == 1 && coop::hero_chatter::FindEventLine(kSceneIds[scene], order, row);
}

// The built-in line (the subtitle and the speaker when this peer's chatter.tsv has no row); null for none.
const ScriptLine* ScriptOf(uint8_t scene, uint8_t arc, int order) {
    auto in = [order](const ScriptLine* t, int n) -> const ScriptLine* {
        return order >= 1 && order <= n ? &t[order - 1] : nullptr;
    };
    if (IsMeetHero(scene) && arc != 1) return nullptr;   // arcs 2..10: chatter.tsv alone
    switch (scene) {
    case N::kVegSceneFirst: return in(kFirst, static_cast<int>(sizeof(kFirst) / sizeof(kFirst[0])));
    case N::kVegSceneDrop: return in(kDrop, static_cast<int>(sizeof(kDrop) / sizeof(kDrop[0])));
    case N::kVegSceneWait: return in(kWait, kWaitBlastLine);
    case N::kVegSceneArrive: return in(kArrive, kArriveLines);
    case N::kVegSceneDrop2: return in(kDrop2, kDrop2Lines);
    case N::kVegSceneGoku: return in(kGoku, kGokuLines);
    case N::kVegSceneAngry: return in(kAngry, kAngryLines);
    case N::kVegSceneMeetJack: return in(kMeetJack, kMeetJackLines);
    case N::kVegSceneMeetMiku: return in(kMeetMiku, kMeetMikuLines);
    case N::kVegSceneMeetLink: return in(kMeetLink, kMeetLinkLines);
    case N::kVegSceneMeetAny: return in(kMeetAny, kMeetAnyLines);
    case N::kVegSceneMeetCut: return in(kMeetCut, 1);
    case N::kVegSceneEdge: return in(kEdge, kEdgeLines);
    case N::kVegSceneCellSecret: return in(kCellSecret, kCellSecretLines);
    case N::kVegSceneCellSecretReply: return in(kCellSecretReply, kCellSecretReplyLines);
    case PkSc(N::kPkSceneArrive): return in(kPkArrive, kPkArriveLines);
    case PkSc(N::kPkSceneMeetJack): return in(kPkMeetJack, static_cast<int>(sizeof(kPkMeetJack) / sizeof(kPkMeetJack[0])));
    case PkSc(N::kPkSceneMeetMiku): return in(kPkMeetMiku, static_cast<int>(sizeof(kPkMeetMiku) / sizeof(kPkMeetMiku[0])));
    case PkSc(N::kPkSceneMeetLink): return in(kPkMeetLink, static_cast<int>(sizeof(kPkMeetLink) / sizeof(kPkMeetLink[0])));
    case PkSc(N::kPkSceneMeetAny): return in(kPkMeetAny, static_cast<int>(sizeof(kPkMeetAny) / sizeof(kPkMeetAny[0])));
    case PkSc(N::kPkSceneGoku): return in(kPkGoku, static_cast<int>(sizeof(kPkGoku) / sizeof(kPkGoku[0])));
    case PkSc(N::kPkSceneDelivery): return in(kPkDelivery, static_cast<int>(sizeof(kPkDelivery) / sizeof(kPkDelivery[0])));
    default: return nullptr;
    }
}

// HOST: how many lines a meet scene (with its arc) has here: chatter.tsv's (orders 1.. in a row), else the built-in.
int SceneLines(uint8_t scene, uint8_t arc) {
    int n = 0;
    coop::hero_chatter::EventLine row;
    while (n < kMaxSceneLines && FindRow(scene, arc, n + 1, row)) ++n;
    if (n > 0) return n;
    while (n < kMaxSceneLines && ScriptOf(scene, arc, n + 1)) ++n;
    return n;
}

// Line `order` of `scene`: its role (VEGETA, GOKU, JACK, MIKU, LINK), from this peer's chatter.tsv row, else the
// script.
std::string RoleOf(uint8_t scene, uint8_t arc, int order) {
    coop::hero_chatter::EventLine row;
    if (FindRow(scene, arc, order, row) && !row.role.empty()) return row.role;
    const ScriptLine* sl = ScriptOf(scene, arc, order);
    if (!sl) return IsPkScene(scene) ? "PICCOLO" : "VEGETA";
    if (sl->vegeta) return "VEGETA";
    return sl->role ? sl->role : "GOKU";
}

// A visitor's own speaker byte: Vegeta / Piccolo (kVegSpeakerVegeta == kStorySpeakerVisitor) or Krillin.
bool IsVisitorSpeaker(uint8_t sp) { return sp == N::kVegSpeakerVegeta || sp == N::kPkSpeakerKrillin; }
static_assert(N::kVegSpeakerVegeta == N::kStorySpeakerVisitor, "Vegeta's and a story visitor's speaker byte agree");

// The subtitle's name for a role.
std::string SpeakerName(const std::string& role) {
    if (role == "VEGETA") return "Vegeta";
    if (role == "GOKU") return "Goku";
    if (role == "JACK") return "Jack";
    if (role == "MIKU") return "Miku";
    if (role == "LINK") return "Link";
    std::string n = role;
    for (size_t i = 1; i < n.size(); ++i) n[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(n[i])));
    return n;
}

// The no-show's throw and blast lines: VEG_WAIT 19/20 or a VEG_ANGRY pair.
bool IsBlastLine(uint8_t scene, int order) {
    return (scene == N::kVegSceneWait && order == kWaitBlastLine) ||
           (scene == N::kVegSceneAngry && order >= 2 && order <= kAngryLines && order % 2 == 0);
}
bool IsShoutScene(uint8_t scene) { return scene == N::kVegSceneWait || scene == N::kVegSceneAngry; }

// kPhWait / kPhAngry are appended so the older values hold: the wait for a Goku, and the throw + blast when none came.
enum Phase : uint8_t { kPhNone = 0, kPhFlyIn, kPhDescend, kPhTalk, kPhFloatUp, kPhFlyOut, kPhEnded, kPhWait, kPhAngry };

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::atomic<N::Session*> g_session{nullptr};
std::minstd_rand g_rng{std::random_device{}()};

N::Session* Sess() { return g_session.load(std::memory_order_acquire); }
bool IsHost() {
    auto* s = Sess();
    return s && s->role() == N::Role::Host;
}

float Dist2D(const Pt& a, const Pt& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y)); }
float Dist3D(const Pt& a, const Pt& b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}
float YawTo(const Pt& from, const Pt& to) { return std::atan2(to.y - from.y, to.x - from.x) * 180.f / 3.14159265f; }
Pt PlaceOf(void* actor) {
    ue_wrap::FVector v{};
    if (actor) E::TryGetActorLocation(actor, v);
    return {v.X, v.Y, v.Z};
}
float Smooth(float t) {
    t = std::clamp(t, 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}

// The game's event state while he is here (Kam 12-12). Vegeta, Piccolo and Krillin bring no music of their own, so
// the game's event track is left on (Perfect Cell and Buu, with their own, pass true).
constexpr bool kEventTrackOff = false;

// ---- this peer's copy of him (both roles) ----
struct Copy {
    bool active = false;
    int64_t startAt = 0;          // this peer's clock at the visit's 0
    void* actor = nullptr;
    int32_t actorIdx = -1;
    void* comp = nullptr;
    float feetOffset = 0.f;
    uint8_t phase = kPhNone;
    uint8_t shownClip = 0xFF, shownSeq = 0;
    Pt pos{}, target{};
    float yaw = 0.f, targetYaw = 0.f;
    uint8_t clip = kFlyLoop, clipSeq = 0;
    int64_t lastPoseAt = 0;
    bool spawnTried = false;      // the mesh did not load (the pak is missing): no copy is made again
    int64_t nextSpawnAt = 0;
    bool placedVoice = false;     // a VEGETA clip plays at him here (moved with him)
    bool auraOn = false;          // ki_fx's aura on his copy (VEG_WAIT 20, until the ball lands)
    bool eventSet = false;        // setEvent(true) ran on his main copy (Perfect Cell's way)
    uint8_t sndPhase = 0;         // the phase his sounds last saw (kPhNone: none yet)
    bool flyOn = false;           // his flight loop plays here
    float flyGain = 0.f;          // its eased level
    int64_t flyRetryAt = 0;       // NowMs(): the next try of a loop that did not start
    // the substitute (Kam 12-11): the main copy is Piccolo, the second Krillin beside him (his place from Piccolo's)
    bool pk = false;
    void* actor2 = nullptr;
    int32_t actor2Idx = -1;
    void* comp2 = nullptr;
    float feetOffset2 = 0.f;
    uint8_t clip2 = kFlyLoop;     // Krillin's clip (clipSeq is shared: a non-looping clip restarts on a bump)
    uint8_t shownClip2 = 0xFF, shownSeq2 = 0;
    // Krillin's own feet and facing (the host's run; a client eases toward the host's kStoryOpPose2 once one came).
    Pt k2Pos{}, k2Target{};
    float k2Yaw = 0.f, k2TargetYaw = 0.f;
    bool k2Synced = false;        // CLIENT: a Pose2 came (else he follows Piccolo's frame, as in flight)
    uint8_t voiceOf = N::kVegSpeakerVegeta;   // whose copy the placed line follows (Piccolo / Krillin)
};
Copy g_c;
ue_wrap::GcPin g_meshPin[kKinds];
ue_wrap::GcPin g_animPins[kKinds][kClips];
void* g_anims[kKinds][kClips] = {};
int32_t g_animIdx[kKinds][kClips] = {};
bool g_animsLoaded[kKinds] = {};

uint8_t MainKind() { return g_c.pk ? kKindPiccolo : kKindVegeta; }
float ClipSec(uint8_t kind, uint8_t clip) {
    if (clip >= kClips) return 0.f;
    return kind == kKindVegeta || kind >= kKinds ? kClipDefs[clip].seconds : kPkClipSec[kind - 1][clip];
}
int64_t ClipMs(uint8_t kind, uint8_t clip) { return static_cast<int64_t>(ClipSec(kind, clip) * 1000.f); }

int64_t EventMs() { return g_c.active ? NowMs() - g_c.startAt : 0; }

// ---- the host's run of him ----
struct Step { uint8_t scene, order, speaker; bool box; uint8_t arc = 0; };   // arc: a meet hero scene's
struct Run {
    int64_t phaseAt = 0;
    uint8_t scene = N::kVegSceneDrop;
    Pt land{}, bay{}, from{}, hover{};
    std::vector<Step> steps;
    size_t next = 0;
    int64_t nextLineAt = 0;       // event ms
    int64_t talkEndAt = 0;        // the last line ends (event ms); 0 while lines remain
    int64_t clipBackAt = 0;       // Hand (the throw) ends: back to the talk/stand clip
    int64_t boxAt = 0;            // the box goes down (event ms); 0 none pending
    bool boxDone = false;
    bool vegetaTalking = false;
    int64_t talkUntil = 0;        // the running line ends (event ms)
    int gokuSlot = -1;            // the Goku he came for
    bool keepFirst = false;       // the week's VEG_FIRST: counted and saved only once all its lines are said
    Pt upFrom{};
    float awayX = 0.f, awayY = 0.f;
    int visitNo = 1;              // this visit's number in the save (1: the first) -- the throw's force
    int note = 0;                 // kNotes index for this visit's box
    bool markNote = false;        // the note counts as sent (mask + save) only once the box line delivered it
    bool persist = false;         // a real visit (not a test): BuildSteps marks the line it picks
    // the wait
    int64_t waitStart = 0;        // event ms of line 1
    int64_t waitLen = kWaitMs;
    int64_t waitSlotMs = 0;       // one slot per line 2..18
    int waitSaid = 0;             // the last VEG_WAIT line said (0: none)
    int64_t waitLineEnd = 0;      // event ms the running wait line ends
    int64_t nextArriveCheck = 0;  // NowMs()
    bool forceNoShow = false;     // VOTVCOOP_VEGETA_TEST=3
    // the meets (Kam 12-11): a non-Goku player came up to him while he waits
    uint32_t metMask = 0;         // bit s: slot s had its meet this visit
    int meetSlot = -1;            // the player met now (-1: no meet running)
    std::vector<Step> meetSteps;
    size_t meetNext = 0;
    int64_t meetStartAt = 0;      // event ms the meet began (the wait's clock pauses this long)
    int lastMeetAny = -1;         // the last VEG_MEET_ANY line's index this visit
    int64_t meetFreeAt = 0;       // event ms: no new meet before this (Kam 12-11: 10 s between two players' meets)
    uint8_t heroArc[3] = {};      // Jack / Miku / Link: the arc this visit (0: none yet; a second Jack replays it)
    int64_t lineEndAt = 0;        // event ms the last line sent (HostLine) ends
    // the edges (Kam 12-11)
    std::vector<Step> edgeQ;      // his edge lines, said when no line plays
    bool talkBuilt = false;       // the talk's steps were built (a Goku who walked off and came back goes on)
    int64_t talkSince = 0;        // event ms the talk began (the wait's clock stands still during it)
    int64_t nextEdgeCheck = 0;    // NowMs()
    bool cellSeen = false;        // Cell came: VEG_EDGE 7 said, he is off
    void* boxActor = nullptr;     // the box he threw this visit
    int32_t boxIdx = -1;
    Pt boxRest{}, boxLast{};
    int64_t boxStillSince = 0;    // NowMs() the box last moved
    bool boxRested = false, boxGokuTook = false, boxTakenSaid = false, boxGoneSaid = false;
    int hits[coop::players::kMaxPeers] = {};
    int64_t lastHitAt[coop::players::kMaxPeers] = {};   // NowMs()
    // the no-show
    int angryStep = 0;            // 0: the throw line due; 1: the blast line due; 2: the shot due; 3: shot, waiting to leave
    uint8_t angryScene = N::kVegSceneWait;   // the no-show's pair: VEG_WAIT 19/20 or a VEG_ANGRY pair
    uint8_t angryThrow = kWaitThrowLine, angryBlast = kWaitBlastLine;
    int64_t angryAt = 0;          // event ms the step is due
    int64_t handAt = 0;           // event ms his Hand clip starts for the shot (0: started or none)
    Pt impact{};
    Pt impactN{0.f, 0.f, 1.f};    // the surface normal at the impact (the cliff face's, else up)
    bool impactSafe = false;      // >25 m from every player when picked (rechecked at the impact)
    // the substitute (Kam 12-11)
    int pkArriveSaid = 0;         // PK_ARRIVE lines said (1..3)
    bool pkArriveOn = false;      // PK_ARRIVE may be said this visit (not spent in this save)
    bool k2Anchored = false;      // Krillin's own spot is fixed (from the descent on): he no longer orbits Piccolo
    Pt k2Land{}, k2From{};        // his own ground spot, and where his descent began
    int pkGokuPending = -1;       // a Goku came mid-meet: his talk once the meet is said out
    uint8_t pkTalker = 0;         // who says the running line (kStorySpeakerVisitor / kPkSpeakerKrillin / a slot)
};
Run g_r;

// ---- the ki ball (every peer: its copy flies from his hand to the impact; on the host the impact is a blast) ----
struct Ball {
    void* actor = nullptr;
    int32_t idx = -1;
    Pt from{}, to{};
    int64_t startAt = 0, arriveAt = 0, goneAt = 0;   // NowMs()
    bool landed = false;
    bool hostBlast = false;       // this peer is the host: the impact spawns the explosion
    bool safe = false;
};
Ball g_ball;

// ---- the thrown box (host), outliving the visit until it rests ----
struct ThrownBox {
    void* actor = nullptr;
    int32_t idx = -1;
    int64_t at = 0;               // NowMs() at the throw
    bool coasted = false;
    void* impactComp = nullptr;   // its comp_physicsImpact_C while hardened
    int32_t impactIdx = -1;
    int32_t resistanceOff = -1;   // damageData.damageResistance in the component
    float resistance = 0.f;       // the value before the throw
};
ThrownBox g_box;

// ---- the rule state (host) ----
constexpr int kNoWeek = -1000;
int g_firedWeek = kNoWeek;
int g_lastDay = -1;               // the day of the last visit (-1: none saved, the old week rule then)
int g_visits = 0;                // visits in this save (0: the next is the first)
uint32_t g_usedMask = 0;          // the snark said since the bag was last full: VEG_DROP 1-8 bits 0..7,
                                  // VEG_DROP2 1-12 bits 8..19
uint32_t g_arriveMask = 0;        // VEG_ARRIVE lines said since the bag was last full (bit i: line i+1)
int g_lastReply = -1;             // the last Goku reply's kReplyPool index (-1: none)
int g_lastAngry = -1;             // the last no-show pair's index (0: VEG_WAIT 19/20, k: VEG_ANGRY 2k-1/2k; -1: none)
uint32_t g_noteMask = 0;          // kNotes 2..N (bits 1..N-1) sent since the bag was last full
int g_meetCount[3] = {};          // Jack / Miku / Link: their arcs' meets so far in this save (the next is count + 1)
int g_meetLast[3] = {};           // the last arc each had (for the 06..10 repeats; this session alone)
int g_cellSecrets = 0;            // the Cell secret's tellings in this save (0: the next is CELL_SECRET 1-2, else 3-4)
bool g_pkDone = false;            // the substitute (Piccolo + Krillin) came in this save (week file 'p')
bool g_craterKept = false;        // the crater (ki_crater) is this save's: the week file keeps it ('C')
int64_t g_alarmOffAt = 0;         // NowMs(): the base alarm his blast raised goes off (0: none owed)
int g_pkTestEnv = -1;             // VOTVCOOP_PK_TEST=1
bool g_pkTestDone = true;
int64_t g_pkTestAt = 0;           // NowMs(): the test visit is due (~20 s after the world came in)
constexpr int64_t kPkTestDelayMs = 20000;
int64_t g_nextPoll = 0;
int g_testEnv = -1;
bool g_testDone = true;
bool g_worldIn = false;
int64_t g_noLocalSince = 0;
uint32_t g_worldSerial = 0;

bool RowOn() { return CFG::ResolveFlag(coop::config_registry::rows::vegeta_drops); }

int ReadDay(int* hourOut = nullptr) {
    int32_t h = 0, m = 0, d = 0;
    if (ue_wrap::daynightcycle::ReadTimeZ(h, m, d)) {
        if (hourOut) *hourOut = h;
        return d;
    }
    if (hourOut) *hourOut = -1;
    return -1;
}

bool IsGokuSkin(const std::string& s) { return s.rfind(kGokuPrefix, 0) == 0; }

struct Player { int slot; bool local; void* body; Pt at; };

// The live non-Goku players (the host's own or a puppet), with where they stand and the skin they wear (lowercase).
struct Other { int slot; Pt at; std::string skin; };
std::vector<Other> LiveOthers() {
    std::vector<Other> out;
    auto lower = [](std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    };
    auto& reg = coop::players::Registry::Get();
    if (void* me = reg.Local(); me && R::IsLive(me)) {
        const std::string skin = lower(coop::local_body::LocalSkinName());
        if (!IsGokuSkin(skin)) out.push_back({reg.LocalPeerId(), PlaceOf(me), skin});
    }
    for (int slot = 0; slot < coop::players::kMaxPeers; ++slot) {
        if (slot == reg.LocalPeerId()) continue;
        if (reg.LifeOf(static_cast<uint8_t>(slot)) != coop::players::PuppetLife::Alive) continue;
        const std::string skin = lower(coop::player_handshake::SkinForSlot(slot));
        if (IsGokuSkin(skin)) continue;
        coop::RemotePlayer* rp = reg.Puppet(static_cast<uint8_t>(slot));
        void* a = rp ? rp->GetActor() : nullptr;
        if (!a || !R::IsLive(a)) continue;
        out.push_back({slot, PlaceOf(a), skin});
    }
    return out;
}

// The meet scene for a skin: Jack, Miku and Link talk back; anyone else gets one line of his.
uint8_t MeetSceneOf(const std::string& skin) {
    if (skin.rfind(kJackPrefix, 0) == 0) return N::kVegSceneMeetJack;
    if (skin.rfind(kMikuPrefix, 0) == 0) return N::kVegSceneMeetMiku;
    if (skin.rfind(kLinkPrefix, 0) == 0) return N::kVegSceneMeetLink;
    return N::kVegSceneMeetAny;
}
// The live Goku players (the host's own or a puppet), with where they stand.
std::vector<Player> LiveGokus() {
    std::vector<Player> out;
    auto& reg = coop::players::Registry::Get();
    if (void* me = reg.Local(); me && R::IsLive(me) && IsGokuSkin(coop::local_body::LocalSkinName()))
        out.push_back({reg.LocalPeerId(), true, me, PlaceOf(me)});
    for (int slot = 0; slot < coop::players::kMaxPeers; ++slot) {
        if (slot == reg.LocalPeerId()) continue;
        if (reg.LifeOf(static_cast<uint8_t>(slot)) != coop::players::PuppetLife::Alive) continue;
        if (!IsGokuSkin(coop::player_handshake::SkinForSlot(slot))) continue;
        coop::RemotePlayer* rp = reg.Puppet(static_cast<uint8_t>(slot));
        void* a = rp ? rp->GetActor() : nullptr;
        if (!a || !R::IsLive(a)) continue;
        out.push_back({slot, false, a, PlaceOf(a)});
    }
    return out;
}

// Peer slot `slot`'s body here (this player's own or a puppet).
bool BodyAt(int slot, Pt& out) {
    auto& reg = coop::players::Registry::Get();
    void* a = nullptr;
    if (slot == reg.LocalPeerId()) {
        a = reg.Local();
    } else if (slot >= 0 && slot < coop::players::kMaxPeers) {
        coop::RemotePlayer* rp = reg.Puppet(static_cast<uint8_t>(slot));
        a = rp ? rp->GetActor() : nullptr;
    }
    if (!a || !R::IsLive(a)) return false;
    out = PlaceOf(a);
    return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
}

// ---- the ground (perfect_cell's feet trace: static + dynamic, the players ignored, a walkable face; then static) ----
constexpr float kWalkableNormalZ = 0.7f;
bool GroundZ(const Pt& p, float& z) {
    void* ctx = coop::players::Registry::Get().Local();
    if (!ctx || !R::IsLive(ctx)) return false;
    const ue_wrap::FVector a{p.x, p.y, p.z + 600.f}, b{p.x, p.y, p.z - 1500.f};
    void* bodies[coop::players::kMaxPeers];
    const int nBodies = coop::players::Registry::Get().LiveBodies(bodies, coop::players::kMaxPeers);
    const uint8_t statDyn[] = {0, 1};
    ue_wrap::trace::Hit h1;
    if (ue_wrap::trace::LineHitForObjects(ctx, a, b, statDyn, 2, bodies, nBodies, &h1) && h1.blocked &&
        std::isfinite(h1.point.Z) && h1.normal.Z >= kWalkableNormalZ) {
        z = h1.point.Z;
        return true;
    }
    const uint8_t stat[] = {0};
    ue_wrap::trace::Hit h2;
    if (ue_wrap::trace::LineHitForObjects(ctx, a, b, stat, 1, nullptr, 0, &h2) && h2.blocked &&
        std::isfinite(h2.point.Z) && h2.normal.Z >= kWalkableNormalZ) {
        z = h2.point.Z;
        return true;
    }
    return false;
}

// HOST: the drone bay, live (droneSellLocation_C near the snapshot's place), else the snapshot's.
Pt DroneBay() {
    Pt best = kDroneBay;
    float bestD = kBayFindCm;
    for (void* d : R::FindObjectsByClass(L"droneSellLocation_C")) {
        if (!d || !R::IsLive(d) || R::NameStartsWith(R::NameOf(d), L"Default__")) continue;
        const Pt at = PlaceOf(d);
        const float dd = Dist3D(at, kDroneBay);
        if (dd < bestD) { bestD = dd; best = at; }
    }
    return best;
}

// ---- the copy ----

bool ActorLive() { return g_c.actor && R::IsLiveByIndex(g_c.actor, g_c.actorIdx); }
bool Actor2Live() { return g_c.actor2 && R::IsLiveByIndex(g_c.actor2, g_c.actor2Idx); }

void LoadAnims(uint8_t kind) {
    if (kind >= kKinds || g_animsLoaded[kind]) return;
    g_animsLoaded[kind] = true;
    int ok = 0;
    for (int i = 0; i < kClips; ++i) {
        const std::wstring n = std::wstring(kKindAnimPrefix[kind]) + kClipDefs[i].name;
        const std::wstring path = std::wstring(kKindAnimDir[kind]) + n + L"." + n;
        void* a = ue_wrap::asset_load::LoadObjectByPath(path.c_str());
        if (a && R::IsLive(a)) {
            g_animPins[kind][i].Pin(a);
            g_anims[kind][i] = a;
            g_animIdx[kind][i] = R::InternalIndexOf(a);
            ++ok;
        } else {
            g_anims[kind][i] = nullptr;
            UE_LOGW("vegeta_drop: clip %ls did not load", path.c_str());
        }
    }
    UE_LOGI("vegeta_drop: %d of %d %ls animation clips loaded from the pak", ok, static_cast<int>(kClips),
            kKindAnimPrefix[kind]);
}

void* SkelComp(void* actor) {
    const int32_t off = actor ? R::FindPropertyOffset(R::ClassOf(actor), L"SkeletalMeshComponent") : -1;
    if (off < 0) return nullptr;
    void* c = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(actor) + off);
    return c && R::IsLive(c) ? c : nullptr;
}

// `second`: Krillin's copy (the PK visit), else the main one (Vegeta / Piccolo).
bool PlayClip(uint8_t clip, bool second = false) {
    void* comp = second ? g_c.comp2 : g_c.comp;
    const uint8_t kind = second ? kKindKrillin : MainKind();
    if (clip >= kClips || !comp || !(second ? Actor2Live() : ActorLive())) return false;
    void* anim = g_anims[kind][clip];
    if (!anim || !R::IsLiveByIndex(anim, g_animIdx[kind][clip])) return false;
    static void* s_fn = nullptr;
    if (!s_fn)
        if (void* cls = R::FindClass(L"SkeletalMeshComponent")) s_fn = R::FindFunction(cls, L"PlayAnimation");
    if (!s_fn) return false;
    ue_wrap::ParamFrame f(s_fn);
    if (!f.valid() || !f.Set<void*>(L"NewAnimToPlay", anim)) return false;
    f.Set<bool>(L"bLooping", kClipDefs[clip].loop);
    return ue_wrap::Call(comp, f);
}

// Krillin's feet: to Piccolo's right and a little behind, in Piccolo's own frame (`yaw` his forward), at his height.
Pt KrillinAt(const Pt& feet, float yaw) {
    const float r = yaw * 3.14159265f / 180.f;
    const float fx = std::cos(r), fy = std::sin(r);   // forward
    const float rx = -fy, ry = fx;                    // right (UE: +Y is right of +X)
    return Pt{feet.x + rx * kPkSideCm - fx * kPkBackCm, feet.y + ry * kPkSideCm - fy * kPkBackCm, feet.z};
}

// The feet of the copy that says a visitor line (`speaker`: Krillin's byte, else the main copy).
Pt VisitorFeet(uint8_t speaker) {
    return g_c.pk && speaker == N::kPkSpeakerKrillin ? g_c.k2Pos : g_c.pos;
}
float VisitorChest(uint8_t speaker) {
    const uint8_t kind = g_c.pk ? (speaker == N::kPkSpeakerKrillin ? kKindKrillin : kKindPiccolo) : kKindVegeta;
    return kKindChestCm[kind] * kKindScale[kind];
}

// Piccolo / Vegeta at `feet` facing `yaw`; Krillin at his own g_c.k2Pos / k2Yaw (the PK visit).
void PlaceActor(const Pt& feet, float yaw) {
    if (ActorLive()) {
        E::SetActorLocation(g_c.actor, ue_wrap::FVector{feet.x, feet.y, feet.z + g_c.feetOffset});
        E::SetActorRotation(g_c.actor, ue_wrap::FRotator{0.f, yaw + kYawOffset, 0.f});
    }
    if (g_c.pk && Actor2Live()) {
        const Pt& k = g_c.k2Pos;
        const float hand = g_c.clip2 == kHand && g_c.shownClip2 == kHand
                               ? kKrillinHandDropCm * kKindScale[kKindKrillin] : 0.f;
        E::SetActorLocation(g_c.actor2, ue_wrap::FVector{k.x, k.y, k.z + g_c.feetOffset2 - hand});
        E::SetActorRotation(g_c.actor2, ue_wrap::FRotator{0.f, g_c.k2Yaw + kYawOffset, 0.f});
    }
}

// ---- the radar blip (both roles: every peer's radar sweeps its own gamemode's radarObjects, so each copy carries one) ----

// The gamemode's radarObjects holds `actor`.
bool OnRadarList(void* gamemode, void* actor) {
    const int32_t off = gamemode ? R::FindPropertyOffset(R::ClassOf(gamemode), L"radarObjects") : -1;
    if (off < 0) return false;
    const auto* base = static_cast<const uint8_t*>(gamemode) + off;
    void* const* data = *reinterpret_cast<void* const* const*>(base);
    const int32_t n = *reinterpret_cast<const int32_t*>(base + sizeof(void*));
    if (!data || n <= 0 || n > 100000) return false;
    for (int32_t i = 0; i < n; ++i)
        if (data[i] == actor) return true;
    return false;
}

// The gamemode's own addRadar(NewItem) / removeRadar(Item).
bool CallRadarList(void* gamemode, const wchar_t* fnName, const wchar_t* param, void* actor) {
    void* fn = gamemode ? R::FindFunction(R::ClassOf(gamemode), fnName) : nullptr;
    if (!fn) return false;
    ue_wrap::ParamFrame f(fn);
    return f.valid() && f.Set<void*>(param, actor) && ue_wrap::Call(gamemode, f);
}

// Puts comp_radarPoint_C on his copy: active, red, and on the host `important` (the base radar alarm: the game's own
// alarmTrigger runTrigger, which alarm_sync carries to clients -- so only the host's copy raises it).
void AddRadarBlip(void* actor, bool important) {
    static void* s_add = nullptr, *s_fin = nullptr;
    if (!s_add || !s_fin)
        if (void* ac = R::FindClass(P::name::ActorClassName)) {
            s_add = R::FindFunction(ac, P::name::AddComponentByClassFn);
            s_fin = R::FindFunction(ac, P::name::FinishAddComponentFn);
        }
    void* cls = R::FindClass(L"comp_radarPoint_C");
    if (!cls) cls = ue_wrap::asset_load::LoadObjectByPath(kRadarPointPath);
    if (!s_add || !s_fin || !cls) {
        UE_LOGW("vegeta_drop: no radar blip (add=%p finish=%p comp_radarPoint_C=%p)", s_add, s_fin, cls);
        return;
    }
    ue_wrap::FTransform rel{};
    ue_wrap::ParamFrame add(s_add);
    if (!add.valid() || !add.Set<void*>(L"Class", cls)) return;
    add.Set<bool>(L"bManualAttachment", true);
    add.SetRaw(L"RelativeTransform", &rel, sizeof(rel));
    add.Set<bool>(L"bDeferredFinish", true);
    void* comp = ue_wrap::Call(actor, add) ? add.Get<void*>(L"ReturnValue") : nullptr;
    if (!comp || !R::IsLive(comp)) {
        UE_LOGW("vegeta_drop: no radar blip -- AddComponentByClass made none");
        return;
    }
    // Its fields before it registers (its BeginPlay reads them at the sweep, not at the add).
    void* ccls = R::ClassOf(comp);
    auto setBool = [&](const wchar_t* name, bool v) {
        int32_t o = -1;
        uint8_t mask = 0;
        if (!R::FindBoolProperty(ccls, name, o, mask) || o < 0) return false;
        uint8_t& b = static_cast<uint8_t*>(comp)[o];
        b = v ? static_cast<uint8_t>(b | mask) : static_cast<uint8_t>(b & ~mask);
        return true;
    };
    const bool activeOk = setBool(L"active", true);
    const bool importantOk = setBool(L"important", important);
    if (const int32_t co = R::FindPropertyOffset(ccls, L"color"); co >= 0) {
        const float red[4] = {1.f, 0.f, 0.f, 1.f};
        std::memcpy(static_cast<uint8_t*>(comp) + co, red, sizeof(red));
    }
    ue_wrap::ParamFrame fin(s_fin);
    fin.Set<void*>(L"Component", comp);
    fin.Set<bool>(L"bManualAttachment", true);
    fin.SetRaw(L"RelativeTransform", &rel, sizeof(rel));
    const bool finished = ue_wrap::Call(actor, fin);   // registers it: its BeginPlay adds the owner to radarObjects
    void* gm = ue_wrap::world_singleton::Gamemode();
    bool listed = OnRadarList(gm, actor);
    bool backstop = false;
    if (!listed && gm) {
        backstop = CallRadarList(gm, L"addRadar", L"NewItem", actor);
        listed = OnRadarList(gm, actor);
    }
    UE_LOGI("vegeta_drop: radar blip on his copy (finish=%d active=%d important=%d/%d, on radarObjects=%d%s)",
            finished ? 1 : 0, activeOk ? 1 : 0, important ? 1 : 0, importantOk ? 1 : 0, listed ? 1 : 0,
            backstop ? " via addRadar" : "");
}

void RemoveRadarBlip(void* actor) {
    void* gm = ue_wrap::world_singleton::Gamemode();
    if (gm && OnRadarList(gm, actor)) CallRadarList(gm, L"removeRadar", L"Item", actor);
}

// One copy of `kind` at `feet` (a SkeletalMeshActor wearing its pak mesh, collision off); false when its mesh did not
// load (the pak is missing: `meshMissing`) or the actor was not made.
bool SpawnOne(uint8_t kind, const Pt& feet, void*& outActor, int32_t& outIdx, void*& outComp, float& outFeet,
              bool& meshMissing) {
    meshMissing = false;
    void* mesh = ue_wrap::asset_load::LoadObjectByPath(kKindMesh[kind]);
    if (!mesh || R::ClassNameOf(mesh) != L"SkeletalMesh") {
        meshMissing = true;
        UE_LOGW("vegeta_drop: the mesh %ls did not load (%ls) -- its pak is missing; that copy runs unseen", kKindMesh[kind],
                mesh ? R::ClassNameOf(mesh).c_str() : L"not found");
        return false;
    }
    g_meshPin[kind].Pin(mesh);
    void* cls = R::FindClass(L"SkeletalMeshActor");
    void* actor = cls ? E::SpawnActor(cls, ue_wrap::FVector{feet.x, feet.y, feet.z}) : nullptr;
    void* comp = actor ? SkelComp(actor) : nullptr;
    if (!actor || !comp || !E::SetSkeletalMesh(comp, mesh)) {
        UE_LOGW("vegeta_drop: the %ls copy was not made (class %p actor %p component %p)", kKindMesh[kind], cls, actor,
                comp);
        if (actor) E::DestroyActor(actor);
        return false;
    }
    outActor = actor;
    outIdx = R::InternalIndexOf(actor);
    outComp = comp;
    E::SetActorEnableCollision(actor, false);   // a visitor: no player is blocked by his bounds
    const float sc = kKindScale[kind];   // the bounds below are read at this scale: the feet offset matches it
    E::SetActorScale3D(actor, ue_wrap::FVector{sc, sc, sc});
    ue_wrap::FVector o{}, ext{};
    outFeet = 0.f;
    const Pt at = PlaceOf(actor);
    if (E::GetActorBounds(actor, false, o, ext) && ext.Z > 5.f) outFeet = at.z - (o.Z - ext.Z);
    UE_LOGI("vegeta_drop: the %ls copy stands (%p), scale %.3f, bounds %.0f cm tall (native %.0f x scale = %.0f), feet "
            "%.0f cm under its origin",
            kKindMesh[kind], actor, sc, 2.f * ext.Z, kKindHeightCm[kind], kKindHeightCm[kind] * sc, outFeet);
    // Kam 12-11: a soft light before him so he is seen at night (Vegeta, Piccolo and Krillin alike).
    coop::visitor_light::Attach(actor, comp, kKindChestCm[kind] * sc, outFeet, sc, kYawOffset);
    LoadAnims(kind);
    return true;
}

void SpawnCopy(const Pt& feet) {
    if (ActorLive() || g_c.spawnTried) return;
    const int64_t now = NowMs();
    if (now < g_c.nextSpawnAt) return;
    g_c.nextSpawnAt = now + 2000;
    bool missing = false;
    void* actor = nullptr;
    if (!SpawnOne(MainKind(), feet, g_c.actor, g_c.actorIdx, g_c.comp, g_c.feetOffset, missing)) {
        if (missing) g_c.spawnTried = true;
        return;
    }
    actor = g_c.actor;
    g_c.shownClip = 0xFF;
    if (g_c.pk && !Actor2Live()) {   // Krillin beside him (his own pak mesh; a miss leaves Piccolo alone)
        bool missing2 = false;
        g_c.actor2 = nullptr;
        if (!SpawnOne(kKindKrillin, g_c.k2Pos, g_c.actor2, g_c.actor2Idx, g_c.comp2, g_c.feetOffset2,
                      missing2))
            g_c.actor2 = nullptr;
        g_c.shownClip2 = 0xFF;
    }
    PlaceActor(feet, g_c.yaw);
    AddRadarBlip(actor, false);   // Kam 12-11: no base alarm for him, just the blip and an anomaly notice
    // Kam 12-12: the game's event state (its event music and behaviour), on his main copy as Perfect Cell's is.
    g_c.eventSet = ue_wrap::votv_lib::SetEvent(true, kEventTrackOff, actor);
    UE_LOGI("vegeta_drop: his copy stands, event state set %d", g_c.eventSet ? 1 : 0);
    if (void* local = coop::players::Registry::Get().Local())
        ue_wrap::votv_lib::AddHint(L"Anomaly detected: unknown flying object on radar", 2, local);
}

void BeginLocal(const Pt& feet, uint32_t eventMs, bool pk = false) {
    if (g_c.active) return;
    g_c = Copy{};
    g_c.active = true;
    g_c.pk = pk;
    g_c.startAt = NowMs() - static_cast<int64_t>(eventMs);
    g_c.pos = g_c.target = feet;
    g_c.k2Pos = g_c.k2Target = KrillinAt(feet, g_c.yaw);
    SpawnCopy(feet);
    UE_LOGI("vegeta_drop: the %s visit began here at %u ms of its clock", pk ? "Piccolo + Krillin" : "Vegeta", eventMs);
}

void EndLocal(const char* why) {
    if (!g_c.active) return;
    bool eventCleared = false;
    if (ActorLive()) {
        if (g_c.auraOn) coop::ki_fx::KiAura(g_c.actor, 0.f, false);
        RemoveRadarBlip(g_c.actor);   // the component's own OnDestroyed handler removes it too
        if (g_c.eventSet) eventCleared = ue_wrap::votv_lib::SetEvent(false, kEventTrackOff, g_c.actor);
        E::DestroyActor(g_c.actor);
    }
    if (Actor2Live()) E::DestroyActor(g_c.actor2);
    UE_LOGI("vegeta_drop: the visit ended here (%s), event state cleared %d", why, eventCleared ? 1 : 0);
    if (g_c.placedVoice) HV::ChatStopAt();   // his line must not go on at his last spot with no him there
    if (g_c.flyOn) HV::WorldStop(kFlyChannel);
    g_c = Copy{};
}

// ---- a line (both roles) ----

// A VEGETA line's level and reach: his waiting yells grow from 1.0 / 30 m (VEG_WAIT 1) to kYellMaxGain /
// kYellMaxRangeCm (VEG_WAIT 18 and the no-show's throw/blast pair); every other line 1.0 / hero_voice's 30 m.
void YellLevel(uint8_t scene, int order, float& gain, float& rangeCm) {
    gain = 1.f;
    rangeCm = 0.f;
    if (!IsShoutScene(scene)) return;
    float f = 1.f;
    if (scene == N::kVegSceneWait && order >= 1 && order <= kWaitLastLine)
        f = static_cast<float>(order - 1) / static_cast<float>(kWaitLastLine - 1);
    // Kam 12-11: "louder over time i meant HEARD from farther and farther away, halfway through his anger he needs to
    // be heard from the entire world": reach grows 30 m -> kYellMidRangeCm over the first half of the wait, then
    // the whole map (kYellWorldCm, ~no falloff) from halfway on and for the throw/blast; loudness only a little.
    gain = 1.f + (kYellMaxGain - 1.f) * f;
    rangeCm = f >= 0.5f ? kYellWorldCm : kHearCm + (kYellMidRangeCm - kHearCm) * (f / 0.5f);
}

// Plays line `order` of `scene` here: the chatter.tsv row's clip when this peer has it (a VEGETA line at his copy, a
// player's line -- GOKU, or a met JACK / MIKU / LINK -- at `speaker`'s body), and the subtitle within 30 m of whoever
// says it, named by the line's role. Returns the line's length in ms (the row's, else the clip's, else a reading time
// from the text).
// `arc`: a meet hero scene's (its VEG_MEET_<HERO>_<NN>). A line with neither text nor clip here is not said (0).
// VEG_MEET_CUT first cuts whatever story line plays (a Goku came mid-meet).
int PlayLine(uint8_t scene, uint8_t arc, int order, uint8_t speaker) {
    const bool pkScene = IsPkScene(scene);
    if (scene > N::kVegSceneLast && !pkScene) return 0;
    if (scene == N::kVegSceneMeetCut) {
        HV::ChatStopStory();
        g_c.placedVoice = false;
    }
    const ScriptLine* sl = ScriptOf(scene, arc, order);
    coop::hero_chatter::EventLine row;
    const bool haveRow = FindRow(scene, arc, order, row);
    // A visitor's own line (Vegeta's, or Piccolo's / Krillin's on the PK visit) plays at his copy.
    const bool vegeta = IsVisitorSpeaker(speaker);
    const std::string role = !vegeta                                ? RoleOf(scene, arc, order)
                             : !pkScene                             ? std::string("VEGETA")
                             : speaker == N::kPkSpeakerKrillin      ? std::string("KRILLIN")
                                                                    : std::string("PICCOLO");
    // A player's line whose role reads VEGETA (a stale chatter.tsv): still named for who stands there.
    const std::string who = SpeakerName(!vegeta && role == "VEGETA" ? std::string("GOKU") : role);
    std::string text = haveRow && !row.text.empty() ? row.text : (sl ? sl->text : "");
    if (text.empty() && !(haveRow && row.hasClip)) return 0;
    int ms = haveRow && row.durMs > 0 ? row.durMs : 0;
    bool played = false;
    auto& reg = coop::players::Registry::Get();
    const bool localSpeaker = !vegeta && speaker == reg.LocalPeerId();
    const Pt feet = vegeta ? VisitorFeet(speaker) : g_c.pos;
    Pt at = feet;
    at.z += vegeta ? VisitorChest(speaker) : kChestAboveFeet;
    if (!vegeta && !BodyAt(speaker, at)) at = Pt{g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestAboveFeet};
    if (haveRow && row.hasClip) {
        const int clipMs = HV::ChatLoad(row.file, row.path);
        if (clipMs > 0) {
            if (ms <= 0) ms = clipMs;
            float gain = 1.f, range = 0.f;
            if (vegeta) YellLevel(scene, order, gain, range);
            if (vegeta && pkScene) range = kYellWorldCm;   // Kam 12-11 "Voices heard throughout the map"
            played = vegeta ? HV::ChatPlayAt(row.file, at.x, at.y, at.z, gain, range)
                            : HV::ChatPlay(row.file, speaker, localSpeaker, true);   // a story line
            g_c.placedVoice = vegeta && played;
            if (g_c.placedVoice) g_c.voiceOf = speaker;
        }
    }
    if (ms <= 0) ms = std::clamp(static_cast<int>(text.size()) * 60 + 800, 1800, 9000);
    bool near = (localSpeaker || pkScene) && !text.empty();   // a PK scene's subtitles: the whole map, as its voices
    if (!near && !text.empty()) {
        void* me = reg.Local();
        float yg = 1.f, yr = 0.f;
        if (vegeta) YellLevel(scene, order, yg, yr);
        near = me && R::IsLive(me) && Dist3D(PlaceOf(me), at) <= (yr > 1.f ? yr : (IsShoutScene(scene) ? kWaitHearCm : kHearCm));
    }
    if (near) coop::chat_feed::Push(who + ": " + text, coop::chat_feed::Keep::Transient);
    // His last line: he charges (ki_fx's aura on his copy) until the ball lands.
    if (IsBlastLine(scene, order) && ActorLive() && !g_c.auraOn) {
        coop::ki_fx::KiAura(g_c.actor, 0.f, true, true);
        g_c.auraOn = true;
    }
    UE_LOGI("vegeta_drop: %s line %d by %s (speaker %u)%s%s, %d ms", SceneId(scene, arc).c_str(), order, role.c_str(),
            static_cast<unsigned>(speaker), played ? " (voiced)" : " (subtitle only)", near ? "" : ", too far to subtitle",
            ms);
    return ms;
}

// The copy follows its pose (a client eases toward the host's) and plays the clip the pose names.
void TickCopy(int64_t dtMs, bool host) {
    if (!g_c.active) return;
    coop::visitor_light::Tick();   // Kam 12-11: the night light follows him (on by night, off by day)
    if (!ActorLive() && g_c.actor) {   // gone under us (a level change)
        UE_LOGW("vegeta_drop: his copy is gone from the world -- made again once a player stands in one");
        g_c.actor = nullptr;
        g_c.comp = nullptr;
        g_c.eventSet = false;   // the event state went with the world; the new copy sets it again
        g_c.spawnTried = false;
        g_c.nextSpawnAt = 0;
    }
    if (!host) {
        const float d = Dist3D(g_c.pos, g_c.target);
        const float k = d > 3000.f ? 1.f : std::min(1.f, static_cast<float>(dtMs) / 1000.f * 10.f);
        g_c.pos.x += (g_c.target.x - g_c.pos.x) * k;
        g_c.pos.y += (g_c.target.y - g_c.pos.y) * k;
        g_c.pos.z += (g_c.target.z - g_c.pos.z) * k;
        const float dy = std::fmod(g_c.targetYaw - g_c.yaw + 540.f, 360.f) - 180.f;
        g_c.yaw += dy * k;
        if (g_c.pk) {   // Krillin: toward the host's own pose of him, else beside Piccolo as in flight
            if (!g_c.k2Synced) {
                g_c.k2Pos = KrillinAt(g_c.pos, g_c.yaw);
                g_c.k2Yaw = g_c.yaw;
            } else {
                const float d2 = Dist3D(g_c.k2Pos, g_c.k2Target);
                const float k2 = d2 > 3000.f ? 1.f : std::min(1.f, static_cast<float>(dtMs) / 1000.f * 10.f);
                g_c.k2Pos.x += (g_c.k2Target.x - g_c.k2Pos.x) * k2;
                g_c.k2Pos.y += (g_c.k2Target.y - g_c.k2Pos.y) * k2;
                g_c.k2Pos.z += (g_c.k2Target.z - g_c.k2Pos.z) * k2;
                const float dy2 = std::fmod(g_c.k2TargetYaw - g_c.k2Yaw + 540.f, 360.f) - 180.f;
                g_c.k2Yaw += dy2 * k2;
            }
        }
    }
    if (g_c.pk && !Actor2Live() && g_c.actor2) {   // Krillin gone under us: made again with Piccolo's next spawn
        g_c.actor2 = nullptr;
        g_c.comp2 = nullptr;
    }
    PlaceActor(g_c.pos, g_c.yaw);
    // The PK visit shares one seq between the two: a bump restarts only a clip that does not loop.
    const bool seqRestarts = !g_c.pk || (g_c.clip < kClips && !kClipDefs[g_c.clip].loop);
    if (g_c.clip != g_c.shownClip || (g_c.clipSeq != g_c.shownSeq && seqRestarts)) {
        if (PlayClip(g_c.clip) || !ActorLive()) {
            g_c.shownClip = g_c.clip;
            g_c.shownSeq = g_c.clipSeq;
        }
    } else {
        g_c.shownSeq = g_c.clipSeq;
    }
    // Krillin: his clip changed, or a bump of the shared seq restarts a clip that does not loop (Hand).
    if (g_c.pk && (g_c.clip2 != g_c.shownClip2 ||
                   (g_c.clipSeq != g_c.shownSeq2 && g_c.clip2 < kClips && !kClipDefs[g_c.clip2].loop))) {
        if (PlayClip(g_c.clip2, true) || !Actor2Live()) {
            g_c.shownClip2 = g_c.clip2;
            g_c.shownSeq2 = g_c.clipSeq;
        }
    } else if (g_c.pk) {
        g_c.shownSeq2 = g_c.clipSeq;
    }
    if (g_c.placedVoice) {
        const Pt f = VisitorFeet(g_c.voiceOf);
        HV::ChatMoveAt(f.x, f.y, f.z + VisitorChest(g_c.voiceOf));
    }
}

// His sounds (both roles), from the phase this peer has: the flight loop at him while he flies or hovers, the landing
// at touchdown (FloatDown -> stand), and the fly-off (FloatUp -> FlyLoop away): Kam's burst, ki_fx's quake (camera
// shake within 40 m, the dust) at the ground under him.
bool Flying(uint8_t ph) { return ph == kPhFlyIn || ph == kPhDescend || ph == kPhFloatUp || ph == kPhFlyOut; }

void TickSounds(int64_t dtMs) {
    if (!g_c.active) return;
    // Cell came (Cell wins, Kam 12-11): the world channels 0/1 are his (music, lines). The flight loop stops once (his
    // music, if it began this frame, is started again by his own tick) and nothing of Vegeta's touches them after.
    if (coop::perfect_cell::Active()) {
        if (g_c.flyOn) HV::WorldStop(kFlyChannel);
        g_c.flyOn = false;
        g_c.sndPhase = g_c.phase;
        return;
    }
    const uint8_t ph = g_c.phase, was = g_c.sndPhase;
    const Pt chest{g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestAboveFeet};
    if (ph != was) {
        g_c.sndPhase = ph;
        if (was == kPhDescend && (ph == kPhWait || ph == kPhTalk)) {   // touchdown
            HV::WorldWarm(kVegSfx);
            const int take = HV::WorldPlay(kMoveSfxChannel, kVegSfx, HV::Event::Rumble, 0, false, g_c.pos.x, g_c.pos.y,
                                           g_c.pos.z + 20.f, kLandGain, 0);
            HV::WorldRange(kMoveSfxChannel, kLandRangeCm);
            UE_LOGI("vegeta_drop: sound -- he landed (clip %s)", take >= 0 ? "played" : "not ready");
        } else if (was == kPhFloatUp && ph == kPhFlyOut) {   // the fly-off
            HV::WorldWarm(kVegSfx);
            const int take = HV::WorldPlay(kMoveSfxChannel, kVegSfx, HV::Event::Burst, 0, false, chest.x, chest.y,
                                           chest.z, kTakeoffGain, 0);
            HV::WorldRange(kMoveSfxChannel, kTakeoffRangeCm);
            Pt ground = g_c.pos;
            float gz = 0.f;
            ground.z = GroundZ(g_c.pos, gz) ? gz : g_c.pos.z - kFloatUpCm;
            if (void* ctx = coop::players::Registry::Get().Local(); ctx && R::IsLive(ctx))
                coop::ki_fx::KiQuake(ctx, ground.x, ground.y, ground.z + 10.f, kQuakeRangeCm, kQuakeDust);
            UE_LOGI("vegeta_drop: sound -- he flew off: burst %s, quake at (%.0f, %.0f, %.0f)",
                    take >= 0 ? "played" : "not ready", ground.x, ground.y, ground.z);
        }
    }
    const int64_t now = NowMs();
    const bool fly = Flying(ph);
    const float want = !fly ? 0.f : (ph == kPhFlyIn || ph == kPhFlyOut) ? kFlyGain : kHoverGain;
    if (fly && !g_c.flyOn && now >= g_c.flyRetryAt) {
        HV::WorldWarm(kVegSfx);
        const uint32_t from = static_cast<uint32_t>(std::max<int64_t>(0, EventMs()));   // peers roughly in step
        g_c.flyGain = ph == kPhFlyIn && EventMs() < 1000 ? 0.f : want * 0.5f;
        if (HV::WorldPlay(kFlyChannel, kVegSfx, HV::Event::SleepLoop, 0, false, chest.x, chest.y, chest.z, g_c.flyGain,
                          from) >= 0) {
            HV::WorldRange(kFlyChannel, kFlyRangeCm);
            g_c.flyOn = true;
            UE_LOGI("vegeta_drop: sound -- his flight loop on (phase %u)", static_cast<unsigned>(ph));
        } else {
            g_c.flyRetryAt = now + kFlyRetryMs;
        }
    }
    if (!g_c.flyOn) return;
    if (!fly) {   // he stands (or the visit ended): the loop fades out in the mixer
        HV::WorldStop(kFlyChannel);
        g_c.flyOn = false;
        g_c.flyGain = 0.f;
        UE_LOGI("vegeta_drop: sound -- his flight loop off (phase %u)", static_cast<unsigned>(ph));
        return;
    }
    const float step = kFlyGainPerS * static_cast<float>(dtMs) / 1000.f;
    g_c.flyGain = g_c.flyGain < want ? std::min(want, g_c.flyGain + step) : std::max(want, g_c.flyGain - step);
    HV::WorldGain(kFlyChannel, g_c.flyGain);
    HV::WorldMove(kFlyChannel, chest.x, chest.y, chest.z);
}

// ---- the wire ----

N::VegetaEventPayload PoseNow(uint8_t op) {
    N::VegetaEventPayload p{};
    p.op = op;
    p.phase = g_c.phase;
    // The PK visit: Piccolo's clip in the low 4 bits, Krillin's in the high 4 (the StoryEvent cue's `clip`).
    p.clip = g_c.pk ? static_cast<uint8_t>((g_c.clip & 0x0F) | ((g_c.clip2 & 0x0F) << 4)) : g_c.clip;
    p.clipSeq = g_c.clipSeq;
    p.eventMs = static_cast<uint32_t>(std::max<int64_t>(0, EventMs()));
    p.x = g_c.pos.x;
    p.y = g_c.pos.y;
    p.z = g_c.pos.z;
    p.yaw = g_c.yaw;
    return p;
}

// The PK visit's cue rides StoryEvent (kStoryEventPk; Majin Buu's kind, the enum's last free byte): the same fields, a
// PK scene as its N::kPkScene* (the meet arc unused). Its ops are Start / Pose / Line / End (kStoryOp* == kVegOp*).
static_assert(N::kStoryOpStart == N::kVegOpStart && N::kStoryOpPose == N::kVegOpPose &&
                  N::kStoryOpLine == N::kVegOpLine && N::kStoryOpEnd == N::kVegOpEnd,
              "the PK cue's ops are Vegeta's");
N::StoryEventPayload ToStory(const N::VegetaEventPayload& v) {
    N::StoryEventPayload s{};
    s.event = N::kStoryEventPk;
    s.op = v.op;
    s.phase = v.phase;
    s.clip = v.clip;
    s.clipSeq = v.clipSeq;
    s.scene = IsPkScene(v.scene) ? static_cast<uint8_t>(v.scene - kScPkBase) : 0;
    s.order = v.order;
    s.speaker = v.speaker;
    s.eventMs = v.eventMs;
    s.x = v.x;
    s.y = v.y;
    s.z = v.z;
    s.yaw = v.yaw;
    return s;
}

void Send(const N::VegetaEventPayload& p, int onlySlot = -1) {
    auto* s = Sess();
    if (!s || !s->connected()) return;
    if (g_c.pk && p.op != N::kVegOpSecret) {
        const N::StoryEventPayload sp = ToStory(p);
        if (onlySlot >= 0) s->SendReliableToSlot(onlySlot, N::ReliableKind::StoryEvent, &sp, sizeof(sp));
        else s->SendReliable(N::ReliableKind::StoryEvent, &sp, sizeof(sp));
        return;
    }
    if (onlySlot >= 0) s->SendReliableToSlot(onlySlot, N::ReliableKind::VegetaEvent, &p, sizeof(p));
    else s->SendReliable(N::ReliableKind::VegetaEvent, &p, sizeof(p));
}

// HOST (the PK visit): Krillin's own pose, beside each pose cue of Piccolo's.
void SendPose2(int onlySlot = -1) {
    auto* s = Sess();
    if (!g_c.pk || !s || !s->connected()) return;
    N::StoryEventPayload sp = ToStory(PoseNow(N::kVegOpPose));
    sp.op = N::kStoryOpPose2;
    sp.x = g_c.k2Pos.x;
    sp.y = g_c.k2Pos.y;
    sp.z = g_c.k2Pos.z;
    sp.yaw = g_c.k2Yaw;
    if (onlySlot >= 0) s->SendReliableToSlot(onlySlot, N::ReliableKind::StoryEvent, &sp, sizeof(sp));
    else s->SendReliable(N::ReliableKind::StoryEvent, &sp, sizeof(sp));
}

// The main copy's clip (Vegeta / Piccolo); on the PK visit Krillin mirrors it (flight, landing, take-off) unless
// SetClip2 sets his own after.
void SetClip(uint8_t clip, bool restart = false) {
    if (clip == g_c.clip && !restart && (!g_c.pk || g_c.clip2 == clip)) return;
    g_c.clip = clip;
    if (g_c.pk) g_c.clip2 = clip;
    ++g_c.clipSeq;
    g_c.lastPoseAt = 0;
}
// Krillin's own clip (the PK visit).
void SetClip2(uint8_t clip, bool restart = false) {
    if (!g_c.pk || (clip == g_c.clip2 && !restart)) return;
    g_c.clip2 = clip;
    ++g_c.clipSeq;
    g_c.lastPoseAt = 0;
}
// Piccolo's own clip, Krillin left as he is (the PK visit).
void SetClipMain(uint8_t clip) {
    if (clip == g_c.clip) return;
    g_c.clip = clip;
    ++g_c.clipSeq;
    g_c.lastPoseAt = 0;
}

void SetPhase(uint8_t ph) {
    g_c.phase = ph;
    g_r.phaseAt = EventMs();
    g_c.lastPoseAt = 0;
    UE_LOGI("vegeta_drop: phase %u at %lld ms", static_cast<unsigned>(ph), static_cast<long long>(g_r.phaseAt));
}

// HOST: a line here and on every peer; its length in ms.
int HostLine(const Step& st) {
    const int ms = PlayLine(st.scene, st.arc, st.order, st.speaker);
    N::VegetaEventPayload p = PoseNow(N::kVegOpLine);
    p.scene = st.scene;
    p.order = st.order;
    p.speaker = st.speaker;
    p.arc = st.arc;
    Send(p);
    g_r.lineEndAt = EventMs() + ms;
    return ms;
}

// ---- the food box (host) ----

// The gamemode's own spawn of one item of its list at `at` (starter_suitcase's). The actor, or null.
void* SpawnRow(void* gamemode, void* fn, const wchar_t* name, const ue_wrap::FVector& at) {
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return nullptr;
    const R::FName row = ue_wrap::fname_utils::StringToFName(name);
    const ue_wrap::FTransform xform = ue_wrap::MakeTransform(at);
    if (!f.SetRaw(L"prop", &row, sizeof(row)) || !f.SetRaw(L"InputPin", &xform, sizeof(xform)) ||
        !f.Set<int32_t>(L"Amount", 1) || !ue_wrap::Call(gamemode, f))
        return nullptr;
    return f.Get<void*>(L"actor ");  // the out pin's name carries a trailing space in the game's graph
}

// The launch velocity that carries a body from `from` toward `to` at exactly `speed` (the high arc for a lob, else the
// low one, never below level so it is not spiked into the ground). The speed is never raised: the visit sets the
// force. With too little speed for the distance, the aim is pulled back along the throw line to 95% of that speed's
// reach (the box lands short and slides on); `shortCm` gets the landing distance then (0 when the aim was in reach).
ue_wrap::FVector LaunchVelocity(const Pt& from, const Pt& to, float speed, bool high, float* shortCm) {
    if (shortCm) *shortCm = 0.f;
    float dx = to.x - from.x, dy = to.y - from.y;
    float d = std::max(1.f, std::sqrt(dx * dx + dy * dy));
    dx /= d;
    dy /= d;
    const float h = to.z - from.z, g = kGravityCmS2;
    const float s2 = speed * speed;
    float disc = s2 * s2 - g * (g * d * d + 2.f * h * s2);
    float ang = 3.14159265f / 4.f;   // the farthest-reaching angle, when even the reach is out
    if (disc < 0.f) {
        const float reach2 = s2 * s2 - 2.f * g * h * s2;   // g^2 d^2 at disc == 0
        if (reach2 > 0.f) {
            d = std::max(1.f, 0.95f * std::sqrt(reach2) / g);
            disc = s2 * s2 - g * (g * d * d + 2.f * h * s2);
        }
        if (shortCm) *shortCm = d;
    }
    if (disc >= 0.f) {
        const float r = std::sqrt(disc);
        ang = std::atan((high ? s2 + r : s2 - r) / (g * d));
        if (!high) ang = std::max(0.f, ang);
    }
    const float hz = speed * std::cos(ang);
    return ue_wrap::FVector{dx * hz, dy * hz, speed * std::sin(ang)};
}

// The box's physicsImpact resistance, raised while it flies (the host decides a prop's break; prop_damage_gate).
void HardenBox(void* box) {
    const int32_t pOff = R::FindPropertyOffset(R::ClassOf(box), L"physicsImpact");
    void* comp = pOff >= 0 ? *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(box) + pOff) : nullptr;
    if (!comp || !R::IsLive(comp)) {
        UE_LOGW("vegeta_drop: the box has no physicsImpact component -- thrown unhardened");
        return;
    }
    void* ccls = R::ClassOf(comp);
    const int32_t dd = R::FindPropertyOffset(ccls, L"damageData");
    void* st = R::PropertyInnerStruct(ccls, L"damageData");
    const int32_t rr = st ? R::FindPropertyOffsetByPrefix(st, L"damageResistance_") : -1;
    if (dd < 0 || rr < 0) {
        UE_LOGW("vegeta_drop: the box's damageData.damageResistance did not resolve (%d+%d) -- thrown unhardened", dd, rr);
        return;
    }
    g_box.impactComp = comp;
    g_box.impactIdx = R::InternalIndexOf(comp);
    g_box.resistanceOff = dd + rr;
    std::memcpy(&g_box.resistance, static_cast<uint8_t*>(comp) + g_box.resistanceOff, sizeof(float));
    std::memcpy(static_cast<uint8_t*>(comp) + g_box.resistanceOff, &kHardResistance, sizeof(float));
}

void UnhardenBox() {
    if (g_box.impactComp && g_box.resistanceOff >= 0 && R::IsLiveByIndex(g_box.impactComp, g_box.impactIdx))
        std::memcpy(static_cast<uint8_t*>(g_box.impactComp) + g_box.resistanceOff, &g_box.resistance, sizeof(float));
    g_box.impactComp = nullptr;
    g_box.resistanceOff = -1;
}

// HOST, every tick: the thrown box goes on the drive stream once it has its element id (the spawn's announce), and its
// resistance comes back after kHardenMs.
void TickThrownBox() {
    if (!g_box.actor) return;
    const int64_t now = NowMs();
    const bool live = R::IsLiveByIndex(g_box.actor, g_box.idx);
    if (live && !g_box.coasted && now - g_box.at <= kCoastWaitMs) {
        const coop::element::ElementId eid = PT::GetPropElementIdForActor(g_box.actor);
        if (eid != coop::element::kInvalidId && eid != 0u) {
            coop::prop_drive_host::Coast(g_box.actor, "vegeta box throw");
            g_box.coasted = true;
            UE_LOGI("vegeta_drop: the thrown box (eid %u) coasts on the drive stream, %lld ms after the throw",
                    static_cast<unsigned>(eid), static_cast<long long>(now - g_box.at));
        }
    } else if (live && !g_box.coasted) {
        g_box.coasted = true;
        UE_LOGW("vegeta_drop: the thrown box had no element id within %lld ms -- its flight is the host's alone",
                static_cast<long long>(kCoastWaitMs));
    }
    if (!live || now - g_box.at >= kHardenMs) {
        UnhardenBox();
        g_box = ThrownBox{};
    }
}

// The note: the game's paper sheet with Chi-Chi's text as its page, filed in the box. False (the sheet gone) when any
// step fails.
bool FileNote(void* gamemode, void* fn, void* inv, const ue_wrap::FVector& at, const ue_wrap::FVector& beside,
              int note) {
    if (!inv || note < 0 || note >= kNoteCount) return false;
    void* paper = SpawnRow(gamemode, fn, kNoteRow, at);
    if (!paper) {
        UE_LOGW("vegeta_drop: the item list made no '%ls' -- no note", kNoteRow);
        return false;
    }
    if (!NB::IsNotebook(paper) || !NB::WritePages(paper, {std::wstring(kNotes[note])})) {
        UE_LOGW("vegeta_drop: the sheet (%ls) took no text -- no note", R::ClassNameOf(paper).c_str());
        E::DestroyActor(paper);
        return false;
    }
    if (const int32_t po = R::FindPropertyOffset(R::ClassOf(paper), L"page"); po >= 0)
        *reinterpret_cast<int32_t*>(static_cast<uint8_t*>(paper) + po) = 0;
    if (!CI::AddItemAsObject(inv, paper)) {
        UE_LOGW("vegeta_drop: the box refused the note -- it lies at the aim instead");
        E::SetActorLocation(paper, beside);   // out of the box's way before the throw
        return true;   // a readable sheet in the world still
    }
    return true;
}

void StoreSaveState();   // the week file, below

// How the box leaves his hand: the visit's force (faster each visit, capped), a soft lob to the Goku who came to him, or
// (nobody came) the cap's force straight at the pad.
enum ThrowHow : uint8_t { kThrowVisit, kThrowGentle, kThrowHard };

// HOST: the box out of his hand, toward the Goku (or the pad), its food and note inside.
void HostThrowBox(ThrowHow how) {
    void* gamemode = ue_wrap::world_singleton::Gamemode();
    void* fn = gamemode ? R::FindFunction(R::ClassOf(gamemode), L"spawnPropThroughGamemode") : nullptr;
    if (!fn) {
        UE_LOGW("vegeta_drop: the gamemode's spawnPropThroughGamemode is not there -- no food this time");
        return;
    }
    // The aim: a spot short of the Goku he came for when he is near, else the pad; on the ground there. The PK visit:
    // from Krillin's hand.
    const Pt me = g_c.pk ? g_c.k2Pos : g_c.pos;
    Pt aim = g_r.bay;
    bool atGoku = false;
    Pt goku{};
    if (how != kThrowHard && g_r.gokuSlot >= 0 && BodyAt(g_r.gokuSlot, goku) && Dist2D(me, goku) <= kGokuAimMaxCm &&
        Dist2D(me, goku) > kShortOfGokuCm + 50.f) {
        const float gd = Dist2D(me, goku);
        aim = Pt{goku.x - (goku.x - me.x) / gd * kShortOfGokuCm, goku.y - (goku.y - me.y) / gd * kShortOfGokuCm,
                 goku.z};
        atGoku = true;
    }
    float gz = 0.f;
    if (GroundZ(aim, gz)) aim.z = gz;
    else if (!atGoku) aim.z = me.z;
    float dx = aim.x - me.x, dy = aim.y - me.y;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len > 1.f) { dx /= len; dy /= len; } else { dx = 1.f; dy = 0.f; }
    const Pt hand{me.x + dx * kHandFwdCm, me.y + dy * kHandFwdCm, me.z + kHandUpCm};
    const ue_wrap::FVector at{hand.x, hand.y, hand.z};
    void* box = nullptr;
    const wchar_t* boxRow = L"";
    for (const wchar_t* r : kBoxRows) {
        box = SpawnRow(gamemode, fn, r, at);
        if (box) { boxRow = r; break; }
    }
    void* inv = box ? CI::InventoryOf(box) : nullptr;
    // Three mains and two sides, at random.
    std::vector<const wchar_t*> mains(std::begin(kMainRows), std::end(kMainRows));
    std::vector<const wchar_t*> sides(std::begin(kSideRows), std::end(kSideRows));
    std::shuffle(mains.begin(), mains.end(), g_rng);
    std::shuffle(sides.begin(), sides.end(), g_rng);
    std::vector<const wchar_t*> food(mains.begin(), mains.begin() + kMainCount);
    food.insert(food.end(), sides.begin(), sides.begin() + kSideCount);
    // Without a box the food lands beside the aim instead.
    const ue_wrap::FVector itemAt{at.X, at.Y, at.Z + 60.f};
    int made = 0, filed = 0;
    for (size_t i = 0; i < food.size(); ++i) {
        const ue_wrap::FVector beside{aim.x + dy * 40.f * (static_cast<float>(i) - 2.f),
                                      aim.y - dx * 40.f * (static_cast<float>(i) - 2.f), aim.z + 60.f};
        void* item = SpawnRow(gamemode, fn, food[i], inv ? itemAt : beside);
        if (!item) {
            UE_LOGW("vegeta_drop: the item list made no '%ls'", food[i]);
            continue;
        }
        ++made;
        if (inv && CI::AddItemAsObject(inv, item)) ++filed;
        else if (inv) E::SetActorLocation(item, beside);   // refused: out of the box's way, at the aim
    }
    const ue_wrap::FVector noteBeside{aim.x + dy * 40.f * 3.f, aim.y - dx * 40.f * 3.f, aim.z + 60.f};
    // The PK visit's box has no note of Chi-Chi's (Kam's scene: "it's not Chi-Chi's cooking").
    const bool noted = !g_c.pk && FileNote(gamemode, fn, inv, itemAt, noteBeside, g_r.note);
    bool delivered = noted;
    if (!noted && !g_c.pk) {
        // The fallback: the note as a chat line on the host, when the host stands near.
        void* host = coop::players::Registry::Get().Local();
        if (host && R::IsLive(host) && Dist3D(PlaceOf(host), aim) <= kHearCm) {
            coop::chat_feed::Push(std::string(box ? "A note in the box: " : "Chi-Chi's note: ") +
                                      coop::text::ToUtf8(kNotes[g_r.note]),
                                  coop::chat_feed::Keep::Transient);
            delivered = true;
        }
    }
    // Delivered (in the box, beside it, or as the chat line): only now does the note count as sent.
    if (delivered && g_r.markNote && g_r.note > 0 && g_r.note < kNoteCount) {
        g_noteMask |= 1u << g_r.note;
        g_r.markNote = false;
        StoreSaveState();
    }
    if (!box) {
        UE_LOGW("vegeta_drop: no box was made -- %d food beside the aim", made);
        return;
    }
    // The throw: visit 1 a soft lob, then faster and flatter each visit, capped. The hand-over a soft lob; the angry
    // one the cap, flat.
    const int v = std::max(1, g_r.visitNo);
    float speed = std::min(kThrowMaxCmS, kThrowFirstCmS + kThrowStepCmS * static_cast<float>(v - 1));
    bool high = v <= 1;
    float spin = std::min(kSpinMaxDegS, kSpinStepDegS * static_cast<float>(v));
    if (how == kThrowGentle) {
        speed = kGentleCmS;
        high = true;
        spin = kSpinStepDegS;
    } else if (how == kThrowHard) {
        speed = kThrowMaxCmS;
        high = false;
        spin = kSpinMaxDegS;
    }
    float shortCm = 0.f;
    const ue_wrap::FVector lin = LaunchVelocity(hand, aim, speed, high, &shortCm);
    const float launched = std::sqrt(lin.X * lin.X + lin.Y * lin.Y + lin.Z * lin.Z);
    const ue_wrap::FVector ang{-dy * spin, dx * spin, 0.f};   // tumbling end over end along the throw
    UnhardenBox();
    g_box = ThrownBox{};
    HardenBox(box);
    E::SetActorSimulatePhysics(box, true);
    const bool thrown = E::SetActorRootPhysicsVelocity(box, lin, ang);
    g_box.actor = box;
    g_box.idx = R::InternalIndexOf(box);
    // Watched for the rest of the visit (VEG_EDGE 1/2): someone not Goku taking it.
    g_r.boxActor = box;
    g_r.boxIdx = g_box.idx;
    g_r.boxLast = PlaceOf(box);
    g_r.boxStillSince = NowMs();
    g_r.boxRested = g_r.boxGokuTook = false;
    g_box.at = NowMs();
    TickThrownBox();   // its id may be there already
    UE_LOGI("vegeta_drop: visit %d -- box '%ls' thrown%s (%s) at %.0f cm/s (speed %.0f; %.0f, %.0f, %.0f) toward %s "
            "(%.0f, %.0f, %.0f), short landing %.0f cm (0: in reach), %d food made, %d inside, note %d %s",
            v, boxRow, thrown ? "" : " (VELOCITY NOT SET)",
            how == kThrowGentle ? "hand-over" : how == kThrowHard ? "ANGRY" : "visit", launched, speed, lin.X, lin.Y, lin.Z,
            atGoku ? "the Goku" : "the pad", aim.x, aim.y, aim.z, shortCm, made, filed, g_r.note + 1,
            noted ? "filed" : "NOT filed (chat fallback)");
}


// ---- the ki blast (Kam 12-11: nobody came for the food) ----

// The ground under `p`, statics only, a long trace both ways (the impact is far out, where the land may rise or fall).
bool GroundZFar(const Pt& p, float& z) {
    void* ctx = coop::players::Registry::Get().Local();
    if (!ctx || !R::IsLive(ctx)) return false;
    const ue_wrap::FVector a{p.x, p.y, p.z + 4000.f}, b{p.x, p.y, p.z - 4000.f};
    void* bodies[coop::players::kMaxPeers];
    const int nBodies = coop::players::Registry::Get().LiveBodies(bodies, coop::players::kMaxPeers);
    const uint8_t stat[] = {0};
    ue_wrap::trace::Hit h;
    if (!ue_wrap::trace::LineHitForObjects(ctx, a, b, stat, 1, bodies, nBodies, &h) || !h.blocked ||
        !std::isfinite(h.point.Z))
        return false;
    z = h.point.Z;
    return true;
}

// The nearest live player body to `p` here (the own and every puppet), cm; 1e30 with none.
float NearestPlayerCm(const Pt& p) {
    void* bodies[coop::players::kMaxPeers];
    const int n = coop::players::Registry::Get().LiveBodies(bodies, coop::players::kMaxPeers);
    float best = 1e30f;
    for (int i = 0; i < n; ++i)
        if (bodies[i] && R::IsLive(bodies[i])) best = std::min(best, Dist3D(PlaceOf(bodies[i]), p));
    return best;
}

// ---- the rock face (Kam 12-11, his screenshot from the front lot: the KEEP CLEAR road and the drone pad's raised
// slab, the wood rail fence past the road, a gravel/snow strip, then the dark rock cliff under the snowy ridge; the
// circled spot low on that face, straight out past the fence) ----
// From the landing spot beside the pad (the lot), straight away from the base (kBaseMiddle -> the lot), then turned up
// to 60 degrees either way: a level trace kCliffEyeCm over the lot (over the rail fence) from kCliffMinCm out to
// kCliffMaxCm. A hit is the rock face when it is a cliff/rock mesh (VotV's cliffs/cliff_rocks*, darkrock, the forest
// rocks) or the landscape with the ground behind it rising kCliffRiseCm -- never a building (kBlastFromBaseCm of the
// main one, kCliffFromBayCm of the pad and its garage), a pole or a tree on flat ground. The impact is then taken low:
// the ground in front of the face, and a second level trace kCliffLowCm over it onto the face.
constexpr float kCliffEyeCm = 250.f;
constexpr float kCliffMinCm = 1500.f, kCliffMaxCm = 15000.f;
constexpr float kCliffFromBayCm = 2000.f;
constexpr float kCliffRiseCm = 150.f;
constexpr float kCliffSteepZ = 0.8f;       // a face: its normal's up part under this
constexpr float kCliffLowCm = 90.f;
constexpr int kCliffPasses = 6;

// True when the component hit is a rock or cliff mesh (the static mesh's own name), or `landscape` the landscape.
bool RockSurface(void* comp, bool& landscape) {
    landscape = false;
    if (!comp || !R::IsLive(comp)) return false;
    const std::wstring cls = R::ClassNameOf(comp);
    if (cls.find(L"Landscape") != std::wstring::npos) {
        landscape = true;
        return false;
    }
    static R::InstanceOffset sMesh{L"StaticMesh"};
    const int32_t o = sMesh.Of(comp);
    void* mesh = o < 0 ? nullptr : *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(comp) + o);
    if (!mesh || !R::IsLive(mesh)) return false;
    std::wstring n = R::ToString(R::NameOf(mesh));
    for (wchar_t& c : n) c = static_cast<wchar_t>(std::towlower(c));
    return n.find(L"cliff") != std::wstring::npos ||
           (n.find(L"rock") != std::wstring::npos && n.find(L"rocket") == std::wstring::npos);
}

bool LevelHit(void* ctx, const Pt& a, const Pt& b, ue_wrap::trace::Hit& h) {
    void* bodies[coop::players::kMaxPeers];
    const int nBodies = coop::players::Registry::Get().LiveBodies(bodies, coop::players::kMaxPeers);
    const uint8_t stat[] = {0};
    h = ue_wrap::trace::Hit{};
    return ue_wrap::trace::LineHitForObjects(ctx, ue_wrap::FVector{a.x, a.y, a.z}, ue_wrap::FVector{b.x, b.y, b.z}, stat,
                                             1, bodies, nBodies, &h) &&
           h.blocked && std::isfinite(h.point.X) && std::isfinite(h.point.Y) && std::isfinite(h.point.Z);
}

bool FindCliffSpot(Pt& out, Pt& normal) {
    void* ctx = coop::players::Registry::Get().Local();
    if (!ctx || !R::IsLive(ctx)) return false;
    const Pt lot = g_r.land;
    float ax = lot.x - kBaseMiddle.x, ay = lot.y - kBaseMiddle.y;
    const float al = std::sqrt(ax * ax + ay * ay);
    if (al > 1.f) { ax /= al; ay /= al; } else { ax = g_r.awayX; ay = g_r.awayY; }
    const float angs[] = {0.f, 8.f, -8.f, 16.f, -16.f, 25.f, -25.f, 35.f, -35.f, 45.f, -45.f, 60.f, -60.f};
    for (float a : angs) {
        const float r = a * 3.14159265f / 180.f, c = std::cos(r), sn = std::sin(r);
        const float dx = ax * c - ay * sn, dy = ax * sn + ay * c;
        // Along this line, past what is not the face (a post, a tree, a turbine's pole): up to kCliffPasses hits.
        Pt from{lot.x + dx * kCliffMinCm, lot.y + dy * kCliffMinCm, lot.z + kCliffEyeCm};
        const Pt to{lot.x + dx * kCliffMaxCm, lot.y + dy * kCliffMaxCm, lot.z + kCliffEyeCm};
        ue_wrap::trace::Hit h;
        Pt hp{};
        bool rock = false, found = false;
        for (int pass = 0; pass < kCliffPasses && !found; ++pass) {
            if (!LevelHit(ctx, from, to, h)) break;
            hp = Pt{h.point.X, h.point.Y, h.point.Z};
            from = Pt{hp.x + dx * 40.f, hp.y + dy * 40.f, from.z};   // the next pass starts just past this hit
            if (Dist2D(hp, lot) >= kCliffMaxCm) break;
            if (h.normal.Z >= kCliffSteepZ) continue;
            if (Dist2D(hp, kBaseMiddle) < kBlastFromBaseCm || Dist2D(hp, g_r.bay) < kCliffFromBayCm) continue;
            bool land = false;
            rock = RockSurface(h.component, land);
            float behind = 0.f;
            const bool rises = GroundZFar(Pt{hp.x + dx * 250.f, hp.y + dy * 250.f, hp.z}, behind) &&
                               behind >= hp.z + kCliffRiseCm;
            found = rock || (land && rises);
        }
        if (!found) continue;
        // Low on the face: the ground in front of it, then a level trace just over that ground onto the face.
        Pt hit = hp;
        ue_wrap::FVector n = h.normal;
        float front = 0.f;
        if (GroundZFar(Pt{hp.x - dx * 200.f, hp.y - dy * 200.f, hp.z}, front) && front < hp.z - 20.f) {
            const Pt la{hp.x - dx * 600.f, hp.y - dy * 600.f, front + kCliffLowCm};
            const Pt lb{hp.x + dx * 400.f, hp.y + dy * 400.f, front + kCliffLowCm};
            ue_wrap::trace::Hit h2;
            if (LevelHit(ctx, la, lb, h2) && Dist2D(Pt{h2.point.X, h2.point.Y, 0.f}, hp) < 800.f) {
                hit = Pt{h2.point.X, h2.point.Y, h2.point.Z};
                n = h2.normal;
            }
        }
        const float nl = std::sqrt(n.X * n.X + n.Y * n.Y + n.Z * n.Z);
        normal = nl > 1e-3f ? Pt{n.X / nl, n.Y / nl, n.Z / nl} : Pt{-dx, -dy, 0.f};
        out = hit;
        UE_LOGI("vegeta_drop: the rock face %.0f deg off straight out, %.0f m from the lot -- %ls (%s), hit (%.0f, %.0f, "
                "%.0f) normal (%.2f, %.2f, %.2f)", a, Dist2D(hit, lot) / 100.f,
                h.component ? R::ClassNameOf(h.component).c_str() : L"?", rock ? "rock mesh" : "landscape, rising",
                hit.x, hit.y, hit.z, normal.x, normal.y, normal.z);
        return true;
    }
    UE_LOGW("vegeta_drop: no rock face found out from the lot (%.0f, %.0f, %.0f) -- the old ground pick", lot.x, lot.y,
            lot.z);
    return false;
}

// HOST: where the blast lands: the rock face out past the fence (FindCliffSpot); else the ground 45 m (else 60, 35,
// 30) from him, straight away from the base or turned up to
// 180 degrees from that, never within kBlastFromBaseCm of the main building, kBlastFromBayCm of the pad (and the garage
// beside it) or kBlastFromPlayerCm of a player. True when such a spot was found; false: `out` is the spot farthest from
// every player, and the blast there is for the look alone (no damage, no force).
bool PickImpact(Pt& out) {
    g_r.impactN = Pt{0.f, 0.f, 1.f};
    if (FindCliffSpot(out, g_r.impactN)) return NearestPlayerCm(out) >= kBlastFromPlayerCm;
    float ax = g_c.pos.x - kBaseMiddle.x, ay = g_c.pos.y - kBaseMiddle.y;
    const float al = std::sqrt(ax * ax + ay * ay);
    if (al > 1.f) { ax /= al; ay /= al; } else { ax = g_r.awayX; ay = g_r.awayY; }
    const float angs[] = {0.f, 25.f, -25.f, 50.f, -50.f, 75.f, -75.f, 105.f, -105.f, 140.f, -140.f, 180.f};
    const float dists[] = {4500.f, 6000.f, 3500.f, 3000.f};
    Pt look{};
    float lookD = -1.f;
    for (float d : dists) {
        for (float a : angs) {
            const float r = a * 3.14159265f / 180.f, c = std::cos(r), sn = std::sin(r);
            const float dx = ax * c - ay * sn, dy = ax * sn + ay * c;
            Pt p{g_c.pos.x + dx * d, g_c.pos.y + dy * d, g_c.pos.z};
            if (Dist2D(p, kBaseMiddle) < kBlastFromBaseCm || Dist2D(p, g_r.bay) < kBlastFromBayCm) continue;
            float z = 0.f;
            if (!GroundZFar(p, z)) continue;
            p.z = z;
            const float np = NearestPlayerCm(p);
            if (np >= kBlastFromPlayerCm) {
                out = p;
                return true;
            }
            if (np > lookD) { lookD = np; look = p; }
        }
    }
    out = lookD >= 0.f ? look : Pt{g_c.pos.x + ax * 4500.f, g_c.pos.y + ay * 4500.f, g_c.pos.z};
    return false;
}

// HOST: the blast at the impact: explosion_C spawned natively in the lane's scope (perfect_cell's), which the host's
// capture sends to every peer. Its damage and force only when no player is within kBlastFromPlayerCm NOW (checked
// again at the impact: someone may have walked there while the ball flew); else the look alone.
void HostBlastAt(const Pt& at, bool safe) {
    const float np = NearestPlayerCm(at);
    const bool hurts = safe && np >= kBlastFromPlayerCm;
    if (!X::ResolveNow(X::Cls::Explosion)) {
        UE_LOGW("vegeta_drop: the explosion class did not resolve -- his blast is the look alone");
        return;
    }
    const Pt& n = g_r.impactN;
    const float loc[3] = {at.x + n.x * 30.f, at.y + n.y * 30.f, at.z + n.z * 30.f}, rot[3] = {0.f, 0.f, 0.f},
                scale[3] = {1.f, 1.f, 1.f};
    const X::Params p{hurts ? kBlastDamage : 0.f, kBlastRadius, hurts ? kBlastForce : 0.f, 0.f, 0.f, false, false};
    void* blast = nullptr;
    {
        coop::explosion_sync::LaneSpawnScope scope;
        blast = X::SpawnDeferred(X::Cls::Explosion, loc, rot, scale, p, nullptr);
    }
    UE_LOGI("vegeta_drop: his ki blast lands at (%.0f, %.0f, %.0f), %.0f m from his feet, nearest player %.0f m -- "
            "blast %p (%s)", at.x, at.y, at.z, Dist2D(at, g_c.pos) / 100.f, np >= 1e29f ? -1.f : np / 100.f, blast,
            hurts ? "damage + force on what is near it" : "the look alone");
}

// ---- the consequences (Kam 12-11: "make the Alarms go off for 15 secs, and a hole in the ground where he shoots at",
// "smoke for a day or so") ----
constexpr int64_t kAlarmMs = 15000;

// The crater's cue: to every peer, or one (a joiner). Straight on VegetaEvent, whatever visit runs.
void SendCrater(int onlySlot = -1) {
    auto* s = Sess();
    if (!s || !s->connected() || s->role() != N::Role::Host) return;
    const coop::ki_crater::State& c = coop::ki_crater::Get();
    N::VegetaEventPayload p{};
    p.op = N::kVegOpCrater;
    p.order = c.valid ? 1 : 0;
    if (c.valid) {
        p.x = c.x;
        p.y = c.y;
        p.z = c.z;
        p.eventMs = c.startGm >= 0 ? static_cast<uint32_t>(c.startGm) : 0xFFFFFFFFu;
        p.yaw = std::atan2(c.ny, c.nx) * 180.f / 3.14159265f;
        const float pitch = std::asin(std::clamp(c.nz, -1.f, 1.f)) * 180.f / 3.14159265f;
        p.arc = static_cast<uint8_t>(std::clamp(std::lround(pitch + 90.f), 0L, 180L));
    }
    if (onlySlot >= 0) s->SendReliableToSlot(onlySlot, N::ReliableKind::VegetaEvent, &p, sizeof(p));
    else s->SendReliable(N::ReliableKind::VegetaEvent, &p, sizeof(p));
}

// CLIENT: the host's crater cue.
void ApplyCrater(const N::VegetaEventPayload& p) {
    if (p.order == 0) {
        coop::ki_crater::Clear();
        return;
    }
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) || !std::isfinite(p.yaw) || p.arc > 180)
        return;
    const float yaw = p.yaw * 3.14159265f / 180.f, pitch = (static_cast<float>(p.arc) - 90.f) * 3.14159265f / 180.f;
    coop::ki_crater::State c;
    c.valid = true;
    c.x = p.x;
    c.y = p.y;
    c.z = p.z;
    c.nx = std::cos(pitch) * std::cos(yaw);
    c.ny = std::cos(pitch) * std::sin(yaw);
    c.nz = std::sin(pitch);
    c.startGm = p.eventMs == 0xFFFFFFFFu ? -1 : static_cast<int32_t>(std::min<uint32_t>(p.eventMs, 0x7FFFFFFFu));
    coop::ki_crater::Set(c);
}

void StoreSaveState();   // the week file, below

// HOST, at the impact: the base alarm on for kAlarmMs (alarm_sync carries it to every peer), and the crater with its
// day of smoke here and on every peer (kept in the week file for a real visit).
void HostConsequences(const Pt& at) {
    if (!coop::alarm_sync::HostSet(true))
        UE_LOGW("vegeta_drop: the base alarm did not take the blast's 'on' at once (queued: trigger not bound yet)");
    g_alarmOffAt = NowMs() + kAlarmMs;   // off on time either way (a queued 'on' is replaced by the 'off')
    coop::ki_crater::State c;
    c.valid = true;
    c.x = at.x;
    c.y = at.y;
    c.z = at.z;
    c.nx = g_r.impactN.x;
    c.ny = g_r.impactN.y;
    c.nz = g_r.impactN.z;
    int32_t gm = -1;
    if (!coop::ki_crater::GameMinutesNow(gm)) gm = -1;
    c.startGm = gm;
    coop::ki_crater::Set(c);
    SendCrater();
    g_craterKept = g_r.persist;
    if (g_r.persist) StoreSaveState();
    UE_LOGI("vegeta_drop: the base alarm on for %lld s; the crater at (%.0f, %.0f, %.0f), smoke from game minute %d%s",
            static_cast<long long>(kAlarmMs / 1000), at.x, at.y, at.z, gm, g_r.persist ? ", kept in the week file" : "");
}

// HOST, every frame: the blast's alarm goes off once its time is up.
void TickAlarm(int64_t now) {
    if (g_alarmOffAt == 0 || now < g_alarmOffAt) return;
    g_alarmOffAt = 0;
    coop::alarm_sync::HostSet(false);
    UE_LOGI("vegeta_drop: the base alarm off (15 s after his blast)");
}

void KillBall() {
    if (g_ball.actor && R::IsLiveByIndex(g_ball.actor, g_ball.idx)) {
        coop::ki_fx::KiAura(g_ball.actor, 0.f, false);
        E::DestroyActor(g_ball.actor);
    }
    g_ball = Ball{};
}

// Every peer: the shot. The burst on him (ki_fx), Goku's burst clip at his hand, and the ball (a bare copy carrying
// ki_fx's aura) flying to `to` at kBallSpeedCmS.
void StartBall(const Pt& to, bool host, bool safe) {
    KillBall();
    float dx = to.x - g_c.pos.x, dy = to.y - g_c.pos.y;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len > 1.f) { dx /= len; dy /= len; } else { dx = 1.f; dy = 0.f; }
    const Pt from{g_c.pos.x + dx * kHandFwdCm, g_c.pos.y + dy * kHandFwdCm, g_c.pos.z + kChestAboveFeet};
    g_ball.from = from;
    g_ball.to = to;
    g_ball.startAt = NowMs();
    g_ball.arriveAt = g_ball.startAt + std::max<int64_t>(200, static_cast<int64_t>(Dist3D(from, to) / kBallSpeedCmS * 1000.f));
    g_ball.hostBlast = host;
    g_ball.safe = safe;
    if (ActorLive()) coop::ki_fx::KiBurst(g_c.actor);
    HV::WorldWarm(kGokuSfx);
    HV::WorldPlay(kSfxShotChannel, kGokuSfx, HV::Event::Burst, -1, false, from.x, from.y, from.z, 1.f, 0);
    void* cls = R::FindClass(L"SkeletalMeshActor");
    void* a = cls ? E::SpawnActor(cls, ue_wrap::FVector{from.x, from.y, from.z}) : nullptr;
    if (a) {
        E::SetActorEnableCollision(a, false);
        g_ball.actor = a;
        g_ball.idx = R::InternalIndexOf(a);
        coop::ki_fx::KiAura(a, 0.f, true);
    }
    UE_LOGI("vegeta_drop: his ki blast fired%s toward (%.0f, %.0f, %.0f), %lld ms of flight", a ? "" : " (NO BALL COPY)",
            to.x, to.y, to.z, static_cast<long long>(g_ball.arriveAt - g_ball.startAt));
}

// Every peer, every tick: the ball flies, lands (the ground impact, the rumble, his aura out; the host's blast), fades.
void TickBall() {
    if (g_ball.startAt == 0) return;
    const int64_t now = NowMs();
    const bool live = g_ball.actor && R::IsLiveByIndex(g_ball.actor, g_ball.idx);
    if (!g_ball.landed) {
        const float t = std::clamp(static_cast<float>(now - g_ball.startAt) /
                                       static_cast<float>(std::max<int64_t>(1, g_ball.arriveAt - g_ball.startAt)),
                                   0.f, 1.f);
        const Pt p{g_ball.from.x + (g_ball.to.x - g_ball.from.x) * t, g_ball.from.y + (g_ball.to.y - g_ball.from.y) * t,
                   g_ball.from.z + (g_ball.to.z - g_ball.from.z) * t};
        if (live) E::SetActorLocation(g_ball.actor, ue_wrap::FVector{p.x, p.y, p.z});
        if (t < 1.f) return;
        g_ball.landed = true;
        g_ball.goneAt = now + kBallFadeMs;
        if (live) coop::ki_fx::KiAura(g_ball.actor, 0.f, false);
        if (g_c.auraOn && ActorLive()) coop::ki_fx::KiAura(g_c.actor, 0.f, false);
        g_c.auraOn = false;
        void* ctx = coop::players::Registry::Get().Local();
        if (void* fx = coop::goku_quirks::HardGroundImpactFx(); fx && ctx)
            coop::goku_quirks::SpawnFxAt(ctx, fx, ue_wrap::FVector{g_ball.to.x, g_ball.to.y, g_ball.to.z + 20.f},
                                         ue_wrap::FRotator{}, 2.5f);
        HV::WorldPlay(kSfxImpactChannel, kGokuSfx, HV::Event::Rumble, -1, false, g_ball.to.x, g_ball.to.y, g_ball.to.z,
                      1.f, 0);
        if (g_ball.hostBlast) {
            HostBlastAt(g_ball.to, g_ball.safe);
            HostConsequences(g_ball.to);
        }
        return;
    }
    if (now >= g_ball.goneAt) KillBall();
}

// HOST: the shot here and on every peer (the op carries the impact, not his pose).
void HostFire() {
    StartBall(g_r.impact, true, g_r.impactSafe);
    N::VegetaEventPayload p = PoseNow(N::kVegOpBlast);
    p.x = g_r.impact.x;
    p.y = g_r.impact.y;
    p.z = g_r.impact.z;
    Send(p);
}

// ---- the week file (perfect_cell's, its own file) ----
// <mod data dir>/vegeta_drop_weeks.txt: one "<save slot, UTF-8>\tw<week>\tv<visits>\tu<used mask>\td<day>\tn<notes sent>
// \ta<arrive mask>\tg<last reply + 1>\tk<last no-show pair + 1>\tJ<Jack meets>\tM<Miku meets>\tL<Link meets>
// \tc<Cell secrets told>\tp<1: Piccolo + Krillin came>\tC<x>,<y>,<z>,<nx>,<ny>,<nz>,<blast game minute>" line a save (C: the
// crater his rage blast left, absent when none) (n: kNotes 2.. as bits 1..; u: the snark
// bag, VEG_DROP2 as bits 8..; a field an older line lacks reads as none), keyed on save_transfer::HostSlot. A New Game
// with no slot yet is kept in memory only.
std::wstring WeeksFile() {
    const std::wstring dir = ue_wrap::paths::ModDataDir();
    return dir.empty() ? std::wstring() : dir + L"\\vegeta_drop_weeks.txt";
}

std::vector<std::string> ReadWeekLines() {
    std::vector<std::string> lines;
    const std::wstring path = WeeksFile();
    if (path.empty()) return lines;
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    std::string line;
    while (in && std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) lines.push_back(line);
    }
    return lines;
}

void LoadSaveState() {
    g_firedWeek = kNoWeek;
    g_lastDay = -1;
    g_visits = 0;
    g_usedMask = 0;
    g_noteMask = 0;
    g_arriveMask = 0;
    g_lastReply = -1;
    g_lastAngry = -1;
    for (int& c : g_meetCount) c = 0;
    g_cellSecrets = 0;
    g_pkDone = false;
    g_craterKept = false;
    coop::ki_crater::Clear();
    const std::wstring& slot = coop::save_transfer::HostSlot();
    if (slot.empty()) return;
    const std::string key = coop::text::ToUtf8(slot) + "\t";
    for (const std::string& l : ReadWeekLines()) {
        if (l.compare(0, key.size(), key) != 0) continue;
        size_t at = key.size();
        while (at < l.size()) {
            size_t t = l.find('\t', at);
            if (t == std::string::npos) t = l.size();
            const std::string f = l.substr(at, t - at);
            if (f.size() > 1) {
                const long v = std::strtol(f.c_str() + 1, nullptr, 10);
                if (f[0] == 'w') g_firedWeek = static_cast<int>(v);
                else if (f[0] == 'v') g_visits = static_cast<int>(std::max(0L, v));
                else if (f[0] == 'u') g_usedMask = static_cast<uint32_t>(std::strtoul(f.c_str() + 1, nullptr, 10)) &
                                                   ((1u << kSnarkLines) - 1u);
                else if (f[0] == 'd') g_lastDay = static_cast<int>(std::max(-1L, v));
                else if (f[0] == 'n') g_noteMask = static_cast<uint32_t>(std::strtoul(f.c_str() + 1, nullptr, 10)) &
                                                   ((1u << kNoteCount) - 2u);
                else if (f[0] == 'a') g_arriveMask = static_cast<uint32_t>(std::strtoul(f.c_str() + 1, nullptr, 10)) &
                                                     ((1u << kArriveLines) - 1u);
                else if (f[0] == 'g') g_lastReply = v >= 1 && v <= kReplyPool ? static_cast<int>(v) - 1 : -1;
                else if (f[0] == 'k') g_lastAngry = v >= 1 && v <= kAngryPairs ? static_cast<int>(v) - 1 : -1;
                else if (f[0] == 'J') g_meetCount[0] = static_cast<int>(std::clamp(v, 0L, 9999L));
                else if (f[0] == 'M') g_meetCount[1] = static_cast<int>(std::clamp(v, 0L, 9999L));
                else if (f[0] == 'L') g_meetCount[2] = static_cast<int>(std::clamp(v, 0L, 9999L));
                else if (f[0] == 'c') g_cellSecrets = static_cast<int>(std::clamp(v, 0L, 9999L));
                else if (f[0] == 'p') g_pkDone = v != 0;
                else if (f[0] == 'C') {
                    coop::ki_crater::State c;
                    if (std::sscanf(f.c_str() + 1, "%f,%f,%f,%f,%f,%f,%d", &c.x, &c.y, &c.z, &c.nx, &c.ny, &c.nz,
                                    &c.startGm) == 7) {
                        c.valid = true;
                        coop::ki_crater::Set(c);
                        g_craterKept = coop::ki_crater::Get().valid;
                    }
                }
            }
            at = t + 1;
        }
        UE_LOGI("vegeta_drop: save '%ls' -- last visit week %d day %d, %d visit(s), lines used 0x%05x, notes sent 0x%04x, "
                "arrivals used 0x%02x, last reply %d, last no-show pair %d",
                slot.c_str(), g_firedWeek, g_lastDay, g_visits, g_usedMask, g_noteMask, g_arriveMask, g_lastReply,
                g_lastAngry);
        return;
    }
}

void StoreSaveState() {
    const std::wstring& slot = coop::save_transfer::HostSlot();
    const std::wstring path = WeeksFile();
    if (slot.empty() || path.empty()) return;
    const std::string key = coop::text::ToUtf8(slot) + "\t";
    std::string bytes;
    for (const std::string& l : ReadWeekLines())
        if (l.compare(0, key.size(), key) != 0) bytes += l + "\n";
    bytes += key + "w" + std::to_string(g_firedWeek) + "\tv" + std::to_string(g_visits) + "\tu" +
             std::to_string(g_usedMask) + "\td" + std::to_string(g_lastDay) + "\tn" + std::to_string(g_noteMask) + "\ta" +
             std::to_string(g_arriveMask) + "\tg" + std::to_string(g_lastReply + 1) + "\tk" +
             std::to_string(g_lastAngry + 1) + "\tJ" + std::to_string(g_meetCount[0]) + "\tM" +
             std::to_string(g_meetCount[1]) + "\tL" + std::to_string(g_meetCount[2]) + "\tc" +
             std::to_string(g_cellSecrets) + "\tp" + (g_pkDone ? "1" : "0");
    if (const coop::ki_crater::State& c = coop::ki_crater::Get(); g_craterKept && c.valid) {
        char buf[160];
        std::snprintf(buf, sizeof(buf), "\tC%.1f,%.1f,%.1f,%.4f,%.4f,%.4f,%d", c.x, c.y, c.z, c.nx, c.ny, c.nz,
                      static_cast<int>(c.startGm));
        bytes += buf;
    }
    bytes += "\n";
    const coop::atomic_file::Result r = coop::atomic_file::Write(std::filesystem::path(path), bytes,
                                                                 coop::atomic_file::Mode::Replace,
                                                                 coop::atomic_file::Sync::ToDisk);
    if (!r.ok())
        UE_LOGW("vegeta_drop: the visit was not kept on disk (%s)", coop::atomic_file::Describe(r).c_str());
}

// Both roles: a new world (in again after one went, or the host's save slot named again) reads this one's state and
// arms the test start once.
void TrackWorld(int64_t now) {
    if (!coop::players::Registry::Get().Local()) {
        if (g_noLocalSince == 0) g_noLocalSince = now;
        if (now - g_noLocalSince > 5000) g_worldIn = false;
        return;
    }
    g_noLocalSince = 0;
    const uint32_t serial = coop::save_transfer::HostSlotSerial();
    if (g_worldIn && serial == g_worldSerial) return;
    g_worldIn = true;
    g_worldSerial = serial;
    if (IsHost()) {
        LoadSaveState();
        SendCrater();   // this save's crater (or none) to every peer
    }
    g_testDone = false;
    g_pkTestDone = false;
    g_pkTestAt = now + kPkTestDelayMs;
}

// ---- the host's run ----

// HOST: a real visit's picks (the bags, the last reply, the last no-show pair) go to disk now -- unless it is the week's
// VEG_FIRST, which KeepFirstIfSaid saves once said in full (an early save would count the visit).
void StorePicks() {
    if (g_r.persist && !g_r.keepFirst) StoreSaveState();
}

// HOST: a random index of `n` whose bit in `mask` is clear (the bag refilled when all are set); marked when `mark`.
int FromBag(uint32_t& mask, int n, bool mark) {
    const uint32_t all = (1u << n) - 1u;
    if ((mask & all) == all) mask = 0;   // the bag again
    std::vector<int> unused;
    for (int i = 0; i < n; ++i)
        if (!(mask & (1u << i))) unused.push_back(i);
    const int pick = unused[g_rng() % unused.size()];
    if (mark) mask |= 1u << pick;
    return pick;
}

// HOST: a random index of `n`, not `last` when there is another.
int NotLast(int n, int last) {
    if (n < 2 || last < 0 || last >= n) return static_cast<int>(g_rng() % static_cast<unsigned>(n));
    const int pick = static_cast<int>(g_rng() % static_cast<unsigned>(n - 1));
    return pick >= last ? pick + 1 : pick;
}

// HOST: the scene's steps. The first visit: VEG_FIRST in order, the box on line 5. A later one: one unused snark line
// of his (VEG_DROP 1-8 / VEG_DROP2 1-12, the box with it), and about half the time a Goku reply (VEG_DROP 9-11 /
// VEG_GOKU 1-10, not the last one).
void BuildSteps(uint8_t scene, int gokuSlot, bool persist) {
    g_r.steps.clear();
    const uint8_t goku = static_cast<uint8_t>(gokuSlot < 0 ? N::kVegSpeakerVegeta : gokuSlot);
    auto speakerOf = [&](uint8_t sc, int order) -> uint8_t {
        coop::hero_chatter::EventLine row;
        bool vegeta = true;
        if (coop::hero_chatter::FindEventLine(kSceneIds[sc], order, row)) vegeta = row.role != "GOKU";
        else if (const ScriptLine* sl = ScriptOf(sc, 0, order)) vegeta = sl->vegeta;
        return vegeta ? static_cast<uint8_t>(N::kVegSpeakerVegeta) : goku;
    };
    if (scene == N::kVegSceneFirst) {
        const int n = static_cast<int>(sizeof(kFirst) / sizeof(kFirst[0]));
        for (int o = 1; o <= n; ++o) {
            const uint8_t sp = speakerOf(scene, o);
            if (sp != N::kVegSpeakerVegeta && gokuSlot < 0) continue;
            g_r.steps.push_back({scene, static_cast<uint8_t>(o), sp, o == kFirstBoxLine});
        }
        return;
    }
    uint32_t used = g_usedMask;
    const int pick = FromBag(used, kSnarkLines, true);
    if (persist) g_usedMask = used;
    if (pick < kDropLines) g_r.steps.push_back({scene, static_cast<uint8_t>(pick + 1), N::kVegSpeakerVegeta, true});
    else
        g_r.steps.push_back({N::kVegSceneDrop2, static_cast<uint8_t>(pick - kDropLines + 1), N::kVegSpeakerVegeta, true});
    if (gokuSlot >= 0 && static_cast<int>(g_rng() % 100) < kReplyPercent) {
        const int r = NotLast(kReplyPool, g_lastReply);
        if (persist) g_lastReply = r;
        const uint8_t sc = r < kReplyCount ? scene : N::kVegSceneGoku;
        const int reply = r < kReplyCount ? kReplyFirst + r : r - kReplyCount + 1;
        g_r.steps.push_back({sc, static_cast<uint8_t>(reply), speakerOf(sc, reply), false});
    }
}

// HOST: this visit's number and Chi-Chi's note. The first visit (VEG_FIRST): note 1. A later one: an unsent note of the
// rest, no repeats until all were sent (the mask kept per save when `persist`).
void PickNote(uint8_t scene, bool persist) {
    g_r.visitNo = g_visits + 1;
    if (scene == N::kVegSceneFirst || kNoteCount < 2) {
        g_r.note = 0;
        return;
    }
    const uint32_t all = (1u << kNoteCount) - 2u;
    if ((g_noteMask & all) == all) g_noteMask = 0;   // the bag again
    std::vector<int> unsent;
    for (int i = 1; i < kNoteCount; ++i)
        if (!(g_noteMask & (1u << i))) unsent.push_back(i);
    g_r.note = unsent[g_rng() % unsent.size()];
    g_r.markNote = persist;   // HostThrowBox marks and saves it once the box (or the chat fallback) delivered it
}

void HostStart(const Player& goku, uint8_t scene, const char* why, bool persist, bool pk = false) {
    if (g_c.active) return;
    g_r = Run{};
    g_r.scene = scene;
    g_r.gokuSlot = goku.slot;
    g_r.bay = DroneBay();
    g_r.land = Pt{g_r.bay.x + kLandOffX, g_r.bay.y + kLandOffY, g_r.bay.z};
    float z = 0.f;
    const bool ground = GroundZ(g_r.land, z);
    if (ground) g_r.land.z = z;
    // He comes from the side away from the pad, high up, and ends over the landing spot.
    float ax = g_r.land.x - g_r.bay.x, ay = g_r.land.y - g_r.bay.y;
    const float al = std::sqrt(ax * ax + ay * ay);
    if (al > 1.f) { ax /= al; ay /= al; } else { ax = 1.f; ay = 0.f; }
    g_r.awayX = ax;
    g_r.awayY = ay;
    g_r.from = Pt{g_r.land.x + ax * kFlyInFromCm, g_r.land.y + ay * kFlyInFromCm, g_r.land.z + kFlyInUpCm};
    g_r.hover = Pt{g_r.land.x, g_r.land.y, g_r.land.z + kHoverUpCm};
    g_r.persist = persist;   // the steps are built when a Goku comes to him (BuildSteps then marks its line)
    if (pk) {   // the substitute: no note of Chi-Chi's, the throw a visit-2 one would be (never thrown: handed over)
        g_r.visitNo = g_visits + 1;
        g_r.note = 0;
        g_r.markNote = false;
    } else {
        PickNote(scene, persist);
    }
    BeginLocal(g_r.from, 0, pk);
    g_c.yaw = YawTo(g_r.from, g_r.hover);
    g_c.k2Pos = KrillinAt(g_c.pos, g_c.yaw);
    g_c.k2Yaw = g_c.yaw;
    SetPhase(kPhFlyIn);
    SetClip(kFlyLoop, true);
    Send(PoseNow(N::kVegOpStart));
    UE_LOGI("vegeta_drop: %s (%s) for slot %d, visit %d, note %d -- %s once a Goku comes to him; bay (%.0f, %.0f, %.0f), landing (%.0f, %.0f, "
            "%.0f)%s", pk ? "Piccolo + Krillin come instead of Vegeta" : "Vegeta comes", why, goku.slot, g_r.visitNo,
            g_r.note + 1, pk ? "PK_SUB_GOKU_D10" : kSceneIds[scene], g_r.bay.x, g_r.bay.y, g_r.bay.z, g_r.land.x,
            g_r.land.y, g_r.land.z, ground ? "" : " (no ground found: the pad's height)");
}

void HostEnd(const char* why) {
    SetPhase(kPhEnded);
    Send(PoseNow(N::kVegOpEnd));
    EndLocal(why);
}

// HOST: the week's VEG_FIRST counts (and is saved) only once all its lines were said, so a talk cut short by the host
// leaving or the world going comes again on that save.
void KeepFirstIfSaid() {
    if (!g_r.keepFirst || g_r.steps.empty() || g_r.next < g_r.steps.size()) return;   // empty = still waiting: no-show
    g_r.keepFirst = false;
    ++g_visits;
    StoreSaveState();
    UE_LOGI("vegeta_drop: VEG_FIRST said in full -- visit %d kept", g_visits);
}

// HOST: the way he faces while down: toward the Goku he came for, else the pad.
float FaceYaw() {
    Pt at{};
    if (g_r.gokuSlot >= 0 && BodyAt(g_r.gokuSlot, at) && Dist2D(g_c.pos, at) > 30.f) return YawTo(g_c.pos, at);
    return YawTo(g_c.pos, g_r.bay);
}

// HOST: the way he faces while he waits: the Goku he shouts for (the nearest), else the base.
float WaitFaceYaw() {
    Pt at{};
    if (g_r.gokuSlot >= 0 && BodyAt(g_r.gokuSlot, at) && Dist2D(g_c.pos, at) > 30.f) return YawTo(g_c.pos, at);
    return YawTo(g_c.pos, kBaseMiddle);
}

// HOST: wait line `order`: odd ones shouted (Taunt, then back to the stand), even ones muttered (the scouter, the talk,
// the stand in turn).
void WaitLine(int64_t ms, int order) {
    const int len = HostLine(Step{N::kVegSceneWait, static_cast<uint8_t>(order), N::kVegSpeakerVegeta, false});
    g_r.waitSaid = order;
    g_r.waitLineEnd = ms + len;
    g_r.vegetaTalking = true;
    g_r.talkUntil = ms + len;
    g_r.nextLineAt = std::max(ms + len + kWaitLineGapMs, g_r.waitStart + static_cast<int64_t>(order) * g_r.waitSlotMs);
    if (order % 2 == 1) {
        SetClip(kTaunt, true);
        g_r.clipBackAt = ms + static_cast<int64_t>(kClipDefs[kTaunt].seconds * 1000.f);
    } else {
        const uint8_t mutter[] = {kScouterLoop, kTalkLoop, kStandV01Loop};
        SetClip(mutter[(order / 2) % 3], true);
        g_r.clipBackAt = 0;
    }
}

// ---- the meets (HOST; Kam 12-11): a non-Goku player within kMeetCm while he waits. Jack, Miku and Link get the next
// scene of their arc (their lines at their body), anyone else one VEG_MEET_ANY line of his. Once per player per visit,
// the closest first, kMeetCooldownMs between two meets; never over a line in progress; the wait's clock stands still
// while it runs. A Goku coming cuts it at once: "Silence." (VEG_MEET_CUT), then his talk. ----

// The meet's end: the wait's clock goes on from where it stood; the next meet waits kMeetCooldownMs.
void EndMeet(int64_t ms, const char* why) {
    if (g_r.meetSlot < 0) return;
    const int64_t paused = std::max<int64_t>(0, ms - g_r.meetStartAt);
    g_r.waitStart += paused;
    g_r.nextLineAt = std::max(g_r.nextLineAt + paused, std::max(ms, g_r.waitLineEnd) + kWaitLineGapMs);
    g_r.meetFreeAt = std::max(ms, g_r.waitLineEnd) + kMeetCooldownMs;
    UE_LOGI("vegeta_drop: the meet with slot %d ended (%s) -- %zu of %zu line(s), the wait paused %.1f s", g_r.meetSlot,
            why, g_r.meetNext, g_r.meetSteps.size(), static_cast<double>(paused) / 1000.0);
    g_r.meetSlot = -1;
    g_r.meetSteps.clear();
    g_r.meetNext = 0;
}

// HOST: the arc a hero (0 Jack, 1 Miku, 2 Link) gets this visit: the same one again for a second player of that hero,
// else the next of the save's count (1..10), then one of 06..10 at random (not the last one). 0: none has lines here.
uint8_t PickArc(int hero, uint8_t scene) {
    if (g_r.heroArc[hero] != 0) return g_r.heroArc[hero];
    const int next = g_meetCount[hero] + 1;
    uint8_t arc = 0;
    if (next <= N::kVegArcMax) {
        arc = static_cast<uint8_t>(next);
    } else {
        const int span = N::kVegArcMax - kArcRepeatFrom + 1;
        const int last = g_meetLast[hero] >= kArcRepeatFrom ? g_meetLast[hero] - kArcRepeatFrom : -1;
        arc = static_cast<uint8_t>(kArcRepeatFrom + NotLast(span, last));
    }
    if (SceneLines(scene, arc) <= 0) {   // not exported yet (and nothing built in): the count waits for it
        UE_LOGI("vegeta_drop: %s has no lines here -- a VEG_MEET_ANY line instead, the arc not counted",
                SceneId(scene, arc).c_str());
        return 0;
    }
    g_r.heroArc[hero] = arc;
    g_meetLast[hero] = arc;
    ++g_meetCount[hero];
    if (g_r.persist) StorePicks();
    return arc;
}

// A non-Goku player near him, not met yet this visit: his meet begins (its first line on the next tick).
void MaybeStartMeet(int64_t ms) {
    if (g_r.meetSlot >= 0 || ms < g_r.waitLineEnd || ms < g_r.meetFreeAt || ms < g_r.lineEndAt) return;
    const Other* pick = nullptr;
    float pd = 1e30f;
    const std::vector<Other> others = LiveOthers();
    for (const Other& o : others) {   // the closest one not met yet
        if (o.slot < 0 || o.slot >= 32 || (g_r.metMask & (1u << o.slot))) continue;
        const float d = Dist2D(o.at, g_c.pos);
        if (d > kMeetCm || std::fabs(o.at.z - g_c.pos.z) > kMeetDzCm || d >= pd) continue;
        pd = d;
        pick = &o;
    }
    if (!pick) return;
    uint8_t scene = MeetSceneOf(pick->skin);
    uint8_t arc = 0;
    if (IsMeetHero(scene)) {
        arc = PickArc(HeroIndex(scene), scene);
        if (arc == 0) scene = N::kVegSceneMeetAny;
    }
    g_r.metMask |= 1u << pick->slot;
    g_r.meetSlot = pick->slot;
    g_r.meetStartAt = ms;
    g_r.meetNext = 0;
    g_r.meetSteps.clear();
    const uint8_t slot = static_cast<uint8_t>(pick->slot);
    if (scene == N::kVegSceneMeetAny) {
        const int n = std::max(1, SceneLines(scene, 0));
        const int i = NotLast(n, g_r.lastMeetAny);
        g_r.lastMeetAny = i;
        g_r.meetSteps.push_back({scene, static_cast<uint8_t>(i + 1), N::kVegSpeakerVegeta, false});
    } else {
        const int n = SceneLines(scene, arc);
        for (int o = 1; o <= n; ++o) {
            const bool his = RoleOf(scene, arc, o) == "VEGETA";
            g_r.meetSteps.push_back({scene, static_cast<uint8_t>(o), his ? N::kVegSpeakerVegeta : slot, false, arc});
        }
    }
    UE_LOGI("vegeta_drop: slot %d ('%s') came up to him (%.1f m) -- %s, %zu line(s)", pick->slot, pick->skin.c_str(),
            pd / 100.f, SceneId(scene, arc).c_str(), g_r.meetSteps.size());
}

// The meet's next line when it is due; true while the meet runs (the wait's own lines hold off).
bool TickMeet(int64_t ms) {
    if (g_r.meetSlot < 0) return false;
    if (ms < g_r.waitLineEnd + kLineGapMs) return true;   // the line now said, then a breath
    if (g_r.meetNext >= g_r.meetSteps.size()) {
        EndMeet(ms, "said in full");
        return false;
    }
    Pt them{};
    if (!BodyAt(g_r.meetSlot, them)) {   // the player went (left, died): the rest is not said
        EndMeet(ms, "the player is not here");
        return false;
    }
    const Step st = g_r.meetSteps[g_r.meetNext++];
    const bool his = st.speaker == N::kVegSpeakerVegeta;
    const int len = HostLine(st);
    g_r.waitLineEnd = ms + len;
    g_r.clipBackAt = 0;
    if (his && len > 0) {
        g_r.vegetaTalking = true;
        g_r.talkUntil = ms + len;
        SetClip(st.scene == N::kVegSceneMeetAny && st.order == 3 ? kScouterLoop : kTalkLoop, true);
    } else {
        SetClip(kStandV01Loop);
    }
    return true;
}

// HOST: the way he faces during a meet: the player he talks to.
bool MeetFaceYaw(float& yaw) {
    Pt at{};
    if (g_r.meetSlot < 0 || !BodyAt(g_r.meetSlot, at) || Dist2D(g_c.pos, at) <= 30.f) return false;
    yaw = YawTo(g_c.pos, at);
    return true;
}

// ---- the edges (HOST; Kam 12-11) ----

// An edge line of his, said once no line plays (EdgeTick).
void QueueEdge(uint8_t order) {
    g_r.edgeQ.push_back(Step{N::kVegSceneEdge, order, N::kVegSpeakerVegeta, false});
    UE_LOGI("vegeta_drop: VEG_EDGE %u queued", static_cast<unsigned>(order));
}

// The next queued edge line when no line plays; true when one was said now. `lineFree` is when the phase's own line
// ends; the phase's next line then waits for the edge line.
bool EdgeTick(int64_t ms, int64_t lineFree) {
    if (g_r.edgeQ.empty() || ms < std::max(lineFree, g_r.lineEndAt + kLineGapMs)) return false;
    const Step st = g_r.edgeQ.front();
    g_r.edgeQ.erase(g_r.edgeQ.begin());
    const int len = HostLine(st);
    g_r.vegetaTalking = len > 0;
    g_r.talkUntil = ms + len;
    if (g_r.clipBackAt == 0) SetClip(st.order == kEdgeHit3 ? kHand : kTalkLoop, true);
    if (st.order == kEdgeHit3) g_r.clipBackAt = ms + static_cast<int64_t>(kClipDefs[kHand].seconds * 1000.f);
    return true;
}

// HOST: a player's swing struck him (the host's own, or a client's kVegOpHit). 1st: VEG_EDGE 3, 2nd: 4, 3rd and on: he
// knocks them back (perfect_cell's punch, no damage: never a kill) with VEG_EDGE 5.
void HostStruck(int slot, const char* who) {
    if (!g_c.active || g_c.pk || slot < 0 || slot >= coop::players::kMaxPeers || g_r.cellSeen) return;
    if (g_c.phase != kPhWait && g_c.phase != kPhTalk) return;   // only while he stands and talks
    Pt was{};   // a client's word is checked against its puppet here (the pose lags: twice the reach)
    if (!BodyAt(slot, was) || Dist3D(was, Pt{g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestAboveFeet}) > 2.f * kSwingReachCm)
        return;
    const int64_t now = NowMs();
    if (g_r.lastHitAt[slot] != 0 && now - g_r.lastHitAt[slot] < kSwingGapMs) return;
    g_r.lastHitAt[slot] = now;
    const int n = ++g_r.hits[slot];
    UE_LOGI("vegeta_drop: slot %d struck him (%s) -- hit %d", slot, who, n);
    if (n == 1) { QueueEdge(kEdgeHit1); return; }
    if (n == 2) { QueueEdge(kEdgeHit2); return; }
    // The knock-back: away from him, a punch with no damage, on the player's own machine.
    auto& reg = coop::players::Registry::Get();
    const bool local = slot == reg.LocalPeerId();
    Pt at{};
    if (!BodyAt(slot, at)) return;
    float dx = at.x - g_c.pos.x, dy = at.y - g_c.pos.y;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len > 1.f) { dx /= len; dy /= len; } else { dx = 1.f; dy = 0.f; }
    const ue_wrap::FVector body{dx * kShoveCmS, dy * kShoveCmS, 300.f};
    const ue_wrap::FVector bone{dx * kShoveCmS * 1.5f, dy * kShoveCmS * 1.5f, 400.f};
    const ue_wrap::FVector hitAt{at.x, at.y, at.z};
    bool ok = false;
    if (local) {
        if (void* me = reg.Local(); me && R::IsLive(me)) ok = E::InvokePunch(me, body, bone, L"chest", 0.f, hitAt);
    } else {
        N::PlayerHitPayload p{};
        p.verb = N::kPlayerHitVerbPunch;
        p.bone = coop::player_hit::BoneIndex(L"chest");
        p.cue = N::kPlayerHitCueCell;   // the known cue of a mod visitor's punch (no damage here, so no cut to scale)
        p.damage = 0.f;
        p.v0[0] = body.X; p.v0[1] = body.Y; p.v0[2] = body.Z;
        p.v1[0] = bone.X; p.v1[1] = bone.Y; p.v1[2] = bone.Z;
        p.v2[0] = hitAt.X; p.v2[1] = hitAt.Y; p.v2[2] = hitAt.Z;
        ok = coop::player_hit::Deliver(static_cast<uint8_t>(slot), p);
    }
    g_c.yaw = YawTo(g_c.pos, at);
    UE_LOGI("vegeta_drop: he knocks slot %d back (no damage) -- %s", slot, ok ? "landed" : "NOT delivered");
    QueueEdge(kEdgeHit3);
}

// HOST: the box he threw, watched (VEG_EDGE 1/2): at rest, then moved with no Goku the nearest player to it.
void WatchBox(int64_t ms) {
    if (!g_r.boxActor || g_r.boxGokuTook || g_r.boxGoneSaid) return;
    if (!R::IsLiveByIndex(g_r.boxActor, g_r.boxIdx)) {   // eaten, broken, gone
        g_r.boxActor = nullptr;
        return;
    }
    const int64_t now = NowMs();
    const Pt at = PlaceOf(g_r.boxActor);
    if (Dist3D(at, g_r.boxLast) > 3.f) {
        g_r.boxLast = at;
        g_r.boxStillSince = now;
    }
    if (!g_r.boxRested) {   // still flying or sliding from the throw
        if (now - g_r.boxStillSince >= kBoxRestMs) {
            g_r.boxRested = true;
            g_r.boxRest = at;
        }
        return;
    }
    const float moved = Dist3D(at, g_r.boxRest);
    if (moved < kBoxMovedCm) return;
    // Who moved it: the nearest live player to it.
    void* bodies[coop::players::kMaxPeers];
    const int n = coop::players::Registry::Get().LiveBodies(bodies, coop::players::kMaxPeers);
    float best = 1e30f;
    void* taker = nullptr;
    for (int i = 0; i < n; ++i) {
        if (!bodies[i] || !R::IsLive(bodies[i])) continue;
        const float d = Dist3D(PlaceOf(bodies[i]), at);
        if (d < best) { best = d; taker = bodies[i]; }
    }
    if (!taker || best > kBoxTakerCm) return;   // knocked by something else (a prop, physics): not a taker
    bool goku = false;
    for (const Player& p : LiveGokus())
        if (p.body == taker) goku = true;
    if (goku) {
        g_r.boxGokuTook = true;
        UE_LOGI("vegeta_drop: a Goku took the box");
        return;
    }
    if (!g_r.boxTakenSaid) {
        g_r.boxTakenSaid = true;
        UE_LOGI("vegeta_drop: someone not Goku took the box (moved %.1f m)", moved / 100.f);
        QueueEdge(kEdgeBoxTaken);
    }
    if (moved >= kBoxStolenCm) {
        g_r.boxGoneSaid = true;
        UE_LOGI("vegeta_drop: the box is %.1f m from where it lay, no Goku took it -- he gives up and leaves",
                moved / 100.f);
        QueueEdge(kEdgeBoxGone);
        // He leaves after it: the talk's remaining lines are dropped.
        if (g_c.phase == kPhTalk) g_r.steps.resize(g_r.next);
    }
    (void)ms;
}

// HOST: the Goku he talks to walked off (kGokuGoneCm) or is gone (died, left, not Goku now): VEG_EDGE 6, then back to
// the wait (its clock as it stood when the talk began) -- or, the box already handed over, he is done.
bool GokuWalkedOff(int64_t ms) {
    if (g_r.gokuSlot < 0) return false;
    Pt at{};
    bool here = false;
    for (const Player& p : LiveGokus())
        if (p.slot == g_r.gokuSlot) { here = true; at = p.at; }
    if (here && Dist2D(at, g_c.pos) <= kGokuGoneCm) return false;
    UE_LOGI("vegeta_drop: the Goku (slot %d) %s mid-talk", g_r.gokuSlot, here ? "walked off" : "is gone");
    if (g_r.boxDone || g_r.boxAt != 0) {   // the box is his already: the line, and the talk ends after it
        g_r.steps.resize(g_r.next);
        g_r.steps.push_back(Step{N::kVegSceneEdge, kEdgeGokuLeft, N::kVegSpeakerVegeta, false});
        g_r.gokuSlot = -1;
        return false;
    }
    QueueEdge(kEdgeGokuLeft);
    g_r.waitStart += std::max<int64_t>(0, ms - g_r.talkSince);   // the talk did not use up the wait
    g_r.waitLineEnd = std::max(g_r.waitLineEnd, g_r.lineEndAt);
    g_r.nextLineAt = std::max(g_r.nextLineAt, g_r.lineEndAt + kWaitLineGapMs);
    g_r.gokuSlot = -1;
    SetPhase(kPhWait);
    SetClip(kStandV01Loop, true);
    g_r.clipBackAt = 0;
    return true;
}

// HOST: Cell came (Kam 12-11: Cell wins): VEG_EDGE 7 now, and he flies off at once.
bool CellCame(int64_t ms) {
    if (g_r.cellSeen || !coop::perfect_cell::Active()) return false;
    if (g_c.phase == kPhFloatUp || g_c.phase == kPhFlyOut || g_c.phase == kPhEnded) return false;
    g_r.cellSeen = true;
    if (g_r.meetSlot >= 0) EndMeet(ms, "Cell came");
    UE_LOGI("vegeta_drop: Perfect Cell came -- VEG_EDGE 7, and he leaves now");
    HV::ChatStopStory();
    g_c.placedVoice = false;
    if (!g_c.pk) HostLine(Step{N::kVegSceneEdge, kEdgeCell, N::kVegSpeakerVegeta, false});
    SetPhase(kPhFloatUp);
    g_r.upFrom = g_c.pos;
    SetClip(kFloatUp, true);
    return true;
}

// HOST: a Goku came to him: the wait ends and the visit's own talk runs (VEG_FIRST / VEG_DROP, the box a soft lob). A
// meet running is cut at once ("Silence.", every peer's line cut). A Goku who walked off and came back: the talk goes
// on where it stopped, after a VEG_ARRIVE line.
void ArriveTalk(int64_t ms, int slot, float distCm) {
    if (g_r.meetSlot >= 0) {
        EndMeet(ms, "a Goku came");
        const int len = HostLine(Step{N::kVegSceneMeetCut, 1, N::kVegSpeakerVegeta, false});
        g_r.waitLineEnd = ms + len;
    }
    g_r.gokuSlot = slot;
    if (!g_r.talkBuilt) {
        BuildSteps(g_r.scene, slot, g_r.persist);
        g_r.talkBuilt = true;
    } else {
        for (size_t i = g_r.next; i < g_r.steps.size(); ++i)   // his lines stay his; Goku's go to this Goku
            if (g_r.steps[i].speaker != N::kVegSpeakerVegeta) g_r.steps[i].speaker = static_cast<uint8_t>(slot);
    }
    if (g_r.waitSaid >= 1) {   // he waited (and yelled): his VEG_ARRIVE line first
        uint32_t used = g_arriveMask;
        const int a = FromBag(used, kArriveLines, true);
        if (g_r.persist) g_arriveMask = used;
        g_r.steps.insert(g_r.steps.begin() + static_cast<std::ptrdiff_t>(g_r.next),
                         Step{N::kVegSceneArrive, static_cast<uint8_t>(a + 1), N::kVegSpeakerVegeta, false});
    }
    StorePicks();
    SetPhase(kPhTalk);
    g_r.talkSince = ms;
    g_r.clipBackAt = 0;
    SetClip(kStandV01Loop, true);
    g_r.vegetaTalking = g_r.waitLineEnd > ms;
    g_r.talkUntil = g_r.waitLineEnd;
    g_r.nextLineAt = std::max(ms + kLineGapMs, g_r.waitLineEnd + kLineGapMs);
    UE_LOGI("vegeta_drop: slot %d came to him (%.1f m) after %.0f s of waiting (%d wait line(s)) -- %s, %zu line(s)", slot,
            distCm / 100.f, static_cast<double>(ms - g_r.waitStart) / 1000.0, g_r.waitSaid, kSceneIds[g_r.scene],
            g_r.steps.size() - g_r.next);
}

// ---- the substitute's run (HOST; Kam 12-11): Piccolo + Krillin do the visit. Vegeta's phases (fly in, descend, the
// wait, the talk, float up, fly off) with their own lines: PK_ARRIVE over the wait, the PK_MEET_* meets (Vegeta's
// rules: the closest first, once per player per visit, kMeetCooldownMs between two; a Goku who comes mid-meet waits for
// it to be said out), a Goku within kGokuArriveCm: PK_SUB_GOKU_D10 (Krillin hands the box over on line 2); nobody by the
// wait's end: PK_SUB_DELIVERY (the box set down on line 4). Each scene once per save (story_once); a test visit (not
// persisted) says them all. No edge lines, no throw at the pad, no blast. ----

// A PK scene may be said: a real visit asks story_once; a test visit always may (and marks nothing).
bool PkMay(uint8_t pkScene) { return !g_r.persist || !coop::story_once::Done(kPkOnceKeys[pkScene]); }
void PkMark(uint8_t pkScene) {
    if (g_r.persist) coop::story_once::Mark(kPkOnceKeys[pkScene]);
}

// The lines of a PK scene here: chatter.tsv's (orders 1.. in a row), else the built-in.
int PkSceneLines(uint8_t sc) {
    int n = 0;
    coop::hero_chatter::EventLine row;
    while (n < 64 && FindRow(sc, 0, n + 1, row)) ++n;
    if (n > 0) return n;
    while (n < 64 && ScriptOf(sc, 0, n + 1)) ++n;
    return n;
}

// The speaker byte for a PK line's role (-1: nobody here says it).
int PkSpeaker(const std::string& role, int gokuSlot, int metSlot) {
    if (role == "PICCOLO") return N::kStorySpeakerVisitor;
    if (role == "KRILLIN") return N::kPkSpeakerKrillin;
    if (role == "GOKU") return gokuSlot;
    if (role == "JACK" || role == "MIKU" || role == "LINK") return metSlot;
    return -1;
}

// A PK scene's steps in order, by role (a line nobody here can say is left out); line `boxLine` carries the box.
std::vector<Step> PkSteps(uint8_t pkScene, int gokuSlot, int metSlot, int boxLine) {
    std::vector<Step> out;
    const uint8_t sc = PkSc(pkScene);
    const int n = PkSceneLines(sc);
    for (int o = 1; o <= n; ++o) {
        const int sp = PkSpeaker(RoleOf(sc, 0, o), gokuSlot, metSlot);
        if (sp < 0) continue;
        out.push_back({sc, static_cast<uint8_t>(o), static_cast<uint8_t>(sp), o == boxLine});
    }
    return out;
}

// The two copies for a line: the one who says it talks, the other stands (a player's line: both stand). Krillin's
// Hand (the box) plays out first.
void PkTalkClips(uint8_t speaker, int64_t ms, int len) {
    SetClipMain(speaker == N::kStorySpeakerVisitor && len > 0 ? kTalkLoop : kStandV01Loop);
    if (g_r.clipBackAt == 0) SetClip2(speaker == N::kPkSpeakerKrillin && len > 0 ? kTalkLoop : kStandV01Loop);
    g_r.pkTalker = speaker;
    g_r.vegetaTalking = IsVisitorSpeaker(speaker) && len > 0;
    g_r.talkUntil = ms + len;
}

// A PK line now (its clips with it); its length in ms.
int PkLine(const Step& st, int64_t ms) {
    const int len = HostLine(st);
    PkTalkClips(st.speaker, ms, len);
    return len;
}

// Krillin's Hand: the box leaves his hand kBoxAtMs in.
void PkHand(int64_t ms) {
    SetClip2(kHand, true);
    g_r.clipBackAt = ms + ClipMs(kKindKrillin, kHand);
    g_r.boxAt = ms + kBoxAtMs;
}

// The talk's end of a line: both stand again (Krillin once his Hand is done).
void PkTalkDone(int64_t ms) {
    if (g_r.clipBackAt != 0 && ms >= g_r.clipBackAt) {
        g_r.clipBackAt = 0;
        const bool his = g_r.vegetaTalking && g_r.pkTalker == N::kPkSpeakerKrillin && ms < g_r.talkUntil;
        SetClip2(his ? kTalkLoop : kStandV01Loop, true);
    }
    if (g_r.vegetaTalking && ms >= g_r.talkUntil) {
        g_r.vegetaTalking = false;
        SetClipMain(kStandV01Loop);
        if (g_r.clipBackAt == 0) SetClip2(kStandV01Loop);
    }
}

// A non-Goku player near one of them, not met yet this visit: the meet begins (its first line on the next tick). Jack,
// Miku and Link their own scene (spent: PK_MEET_ANY), anyone else PK_MEET_ANY; a spent scene: met, no lines.
void PkMaybeStartMeet(int64_t ms) {
    if (g_r.meetSlot >= 0 || ms < g_r.waitLineEnd || ms < g_r.meetFreeAt || ms < g_r.lineEndAt) return;
    const Pt kri = g_c.k2Pos;
    const Other* pick = nullptr;
    float pd = 1e30f;
    const std::vector<Other> others = LiveOthers();
    for (const Other& o : others) {   // the closest one not met yet
        if (o.slot < 0 || o.slot >= 32 || (g_r.metMask & (1u << o.slot))) continue;
        const float d = std::min(Dist2D(o.at, g_c.pos), Dist2D(o.at, kri));
        if (d > kMeetCm || std::fabs(o.at.z - g_c.pos.z) > kMeetDzCm || d >= pd) continue;
        pd = d;
        pick = &o;
    }
    if (!pick) return;
    g_r.metMask |= 1u << pick->slot;
    const uint8_t vs = MeetSceneOf(pick->skin);
    uint8_t ps = vs == N::kVegSceneMeetJack   ? N::kPkSceneMeetJack
                 : vs == N::kVegSceneMeetMiku ? N::kPkSceneMeetMiku
                 : vs == N::kVegSceneMeetLink ? N::kPkSceneMeetLink
                                              : N::kPkSceneMeetAny;
    if (ps != N::kPkSceneMeetAny && !PkMay(ps)) ps = N::kPkSceneMeetAny;
    if (!PkMay(ps)) {
        UE_LOGI("vegeta_drop: slot %d ('%s') came up to Piccolo + Krillin -- %s already said in this save, no meet",
                pick->slot, pick->skin.c_str(), kPkSceneIds[ps]);
        return;
    }
    std::vector<Step> steps = PkSteps(ps, -1, pick->slot, 0);
    if (steps.empty()) return;
    PkMark(ps);
    g_r.meetSlot = pick->slot;
    g_r.meetStartAt = ms;
    g_r.meetNext = 0;
    g_r.meetSteps = std::move(steps);
    UE_LOGI("vegeta_drop: slot %d ('%s') came up to Piccolo + Krillin (%.1f m) -- %s, %zu line(s)", pick->slot,
            pick->skin.c_str(), pd / 100.f, kPkSceneIds[ps], g_r.meetSteps.size());
}

// The meet's next line when it is due; true while the meet runs.
bool PkTickMeet(int64_t ms) {
    if (g_r.meetSlot < 0) return false;
    if (ms < g_r.waitLineEnd + kLineGapMs) return true;
    if (g_r.meetNext >= g_r.meetSteps.size()) {
        EndMeet(ms, "said in full");
        return false;
    }
    Pt them{};
    if (!BodyAt(g_r.meetSlot, them)) {
        EndMeet(ms, "the player is not here");
        return false;
    }
    const Step st = g_r.meetSteps[g_r.meetNext++];
    g_r.waitLineEnd = ms + PkLine(st, ms);
    return true;
}

// A Goku came to them: PK_SUB_GOKU_D10 (spent in this save: the box alone, then they go).
void PkArriveTalk(int64_t ms, int slot, float distCm) {
    g_r.gokuSlot = slot;
    g_r.pkGokuPending = -1;
    g_r.steps.clear();
    g_r.next = 0;
    if (PkMay(N::kPkSceneGoku)) {
        g_r.steps = PkSteps(N::kPkSceneGoku, slot, -1, kPkGokuBoxLine);
        PkMark(N::kPkSceneGoku);
    }
    g_r.talkBuilt = true;
    SetPhase(kPhTalk);
    g_r.talkSince = ms;
    g_r.nextLineAt = std::max(ms + kLineGapMs, g_r.waitLineEnd + kLineGapMs);
    UE_LOGI("vegeta_drop: slot %d came to Piccolo + Krillin (%.1f m) after %.0f s -- PK_SUB_GOKU_D10, %zu line(s)", slot,
            distCm / 100.f, static_cast<double>(ms - g_r.waitStart) / 1000.0, g_r.steps.size());
}

// Nobody came by the wait's end: PK_SUB_DELIVERY (spent: the box alone), then they go.
void PkDeliver(int64_t ms) {
    g_r.gokuSlot = -1;
    g_r.steps.clear();
    g_r.next = 0;
    if (PkMay(N::kPkSceneDelivery)) {
        g_r.steps = PkSteps(N::kPkSceneDelivery, -1, -1, kPkDeliveryBoxLine);
        PkMark(N::kPkSceneDelivery);
    }
    g_r.talkBuilt = true;
    SetPhase(kPhTalk);
    g_r.talkSince = ms;
    g_r.nextLineAt = std::max(ms + kLineGapMs, g_r.waitLineEnd + kLineGapMs);
    UE_LOGI("vegeta_drop: no Goku came to Piccolo + Krillin in %.0f s -- PK_SUB_DELIVERY, %zu line(s)",
            static_cast<double>(ms - g_r.waitStart) / 1000.0, g_r.steps.size());
}

void PkWaitTick(int64_t ms) {
    const int64_t now = NowMs();
    if (now >= g_r.nextArriveCheck) {
        g_r.nextArriveCheck = now + kArriveCheckMs;
        const std::vector<Player> gokus = LiveGokus();
        const Player* nearest = nullptr;
        float nd = 1e30f;
        for (const Player& p : gokus) {
            const float d = Dist2D(p.at, g_c.pos);
            if (d < nd) { nd = d; nearest = &p; }
        }
        if (nearest) g_r.gokuSlot = nearest->slot;   // they face the nearest Goku
        if (nearest && nd <= kGokuArriveCm && std::fabs(nearest->at.z - g_c.pos.z) <= kGokuArriveDzCm) {
            if (g_r.meetSlot < 0 && ms >= g_r.waitLineEnd) {
                PkArriveTalk(ms, nearest->slot, nd);
                return;
            }
            if (g_r.pkGokuPending < 0)
                UE_LOGI("vegeta_drop: a Goku (slot %d) came mid-%s -- his talk once it is said", nearest->slot,
                        g_r.meetSlot >= 0 ? "meet" : "line");
            g_r.pkGokuPending = nearest->slot;
        }
        if (g_r.pkGokuPending < 0) PkMaybeStartMeet(ms);
    }
    if (float my = 0.f; MeetFaceYaw(my)) g_c.yaw = my;
    else g_c.yaw = WaitFaceYaw();
    PkTalkDone(ms);
    if (PkTickMeet(ms)) return;
    if (g_r.pkGokuPending >= 0) {
        if (ms < g_r.waitLineEnd + kLineGapMs) return;
        Pt at{};
        if (BodyAt(g_r.pkGokuPending, at)) PkArriveTalk(ms, g_r.pkGokuPending, Dist2D(at, g_c.pos));
        else g_r.pkGokuPending = -1;
        return;
    }
    // PK_ARRIVE: line k at a third of the wait each (the meets pause the wait's clock), never over a line.
    if (g_r.pkArriveOn && g_r.pkArriveSaid < kPkArriveLines) {
        const int k = g_r.pkArriveSaid + 1;
        const int64_t due = g_r.waitStart + static_cast<int64_t>(k - 1) * g_r.waitLen / kPkArriveLines;
        if (ms >= due && ms >= g_r.waitLineEnd + kWaitLineGapMs && ms >= g_r.lineEndAt + kLineGapMs) {
            const uint8_t sc = PkSc(N::kPkSceneArrive);
            const int sp = PkSpeaker(RoleOf(sc, 0, k), -1, -1);
            g_r.pkArriveSaid = k;
            if (k == 1) PkMark(N::kPkSceneArrive);
            if (sp >= 0) g_r.waitLineEnd = ms + PkLine(Step{sc, static_cast<uint8_t>(k), static_cast<uint8_t>(sp), false}, ms);
        }
        return;
    }
    if (ms >= std::max(g_r.waitStart + g_r.waitLen, g_r.waitLineEnd + kWaitLineGapMs)) PkDeliver(ms);
}

void PkTalkTick(int64_t ms) {
    g_c.yaw = FaceYaw();
    if (g_r.boxAt != 0 && ms >= g_r.boxAt && !g_r.boxDone) {
        g_r.boxDone = true;
        g_r.boxAt = 0;
        HostThrowBox(kThrowGentle);   // to the Goku who came (else set down at the pad)
    }
    PkTalkDone(ms);
    if (g_r.next < g_r.steps.size()) {
        if (ms < g_r.nextLineAt) return;
        const Step st = g_r.steps[g_r.next++];
        Pt at{};
        if (!IsVisitorSpeaker(st.speaker) && !BodyAt(st.speaker, at)) {   // the Goku left: his line is skipped
            UE_LOGI("vegeta_drop: %s line %u skipped -- slot %u is not here", SceneId(st.scene, 0).c_str(),
                    static_cast<unsigned>(st.order), static_cast<unsigned>(st.speaker));
            return;
        }
        const int len = PkLine(st, ms);
        g_r.nextLineAt = ms + len + kLineGapMs;
        if (st.box && !g_r.boxDone && g_r.boxAt == 0) PkHand(ms);
        if (g_r.next >= g_r.steps.size()) g_r.talkEndAt = g_r.nextLineAt;
        return;
    }
    // All said (or none): the box if it never went down, then a moment and they go.
    if (!g_r.boxDone && g_r.boxAt == 0) {
        PkHand(ms);
        g_r.talkEndAt = std::max(g_r.talkEndAt, ms + ClipMs(kKindKrillin, kHand));
        return;
    }
    if (g_r.boxAt != 0 || g_r.clipBackAt != 0) return;
    if (ms >= std::max({g_r.talkEndAt, g_r.nextLineAt, g_r.lineEndAt + kLineGapMs}) + kAfterMs) {
        SetPhase(kPhFloatUp);
        g_r.upFrom = g_c.pos;
        SetClip(kFloatUp, true);
    }
}

// ---- Krillin as his own visitor (HOST; Kam 12-11: "they should be 2 diff entities", "Krillin is clipping") ----

// The walkable ground under `p` near `refZ` (a short trace from 1.5 m over it: a roof or an overhang over the spot is
// not his ground).
bool KrillinGround(const Pt& p, float refZ, float& z) {
    void* ctx = coop::players::Registry::Get().Local();
    if (!ctx || !R::IsLive(ctx)) return false;
    const ue_wrap::FVector a{p.x, p.y, refZ + 150.f}, b{p.x, p.y, refZ - 300.f};
    void* bodies[coop::players::kMaxPeers];
    const int nBodies = coop::players::Registry::Get().LiveBodies(bodies, coop::players::kMaxPeers);
    const uint8_t statDyn[] = {0, 1};
    ue_wrap::trace::Hit h;
    if (!ue_wrap::trace::LineHitForObjects(ctx, a, b, statDyn, 2, bodies, nBodies, &h) || !h.blocked ||
        !std::isfinite(h.point.Z) || h.normal.Z < kWalkableNormalZ)
        return false;
    z = h.point.Z;
    return true;
}

// A line between two points is clear of level geometry and props (-1, could not trace: taken as clear).
bool LineClear(const Pt& a, const Pt& b) {
    void* ctx = coop::players::Registry::Get().Local();
    if (!ctx || !R::IsLive(ctx)) return true;
    return ue_wrap::trace::LineBlockedStatDyn(ctx, ue_wrap::FVector{a.x, a.y, a.z}, ue_wrap::FVector{b.x, b.y, b.z}) != 1;
}

// His own spot beside Piccolo landing at `land` facing `yaw`: his own ground (within kPkSpotDzCm of Piccolo's), nothing
// between them at knee and chest height, room over his head. The right side first, then the left, closer, behind.
Pt PlanKrillinSpot(const Pt& land, float yaw) {
    const float r = yaw * 3.14159265f / 180.f;
    const float fx = std::cos(r), fy = std::sin(r), rx = -fy, ry = fx;
    const float tall = kKindHeightCm[kKindKrillin] * kKindScale[kKindKrillin];
    struct Off { float side, back; };
    const Off offs[] = {{kPkSideCm, kPkBackCm}, {-kPkSideCm, kPkBackCm}, {130.f, 90.f}, {-130.f, 90.f}, {0.f, 170.f}};
    Pt firstGround{};
    bool haveFirst = false;
    for (const Off& o : offs) {
        Pt p{land.x + rx * o.side - fx * o.back, land.y + ry * o.side - fy * o.back, land.z};
        float gz = 0.f;
        if (!KrillinGround(p, land.z, gz) || std::fabs(gz - land.z) > kPkSpotDzCm) continue;
        p.z = gz;
        if (!haveFirst) { firstGround = p; haveFirst = true; }
        bool clear = true;
        for (float h : {45.f, 0.75f * tall}) {   // knee, chest: from Piccolo's middle to a little past his
            const float dx = p.x - land.x, dy = p.y - land.y, dl = std::max(1.f, std::sqrt(dx * dx + dy * dy));
            const Pt past{p.x + dx / dl * 40.f, p.y + dy / dl * 40.f, p.z + h};
            if (!LineClear(Pt{land.x, land.y, land.z + h}, past)) clear = false;
        }
        if (clear && !LineClear(Pt{p.x, p.y, p.z + 30.f}, Pt{p.x, p.y, p.z + tall + 10.f})) clear = false;
        if (!clear) continue;
        UE_LOGI("vegeta_drop: Krillin's own spot (%.0f, %.0f, %.0f): side %.0f back %.0f, ground %+.0f cm from Piccolo's",
                p.x, p.y, p.z, o.side, o.back, gz - land.z);
        return p;
    }
    if (haveFirst) {
        UE_LOGW("vegeta_drop: no clear spot beside Piccolo -- Krillin on his own ground at (%.0f, %.0f, %.0f)",
                firstGround.x, firstGround.y, firstGround.z);
        return firstGround;
    }
    UE_LOGW("vegeta_drop: no ground found beside Piccolo -- Krillin at Piccolo's height");
    return KrillinAt(land, yaw);
}

// The way Krillin faces once down: the Goku in the talk, the player met, else the nearest player within 30 m, else
// Piccolo's way.
float KrillinFaceYaw() {
    const Pt& me = g_c.k2Pos;
    Pt at{};
    if (g_c.phase == kPhTalk && g_r.gokuSlot >= 0 && BodyAt(g_r.gokuSlot, at) && Dist2D(me, at) > 30.f)
        return YawTo(me, at);
    if (g_r.meetSlot >= 0 && BodyAt(g_r.meetSlot, at) && Dist2D(me, at) > 30.f) return YawTo(me, at);
    void* bodies[coop::players::kMaxPeers];
    const int n = coop::players::Registry::Get().LiveBodies(bodies, coop::players::kMaxPeers);
    float best = 3000.f;
    bool found = false;
    for (int i = 0; i < n; ++i) {
        if (!bodies[i] || !R::IsLive(bodies[i])) continue;
        const Pt b = PlaceOf(bodies[i]);
        const float d = Dist2D(me, b);
        if (d > 30.f && d < best) { best = d; at = b; found = true; }
    }
    return found ? YawTo(me, at) : g_c.yaw;
}

// Turns `yaw` toward `want` at kPkTurnDegS.
float TurnToward(float yaw, float want, int64_t dtMs) {
    const float d = std::fmod(want - yaw + 540.f, 360.f) - 180.f;
    const float step = kPkTurnDegS * static_cast<float>(dtMs) / 1000.f;
    return yaw + std::clamp(d, -step, step);
}

// At the top of the descent: his spot is planned once (Piccolo's landing spot and the way he will face there).
void AnchorKrillin() {
    if (!g_c.pk || g_r.k2Anchored) return;
    g_r.k2From = g_c.k2Pos;
    g_r.k2Land = PlanKrillinSpot(g_r.land, WaitFaceYaw());
    g_r.k2Anchored = true;
}

// HOST, every tick of the PK visit: Krillin's own feet and facing. In flight in he keeps Piccolo's frame; from the
// descent on his place is his own (his spot, then risen and flown off by Piccolo's own travel, never turned with him).
void HostKrillin(int64_t dtMs) {
    if (!g_c.pk) return;
    const int64_t inPhase = EventMs() - g_r.phaseAt;
    if (!g_r.k2Anchored) {
        g_c.k2Pos = KrillinAt(g_c.pos, g_c.yaw);
        g_c.k2Yaw = TurnToward(g_c.k2Yaw, g_c.yaw, dtMs * 3);
        return;
    }
    switch (g_c.phase) {
    case kPhDescend: {
        const float t = Smooth(std::min(1.f, static_cast<float>(inPhase) / static_cast<float>(kDescendMs)));
        g_c.k2Pos = Pt{g_r.k2From.x + (g_r.k2Land.x - g_r.k2From.x) * t, g_r.k2From.y + (g_r.k2Land.y - g_r.k2From.y) * t,
                       g_r.k2From.z + (g_r.k2Land.z - g_r.k2From.z) * t};
        g_c.k2Yaw = TurnToward(g_c.k2Yaw, KrillinFaceYaw(), dtMs);
        break;
    }
    case kPhFlyOut:   // alongside, as far from Piccolo as he stood
        g_c.k2Pos = Pt{g_c.pos.x + g_r.k2Land.x - g_r.land.x, g_c.pos.y + g_r.k2Land.y - g_r.land.y,
                       g_c.pos.z + g_r.k2Land.z - g_r.land.z};
        g_c.k2Yaw = TurnToward(g_c.k2Yaw, g_c.yaw, dtMs);
        break;
    case kPhFloatUp:
        g_c.k2Pos = Pt{g_r.k2Land.x + g_c.pos.x - g_r.land.x, g_r.k2Land.y + g_c.pos.y - g_r.land.y,
                       g_r.k2Land.z + g_c.pos.z - g_r.land.z};
        break;
    default:   // down (the wait, the talk): his own spot, his own facing
        g_c.k2Pos = g_r.k2Land;
        g_c.k2Yaw = TurnToward(g_c.k2Yaw, KrillinFaceYaw(), dtMs);
        break;
    }
}

void HostRun(int64_t dtMs) {
    const int64_t ms = EventMs();
    const int64_t inPhase = ms - g_r.phaseAt;
    // The PK visit's Goku talk alone is ~2.5 min (24 lines) after up to 2 min of wait and its meets: 3 min more.
    const int64_t maxVisitMs = g_c.pk ? kMaxVisitMs + 3 * 60 * 1000 : kMaxVisitMs;
    if (ms > maxVisitMs && (g_c.phase < kPhFloatUp || g_c.phase == kPhWait || g_c.phase == kPhAngry)) {
        UE_LOGW("vegeta_drop: the visit ran past %lld s -- he leaves", static_cast<long long>(maxVisitMs / 1000));
        KeepFirstIfSaid();
        SetPhase(kPhFloatUp);
        g_r.upFrom = g_c.pos;
        SetClip(kFloatUp, true);
    }
    CellCame(ms);   // Cell wins: VEG_EDGE 7 and he is off (the PK visit: they go, no line)
    if (!g_c.pk && (g_c.phase == kPhWait || g_c.phase == kPhTalk)) {
        if (const int64_t now = NowMs(); now >= g_r.nextEdgeCheck) {
            g_r.nextEdgeCheck = now + kEdgeCheckMs;
            WatchBox(ms);
            if (g_c.phase == kPhTalk) GokuWalkedOff(ms);
        }
    }
    switch (g_c.phase) {
    case kPhFlyIn: {
        const float d = Dist3D(g_c.pos, g_r.hover);
        const float step = kFlySpeed * static_cast<float>(dtMs) / 1000.f;
        if (d <= std::max(step, 5.f)) {
            g_c.pos = g_r.hover;
            AnchorKrillin();   // the PK visit: Krillin's own spot, fixed from here on
            SetPhase(kPhDescend);
            SetClip(kFloatDown, true);
            break;
        }
        const float k = step / d;
        if (Dist2D(g_c.pos, g_r.hover) > 30.f) g_c.yaw = YawTo(g_c.pos, g_r.hover);
        g_c.pos.x += (g_r.hover.x - g_c.pos.x) * k;
        g_c.pos.y += (g_r.hover.y - g_c.pos.y) * k;
        g_c.pos.z += (g_r.hover.z - g_c.pos.z) * k;
        break;
    }
    case kPhDescend: {
        const float t = static_cast<float>(inPhase) / static_cast<float>(kDescendMs);
        g_c.pos.z = g_r.hover.z + (g_r.land.z - g_r.hover.z) * Smooth(t);
        g_c.yaw = WaitFaceYaw();
        if (t >= 1.f) {
            g_c.pos = g_r.land;
            SetPhase(kPhWait);
            SetClip(kStandV01Loop);   // the box in his hand, the stand he holds it in
            g_r.waitStart = ms + kSettleMs;
            g_r.waitLen = g_r.forceNoShow ? kTestWaitMs : kWaitMs;
            g_r.waitSlotMs = std::max<int64_t>(1, g_r.waitLen / (kWaitLastLine - 1));
            g_r.nextLineAt = g_r.waitStart;
            HV::WorldWarm(kGokuSfx);
            if (g_c.pk) {
                g_r.pkArriveOn = PkMay(N::kPkSceneArrive);
                g_r.nextLineAt = 0;
            }
        }
        break;
    }
    case kPhWait: {
        if (g_c.pk) {
            PkWaitTick(ms);
            break;
        }
        const int64_t now = NowMs();
        if (now >= g_r.nextArriveCheck) {
            g_r.nextArriveCheck = now + kArriveCheckMs;
            const std::vector<Player> gokus = LiveGokus();
            const Player* nearest = nullptr;
            float nd = 1e30f;
            for (const Player& p : gokus) {
                const float d = Dist2D(p.at, g_c.pos);
                if (d < nd) { nd = d; nearest = &p; }
            }
            if (nearest) g_r.gokuSlot = nearest->slot;   // he shouts at the nearest Goku
            if (nearest && !g_r.forceNoShow && nd <= kGokuArriveCm &&
                std::fabs(nearest->at.z - g_c.pos.z) <= kGokuArriveDzCm) {
                ArriveTalk(ms, nearest->slot, nd);
                break;
            }
            MaybeStartMeet(ms);   // a non-Goku player came up to him
        }
        if (float my = 0.f; MeetFaceYaw(my)) g_c.yaw = my;
        else g_c.yaw = WaitFaceYaw();
        if (g_r.clipBackAt != 0 && ms >= g_r.clipBackAt) {
            g_r.clipBackAt = 0;
            SetClip(kStandV01Loop, true);
        }
        if (g_r.clipBackAt == 0 && g_r.vegetaTalking && ms >= g_r.talkUntil) {
            g_r.vegetaTalking = false;
            if (g_c.clip == kTalkLoop) SetClip(kStandV01Loop, true);
        }
        if (EdgeTick(ms, g_r.waitLineEnd + kLineGapMs)) {   // struck, or the Goku walked off: his edge line first
            g_r.waitLineEnd = g_r.lineEndAt;
            g_r.nextLineAt = std::max(g_r.nextLineAt, g_r.lineEndAt + kWaitLineGapMs);
            break;
        }
        if (TickMeet(ms)) break;   // the meet runs: no wait line, no no-show, the wait's clock paused
        if (g_r.waitSaid < kWaitLastLine) {
            if (ms < g_r.nextLineAt) break;
            int order = 1;
            if (g_r.waitSaid > 0) {
                order = 1 + static_cast<int>((ms - g_r.waitStart) / g_r.waitSlotMs);   // the slot's line: skips keep the time
                if (ms - g_r.waitStart >= g_r.waitLen) order = kWaitLastLine;       // the time is up: the last chance
                order = std::clamp(order, g_r.waitSaid + 1, kWaitLastLine);
            }
            WaitLine(ms, order);
            break;
        }
        if (ms >= std::max(g_r.waitStart + g_r.waitLen, g_r.waitLineEnd + kWaitLineGapMs)) {
            UE_LOGI("vegeta_drop: no Goku came in %.0f s -- he throws the box and blasts the ground",
                    static_cast<double>(ms - g_r.waitStart) / 1000.0);
            SetPhase(kPhAngry);
            g_r.angryStep = 0;
            g_r.angryAt = ms;
            const int pair = NotLast(kAngryPairs, g_lastAngry);
            if (g_r.persist) g_lastAngry = pair;
            if (pair == 0) {
                g_r.angryScene = N::kVegSceneWait;
                g_r.angryThrow = kWaitThrowLine;
                g_r.angryBlast = kWaitBlastLine;
            } else {
                g_r.angryScene = N::kVegSceneAngry;
                g_r.angryThrow = static_cast<uint8_t>(pair * 2 - 1);
                g_r.angryBlast = static_cast<uint8_t>(pair * 2);
            }
            StorePicks();
            UE_LOGI("vegeta_drop: the no-show lines -- %s %u / %u", kSceneIds[g_r.angryScene],
                    static_cast<unsigned>(g_r.angryThrow), static_cast<unsigned>(g_r.angryBlast));
        }
        break;
    }
    case kPhAngry: {
        if (g_r.boxAt != 0 && ms >= g_r.boxAt && !g_r.boxDone) {
            g_r.boxDone = true;
            g_r.boxAt = 0;
            HostThrowBox(kThrowHard);
        }
        if (g_r.clipBackAt != 0 && ms >= g_r.clipBackAt) {
            g_r.clipBackAt = 0;
            SetClip(kStandV01Loop, true);
        }
        if (g_r.handAt != 0 && ms >= g_r.handAt) {   // the arm out for the shot, its release on the shot
            g_r.handAt = 0;
            SetClip(kHand, true);
            g_r.clipBackAt = ms + static_cast<int64_t>(kClipDefs[kHand].seconds * 1000.f);
        }
        if (g_r.angryStep < 2) g_c.yaw = YawTo(g_c.pos, g_r.bay);   // at the pad he throws at
        else if (Dist2D(g_c.pos, g_r.impact) > 30.f) g_c.yaw = YawTo(g_c.pos, g_r.impact);   // turned round to the shot
        if (ms < g_r.angryAt) break;
        if (g_r.angryStep == 0) {   // the throw line and the throw, hard, at the pad
            const int len = HostLine(Step{g_r.angryScene, g_r.angryThrow, N::kVegSpeakerVegeta, true});
            SetClip(kHand, true);
            g_r.clipBackAt = ms + static_cast<int64_t>(kClipDefs[kHand].seconds * 1000.f);
            g_r.boxAt = ms + kBoxAtMs;
            g_r.angryStep = 1;
            g_r.angryAt = std::max(ms + len, g_r.clipBackAt) + kAngryGapMs;
        } else if (g_r.angryStep == 1) {   // the blast line: he turns round, charges, and fires late in the line
            g_r.impactSafe = PickImpact(g_r.impact);
            g_c.yaw = YawTo(g_c.pos, g_r.impact);
            const int len = HostLine(Step{g_r.angryScene, g_r.angryBlast, N::kVegSpeakerVegeta, false});
            SetClip(kTaunt, true);
            g_r.clipBackAt = 0;
            const int64_t fire = ms + std::clamp<int64_t>(len - 600, 1500, 6000);
            g_r.handAt = std::max(ms + 1, fire - kBoxAtMs);
            g_r.angryStep = 2;
            g_r.angryAt = fire;
            UE_LOGI("vegeta_drop: the blast will land at (%.0f, %.0f, %.0f), %.0f m from him -- %s", g_r.impact.x,
                    g_r.impact.y, g_r.impact.z, Dist2D(g_r.impact, g_c.pos) / 100.f,
                    g_r.impactSafe ? "clear of the players, the pad and the base" : "NO CLEAR SPOT: the look alone");
        } else if (g_r.angryStep == 2) {   // the shot
            HostFire();
            g_r.angryStep = 3;
            g_r.angryAt = ms + (g_ball.arriveAt - g_ball.startAt) + kLeaveAfterBlastMs;
        } else {   // he flies off, angry
            SetPhase(kPhFloatUp);
            g_r.upFrom = g_c.pos;
            SetClip(kFloatUp, true);
        }
        break;
    }
    case kPhTalk: {
        if (g_c.pk) {
            PkTalkTick(ms);
            break;
        }
        g_c.yaw = FaceYaw();
        if (g_r.boxAt != 0 && ms >= g_r.boxAt && !g_r.boxDone) {
            g_r.boxDone = true;
            g_r.boxAt = 0;
            HostThrowBox(kThrowGentle);
        }
        if (g_r.clipBackAt != 0 && ms >= g_r.clipBackAt) {
            g_r.clipBackAt = 0;
            const bool talking = g_r.vegetaTalking && ms < g_r.talkUntil;
            SetClip(talking ? kTalkLoop : kStandV01Loop, true);
        }
        if (g_r.clipBackAt == 0 && g_r.vegetaTalking && ms >= g_r.talkUntil) {
            g_r.vegetaTalking = false;
            SetClip(kStandV01Loop);
        }
        if (EdgeTick(ms, g_r.nextLineAt)) {   // the box taken, struck, the Goku walked off: his edge line between
            g_r.nextLineAt = g_r.lineEndAt + kLineGapMs;
            g_r.talkEndAt = std::max(g_r.talkEndAt, g_r.nextLineAt);
            break;
        }
        if (g_r.next < g_r.steps.size()) {
            if (ms < g_r.nextLineAt) break;
            const Step st = g_r.steps[g_r.next++];
            const bool vegeta = st.speaker == N::kVegSpeakerVegeta;
            Pt gokuAt{};
            if (!vegeta && !BodyAt(st.speaker, gokuAt)) {   // the Goku left: his line is skipped
                UE_LOGI("vegeta_drop: %s line %u skipped -- the Goku (slot %u) is not here", kSceneIds[st.scene],
                        static_cast<unsigned>(st.order), static_cast<unsigned>(st.speaker));
                break;
            }
            const int len = HostLine(st);
            g_r.nextLineAt = ms + len + kLineGapMs;
            if (vegeta) {
                g_r.vegetaTalking = true;
                g_r.talkUntil = ms + len;
            }
            if (st.box && !g_r.boxDone) {
                SetClip(kHand, true);
                g_r.clipBackAt = ms + static_cast<int64_t>(kClipDefs[kHand].seconds * 1000.f);
                g_r.boxAt = ms + kBoxAtMs;
            } else if (g_r.clipBackAt == 0) {
                SetClip(vegeta ? kTalkLoop : kStandV01Loop, true);
            }
            if (g_r.next >= g_r.steps.size()) g_r.talkEndAt = g_r.nextLineAt;
            break;
        }
        // No lines (or all said): the box if it never went down, then he waits a moment and goes.
        if (!g_r.boxDone && g_r.boxAt == 0) {
            SetClip(kHand, true);
            g_r.clipBackAt = ms + static_cast<int64_t>(kClipDefs[kHand].seconds * 1000.f);
            g_r.boxAt = ms + kBoxAtMs;
            if (g_r.talkEndAt < ms) g_r.talkEndAt = ms + static_cast<int64_t>(kClipDefs[kHand].seconds * 1000.f);
            break;
        }
        if (g_r.boxAt != 0 || g_r.clipBackAt != 0 || !g_r.edgeQ.empty()) break;
        if (ms >= std::max({g_r.talkEndAt, g_r.nextLineAt, g_r.lineEndAt + kLineGapMs}) + kAfterMs) {
            KeepFirstIfSaid();
            SetPhase(kPhFloatUp);
            g_r.upFrom = g_c.pos;
            SetClip(kFloatUp, true);
        }
        break;
    }
    case kPhFloatUp: {
        const float t = static_cast<float>(inPhase) / static_cast<float>(kFloatUpMs);
        g_c.pos.z = g_r.upFrom.z + kFloatUpCm * Smooth(t);
        if (t >= 1.f) {
            g_r.upFrom = g_c.pos;
            g_c.yaw = YawTo(g_c.pos, Pt{g_c.pos.x + g_r.awayX, g_c.pos.y + g_r.awayY, g_c.pos.z});
            SetPhase(kPhFlyOut);
            SetClip(kFlyLoop, true);
        }
        break;
    }
    case kPhFlyOut: {
        const float t = std::min(1.f, static_cast<float>(inPhase) / static_cast<float>(kFlyOutMs));
        const float e = t * t;
        g_c.pos = Pt{g_r.upFrom.x + g_r.awayX * kFlyOutAwayCm * e, g_r.upFrom.y + g_r.awayY * kFlyOutAwayCm * e,
                     g_r.upFrom.z + kFlyOutUpCm * e};
        if (t >= 1.f) HostEnd("he flew off");
        break;
    }
    default:
        break;
    }
    if (g_c.active) HostKrillin(dtMs);
}

// ---- the trigger (host) ----

void PollTest() {
    if (g_testEnv < 0) {
        char* v = nullptr;
        size_t n = 0;
        g_testEnv = (_dupenv_s(&v, &n, "VOTVCOOP_VEGETA_TEST") == 0 && v && v[0] >= '1' && v[0] <= '3')
                        ? (v[0] - '0') : 0;
        std::free(v);
        if (g_testEnv)
            UE_LOGI("vegeta_drop: VOTVCOOP_VEGETA_TEST=%d -- he comes once a Goku is in the session (%s)", g_testEnv,
                    g_testEnv == 2   ? "the later-visit scene"
                    : g_testEnv == 3 ? "nobody counts as coming: the 20 s wait, the throw and the blast"
                                     : "the save's scene");
    }
    if (!g_testEnv || !g_worldIn || g_testDone || coop::jack_calls::HostCallBusy()) return;
    const std::vector<Player> gokus = LiveGokus();   // first: DroneBay walks every object
    if (gokus.empty()) return;
    const Pt bay = DroneBay();
    const Player* best = &gokus[0];
    for (const Player& p : gokus)
        if (Dist2D(p.at, bay) < Dist2D(best->at, bay)) best = &p;
    g_testDone = true;
    const uint8_t scene = g_testEnv == 2 || g_visits > 0 ? N::kVegSceneDrop : N::kVegSceneFirst;
    HostStart(*best, scene, "VOTVCOOP_VEGETA_TEST", false);
    g_r.forceNoShow = g_testEnv == 3;
}

// VOTVCOOP_PK_TEST=1: the substitute's visit ~20 s after each world load, a Goku in the session or not (nothing kept).
void PollPkTest(int64_t now) {
    if (g_pkTestEnv < 0) {
        char* v = nullptr;
        size_t n = 0;
        g_pkTestEnv = (_dupenv_s(&v, &n, "VOTVCOOP_PK_TEST") == 0 && v && v[0] == '1') ? 1 : 0;
        std::free(v);
        if (g_pkTestEnv)
            UE_LOGI("vegeta_drop: VOTVCOOP_PK_TEST=1 -- Piccolo + Krillin come ~%lld s after each world load",
                    static_cast<long long>(kPkTestDelayMs / 1000));
    }
    if (!g_pkTestEnv || !g_worldIn || g_pkTestDone || now < g_pkTestAt || coop::jack_calls::HostCallBusy()) return;
    g_pkTestDone = true;
    const std::vector<Player> gokus = LiveGokus();
    const Pt bay = DroneBay();
    Player none{-1, false, nullptr, bay};
    const Player* best = gokus.empty() ? &none : &gokus[0];
    for (const Player& p : gokus)
        if (Dist2D(p.at, bay) < Dist2D(best->at, bay)) best = &p;
    HostStart(*best, N::kVegSceneDrop, "VOTVCOOP_PK_TEST", false, true);
}

void PollWeek() {
    // Update 7 stability: Teto's and Yamcha's visits are stories too (their lines and story priority would overlap his).
    if (!g_worldIn || !RowOn() || coop::perfect_cell::Active() || coop::majin_buu::Active() ||
        coop::teto_visit::Active() || coop::yamcha_visit::Active() ||
        coop::jack_calls::HostCallBusy())   // Kam 12-12: a Jack call rings or runs -- the visit (or PK's) comes after it
        return;
    int hour = -1;
    const int day = ReadDay(&hour);
    if (day < 0 || hour < 0) return;
    const int week = day / 7;
    // Every kVisitEveryDays days (Kam 12-11: lunch, every 5 days): the day gap from the last visit; a line saved before
    // the day was kept falls back to the old once-a-week rule. He comes from 12:00 until 13:59 once a Goku is in the
    // session; none by then: still due, so the next day's 12:00 window (the gap counts from the last visit).
    const bool due = g_lastDay >= 0 ? day - g_lastDay >= kVisitEveryDays : week != g_firedWeek;
    if (!due || hour < kDayHourFrom || hour >= kDayHourTo) return;
    const std::vector<Player> gokus = LiveGokus();   // first: DroneBay walks every object
    if (gokus.empty()) return;
    // Any Goku in the session will do (he waits at the pad and shouts for him); the nearest to the pad is the one named.
    const Pt bay = DroneBay();
    const Player* best = &gokus[0];
    for (const Player& p : gokus)
        if (Dist2D(p.at, bay) < Dist2D(best->at, bay)) best = &p;
    g_firedWeek = week;
    g_lastDay = day;
    // The substitute (Kam 12-11): his second visit of the save (the day-10 lunch when nothing slipped) is Piccolo +
    // Krillin's. Vegeta's count is not moved (his next visit is his 2nd: VEG_DROP, the 2nd throw's force, his bags);
    // 'p1' in the week file keeps it from coming again, and the day gap counts from it.
    if (g_visits == 1 && !g_pkDone) {
        g_pkDone = true;
        char pwhy[80];
        std::snprintf(pwhy, sizeof(pwhy), "lunch, day %d (%02d:00): Vegeta's 2nd visit, the substitute", day, hour);
        HostStart(*best, N::kVegSceneDrop, pwhy, true, true);
        StoreSaveState();
        return;
    }
    const uint8_t scene = g_visits > 0 ? N::kVegSceneDrop : N::kVegSceneFirst;
    char why[64];
    std::snprintf(why, sizeof(why), "lunch, day %d (%02d:00, every %d days)", day, hour, kVisitEveryDays);
    HostStart(*best, scene, why, true);   // BuildSteps marks the line it picked
    if (scene == N::kVegSceneFirst) {
        g_r.keepFirst = true;             // KeepFirstIfSaid counts and saves it once the talk is done
        return;
    }
    ++g_visits;
    StoreSaveState();
}

// ---- the Cell secret (Kam 12-11 "if Goku kills Cell before Day 100 ... not to tell Vegeta he killed him before the
// cell games, he would be reaaalllyy angry") ----
// HOST: perfect_cell's StartDie (a Super Saiyan Goku beat him, game day < 100) arms it. Once Cell's visit is over and
// no story event runs (hero_voice's story priority clear) for kSecretQuietMs, the Goku who beat him (else the live
// Goku nearest where Cell fell) says CELL_SECRET 1+2 (the save's first telling) or 3+4, then each of Jack, Miku and
// Link in the session (the first live one of that skin family, nearest the Goku) answers once from CELL_SECRET_REPLY
// (1 Jack, 2 Miku, 3 Link), every line at its speaker's body through PlayLine (chatter.tsv row + clip, else the
// built-in subtitle). Every peer hears it from the line cue (kVegOpSecret: scene + order + speaker, no visit). The
// tellings are counted in the week file ('c'). The sequence is a story event of its own ("cell_secret").
constexpr int64_t kSecretQuietMs = 3000;
constexpr int64_t kSecretGokuGapMs = kLineGapMs;
constexpr int64_t kSecretReplyGapMs = 500;
constexpr int64_t kSecretMaxWaitMs = 10 * 60 * 1000;   // armed and never quiet this long: dropped
constexpr int64_t kSecretStoryTailMs = 1500;           // a client keeps the story key on this long past a line

struct Secret {
    bool armed = false;
    bool running = false;
    int gokuSlot = -1;
    Pt fell{};
    int64_t armedAt = 0, quietSince = 0;
    std::vector<Step> steps;
    size_t next = 0;
    int64_t nextAt = 0, endAt = 0;
};
Secret g_secret;
int64_t g_secretClientUntil = 0;   // CLIENT: the story key stays on until this (NowMs)

N::VegetaEventPayload SecretCue(const Step& st) {
    N::VegetaEventPayload p{};
    p.op = N::kVegOpSecret;
    p.scene = st.scene;
    p.order = st.order;
    p.speaker = st.speaker;
    return p;
}

// HOST: the lines, or false when no Goku is here to say them.
bool BuildSecret() {
    const std::vector<Player> gokus = LiveGokus();
    const Player* goku = nullptr;
    for (const Player& g : gokus)
        if (g.slot == g_secret.gokuSlot) goku = &g;
    if (!goku) {
        float best = 0.f;
        for (const Player& g : gokus) {
            const float d = Dist3D(g.at, g_secret.fell);
            if (!goku || d < best) { goku = &g; best = d; }
        }
    }
    if (!goku) return false;
    const uint8_t gs = static_cast<uint8_t>(goku->slot);
    const bool first = g_cellSecrets == 0;
    g_secret.steps.clear();
    g_secret.steps.push_back({N::kVegSceneCellSecret, static_cast<uint8_t>(first ? 1 : 3), gs, false});
    g_secret.steps.push_back({N::kVegSceneCellSecret, static_cast<uint8_t>(first ? 2 : 4), gs, false});
    const std::vector<Other> others = LiveOthers();
    const uint8_t heroes[3] = {N::kVegSceneMeetJack, N::kVegSceneMeetMiku, N::kVegSceneMeetLink};
    for (int h = 0; h < 3; ++h) {
        const Other* pick = nullptr;
        float best = 0.f;
        for (const Other& o : others) {
            if (MeetSceneOf(o.skin) != heroes[h]) continue;
            const float d = Dist3D(o.at, goku->at);
            if (!pick || d < best) { pick = &o; best = d; }
        }
        if (pick)
            g_secret.steps.push_back(
                {N::kVegSceneCellSecretReply, static_cast<uint8_t>(h + 1), static_cast<uint8_t>(pick->slot), false});
    }
    UE_LOGI("vegeta_drop: the Cell secret -- Goku slot %d (%s), %s telling, %zu repl%s", goku->slot,
            goku->slot == g_secret.gokuSlot ? "who beat him" : "the nearest", first ? "the first" : "a later",
            g_secret.steps.size() - 2, g_secret.steps.size() - 2 == 1 ? "y" : "ies");
    ++g_cellSecrets;
    StoreSaveState();
    return true;
}

// HOST, every tick.
void SecretTick(int64_t now) {
    if (!g_secret.armed) return;
    if (!coop::players::Registry::Get().Local()) {   // the world went
        g_secret = Secret{};
        return;
    }
    if (!g_secret.running) {
        if (now - g_secret.armedAt > kSecretMaxWaitMs) {
            UE_LOGI("vegeta_drop: the Cell secret -- never quiet in %lld s, dropped",
                    static_cast<long long>(kSecretMaxWaitMs / 1000));
            g_secret = Secret{};
            return;
        }
        if (coop::perfect_cell::Active() || g_c.active || HV::StoryActive() || coop::jack_calls::HostCallBusy()) {
            g_secret.quietSince = 0;
            return;
        }
        if (g_secret.quietSince == 0) g_secret.quietSince = now;
        if (now - g_secret.quietSince < kSecretQuietMs) return;
        if (!BuildSecret()) {
            UE_LOGI("vegeta_drop: the Cell secret -- no live Goku to tell it, dropped");
            g_secret = Secret{};
            return;
        }
        g_secret.running = true;
        g_secret.next = 0;
        g_secret.nextAt = now;
    }
    if (g_secret.next >= g_secret.steps.size()) {
        if (now >= g_secret.endAt) g_secret = Secret{};
        return;
    }
    if (now < g_secret.nextAt) return;
    const Step& st = g_secret.steps[g_secret.next++];
    const int ms = PlayLine(st.scene, 0, st.order, st.speaker);
    Send(SecretCue(st));
    const bool gokuNext = g_secret.next < g_secret.steps.size() &&
                          g_secret.steps[g_secret.next].scene == N::kVegSceneCellSecret;
    g_secret.nextAt = now + ms + (gokuNext ? kSecretGokuGapMs : kSecretReplyGapMs);
    g_secret.endAt = now + ms;
}

}  // namespace

void OnCellBeaten(int gokuSlot, float x, float y, float z) {
    if (!IsHost()) return;
    if (g_secret.armed) return;
    g_secret = Secret{};
    g_secret.armed = true;
    g_secret.gokuSlot = gokuSlot;
    g_secret.fell = Pt{x, y, z};
    g_secret.armedAt = NowMs();
    UE_LOGI("vegeta_drop: the Cell secret armed (Goku slot %d beat Cell before day 100)", gokuSlot);
}

void Install(coop::net::Session* session) { g_session.store(session, std::memory_order_release); }

void Tick() {
    HV::SetStory("vegeta", g_c.active && !g_c.pk);   // hero_voice's story priority: his visit owns the voices while it runs
    HV::SetStory("pk", g_c.active && g_c.pk);        // ...and Piccolo + Krillin's
    auto* s = Sess();
    const int64_t now = NowMs();
    HV::SetStory("cell_secret", s && (g_secret.running || now < g_secretClientUntil));
    if (!s) return;
    const bool host = s->role() == N::Role::Host;
    if (host) SecretTick(now);
    static int64_t s_last = 0;
    const int64_t dt = s_last == 0 ? 0 : std::min<int64_t>(now - s_last, 200);
    s_last = now;
    TrackWorld(now);
    if (host) TickAlarm(now);
    coop::ki_crater::Tick();
    if (host) TickThrownBox();
    if (coop::players::Registry::Get().Local()) TickBall();
    if (host) {
        if (!g_c.active) {
            if (now >= g_nextPoll) {
                g_nextPoll = now + kPollMs;
                PollPkTest(now);
                if (!g_c.active) PollTest();
                if (!g_c.active) PollWeek();
            }
        } else {
            HostRun(dt);
            if (g_c.active && now - g_c.lastPoseAt >= kPoseEveryMs) {
                g_c.lastPoseAt = now;
                Send(PoseNow(N::kVegOpPose));
                SendPose2();
            }
        }
    }
    if (!g_c.active) return;
    static int64_t s_noLocalSince = 0;
    if (!coop::players::Registry::Get().Local()) {
        if (s_noLocalSince == 0) s_noLocalSince = now;
        if (now - s_noLocalSince > 5000) {
            s_noLocalSince = 0;
            if (host) Send(PoseNow(N::kVegOpEnd));
            KillBall();
            EndLocal("the world unloaded");
        }
        return;
    }
    s_noLocalSince = 0;
    if (!ActorLive() && !g_c.spawnTried) SpawnCopy(g_c.pos);
    TickCopy(dt, host);
    TickSounds(dt);
}

namespace {
// CLIENT: a visit's cue -- Vegeta's (VegetaEvent) or, `pk`, Piccolo + Krillin's (StoryEvent, its scene made internal
// and both clips in `clip`).
void ApplyCue(const coop::net::VegetaEventPayload& p, bool pk) {
    const bool placeOk = std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) && std::isfinite(p.yaw) &&
                         std::fabs(p.x) <= 1e7f && std::fabs(p.y) <= 1e7f && std::fabs(p.z) <= 1e7f;
    const uint8_t clip = pk ? static_cast<uint8_t>(p.clip & 0x0F) : p.clip;
    const uint8_t clip2 = pk ? static_cast<uint8_t>(p.clip >> 4) : kStandV01Loop;
    if (!placeOk || clip >= kClips || clip2 >= kClips) return;
    if (g_c.active && g_c.pk != pk) {   // the other visitor's cue: the copy here is stale
        if (p.op == N::kVegOpEnd) return;
        EndLocal("the host's visitor changed");
    }
    const Pt at{p.x, p.y, p.z};
    switch (p.op) {
    case N::kVegOpEnd:
        EndLocal("the host's visit ended");
        return;
    case N::kVegOpBlast:   // x, y, z: the impact; his pose comes on the next pose cue
        if (!g_c.active) return;
        g_c.targetYaw = p.yaw;
        StartBall(at, false, false);
        return;
    case N::kVegOpStart:
    case N::kVegOpPose:
    case N::kVegOpLine:
        break;
    default:
        return;
    }
    if (!g_c.active) {
        if (p.phase == kPhEnded) return;
        BeginLocal(at, p.eventMs, pk);
        g_c.pos = at;
        g_c.yaw = p.yaw;
    } else {
        const int64_t start = NowMs() - static_cast<int64_t>(p.eventMs);
        if (std::llabs(start - g_c.startAt) > 500) g_c.startAt = start;
    }
    if (!ActorLive() && !g_c.spawnTried) SpawnCopy(at);
    g_c.target = at;
    g_c.targetYaw = p.yaw;
    g_c.phase = p.phase;
    g_c.clip = clip;
    if (pk) g_c.clip2 = clip2;
    g_c.clipSeq = p.clipSeq;
    if (p.op == N::kVegOpLine) {
        g_c.pos = at;   // the line comes from where he is
        PlayLine(p.scene, !pk && p.arc <= N::kVegArcMax ? p.arc : 0, p.order, p.speaker);
    }
}
}  // namespace

void OnCue(const coop::net::VegetaEventPayload& p, uint8_t senderSlot) {
    auto* s = Sess();
    if (!s) return;
    if (s->role() == N::Role::Host) {   // the host runs him; a client sends its player's swing alone
        if (p.op == N::kVegOpHit && senderSlot < coop::players::kMaxPeers) HostStruck(senderSlot, "a client's swing");
        return;
    }
    if (p.op == N::kVegOpHit) return;
    if (p.op == N::kVegOpCrater) {   // the crater his blast left (any time, not only in a visit)
        if (senderSlot == 0) ApplyCrater(p);
        return;
    }
    if (p.op == N::kVegOpSecret) {   // the Cell secret: a player's line alone, no visit of his
        if (p.scene != N::kVegSceneCellSecret && p.scene != N::kVegSceneCellSecretReply) return;
        if (p.speaker >= coop::players::kMaxPeers) return;
        const int ms = PlayLine(p.scene, 0, p.order, p.speaker);
        g_secretClientUntil = NowMs() + ms + kSecretStoryTailMs;
        return;
    }
    ApplyCue(p, false);
}

void OnStoryCue(const coop::net::StoryEventPayload& sp) {
    auto* s = Sess();
    if (!s || s->role() == N::Role::Host || sp.event != N::kStoryEventPk) return;
    if (sp.op == N::kStoryOpPose2) {   // Krillin's own pose (his visit's copy comes with Piccolo's cues)
        const bool ok = std::isfinite(sp.x) && std::isfinite(sp.y) && std::isfinite(sp.z) && std::isfinite(sp.yaw) &&
                        std::fabs(sp.x) <= 1e7f && std::fabs(sp.y) <= 1e7f && std::fabs(sp.z) <= 1e7f;
        if (!ok || !g_c.active || !g_c.pk) return;
        g_c.k2Target = Pt{sp.x, sp.y, sp.z};
        g_c.k2TargetYaw = sp.yaw;
        if (!g_c.k2Synced) {   // the first: from where he stands here now
            g_c.k2Synced = true;
            if (Dist3D(g_c.k2Pos, g_c.k2Target) > 3000.f) { g_c.k2Pos = g_c.k2Target; g_c.k2Yaw = sp.yaw; }
        }
        return;
    }
    if (sp.op !=N::kStoryOpStart && sp.op != N::kStoryOpPose && sp.op != N::kStoryOpLine && sp.op != N::kStoryOpEnd)
        return;
    if (sp.op == N::kStoryOpLine && sp.scene > N::kPkSceneLast) return;
    N::VegetaEventPayload p{};
    p.op = sp.op;
    p.phase = sp.phase;
    p.clip = sp.clip;
    p.clipSeq = sp.clipSeq;
    p.scene = sp.op == N::kStoryOpLine ? PkSc(sp.scene) : 0;
    p.order = sp.order;
    p.speaker = sp.speaker;
    p.eventMs = sp.eventMs;
    p.x = sp.x;
    p.y = sp.y;
    p.z = sp.z;
    p.yaw = sp.yaw;
    ApplyCue(p, true);
}

void QueueConnectBroadcastForSlot(int slot) {
    if (IsHost() && coop::ki_crater::Get().valid) SendCrater(slot);   // a joiner mid-day sees the crater and smoke
    if (!IsHost() || !g_c.active || g_c.phase == kPhEnded) return;
    Send(PoseNow(N::kVegOpStart), slot);
    SendPose2(slot);
    UE_LOGI("vegeta_drop: joiner slot %d told of the visit in progress (phase %u, %u ms in)", slot,
            static_cast<unsigned>(g_c.phase), static_cast<unsigned>(EventMs()));
}

void OnDisconnect() {
    // A host whose last client left: the session lives on, and so does his visit.
    if (auto* s = Sess(); s && s->running() && s->role() == N::Role::Host) return;
    KillBall();
    EndLocal("the session ended");
    if (g_alarmOffAt != 0) {   // the blast's alarm is not left ringing
        g_alarmOffAt = 0;
        coop::alarm_sync::HostSet(false);
    }
    if (auto* s = Sess(); !s || s->role() != N::Role::Host) coop::ki_crater::Clear();   // the host's stays (its save's)
    UnhardenBox();   // a box still in flight gets its own resistance back
    g_box = ThrownBox{};
    g_r = Run{};
    g_secret = Secret{};
    g_secretClientUntil = 0;
    g_session.store(nullptr, std::memory_order_release);
}

void OnLocalSwing(void* player) {
    if (!g_c.active || g_c.pk || !player || (g_c.phase != kPhWait && g_c.phase != kPhTalk)) return;
    const Pt me = PlaceOf(player);
    const Pt chest{g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestAboveFeet};
    if (Dist3D(me, chest) > kSwingReachCm) return;
    if (IsHost()) {
        HostStruck(coop::players::Registry::Get().LocalPeerId(), "the host's player");
    } else {
        N::VegetaEventPayload p{};
        p.op = N::kVegOpHit;
        p.x = me.x;
        p.y = me.y;
        p.z = me.z;
        Send(p);
    }
}

bool Active() { return g_c.active; }

}  // namespace coop::vegeta_drop
