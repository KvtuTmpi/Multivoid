// coop/world/majin_buu.cpp -- see coop/world/majin_buu.h.
//
// Reused (template rule): perfect_cell's whole visitor -- his copy (a SkeletalMeshActor wearing a pak mesh,
// PlayAnimation one clip at a time, the feet offset from the bounds, collision off), the window hover point and the
// descent, the landing and the walk to the front door, the door's own hit/doorOpen, the indoor walk (the floor trace,
// the swept steps, the NavMesh path and its detours), the host's pose stream at ~10 Hz and a client's easing toward
// it, the join replay, the world-unload end and the visit file per save slot (save_transfer::HostSlot, atomic_file);
// the functions below the "perfect_cell's" markers are copied from it as they stand (its log tag renamed). vegeta_drop's
// lines: hero_chatter's chatter.tsv rows (FindEventLine) played at the visitor's copy (hero_voice::ChatPlayAt) or a
// player's body (ChatPlay, a story line), the subtitle a transient chat_feed line within 30 m, its zero-damage shove
// (E::InvokePunch / player_hit::Deliver with kPlayerHitCueCell), and the story priority (hero_voice::SetStory).
// prop_food_sync's walk of every food class (object_index, ue_wrap::food::IsFoodClass) finds the food, and the host's
// own K2_DestroyActor (prop_lifecycle's destroy seam broadcasts it) eats it, the hands let go first
// (remote_prop::ReleaseAnyHandOn). New here: hero_voice::ChatPlayAside for the BUU_REACT asides, several bodies at once.

#include "coop/world/majin_buu.h"

#include "coop/atomic_file/atomic_file.h"
#include "coop/comms/chat_feed.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/hand_item.h"
#include "coop/player/hero_chatter.h"
#include "coop/player/hero_voice.h"
#include "coop/player/local_body.h"
#include "coop/player/player_hit.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/props/remote_prop.h"
#include "coop/save/save_transfer.h"
#include "coop/session/player_handshake.h"
#include "coop/text/utf8_codec.h"
#include "coop/world/perfect_cell.h"
#include "coop/world/story_once.h"
#include "coop/world/vegeta_drop.h"
#include "coop/world/visitor_body.h"
#include "coop/world/visitor_light.h"

#include "ue_wrap/actors/food.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/gc_pin.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/paths.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/trace.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/devices/door.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_component.h"
#include "ue_wrap/engine/engine_pawn.h"
#include "ue_wrap/engine/engine_player_verbs.h"
#include "ue_wrap/engine/world_identity.h"
#include "ue_wrap/world/daynightcycle.h"
#include "ue_wrap/world/votv_lib.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace coop::majin_buu {
namespace {

namespace E  = ue_wrap::engine;
namespace R  = ue_wrap::reflection;
namespace N  = coop::net;
namespace HV = coop::hero_voice;
namespace F  = ue_wrap::food;

// ---- the assets (the buu pak, mounted at /Game/Mods/VOTVCoop/buu/; buu_event/build_all.ps1) ----
constexpr const wchar_t* kMeshPath = L"/Game/Mods/VOTVCoop/buu/SK_Buu.SK_Buu";
constexpr const wchar_t* kAnimDir = L"/Game/Mods/VOTVCoop/buu/";

// Kakarot's Fat Buu (C041A) has no walk, run, fly or eat clip of his own: the walk, the pick-up and the shove are the
// generic C000A clips on his skeleton (buu_event/scripts/build_buu.py), his chew is his skill 4's head-bob loop
// (C041A_S_SKL004_03LP), his laugh his boss intro (BTL_Phase01, arms up).
enum Clip : uint8_t {
    kStand, kFloat, kFloatF, kFloatUp, kFloatDown, kTalkLoop, kTaunt, kWalk, kPickUp, kShove, kChew, kPowerUpLoop,
    kClips
};
struct ClipDef { const wchar_t* name; float seconds; bool loop; float rate; };
// The walk (C000A_FLD_Run01_02LP, Cell's): its planted foot moves ~160 cm/s at rate 1.0; Buu waddles at 0.55.
constexpr float kWalkClipCmPerS = 160.f;
constexpr float kWalkRate = 0.55f;
constexpr float kWalkSpeed = kWalkClipCmPerS * kWalkRate;   // 88 cm/s
// Lengths from the pak's own import (buu_event/out/ue_anims.json, 30 fps).
const ClipDef kClipDefs[kClips] = {
    {L"Stand", 2.0f, true, 1.f},        {L"Float", 2.0f, true, 1.f},       {L"FloatF", 1.0f, true, 1.f},
    {L"FloatUp", 1.3f, false, 1.f},     {L"FloatDown", 1.3f, false, 1.f},  {L"TalkLoop", 2.0f, true, 1.f},
    {L"Taunt", 2.6667f, false, 1.f},    {L"Walk", 1.0f, true, kWalkRate},  {L"PickUp", 1.1667f, false, 1.f},
    {L"Shove", 1.0f, false, 1.f},       {L"Sk4Loop2", 0.6333f, true, 1.f}, {L"PowerUpLoop", 1.0f, true, 1.f},
};

// ---- the places (perfect_cell's: the base's own actors, map_snapshots/actors_all_1117) ----
constexpr float kWindowX = 493.f, kWindowY = 1794.f, kWindowZ = 6327.f;
constexpr float kHoverOutCm = 497.f;
constexpr float kWindowFindCm = 400.f;
constexpr float kHoverX = kWindowX + kHoverOutCm, kHoverY = kWindowY, kHoverZ = 6500.f, kHoverYaw = 180.f;
constexpr float kChestAboveFeet = 150.f;     // a 2.4 m Buu's chest over his feet
constexpr float kDescendFromZ = 9000.f;      // he comes down from here
constexpr float kFlyAwayZ = 20000.f;
constexpr float kHeightCm = 240.f;           // his Kakarot height (antenna included); the mesh is native, scale 1.0
constexpr float kYawOffset = -90.f;          // Cell's pipeline: the mesh faces +Y, the actor turns -90
struct Pt { float x, y, z; };
const Pt kPathToDoor[] = {{900.f, 1500.f, 6260.f}, {700.f, 1200.f, 6260.f}, {317.f, 1068.f, 6250.f},
                          {200.f, 790.f, 6245.f}};
const Pt kPathInside[] = {{20.f, 690.f, 6245.f}, {-500.f, 700.f, 6245.f}};
const Pt kPathOut[] = {{-500.f, 700.f, 6245.f}, {20.f, 690.f, 6245.f}, {200.f, 790.f, 6245.f},
                       {317.f, 1068.f, 6250.f}, {700.f, 1300.f, 6300.f}};
constexpr Pt kFrontDoor = {125.f, 696.f, 6233.f};
constexpr float kDoorFindCm = 300.f;
struct Box { float x0, x1, y0, y1, z0, z1; };
constexpr Box kBaseBoxes[] = {
    {-1380.f, 100.f, 420.f, 2300.f, 6150.f, 6600.f},   // the lobby and the corridor
    {100.f, 460.f, 1400.f, 2250.f, 6150.f, 6600.f},    // the signal room
};
constexpr float kDoorPathCm = 120.f;

// ---- the timeline ----
constexpr int64_t kDescendMs = 6000;
constexpr int64_t kSpeechDelayMs = 1500;     // after he settles at the window
constexpr int64_t kLineGapMs = 400;          // between two lines of a scene
constexpr int64_t kGokuGapMs = 900;          // BUU_ARRIVE's end to BUU_GOKU's first line
constexpr int64_t kLaughMs = 2700;           // the laugh after the window talk (Taunt)
constexpr int64_t kEatCapMs = 4 * 60 * 1000; // inside this long: he leaves, food or not
constexpr int64_t kVisitCapMs = 9 * 60 * 1000;   // a visit never outlives this (an end from anywhere)
constexpr int64_t kFlyUpMs = 6000;
constexpr int64_t kPoseEveryMs = 100;         // ~10 Hz
constexpr float kFlySpeed = 350.f;            // cm/s on the way out, floating

// ---- the asides (BUU_REACT, Kam 12-11: "quieter (~0.5 gain), played OVER his arrival speech") ----
constexpr float kAsideGain = 0.5f;
constexpr int64_t kAsideFirstMs = 1500;       // into BUU_ARRIVE, the first aside at the earliest
constexpr int64_t kAsideTailMs = 3500;        // and the last one starts this long before it ends
constexpr int64_t kAsideApartMs = 1200;       // two asides start at least this far apart

// ---- the food ----
constexpr float kEatReachCm = 140.f;          // in plan: close enough to pick it up
constexpr float kEatReachUpCm = 230.f;        // ...and no higher over his feet than this (a shelf he can reach)
constexpr float kEatReachDownCm = 80.f;
constexpr float kFoodZMin = 6100.f, kFoodZMax = 6600.f;   // the ground floor's band (feet + shelves)
constexpr int64_t kGrabAtPct = 55;            // into PickUp, the food is gone
constexpr int64_t kChewMs = 1900;             // three bobs of Sk4Loop2
constexpr int64_t kFoodGiveUpMs = 25000;      // a food not reached in this long is left alone
constexpr int64_t kRescanMs = 1500;
constexpr int kEatLinePct = 45;               // a BUU_EAT line after a bite, this often (never over a line)
constexpr int64_t kEatLineGapMs = 7000;

// ---- the shove (zero damage; vegeta_drop's) ----
constexpr float kPushCm = 120.f;              // a player this near (in plan) while he walks is in his way
constexpr float kPushDzCm = 160.f;
constexpr float kShoveCmS = 900.f;
constexpr int64_t kPushSlotGapMs = 3500;      // one player is shoved at most this often
constexpr int64_t kPushHoldMs = 700;          // the shove holds his walk this long
constexpr int64_t kPushLineGapMs = 6000;
constexpr int64_t kPushLookMs = 250;

// ---- his idle mutters (Kam 12-11: "just to make him more annoying") ----
// A BUU_IDLE line (chatter.tsv only) every kIdleMinMs..kIdleMaxMs while he walks, through the line queue like
// BUU_EAT/BUU_PUSH (so never over another of his lines), at least kIdleAfterLineMs after any other line ends.
constexpr int64_t kIdleMinMs = 6000, kIdleMaxMs = 12000;
constexpr int64_t kIdleAfterLineMs = 3000;

// ---- his footsteps (Kam 12-11: "he have walking sounds? (20% Volume ofc)") ----
// buu.step1..4.wav (Kakarot's own field footsteps, carpet + wood, pitched down: buu_event/scripts/make_steps.py) on
// hero_voice's world channel kStepChannel, at his feet, on every peer from its own copy: the walk clip's two foot
// contacts (C000A_FLD_Run01_02LP's ATPlaySoundFootStep notifies, seconds into the 1.0 s clip) at its play rate, while
// the walk shows in a ground phase and the copy really moved since the last contact. Nothing goes on the wire.
constexpr const char* kBuuSfx = "buu";
constexpr int kStepChannel = 4;               // perfect_cell/vegeta_drop have 0-3
constexpr float kStepGain = 0.2f;
constexpr float kStepRangeCm = 2200.f;
constexpr float kStepContactS[] = {0.034f, 0.532f};
constexpr float kStepMinMoveCm = 25.f;        // less since the last contact: he is held (a wall), no step

// ---- his bites and his flight (12-12: "no sound effects for his eating and his flying", kept subtle) ----
// Kakarot has no Fat Buu eat or fly sound of his own, so both are Kakarot's field sounds (buu_event/scripts/
// make_sfx.py): buu.chomp1..4.wav (the field meal's bites, pitched down) and buu.flyloop1.wav (the slow-flight wind,
// its own seamless loop). Both at his copy on every peer, mod effects level, like his steps; nothing on the wire.
// A chomp at each bob of the chew clip showing on the copy (kChewMs = three bobs of Sk4Loop2), kChompAtS into the bob.
// The wind loops while he flies -- the float down, the landing, the float out of the base and the lift off -- faded
// in and out, following him; it fades on past the visit's end like the music.
constexpr int kChompChannel = 16, kFlyChannel = 17;   // hero_voice's world channels (kWorldChannels)
constexpr float kChompGain = 0.3f;
constexpr float kChompRangeCm = 1500.f;
constexpr float kChompAtS = 0.1f;
constexpr int64_t kChompsPerChew = 3;
constexpr float kMouthAboveFeet = 190.f;
constexpr float kFlyGain = 0.22f;
constexpr float kFlyRangeCm = 6000.f;          // he comes down from ~26 m over the roof
constexpr int64_t kFlyFadeInMs = 800, kFlyFadeOutMs = 1200;

// ---- his music (Kam 12-11: "(40% Volume to not over power Dialoge) For when Buu appears... and Dogsong when he
// starts to walk for food") ----
// perfect_cell's music (a SleepLoop world clip, world-wide, looping, WorldGain fades), on channels of its own so it
// never touches Cell's channel 0 when Cell comes and Buu leaves: buu.sleeploop1.wav (the Majin theme, cut to 180 s,
// buu_event/scripts/make_music.py) from his float down, at the event's clock like Cell's; buu.sleeploop2.wav
// (Dogsong) once he walks for food (kPhApproach on), crossfaded in, from where this peer first saw the walk (a joiner:
// from its start); both faded out when he leaves (kPhLeave on, Cell's coming included) or the visit ends here. World
// channels are not story voices: his own lines (SetStory "buu") never mute it, and 0.4 keeps the dialogue on top.
// Nothing goes on the wire: every peer plays it from the phase its pose stream carries.
constexpr int kThemeChannel = 5, kDogChannel = 6;
constexpr int kThemePick = 0, kDogPick = 1;   // buu.sleeploop1 / buu.sleeploop2 (sorted)
constexpr float kMusicGain = 0.153f;  // Kam 12-11: 0.4 too loud, then 0.18 -15%
constexpr int64_t kCrossfadeMs = 1500;
constexpr int64_t kMusicFadeMs = 2000;

// ---- the door (perfect_cell's BashDoors; he pushes it open) ----
constexpr float kDoorHitDamage = 40.f;
constexpr int kDoorHits = 1;
constexpr int64_t kDoorHitEveryMs = 1100;

// ---- the trigger (host) ----
constexpr int kDailyChancePct = 15;           // Kam: "small daily chance"
constexpr int kMinDaysApart = 3;
constexpr int kHourFrom = 9, kHourTo = 18;    // daytime: he comes at a rolled hour in [9, 18)
constexpr int64_t kPollMs = 2000;
constexpr int64_t kTestAfterMs = 20000;       // VOTVCOOP_BUU_TEST: this long after a world is in

// ---- who counts as there (Kam 12-11: "The whole perimeter of the base/ as far as buu can be heard") ----
// A player is there when inside the base's perimeter (the base boxes and the door path out to the yard, grown by
// kPerimeterMarginCm in plan, in a z band from the yard to the roof) OR within kBuuEarshotCm of him. Used by the
// daily roll (nobody there: no visit yet) and the BUU_GOKU pick (no Goku there: no talk, "buu_goku" stays unmarked).
constexpr float kBuuEarshotCm = 3000.f;       // hero_voice's kRangeCm: his BUU_* lines (ChatPlayAt, no range given)
                                              // and Goku's (ChatPlay at his body) are silent at 30 m, linear
constexpr float kPerimeterMarginCm = 6000.f;  // the fence and yard round the base and the door path (an estimate)
constexpr float kPerimeterZMin = 5600.f, kPerimeterZMax = 7600.f;   // the yard's ground up to the roof

// ---- who is who (hero_chatter's roles.tsv prefixes) ----
constexpr const char* kGokuPrefix = "goku_kakarot";
constexpr const char* kJackPrefix = "bl2_handsomejack";
constexpr const char* kMikuPrefix = "hatsune_miku";
constexpr const char* kLinkPrefix = "oot_link";
constexpr float kHearCm = 3000.f;             // hero_chatter's: a subtitle within 30 m of the speaker
constexpr float kAssumedMaxHp = 100.f;

// ---- the script: chatter.tsv's BUU_* rows as written (Kam's Fish project "Buu"), the subtitle and the speaker when
// this peer's chatter.tsv has no row ----
struct ScriptLine { const char* role; const char* text; };
const ScriptLine kArrive[] = {
    {"BUU", "Helloooo in there! Buu see you!"},
    {"BUU", "Buu ride funny time travel rocket! Whoosh! Spin spin spin! Hee hee!"},
    {"BUU", "But now Buu tummy rumble. Buu hungry. Buu want food... NOW!"},
    {"BUU", "Buu coming in! You hide snacks? Buu find snacks!"},
};
const ScriptLine kEat[] = {
    {"BUU", "Mmm! Num num num!"},
    {"BUU", "Yummy yummy in Buu tummy!"},
    {"BUU", "More! Buu want MORE!"},
    {"BUU", "This one crunchy! Buu like crunchy!"},
    {"BUU", "Hee hee hee!"},
};
const ScriptLine kPush[] = {
    {"BUU", "Move! Buu busy!"},
    {"BUU", "Out of Buu way!"},
    {"BUU", "You no eat Buu food!"},
    {"BUU", "Boop! Hee hee!"},
};
const ScriptLine kLeave[] = {
    {"BUU", "Ahh... Buu full now. Buu happy!"},
    {"BUU", "Bye bye! Buu come back when tummy rumble again!"},
};
const ScriptLine kGoku[] = {
    {"BUU", "Ooh! Spiky man! You have snacks?"},
    {"GOKU", "Snacks? Hey, I'm hungry too! Who are you? You're kinda... pink."},
    {"BUU", "Buu is Buu! Buu ride funny time rocket! You strong? Buu can tell!"},
    {"GOKU", "Whoa, your power's huge! Wanna spar after lunch?"},
    {"KAI", "GOKU! Don't you dare! That's MAJIN BUU!"},
    {"GOKU", "King Kai? Majin... who?"},
    {"KAI", "The Supreme Kai warned me about him! He's not supposed to wake up for years! Just let him eat and do NOT "
            "make him mad!"},
    {"GOKU", "Aw, he seems nice! Food's inside, Buu. Save me some!"},
    {"BUU", "Spiky man nice! Buu not turn you into candy! Hee hee!"},
    {"KAI", "Why do I even bother..."},
};
const ScriptLine kReact[] = {
    {"JACK", "Whaaat the hell is that thing?"},
    {"JACK", "Is that... a giant wad of bubblegum? With a cape?"},
    {"MIKU", "Oh my gosh... he's so pink! Is he friendly?"},
    {"MIKU", "Um... should we hide the snacks?"},
    {"LINK", "Huh?!"},
    {"LINK", "Hmm..."},
    {"GOKU", "Whoa... that guy's ki is crazy!"},
    {"GOKU", "Huh. Never sensed anything like that before..."},
};
#define BUU_N(a) static_cast<int>(sizeof(a) / sizeof((a)[0]))
const char* const kSceneIds[] = {"BUU_ARRIVE", "BUU_EAT", "BUU_PUSH", "BUU_LEAVE", "BUU_GOKU", "BUU_REACT",
                                 "BUU_IDLE"};   // BUU_IDLE has no built-in script: chatter.tsv's rows or nothing
static_assert(BUU_N(kSceneIds) == N::kBuuSceneLast + 1, "one chatter.tsv id per scene");

const ScriptLine* ScriptOf(uint8_t scene, int order) {
    const ScriptLine* t = nullptr;
    int n = 0;
    switch (scene) {
    case N::kBuuSceneArrive: t = kArrive; n = BUU_N(kArrive); break;
    case N::kBuuSceneEat: t = kEat; n = BUU_N(kEat); break;
    case N::kBuuScenePush: t = kPush; n = BUU_N(kPush); break;
    case N::kBuuSceneLeave: t = kLeave; n = BUU_N(kLeave); break;
    case N::kBuuSceneGoku: t = kGoku; n = BUU_N(kGoku); break;
    case N::kBuuSceneReact: t = kReact; n = BUU_N(kReact); break;
    default: return nullptr;
    }
    return order >= 1 && order <= n ? &t[order - 1] : nullptr;
}

bool FindRow(uint8_t scene, int order, coop::hero_chatter::EventLine& row) {
    return scene <= N::kBuuSceneLast && coop::hero_chatter::FindEventLine(kSceneIds[scene], order, row);
}

// How many lines `scene` has here: chatter.tsv's (orders 1.. in a row), else the built-in.
int SceneLines(uint8_t scene) {
    int n = 0;
    coop::hero_chatter::EventLine row;
    while (n < 20 && FindRow(scene, n + 1, row)) ++n;
    if (n > 0) return n;
    while (n < 20 && ScriptOf(scene, n + 1)) ++n;
    return n;
}

// Line `order` of `scene`: its role, from this peer's chatter.tsv row, else the script.
std::string RoleOf(uint8_t scene, int order) {
    coop::hero_chatter::EventLine row;
    if (FindRow(scene, order, row) && !row.role.empty()) return row.role;
    const ScriptLine* sl = ScriptOf(scene, order);
    return sl ? sl->role : "BUU";
}

std::string SpeakerName(const std::string& role) {
    if (role == "BUU") return "Majin Buu";
    if (role == "KAI") return "King Kai";
    if (role == "GOKU") return "Goku";
    if (role == "JACK") return "Jack";
    if (role == "MIKU") return "Miku";
    if (role == "LINK") return "Link";
    return role;
}

// The chatter role a skin wears (roles.tsv's prefixes); empty for none of them.
std::string RoleOfSkin(const std::string& skin) {
    if (skin.rfind(kGokuPrefix, 0) == 0) return "GOKU";
    if (skin.rfind(kJackPrefix, 0) == 0) return "JACK";
    if (skin.rfind(kMikuPrefix, 0) == 0) return "MIKU";
    if (skin.rfind(kLinkPrefix, 0) == 0) return "LINK";
    return std::string();
}

enum Phase : uint8_t { kPhNone = 0, kPhDescend, kPhStare, kPhApproach, kPhBatter, kPhEnter, kPhEat, kPhLeave,
                       kPhFlyUp, kPhEnded };

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::atomic<N::Session*> g_session{nullptr};
std::minstd_rand g_rng{std::random_device{}()};

// ---- this peer's copy of him (both roles) ----
struct Copy {
    bool active = false;
    int64_t startAt = 0;          // this peer's clock at the event's 0
    void* actor = nullptr;
    int32_t actorIdx = -1;
    void* comp = nullptr;
    float feetOffset = 0.f;
    uint8_t phase = kPhNone;
    uint8_t shownClip = 0xFF, shownSeq = 0;
    Pt pos{}, target{};
    float yaw = kHoverYaw, targetYaw = kHoverYaw;
    uint8_t clip = kFloat, clipSeq = 0;
    int64_t lastPoseAt = 0;
    bool spawnTried = false;
    int64_t nextSpawnAt = 0;
    bool placedVoice = false;     // his own line plays at his copy (ChatMoveAt follows him)
    int64_t walkFrom = 0;         // this peer's clock when the walk clip started on the copy; 0: not walking
    int64_t stepsDone = 0;        // foot contacts of this walk so far
    Pt stepFrom{};                // where the last contact was
    int64_t chewFrom = 0;         // this peer's clock when the chew clip started on the copy; 0: not chewing
    int64_t chompsDone = 0;       // bobs of this chew so far
    coop::visitor_body::Body body;   // Kam 12-11: his capsule, on while he stands on the ground
    bool eventSet = false;        // setEvent(true) ran on his actor (Perfect Cell's way)
};
Copy g_c;
ue_wrap::GcPin g_meshPin;
ue_wrap::GcPin g_animPins[kClips];
void* g_anims[kClips] = {};
int32_t g_animIdx[kClips] = {};
bool g_animsLoaded = false;

// ---- the host's run of him ----
struct Step { uint8_t scene; uint8_t order; uint8_t speaker; };
struct Aside { int64_t at; Step st; };
struct Run {
    int64_t phaseAt = 0;
    int pathIdx = 0;
    // the lines: one at a time from the queue, the next once the last one's length and a gap have passed
    std::vector<Step> queue;
    int64_t lineFreeAt = 0;
    std::vector<Aside> asides;
    int gokuSlot = -1;            // the Goku of BUU_GOKU (no aside of his); -1 none
    bool speechQueued = false, gokuQueued = false, laughed = false;
    int64_t speechEndAt = 0, laughEnd = 0;
    // the door
    void* door = nullptr;
    int32_t doorIdx = -1;
    int doorHits = 0;
    int64_t nextDoorHit = 0;
    // perfect_cell's BashDoors
    int64_t attackEnd = 0;
    bool hitPending = false;
    struct DoorAt { void* door; int32_t idx; Pt at; bool bashed = false; int swings = 0; int64_t nextSwing = 0; };
    std::vector<DoorAt> doors;
    bool doorsListed = false;
    int64_t nextDoorLook = 0;
    void* bashDoor = nullptr;
    int32_t bashIdx = -1;
    int64_t bashAt = 0;
    // the landing
    bool landStarted = false, landed = false;
    float landFromZ = 0.f, landToZ = 0.f;
    // the food
    int64_t eatStart = 0;
    void* food = nullptr;         // the one he goes for
    int32_t foodIdx = -1;
    int64_t foodSince = 0;
    std::vector<std::pair<void*, int32_t>> skipped;   // not reached in time: left alone
    int64_t nextScan = 0;
    int64_t grabAt = 0, chewEnd = 0;
    int eaten = 0;
    int64_t nextEatLineAt = 0;
    // the shove
    int64_t pushHoldUntil = 0, nextPushLook = 0, nextPushLineAt = 0;
    int64_t lastPushAt[coop::players::kMaxPeers] = {};
    int lastPushLine = -1, lastEatLine = -1;
    // the idle mutters
    int64_t nextIdleAt = 0;
    int lastIdleLine = -1;
    // the way out
    bool leaveQueued = false;
    Pt flyStart{};
};
Run g_r;

// HOST trigger state
int g_lastDay = -1000;            // the game day of his last visit in this world (per save on disk)
int g_rollDay = -1;               // the game day the roll below is for
int g_rollHour = -1;              // the hour he comes on g_rollDay; -1: not today
int64_t g_nextPoll = 0;
int g_testEnv = -1;
// A VOTVCOOP_BUU_TEST run plays every scene each time and remembers nothing (first-time memory is for real saves).
bool OnceDone(const char* k) { return g_testEnv != 1 && coop::story_once::Done(k); }
void OnceMark(const char* k) { if (g_testEnv != 1) coop::story_once::Mark(k); }
bool g_testDone = true;
int64_t g_worldInAt = 0;
bool g_worldIn = false;
int64_t g_noLocalSince = 0;
uint32_t g_worldSerial = 0;

N::Session* Sess() { return g_session.load(std::memory_order_acquire); }
bool IsHost() {
    auto* s = Sess();
    return s && s->role() == N::Role::Host;
}
int64_t EventMs() { return g_c.active ? NowMs() - g_c.startAt : 0; }

float Dist2D(const Pt& a, const Pt& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y)); }
float Dist3D(const Pt& a, const Pt& b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}
float YawTo(const Pt& from, const Pt& to) {
    return std::atan2(to.y - from.y, to.x - from.x) * 180.f / 3.14159265f;
}
Pt PlaceOf(void* actor) {
    ue_wrap::FVector v{};
    if (actor) E::TryGetActorLocation(actor, v);
    return {v.X, v.Y, v.Z};
}

bool InBox(const Box& b, const Pt& p) {
    return p.x >= b.x0 && p.x <= b.x1 && p.y >= b.y0 && p.y <= b.y1 && p.z >= b.z0 && p.z <= b.z1;
}
// Feet `p` inside the base (either box)?
bool InBase(const Pt& p) {
    for (const Box& b : kBaseBoxes)
        if (InBox(b, p)) return true;
    return false;
}
// Feet `p` within `cm` of the door path (lobby to yard) in plan?
bool NearDoorPath(const Pt& p, float cm) {
    const Pt* path = kPathOut;
    const int n = static_cast<int>(sizeof(kPathOut) / sizeof(kPathOut[0]));
    for (int i = 0; i + 1 < n; ++i) {
        const float ax = path[i].x, ay = path[i].y, bx = path[i + 1].x, by = path[i + 1].y;
        const float vx = bx - ax, vy = by - ay, l2 = vx * vx + vy * vy;
        float t = l2 > 1.f ? ((p.x - ax) * vx + (p.y - ay) * vy) / l2 : 0.f;
        t = std::clamp(t, 0.f, 1.f);
        const float dx = p.x - (ax + vx * t), dy = p.y - (ay + vy * t);
        if (dx * dx + dy * dy <= cm * cm) return true;
    }
    return false;
}
// Feet `p` on the way in and out (the door path, lobby to yard), within kDoorPathCm of it in plan?
bool OnDoorPath(const Pt& p) { return NearDoorPath(p, kDoorPathCm); }
// Feet `p` inside the base's perimeter: a base box or the door path, grown by kPerimeterMarginCm in plan, within
// [kPerimeterZMin, kPerimeterZMax]?
bool InPerimeter(const Pt& p) {
    if (!(p.z >= kPerimeterZMin && p.z <= kPerimeterZMax)) return false;   // a NaN is out too
    if (InBase(p)) return true;
    for (const Box& b : kBaseBoxes) {
        const float dx = std::max({b.x0 - p.x, 0.f, p.x - b.x1});
        const float dy = std::max({b.y0 - p.y, 0.f, p.y - b.y1});
        if (dx * dx + dy * dy <= kPerimeterMarginCm * kPerimeterMarginCm) return true;
    }
    return NearDoorPath(p, kPerimeterMarginCm);
}
// Kam 12-11: a player at `p` is there for him (at `buu`) when inside the perimeter or within his earshot.
bool ThereFor(const Pt& p, const Pt& buu) { return InPerimeter(p) || Dist3D(p, buu) <= kBuuEarshotCm; }
// `p` held inside the base or on the door path: else the nearest point of a box.
Pt ClampToBase(const Pt& p) {
    if (InBase(p) || OnDoorPath(p)) return p;
    Pt best = p;
    float bestD = 1e30f;
    for (const Box& b : kBaseBoxes) {
        const Pt c{std::clamp(p.x, b.x0, b.x1), std::clamp(p.y, b.y0, b.y1), std::clamp(p.z, b.z0, b.z1)};
        const float d = (c.x - p.x) * (c.x - p.x) + (c.y - p.y) * (c.y - p.y) + (c.z - p.z) * (c.z - p.z);
        if (d < bestD) { bestD = d; best = c; }
    }
    return best;
}

// ---- the floor under him (perfect_cell's FloorZ) ----
constexpr float kFloorUpCm = 120.f, kFloorDownCm = 250.f;   // the floor trace, about his feet
constexpr float kFloorZMin = 6100.f, kFloorZMax = 6650.f;   // a hit outside this is not the ground floor
constexpr float kLandTraceDownCm = 1500.f;   // the landing's trace: the ground under the hover point, however far down
constexpr float kDoorBashCm = 170.f;         // a closed door this near is broken open
constexpr int64_t kDoorLookMs = 300;
constexpr int kDoorMaxSwings = 3;            // a door still shut after a swing is swung again, this many in all
constexpr int64_t kDoorReswingMs = 1500;     // after the last swing ends
constexpr float kWalkableNormalZ = 0.7f;

// Why a trace gave no floor (for the log).
std::string TraceText(bool ran, const ue_wrap::trace::Hit& h) {
    char buf[200];
    if (!ran) return "unresolved";
    if (!h.blocked) return "clear";
    const std::wstring an = h.actor && R::IsLive(h.actor) ? R::ToString(R::NameOf(h.actor)) : L"?";
    const std::wstring ac = h.actor && R::IsLive(h.actor) ? R::ClassNameOf(h.actor) : L"?";
    std::snprintf(buf, sizeof(buf), "hit z=%.0f nz=%.2f on %ls (%ls)", h.point.Z, h.normal.Z, an.c_str(), ac.c_str());
    return buf;
}

bool InFloorBand(float z) { return std::isfinite(z) && z >= kFloorZMin && z <= kFloorZMax; }

bool FloorZ(const Pt& p, float& z, float downCm = kFloorDownCm) {
    // The log: each outcome (0 stat+dyn, 1 static, 3 none, 4 no context) said once per phase,
    // the landing's trace and the walk's apart, at most 6 lines per phase each.
    static uint8_t sPhase[2] = {0xFF, 0xFF};
    static uint8_t sSaidMask[2] = {0, 0};
    static int sSaidN[2] = {0, 0};
    const int which = downCm > kFloorDownCm ? 1 : 0;
    if (sPhase[which] != g_c.phase) {
        sPhase[which] = g_c.phase;
        sSaidMask[which] = 0;
        sSaidN[which] = 0;
    }
    auto shouldSay = [&](int outcome) {
        const uint8_t bit = static_cast<uint8_t>(1u << outcome);
        if ((sSaidMask[which] & bit) || sSaidN[which] >= 6) return false;
        sSaidMask[which] |= bit;
        ++sSaidN[which];
        return true;
    };
    const char* kind = which ? "land" : "walk";
    const unsigned ph = g_c.phase;

    void* ctx = g_c.actor && R::IsLiveByIndex(g_c.actor, g_c.actorIdx) ? g_c.actor
                                                                         : coop::players::Registry::Get().Local();
    if (!ctx || !R::IsLive(ctx)) {
        if (shouldSay(4)) UE_LOGW("majin_buu: floor (%s, phase %u): no world context -- no floor", kind, ph);
        return false;
    }
    const float startZ = (std::min)(p.z + kFloorUpCm, kFloorZMax + 10.f);
    const ue_wrap::FVector a{p.x, p.y, startZ}, b{p.x, p.y, p.z - downCm};
    // 1. static + dynamic, the players ignored, a walkable face
    const uint8_t statDyn[] = {0, 1};
    void* bodies[coop::players::kMaxPeers];
    const int nBodies = coop::players::Registry::Get().LiveBodies(bodies, coop::players::kMaxPeers);
    ue_wrap::trace::Hit h1;
    const bool ran1 = ue_wrap::trace::LineHitForObjects(ctx, a, b, statDyn, 2, bodies, nBodies, &h1);
    if (ran1 && h1.blocked && InFloorBand(h1.point.Z) && h1.normal.Z >= kWalkableNormalZ) {
        z = h1.point.Z;
        if (shouldSay(0))
            UE_LOGI("majin_buu: floor (%s, phase %u) at (%.0f,%.0f,%.0f): stat+dyn %s", kind, ph, p.x, p.y, p.z,
                    TraceText(ran1, h1).c_str());
        return true;
    }
    // 2. the building's floors only, a walkable face
    const uint8_t stat[] = {0};
    ue_wrap::trace::Hit h2;
    const bool ran2 = ue_wrap::trace::LineHitForObjects(ctx, a, b, stat, 1, nullptr, 0, &h2);
    const std::string t1 = TraceText(ran1, h1), t2 = TraceText(ran2, h2);
    if (ran2 && h2.blocked && InFloorBand(h2.point.Z) && h2.normal.Z >= kWalkableNormalZ) {
        z = h2.point.Z;
        if (shouldSay(1))
            UE_LOGI("majin_buu: floor (%s, phase %u) at (%.0f,%.0f,%.0f): stat+dyn %s; static %s -- used",
                    kind, ph, p.x, p.y, p.z, t1.c_str(), t2.c_str());
        return true;
    }
    if (shouldSay(3))
        UE_LOGW("majin_buu: floor (%s, phase %u) at (%.0f,%.0f,%.0f): stat+dyn %s; static %s -- no floor (eases "
                "toward the path's height)", kind, ph, p.x, p.y, p.z, t1.c_str(), t2.c_str());
    return false;
}

// ---- the copy (perfect_cell's) ----

bool ActorLive() { return g_c.actor && R::IsLiveByIndex(g_c.actor, g_c.actorIdx); }

void LoadAnims() {
    if (g_animsLoaded) return;
    g_animsLoaded = true;
    int ok = 0;
    for (int i = 0; i < kClips; ++i) {
        const std::wstring n = std::wstring(L"A_Buu_") + kClipDefs[i].name;
        const std::wstring path = std::wstring(kAnimDir) + n + L"." + n;
        void* a = ue_wrap::asset_load::LoadObjectByPath(path.c_str());
        if (a && R::IsLive(a)) {
            g_animPins[i].Pin(a);
            g_anims[i] = a;
            g_animIdx[i] = R::InternalIndexOf(a);
            ++ok;
        } else {
            g_anims[i] = nullptr;
        }
    }
    UE_LOGI("majin_buu: %d of %d animation clips loaded from the pak", ok, static_cast<int>(kClips));
}

void* SkelComp(void* actor) {
    const int32_t off = actor ? R::FindPropertyOffset(R::ClassOf(actor), L"SkeletalMeshComponent") : -1;
    if (off < 0) return nullptr;
    void* c = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(actor) + off);
    return c && R::IsLive(c) ? c : nullptr;
}

bool PlayClip(uint8_t clip) {
    if (clip >= kClips || !g_c.comp || !ActorLive()) return false;
    void* anim = g_anims[clip];
    if (!anim || !R::IsLiveByIndex(anim, g_animIdx[clip])) return false;
    static void* s_fn = nullptr;
    static void* s_rateFn = nullptr;
    if (!s_fn || !s_rateFn) {
        if (void* cls = R::FindClass(L"SkeletalMeshComponent")) {
            if (!s_fn) s_fn = R::FindFunction(cls, L"PlayAnimation");
            if (!s_rateFn) s_rateFn = R::FindFunction(cls, L"SetPlayRate");
        }
    }
    if (!s_fn) return false;
    ue_wrap::ParamFrame f(s_fn);
    if (!f.valid() || !f.Set<void*>(L"NewAnimToPlay", anim)) return false;
    f.Set<bool>(L"bLooping", kClipDefs[clip].loop);
    if (!ue_wrap::Call(g_c.comp, f)) return false;
    // The single-node instance PlayAnimation made takes the clip's rate (the walk's rate; 1 for every other clip).
    if (s_rateFn) {
        ue_wrap::ParamFrame r(s_rateFn);
        if (r.valid() && r.Set<float>(L"Rate", kClipDefs[clip].rate)) ue_wrap::Call(g_c.comp, r);
    } else {
        static bool s_said = false;
        if (!s_said) {
            s_said = true;
            UE_LOGW("majin_buu: SkeletalMeshComponent.SetPlayRate not found -- the walk plays at full rate");
        }
    }
    return true;
}

// Places the actor so his feet are at `feet`, facing `yaw` (his forward).
void PlaceActor(const Pt& feet, float yaw) {
    if (!ActorLive()) return;
    E::SetActorLocation(g_c.actor, ue_wrap::FVector{feet.x, feet.y, feet.z + g_c.feetOffset});
    E::SetActorRotation(g_c.actor, ue_wrap::FRotator{0.f, yaw + kYawOffset, 0.f});
}

// ---- the players (perfect_cell's) ----

struct Target {
    int slot = -1;        // peer slot; the host's own is its LocalPeerId
    bool local = false;
    void* body = nullptr;
    Pt at{};
    float frac = 1.f;     // health / max
    float maxHp = kAssumedMaxHp;
};

bool LocalHealth(void* me, float& hp, float& maxHp) {
    static void* s_cls = nullptr;
    static int32_t s_h = -1, s_m = -1;
    void* cls = me ? R::ClassOf(me) : nullptr;
    if (!cls) return false;
    if (cls != s_cls) {
        s_cls = cls;
        s_h = R::FindPropertyOffset(cls, L"save_health");
        s_m = R::FindPropertyOffset(cls, L"save_maxHealth");
    }
    if (s_h < 0 || s_m < 0) return false;
    std::memcpy(&hp, static_cast<const uint8_t*>(me) + s_h, sizeof(hp));
    std::memcpy(&maxHp, static_cast<const uint8_t*>(me) + s_m, sizeof(maxHp));
    return std::isfinite(hp) && std::isfinite(maxHp) && maxHp > 0.f;
}

std::vector<Target> LivePlayers() {
    std::vector<Target> out;
    auto& reg = coop::players::Registry::Get();
    if (void* me = reg.Local(); me && R::IsLive(me)) {
        Target t;
        t.slot = reg.LocalPeerId();
        t.local = true;
        t.body = me;
        t.at = PlaceOf(me);
        float hp = 0.f, mx = 0.f;
        if (LocalHealth(me, hp, mx)) { t.frac = hp / mx; t.maxHp = mx; }
        if (t.frac > 0.f) out.push_back(t);
    }
    for (int slot = 0; slot < coop::players::kMaxPeers; ++slot) {
        if (reg.LifeOf(static_cast<uint8_t>(slot)) != coop::players::PuppetLife::Alive) continue;
        coop::RemotePlayer* rp = reg.Puppet(static_cast<uint8_t>(slot));
        void* a = rp ? rp->GetActor() : nullptr;
        if (!a || !R::IsLive(a)) continue;
        Target t;
        t.slot = slot;
        t.body = a;
        t.at = PlaceOf(a);
        t.frac = rp->GetHealth();
        out.push_back(t);
    }
    return out;
}

void SetClip(uint8_t clip, bool restart = false);

// ---- the walk (perfect_cell's) ----

bool MoveToward(const Pt& to, float speed, int64_t dtMs) {
    const float d = Dist3D(g_c.pos, to);
    const float step = speed * static_cast<float>(dtMs) / 1000.f;
    if (d <= std::max(step, 5.f)) {
        g_c.pos = to;
        return true;
    }
    const float k = step / d;
    if (Dist2D(g_c.pos, to) > 5.f) g_c.yaw = YawTo(g_c.pos, to);
    g_c.pos.x += (to.x - g_c.pos.x) * k;
    g_c.pos.y += (to.y - g_c.pos.y) * k;
    g_c.pos.z += (to.z - g_c.pos.z) * k;
    return false;
}

// Follows `path` (n points) from g_r.pathIdx; true at its end.
bool FollowPath(const Pt* path, int n, float speed, int64_t dtMs) {
    while (g_r.pathIdx < n && MoveToward(path[g_r.pathIdx], speed, dtMs)) ++g_r.pathIdx;
    return g_r.pathIdx >= n;
}

// Indoors (Kam 12-10 (2)): he walks on the floor at the walk clip's own speed at its 0.4 rate, his feet put on the
// floor the trace finds under him (else where the move left them). True once at `to` in plan.
bool WalkToward(const Pt& to, int64_t dtMs) {
    const bool there = MoveToward(Pt{to.x, to.y, g_c.pos.z}, kWalkSpeed, dtMs);
    float z = 0.f;
    if (FloorZ(g_c.pos, z)) g_c.pos.z = z;
    else g_c.pos.z += (to.z - g_c.pos.z) * 0.1f;   // no floor hit: ease toward the path point's own height
    return there;
}

// ---- walls (Kam 12-10 23:54Z: "He also just clipped thru all walls") ----
// Every walking step is swept at his waist (three parallel lines, his middle and either side, WorldStatic +
// WorldDynamic, the players' bodies and himself ignored); a blocked step slides along the wall or is not taken. The
// way to a goal is a NavMesh path (engine_nav's FindNavPath, the director's routes' query), re-asked when the goal
// moved, when a step was blocked, or when the path ran out short of the goal; without a path he walks straight at
// the goal (the old route), the sweep still holding him out of the walls.
constexpr float kSweepUpCm = 100.f;          // the sweep's height over his feet
constexpr float kSweepRadiusCm = 35.f;       // his body's half width, and the look-ahead past the step
constexpr float kRepathMovedCm = 150.f;      // a goal this far from the last path's end is asked again at once
constexpr int64_t kRepathEveryMs = 1000;     // otherwise (blocked, run out, no path) at most this often
constexpr float kPathArriveCm = 150.f;       // a path ending further than this from the goal is partial
constexpr float kDoorDetourCm = 800.f;       // no path: a closed door this near is walked to (and bashed)
// Review 12-10: on a NavMesh path the mesh already keeps him off the static walls (built at its agent radius), so only
// his middle line is swept, a short look-ahead past the step -- that catches the doors and props the mesh ignores. The
// side lines (no path) sit just inside the mesh's agent radius so a path hugging a wall is not called blocked.
constexpr float kNavLookCm = 10.f;           // on a path: the middle line's look-ahead past the step
constexpr float kSideFallbackCm = 20.f;      // the side lines' offset when the NavMesh's radius is unread
constexpr float kPathPointCm = 30.f;         // a path point this near (in plan) is passed
constexpr int64_t kStuckMs = 1500;           // blocked this long, having moved less than kStuckMovedCm: stuck
constexpr float kStuckMovedCm = 20.f;
constexpr int64_t kUnsweptMs = 1000;         // stuck on a path: the NavMesh's own step, unswept, this long
// Kam 12-11 (his screenshot: belly and cape through a wall shelf in a narrow hall): the sweep runs at three heights --
// his knees (WorldStatic only, so a can on the floor does not stop him), his belly and his chest (WorldStatic +
// WorldDynamic, so a wall-mounted shelf counts) -- and every walking step is followed by KeepClear: short rays out to
// his sides at the same heights push him off anything nearer than his real body radius (belly + cape, measured from
// his mesh's bounds at spawn). Rays on both sides cancel where the walls are equal, so in a narrow hall he walks its
// middle instead of hugging one side.
// Kam 12-11 (2) ("Stuck on the stairs"): the bounds are padded (depth 83 cm read, held at the old 80 cap), so he could
// not reach a path point at the top of the outside stairwell -- KeepClear pushed him back off the low side walls harder
// than he walks. Now: the radius is 75% of the bounds' depth, 50-65 cm; KeepClear never pushes against his walk (only
// sideways or on), a point is passed as near as the push allows, the step sweep is measured from the higher floor
// (a stair's riser is not a wall), and no progress for kNarrowAfterMs drops him to the old narrow test for a while.
constexpr float kSweepUpsCm[] = {45.f, 100.f, 160.f};   // knees (static only), belly, chest -- over the higher floor
constexpr float kBodyRadiusDefaultCm = 60.f;  // his belly + cape spread when the bounds do not read
constexpr float kBodyRadiusMinCm = 50.f, kBodyRadiusMaxCm = 65.f;
constexpr float kBodyRadiusOfBounds = 0.75f;  // the bounds' depth is padded: this much of it is his body
// Kam 12-11 (3) ("Give gim jump checks if he is stuck for too long and relocation checks"): walking with under
// kStuckMovedCm of progress, the recovery escalates -- 2 s: the old narrow test (belly line, no side push); 4 s: a hop
// up and on along his way; 8 s: a float to the next clear spot ahead on his path (floor under it, room for his body,
// no player there). The hop and the float are eased arcs of g_c.pos, so the pose stream carries them to every peer.
constexpr int64_t kNarrowAfterMs = 2000;
constexpr int64_t kNarrowForMs = 4000;        // the narrow test this long once it starts
constexpr int64_t kHopAfterMs = 4000;
constexpr int64_t kRelocateAfterMs = 8000;
constexpr float kHopUpCm = 100.f, kHopOnCm = 100.f;
constexpr int64_t kHopMs = 700;
constexpr float kFloatUpCm = 150.f;           // the relocation's arc
constexpr int64_t kFloatMs = 900;
constexpr float kRoomCm = 35.f;               // a relocation spot: no wall nearer than this at his belly
int64_t g_narrowUntil = 0;                    // NowMs: the narrow test until then
int64_t g_progAt = 0;                         // NowMs of the last real progress (0: not walking)
int64_t g_lastWalkAt = 0;                     // NowMs of the last WalkStep (a gap restarts the stuck clock)
Pt g_progFrom{};
bool g_hopDone = false;                       // this stuck spell's hop was taken
struct Arc { bool on = false; Pt from{}, to{}; float up = 0.f; int64_t at = 0, ms = 0; };
Arc g_arc;
constexpr float kClearDirsDeg[] = {60.f, 90.f, 120.f, -60.f, -90.f, -120.f};   // KeepClear's rays, from his forward
constexpr float kClearSpeedCmS = 250.f;       // the most KeepClear moves him in a second
constexpr int64_t kClearEveryMs = 33;         // KeepClear's rays at most this often
float g_bodyRadiusCm = kBodyRadiusDefaultCm;  // set at his spawn from the mesh's bounds
float g_clearCm = 0.f;                        // the last push KeepClear wanted (a path point is passed this much further)
int64_t g_clearAt = 0;
struct Nav {
    std::vector<Pt> pts;
    int idx = 0;
    bool ok = false, blocked = false;
    Pt goal{};
    int64_t at = 0, nextLog = 0;
    int fails = 0;
    int64_t blockedSince = 0, unsweptUntil = 0, nextStuckLog = 0;   // the stuck timer (NowMs), 0 none
    Pt blockedFrom{};
};
Nav g_nav;

void* WorldCtx() {
    void* ctx = ActorLive() ? g_c.actor : coop::players::Registry::Get().Local();
    return ctx && R::IsLive(ctx) ? ctx : nullptr;
}

// The side lines' offset: the NavMesh's agent radius - 10 cm (read once it reads), else kSideFallbackCm.
float SweepSideCm() {
    static float sSide = 0.f;
    static int64_t sNextTry = 0;
    if (sSide > 0.f) return sSide;
    const int64_t now = NowMs();
    if (now >= sNextTry) {
        sNextTry = now + 5000;
        E::NavLimits n;
        if (E::ReadNavLimits(&n) && std::isfinite(n.radiusCm) && n.radiusCm - 10.f >= 5.f) {
            sSide = (std::min)(n.radiusCm - 10.f, kSweepRadiusCm);
            UE_LOGI("majin_buu: the sweep's side lines at %.0f cm (the NavMesh's agent radius %.0f - 10)", sSide,
                    n.radiusCm);
            return sSide;
        }
    }
    return kSideFallbackCm;
}

// The step `from` -> `to` (feet) blocked by a wall at his waist? `nx`/`ny` the wall's normal in plan, `by` the
// actor hit. A walkable face (a stair, a ramp, the ground) does not block. `middleOnly` (on a NavMesh path) sweeps his
// middle line alone; `lookCm` the look-ahead past the step.
bool StepBlocked(const Pt& from, const Pt& to, float* nx = nullptr, float* ny = nullptr, bool middleOnly = false,
                 float lookCm = kSweepRadiusCm, void** by = nullptr) {
    void* ctx = WorldCtx();
    float dx = to.x - from.x, dy = to.y - from.y;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (!ctx || len < 0.01f) return false;
    dx /= len;
    dy /= len;
    void* ignore[coop::players::kMaxPeers + 1];
    int nIgnore = coop::players::Registry::Get().LiveBodies(ignore, coop::players::kMaxPeers);
    if (ActorLive()) ignore[nIgnore++] = g_c.actor;
    const uint8_t statDyn[] = {0, 1};
    const float s = middleOnly ? 0.f : SweepSideCm();
    const float side[] = {0.f, s, -s};
    const bool narrow = NowMs() < g_narrowUntil;   // the stuck fallback: the belly line alone, as before
    const float baseZ = (std::max)(from.z, to.z);   // over the higher floor: a stair's riser is not a wall
    for (int k = 0; k < (middleOnly ? 1 : 3) * 3; ++k) {
        const int i = k / 3;
        if (narrow && k % 3 != 1) continue;
        const float up = kSweepUpsCm[k % 3];
        const float o = side[i];
        const float px = -dy * o, py = dx * o;
        const ue_wrap::FVector a{from.x + px, from.y + py, baseZ + up};
        const ue_wrap::FVector b{to.x + dx * lookCm + px, to.y + dy * lookCm + py, baseZ + up};
        ue_wrap::trace::Hit h;
        if (!ue_wrap::trace::LineHitForObjects(ctx, a, b, statDyn, k % 3 == 0 ? 1 : 2, ignore, nIgnore, &h) ||
            !h.blocked)
            continue;
        if (h.normal.Z >= kWalkableNormalZ) continue;
        if (by) *by = h.actor;
        if (nx && ny) {
            const float nl = std::sqrt(h.normal.X * h.normal.X + h.normal.Y * h.normal.Y);
            *nx = nl > 0.01f ? h.normal.X / nl : -dx;
            *ny = nl > 0.01f ? h.normal.Y / nl : -dy;
        }
        return true;
    }
    return false;
}

// One swept walking step toward `to`: WalkToward's move, undone when the sweep finds a wall, then slid along the
// wall if that way is clear. True once at `to` in plan. `onNav`: `to` is a NavMesh path point (the middle line
// alone, kNavLookCm ahead). Stuck (blocked over kStuckMs, moved under kStuckMovedCm): on a path the NavMesh's own
// step is taken unswept for kUnsweptMs; without one the step is tried turned 45 degrees either way.
bool WalkStepInner(const Pt& to, int64_t dtMs, bool onNav) {
    const int64_t now = NowMs();
    if (onNav && now < g_nav.unsweptUntil) {
        g_nav.blockedSince = 0;
        return WalkToward(to, dtMs);
    }
    const Pt before = g_c.pos;
    const bool there = WalkToward(to, dtMs);
    const float look = onNav ? kNavLookCm : kSweepRadiusCm;
    float nx = 0.f, ny = 0.f;
    void* by = nullptr;
    if (!StepBlocked(before, g_c.pos, &nx, &ny, onNav, look, &by)) {
        g_nav.blockedSince = 0;
        return there;
    }
    g_nav.blocked = true;
    const float mx = g_c.pos.x - before.x, my = g_c.pos.y - before.y;
    const float into = mx * nx + my * ny;
    const Pt slid{before.x + mx - into * nx, before.y + my - into * ny, before.z};
    g_c.pos = before;
    if (into < 0.f && Dist2D(before, slid) > 0.5f && !StepBlocked(before, slid, nullptr, nullptr, onNav, look)) {
        g_c.pos = slid;
        float z = 0.f;
        if (FloorZ(g_c.pos, z)) g_c.pos.z = z;
    }
    // the stuck timer
    if (g_nav.blockedSince == 0 || Dist2D(g_c.pos, g_nav.blockedFrom) >= kStuckMovedCm) {
        g_nav.blockedSince = now;
        g_nav.blockedFrom = g_c.pos;
        return false;
    }
    if (now - g_nav.blockedSince <= kStuckMs) return false;
    if (now >= g_nav.nextStuckLog) {
        g_nav.nextStuckLog = now + 1000;
        const std::wstring cls = by && R::IsLive(by) ? R::ClassNameOf(by) : L"?";
        UE_LOGW("majin_buu: stuck at (%.0f,%.0f,%.0f) blocked by %ls (phase %u, %s)", g_c.pos.x, g_c.pos.y,
                g_c.pos.z, cls.c_str(), static_cast<unsigned>(g_c.phase),
                onNav ? "on a path: its step unswept for a second" : "no path: tries 45 degrees either way");
    }
    if (onNav) {
        g_nav.unsweptUntil = now + kUnsweptMs;
        g_nav.blockedSince = 0;
        g_nav.blocked = false;   // keep the path he is on; it is walked unswept
        return WalkToward(to, dtMs);
    }
    const Pt cur = g_c.pos;
    constexpr float kC = 0.70710678f;
    for (const float sgn : {1.f, -1.f}) {
        const float rx = mx * kC - my * kC * sgn, ry = mx * kC * sgn + my * kC;
        const Pt turned{cur.x + rx, cur.y + ry, cur.z};
        if (Dist2D(cur, turned) > 0.5f && !StepBlocked(cur, turned)) {
            g_c.pos = turned;
            float z = 0.f;
            if (FloorZ(g_c.pos, z)) g_c.pos.z = z;
            return false;
        }
    }
    return false;
}

// Kam 12-11: after each step, his body held off the walls and shelves at his sides: rays out to his real body radius
// at his knees (static), belly and chest (static + dynamic); each hit nearer than the radius pushes him away by the
// difference. Opposite walls cancel, so a hall narrower than his body keeps him on its middle line. The push is capped
// at kClearSpeedCmS and not taken into a wall (the middle sweep). The food he walks to is ignored.
void KeepClear(float walkX, float walkY) {
    const int64_t now = NowMs();
    if (now < g_narrowUntil) { g_clearCm = 0.f; return; }
    if (now - g_clearAt < kClearEveryMs) return;
    const int64_t dt = g_clearAt == 0 ? kClearEveryMs : (std::min<int64_t>)(now - g_clearAt, 200);
    g_clearAt = now;
    void* ctx = WorldCtx();
    if (!ctx) return;
    void* ignore[coop::players::kMaxPeers + 2];
    int nIgnore = coop::players::Registry::Get().LiveBodies(ignore, coop::players::kMaxPeers);
    if (ActorLive()) ignore[nIgnore++] = g_c.actor;
    if (g_r.food && R::IsLiveByIndex(g_r.food, g_r.foodIdx)) ignore[nIgnore++] = g_r.food;
    const uint8_t statDyn[] = {0, 1};
    const float rad = g_bodyRadiusCm;
    const float fwd = (g_c.yaw) * 3.14159265f / 180.f;
    float pushX = 0.f, pushY = 0.f;
    for (const float deg : kClearDirsDeg) {
        const float a = fwd + deg * 3.14159265f / 180.f;
        const float dx = std::cos(a), dy = std::sin(a);
        float nearest = rad;
        for (int k = 0; k < 3; ++k) {
            const float up = kSweepUpsCm[k];
            const ue_wrap::FVector from{g_c.pos.x, g_c.pos.y, g_c.pos.z + up};
            const ue_wrap::FVector to{g_c.pos.x + dx * rad, g_c.pos.y + dy * rad, g_c.pos.z + up};
            ue_wrap::trace::Hit h;
            if (!ue_wrap::trace::LineHitForObjects(ctx, from, to, statDyn, k == 0 ? 1 : 2, ignore, nIgnore, &h) ||
                !h.blocked || h.normal.Z >= kWalkableNormalZ)
                continue;
            const float d = std::sqrt((h.point.X - from.X) * (h.point.X - from.X) +
                                      (h.point.Y - from.Y) * (h.point.Y - from.Y));
            if (d < nearest) nearest = d;
        }
        if (nearest < rad) {
            pushX -= dx * (rad - nearest);
            pushY -= dy * (rad - nearest);
        }
    }
    // six rays, three a side: the sum is about three times one side's overlap
    pushX /= 3.f;
    pushY /= 3.f;
    // Kam 12-11 (2): never against his walk -- the part of the push back along it is dropped, so a wall by a path
    // point or a stairwell narrower than him slows nothing; he only slides sideways off the walls (or on).
    if (const float wl = std::sqrt(walkX * walkX + walkY * walkY); wl > 0.01f) {
        const float ux = walkX / wl, uy = walkY / wl;
        const float along = pushX * ux + pushY * uy;
        if (along < 0.f) {
            pushX -= along * ux;
            pushY -= along * uy;
        }
    }
    float len = std::sqrt(pushX * pushX + pushY * pushY);
    g_clearCm = len;
    if (len < 0.5f) return;
    const float cap = kClearSpeedCmS * static_cast<float>(dt) / 1000.f;
    if (len > cap) {
        pushX *= cap / len;
        pushY *= cap / len;
        len = cap;
    }
    const Pt to{g_c.pos.x + pushX, g_c.pos.y + pushY, g_c.pos.z};
    if (StepBlocked(g_c.pos, to, nullptr, nullptr, true, 0.f)) return;
    g_c.pos = to;
    float z = 0.f;
    if (FloorZ(g_c.pos, z)) g_c.pos.z = z;
}

// The arc's place now; false once it has landed (his feet put on the floor under it).
bool ArcTick(int64_t now) {
    if (!g_arc.on) return false;
    const float t = (std::min)(1.f, static_cast<float>(now - g_arc.at) / static_cast<float>(g_arc.ms));
    const float e = t * t * (3.f - 2.f * t);
    g_c.pos.x = g_arc.from.x + (g_arc.to.x - g_arc.from.x) * e;
    g_c.pos.y = g_arc.from.y + (g_arc.to.y - g_arc.from.y) * e;
    g_c.pos.z = g_arc.from.z + (g_arc.to.z - g_arc.from.z) * e + g_arc.up * std::sin(t * 3.14159265f);
    if (t < 1.f) return true;
    g_arc.on = false;
    float z = 0.f;
    if (FloorZ(g_c.pos, z)) g_c.pos.z = z;
    return false;
}

void StartArc(const Pt& to, float up, int64_t ms, int64_t now) {
    g_arc = Arc{true, g_c.pos, to, up, now, ms};
    if (Dist2D(g_c.pos, to) > 5.f) g_c.yaw = YawTo(g_c.pos, to);
}

// A belly-high line between two points is clear of walls (WorldStatic + WorldDynamic, players and himself ignored).
bool LineClear(const Pt& a, const Pt& b, float up) {
    void* ctx = WorldCtx();
    if (!ctx) return false;
    void* ignore[coop::players::kMaxPeers + 1];
    int nIgnore = coop::players::Registry::Get().LiveBodies(ignore, coop::players::kMaxPeers);
    if (ActorLive()) ignore[nIgnore++] = g_c.actor;
    const uint8_t statDyn[] = {0, 1};
    ue_wrap::trace::Hit h;
    const ue_wrap::FVector fa{a.x, a.y, a.z + up}, fb{b.x, b.y, b.z + up};
    return ue_wrap::trace::LineHitForObjects(ctx, fa, fb, statDyn, 2, ignore, nIgnore, &h) && !h.blocked;
}

// A spot he may be put on: the NavMesh's point near `p`, a floor under it, no wall within kRoomCm at his belly or
// chest in eight ways, a clear line down from over his head (not inside anything), and no player within his body.
bool RoomAt(const Pt& p, Pt& out) {
    void* ctx = WorldCtx();
    if (!ctx) return false;
    ue_wrap::FVector nav{p.x, p.y, p.z};
    const ue_wrap::FVector ext{100.f, 100.f, 200.f};
    if (!E::ProjectToNav(ctx, ue_wrap::FVector{p.x, p.y, p.z}, ext, &nav)) nav = ue_wrap::FVector{p.x, p.y, p.z};
    Pt c{nav.X, nav.Y, nav.Z};
    float z = 0.f;
    if (!FloorZ(c, z)) return false;
    c.z = z;
    if (!LineClear(Pt{c.x, c.y, c.z + 230.f}, c, 20.f)) return false;   // from over his head down to his knees
    for (int i = 0; i < 8; ++i) {
        const float a = static_cast<float>(i) * 0.78539816f;
        const Pt e{c.x + std::cos(a) * kRoomCm, c.y + std::sin(a) * kRoomCm, c.z};
        if (!LineClear(c, e, 100.f) || !LineClear(c, e, 160.f)) return false;
    }
    for (const Target& t : LivePlayers())
        if (Dist2D(t.at, c) < g_bodyRadiusCm + 40.f && std::fabs(t.at.z - 90.f - c.z) < 200.f) return false;
    out = c;
    return true;
}

// The relocation: the next clear spot on his way -- the path's points from the one he is on, then the goal; each
// tried at 1/2, 3/4 of the way to it and at itself, with a clear line to it at his chest. False when none has room.
bool Relocate(const Pt& goal, int64_t now) {
    std::vector<Pt> tries;
    if (g_nav.ok)
        for (int i = g_nav.idx; i < static_cast<int>(g_nav.pts.size()) && tries.size() < 12; ++i)
            tries.push_back(g_nav.pts[i]);
    tries.push_back(goal);
    for (const Pt& p : tries)
        for (const float f : {0.5f, 0.75f, 1.f}) {   // nearer first
            const Pt q{g_c.pos.x + (p.x - g_c.pos.x) * f, g_c.pos.y + (p.y - g_c.pos.y) * f,
                       g_c.pos.z + (p.z - g_c.pos.z) * f};
            if (Dist2D(q, g_c.pos) < kStuckMovedCm) continue;
            Pt at{};
            if (!RoomAt(q, at) || !LineClear(g_c.pos, at, 120.f)) continue;   // never floated through a wall
            StartArc(at, kFloatUpCm, kFloatMs, now);
            g_nav.blocked = true;   // a fresh path from where he lands
            UE_LOGW("majin_buu: stuck %lld ms at (%.0f,%.0f,%.0f) -- he floats over to (%.0f,%.0f,%.0f)",
                    static_cast<long long>(kRelocateAfterMs), g_c.pos.x, g_c.pos.y, g_c.pos.z, at.x, at.y, at.z);
            return true;
        }
    UE_LOGW("majin_buu: stuck %lld ms at (%.0f,%.0f,%.0f) -- no clear spot on his way to float to; tried %zu",
            static_cast<long long>(kRelocateAfterMs), g_c.pos.x, g_c.pos.y, g_c.pos.z, tries.size() * 3);
    return false;
}

bool WalkStep(const Pt& to, int64_t dtMs, bool onNav = false) {
    const int64_t now = NowMs();
    if (g_lastWalkAt == 0 || now - g_lastWalkAt > 500) {   // a new walk (or one after a pause): a fresh stuck clock
        g_progAt = now;
        g_progFrom = g_c.pos;
        g_hopDone = false;
        if (g_arc.on && now - g_lastWalkAt > 500) {          // an arc left mid-air: put him down where he is
            g_arc.on = false;
            float z = 0.f;
            if (FloorZ(g_c.pos, z)) g_c.pos.z = z;
        }
    }
    g_lastWalkAt = now;
    if (ArcTick(now)) return false;
    const Pt before = g_c.pos;
    bool there = WalkStepInner(to, dtMs, onNav);
    KeepClear(to.x - before.x, to.y - before.y);
    // a goal KeepClear holds him off (by a wall) counts as reached as near as the push allows
    if (!there && Dist2D(g_c.pos, to) <= kPathPointCm + (std::min)(g_clearCm, g_bodyRadiusCm)) there = true;
    // the stuck recovery (Kam 12-11 (3)), by how long he has walked without kStuckMovedCm of progress
    if (there || Dist2D(g_c.pos, g_progFrom) >= kStuckMovedCm) {
        g_progAt = now;
        g_progFrom = g_c.pos;
        g_hopDone = false;
        return there;
    }
    const int64_t stuck = now - g_progAt;
    if (stuck >= kNarrowAfterMs && now >= g_narrowUntil && stuck < kNarrowAfterMs + kNarrowForMs) {
        g_narrowUntil = now + kNarrowForMs;
        UE_LOGW("majin_buu: no progress for %lld ms at (%.0f,%.0f,%.0f) -- the narrow wall test (belly line, no side "
                "push) for %lld ms", static_cast<long long>(stuck), g_c.pos.x, g_c.pos.y, g_c.pos.z,
                static_cast<long long>(kNarrowForMs));
    }
    if (stuck >= kHopAfterMs && !g_hopDone) {
        g_hopDone = true;
        const float dx = to.x - g_c.pos.x, dy = to.y - g_c.pos.y;
        const float d = std::sqrt(dx * dx + dy * dy);
        Pt land = g_c.pos;   // straight up when the way on is not clear
        if (d > 1.f) {
            const float on = (std::min)(kHopOnCm, d);
            const Pt fwd{g_c.pos.x + dx / d * on, g_c.pos.y + dy / d * on, g_c.pos.z};
            float z = 0.f;
            if (LineClear(g_c.pos, fwd, kHopUpCm + 60.f) && FloorZ(fwd, z) && std::fabs(z - g_c.pos.z) < 150.f)
                land = Pt{fwd.x, fwd.y, z};
        }
        StartArc(land, kHopUpCm, kHopMs, now);
        UE_LOGW("majin_buu: stuck %lld ms at (%.0f,%.0f,%.0f) -- he hops %s", static_cast<long long>(stuck), g_c.pos.x,
                g_c.pos.y, g_c.pos.z, Dist2D(land, g_c.pos) > 1.f ? "up and on along his way" : "straight up");
    }
    if (stuck >= kRelocateAfterMs) {
        Relocate(to, now);
        g_progAt = now;          // the clock starts over from here, landed or not (the next spell hops again)
        g_progFrom = g_c.pos;
        g_hopDone = false;
    }
    return there;
}

// No path: the nearest closed door (of the base's, listed by BashDoors) within kDoorDetourCm that is nearer the goal
// than he is -- the navmesh may hold a closed door shut. False when none.
bool DoorDetour(const Pt& goal, Pt& out) {
    float bestD = kDoorDetourCm;
    bool found = false;
    for (const Run::DoorAt& d : g_r.doors) {
        if (d.bashed || !R::IsLiveByIndex(d.door, d.idx)) continue;
        bool open = true;
        if (!ue_wrap::door::TryReadOpenIntent(d.door, open) || open) continue;
        const float dd = Dist2D(g_c.pos, d.at);
        if (dd < bestD && Dist2D(d.at, goal) < Dist2D(g_c.pos, goal)) {
            bestD = dd;
            out = d.at;
            found = true;
        }
    }
    return found;
}

// Asks the NavMesh for his way to `goal`; a start or end off the mesh is projected onto it and asked again once.
void Repath(const Pt& goal, int64_t now) {
    g_nav.at = now;
    g_nav.goal = goal;
    g_nav.blocked = false;
    g_nav.idx = 1;   // the query's own first point is its start
    g_nav.pts.clear();
    std::vector<ue_wrap::FVector> pts;
    void* ctx = WorldCtx();
    const ue_wrap::FVector from{g_c.pos.x, g_c.pos.y, g_c.pos.z}, to{goal.x, goal.y, goal.z};
    bool ok = ctx && E::FindNavPath(ctx, from, to, pts);
    if (ctx && !ok) {
        const ue_wrap::FVector ext{150.f, 150.f, 300.f};
        ue_wrap::FVector f2 = from, t2 = to;
        const bool pf = E::ProjectToNav(ctx, from, ext, &f2), pt = E::ProjectToNav(ctx, to, ext, &t2);
        if (pf || pt) ok = E::FindNavPath(ctx, f2, t2, pts);
    }
    const char* why = !ctx ? "no world context" : !ok ? "no path" : nullptr;
    if (ok) {
        const ue_wrap::FVector& last = pts.back();
        if (Dist2D(Pt{last.X, last.Y, last.Z}, goal) > kPathArriveCm) { ok = false; why = "partial"; }
    }
    g_nav.ok = ok;
    if (ok)
        for (const ue_wrap::FVector& v : pts) g_nav.pts.push_back(Pt{v.X, v.Y, v.Z});
    g_nav.fails = ok ? 0 : g_nav.fails + 1;
    if (now >= g_nav.nextLog) {
        g_nav.nextLog = now + 1000;
        if (ok)
            UE_LOGI("majin_buu: nav path (phase %u) (%.0f,%.0f,%.0f) -> (%.0f,%.0f,%.0f): %zu points",
                    static_cast<unsigned>(g_c.phase), from.X, from.Y, from.Z, to.X, to.Y, to.Z, g_nav.pts.size());
        else
            UE_LOGW("majin_buu: nav path (phase %u) (%.0f,%.0f,%.0f) -> (%.0f,%.0f,%.0f): %s (%d in a row) -- "
                    "straight at it, swept", static_cast<unsigned>(g_c.phase), from.X, from.Y, from.Z, to.X, to.Y,
                    to.Z, why, g_nav.fails);
    }
}

// Walks him toward `goal` along a NavMesh path, every step swept. True once at `goal` in plan.
bool NavWalk(const Pt& goal, int64_t dtMs) {
    const int64_t now = NowMs();
    const bool moved = g_nav.at == 0 || Dist2D(goal, g_nav.goal) > kRepathMovedCm;
    const bool stale = g_nav.blocked || !g_nav.ok || g_nav.idx >= static_cast<int>(g_nav.pts.size());
    if (moved || (stale && now - g_nav.at >= kRepathEveryMs)) Repath(goal, now);
    if (!g_nav.ok) {
        Pt door{};
        if (DoorDetour(goal, door)) {   // toward the shut door; BashDoors breaks it at kDoorBashCm
            WalkStep(door, dtMs);
            return false;
        }
        return WalkStep(goal, dtMs);
    }
    const int n = static_cast<int>(g_nav.pts.size());
    // Kam 12-11: a point KeepClear holds him off (one by a wall) is passed as near as the push allows
    const float passCm = kPathPointCm + (std::min)(g_clearCm, g_bodyRadiusCm);
    while (g_nav.idx < n && Dist2D(g_c.pos, g_nav.pts[g_nav.idx]) <= passCm) ++g_nav.idx;
    if (g_nav.idx < n) {
        if (WalkStep(g_nav.pts[g_nav.idx], dtMs, true)) ++g_nav.idx;
        return false;
    }
    return WalkStep(goal, dtMs);
}

bool WalkPath(const Pt* path, int n, int64_t dtMs) {
    if (g_r.pathIdx < n && NavWalk(path[g_r.pathIdx], dtMs)) ++g_r.pathIdx;
    return g_r.pathIdx >= n;
}

// HOST, indoors: a closed door near him is broken open -- a swing, then the door's own hit and doorOpen, as the front
// door's battering does. The base's doors are listed once as he comes in (they do not move). True while a bash holds
// him (the swing playing).
bool BashDoors(int64_t ms) {
    if (g_r.bashAt != 0) {
        if (ms < g_r.bashAt) return true;
        if (g_r.bashDoor && R::IsLiveByIndex(g_r.bashDoor, g_r.bashIdx)) {
            ue_wrap::door::CallHit(g_r.bashDoor, ActorLive() ? g_c.actor : nullptr, kDoorHitDamage);
            const bool opened = ue_wrap::door::CallDoorOpen(g_r.bashDoor, true);
            UE_LOGI("majin_buu: he breaks a door open (doorOpen %d)", opened ? 1 : 0);
        }
        g_r.bashAt = 0;
        g_r.bashDoor = nullptr;
        return ms < g_r.attackEnd;
    }
    if (ms < g_r.attackEnd || ms < g_r.nextDoorLook) return false;   // never in the middle of a swing at a player
    g_r.nextDoorLook = ms + kDoorLookMs;
    if (!g_r.doorsListed) {
        g_r.doorsListed = true;
        for (void* d : R::FindObjectsByClass(L"door_C")) {
            if (!d || !R::IsLive(d) || R::NameStartsWith(R::NameOf(d), L"Default__")) continue;
            const Pt at = PlaceOf(d);
            if (!InBase(at) && !OnDoorPath(at) && Dist3D(at, kFrontDoor) > kDoorFindCm) continue;
            g_r.doors.push_back({d, R::InternalIndexOf(d), at});
        }
        UE_LOGI("majin_buu: %zu doors in his way indoors", g_r.doors.size());
    }
    for (Run::DoorAt& d : g_r.doors) {
        if (d.bashed || ms < d.nextSwing || !R::IsLiveByIndex(d.door, d.idx) || Dist2D(g_c.pos, d.at) > kDoorBashCm)
            continue;
        bool open = true;
        if (!ue_wrap::door::TryReadOpenIntent(d.door, open) || open) continue;
        const uint8_t clip = kShove;   // he shoves it open (Cell swings at it)
        const int64_t len = static_cast<int64_t>(kClipDefs[clip].seconds * 1000.f);
        // up to kDoorMaxSwings per door, kDoorReswingMs apart: a door that does not open is not swung at forever
        if (++d.swings >= kDoorMaxSwings) d.bashed = true;
        d.nextSwing = ms + len + kDoorReswingMs;
        if (d.swings > 1)
            UE_LOGI("majin_buu: a door still shut -- swing %d of %d", d.swings, kDoorMaxSwings);
        SetClip(clip, true);
        g_c.yaw = YawTo(g_c.pos, d.at);
        g_r.attackEnd = ms + len;
        g_r.bashAt = ms + len * 45 / 100;
        g_r.bashDoor = d.door;
        g_r.bashIdx = d.idx;
        return true;
    }
    return false;
}

Pt HoverPoint() {
    Pt best{kHoverX, kHoverY, kHoverZ};
    float bestD = kWindowFindCm;
    for (void* w : R::FindObjectsByClass(L"d_window_C")) {
        if (!w || !R::IsLive(w) || !R::NameStartsWith(R::NameOf(w), L"newbaseWindow")) continue;
        const Pt at = PlaceOf(w);
        const float d = Dist3D(at, Pt{kWindowX, kWindowY, kWindowZ});
        if (d < bestD) { bestD = d; best = Pt{at.x + kHoverOutCm, at.y, kHoverZ}; }
    }
    UE_LOGI("majin_buu: the main window %s -- he hovers at (%.0f, %.0f, %.0f)",
            bestD < kWindowFindCm ? "found live" : "not found (the snapshot's place)", best.x, best.y, best.z);
    return best;
}
Pt g_hover{kHoverX, kHoverY, kHoverZ};

void* FindFrontDoor() {
    void* best = nullptr;
    float bestD = kDoorFindCm;
    for (void* d : R::FindObjectsByClass(L"door_C")) {
        if (!d || !R::IsLive(d) || R::NameStartsWith(R::NameOf(d), L"Default__")) continue;
        const float dd = Dist3D(PlaceOf(d), kFrontDoor);
        if (dd < bestD) { bestD = dd; best = d; }
    }
    return best;
}

// ---- the copy (perfect_cell's SpawnCopy, with no event state: he is a guest, not a boss) ----

void SpawnCopy(const Pt& feet) {
    if (ActorLive() || g_c.spawnTried) return;
    const int64_t now = NowMs();
    if (now < g_c.nextSpawnAt) return;
    g_c.nextSpawnAt = now + 2000;
    void* mesh = ue_wrap::asset_load::LoadObjectByPath(kMeshPath);
    if (!mesh || R::ClassNameOf(mesh) != L"SkeletalMesh") {
        g_c.spawnTried = true;   // a missing pak does not come back by trying again
        UE_LOGW("majin_buu: his mesh %ls did not load (%ls) -- the buu pak is missing; the visit runs unseen",
                kMeshPath, mesh ? R::ClassNameOf(mesh).c_str() : L"not found");
        return;
    }
    g_meshPin.Pin(mesh);
    void* cls = R::FindClass(L"SkeletalMeshActor");
    void* actor = cls ? E::SpawnActor(cls, ue_wrap::FVector{feet.x, feet.y, feet.z}) : nullptr;
    void* comp = actor ? SkelComp(actor) : nullptr;
    if (!actor || !comp || !E::SetSkeletalMesh(comp, mesh)) {
        UE_LOGW("majin_buu: his copy was not made (class %p actor %p component %p)", cls, actor, comp);
        if (actor) E::DestroyActor(actor);
        return;
    }
    g_c.actor = actor;
    g_c.actorIdx = R::InternalIndexOf(actor);
    g_c.comp = comp;
    E::SetActorEnableCollision(actor, false);
    E::SetActorScale3D(actor, ue_wrap::FVector{1.f, 1.f, 1.f});
    ue_wrap::FVector o{}, ext{};
    float boundsScale = 0.f;
    if (E::GetActorBounds(actor, false, o, ext) && ext.Z > 5.f) boundsScale = kHeightCm / (2.f * ext.Z);
    g_c.feetOffset = 0.f;
    const Pt at = PlaceOf(actor);
    if (E::GetActorBounds(actor, false, o, ext) && ext.Z > 5.f) g_c.feetOffset = at.z - (o.Z - ext.Z);
    // Kam 12-11: his body's real half width for the walls and his capsule -- the bounds' depth (Y: the mesh faces +Y,
    // the actor not turned yet, so his arms spread on X), belly and cape, held to a sane band.
    g_bodyRadiusCm = kBodyRadiusDefaultCm;
    if (std::isfinite(ext.Y) && ext.Y > 5.f)
        g_bodyRadiusCm = (std::max)(kBodyRadiusMinCm, (std::min)(kBodyRadiusMaxCm, ext.Y * kBodyRadiusOfBounds));
    UE_LOGI("majin_buu: his body radius %.0f cm (bounds half extents x %.0f y %.0f)", g_bodyRadiusCm, ext.X, ext.Y);
    LoadAnims();
    g_c.shownClip = 0xFF;
    PlaceActor(feet, g_c.yaw);
    coop::visitor_light::Attach(actor, comp, kChestAboveFeet, g_c.feetOffset, 1.f, kYawOffset);   // Kam 12-11: seen at night
    // Kam 12-11: his capsule (pushes props on the host, players on every peer), on while he is on his feet
    g_c.body = coop::visitor_body::Add(actor, comp, g_bodyRadiusCm, kHeightCm * 0.5f, g_c.feetOffset, 1.f, IsHost());
    // Kam 12-12: the game's event state, on his actor as Perfect Cell's is; his own music plays, so the game's event
    // track is kept quiet (true), as Cell's is.
    g_c.eventSet = ue_wrap::votv_lib::SetEvent(true, true, actor);
    UE_LOGI("majin_buu: his copy stands (%p), bounds %.0f cm (a bounds-forced scale would be %.2f; kept 1.0), feet %.0f "
            "cm under its origin, event state set %d", actor, 2.f * ext.Z, boundsScale, g_c.feetOffset,
            g_c.eventSet ? 1 : 0);
}

void BeginLocal(const Pt& feet, uint32_t eventMs) {
    if (g_c.active) return;
    g_c = Copy{};
    g_c.active = true;
    g_c.startAt = NowMs() - static_cast<int64_t>(eventMs);
    g_c.pos = g_c.target = feet;
    SpawnCopy(feet);
    HV::WorldWarm(kBuuSfx);
    UE_LOGI("majin_buu: the visit began here at %u ms of its clock", eventMs);
}

void EndLocal(const char* why) {
    if (!g_c.active) return;
    if (g_c.placedVoice) HV::ChatStopAt();
    const bool eventCleared = ActorLive() && g_c.eventSet && ue_wrap::votv_lib::SetEvent(false, true, g_c.actor);
    if (ActorLive()) E::DestroyActor(g_c.actor);
    UE_LOGI("majin_buu: the visit ended here (%s), event state cleared %d", why, eventCleared ? 1 : 0);
    g_c = Copy{};
}

// ---- a line (both roles) ----

// The body of peer slot `slot` (its capsule's centre), the local player's included. False when none stands.
bool BodyAt(int slot, Pt& out) {
    auto& reg = coop::players::Registry::Get();
    if (slot == reg.LocalPeerId()) {
        void* me = reg.Local();
        if (!me || !R::IsLive(me)) return false;
        out = PlaceOf(me);
        return true;
    }
    if (slot < 0 || slot >= coop::players::kMaxPeers) return false;
    coop::RemotePlayer* rp = reg.Puppet(static_cast<uint8_t>(slot));
    void* a = rp ? rp->GetActor() : nullptr;
    if (!a || !R::IsLive(a)) return false;
    out = PlaceOf(a);
    return true;
}

// Plays line `order` of `scene` here: the chatter.tsv row's clip when this peer has it (a BUU line at his copy, a
// player's -- GOKU, KAI, JACK, MIKU, LINK -- at `speaker`'s body; `aside` a BUU_REACT aside at kAsideGain alongside
// his line), and the subtitle within 30 m of whoever says it. Returns the line's length in ms (the row's, else the
// clip's, else a reading time from the text); 0 when the line has neither text nor clip here.
int PlayLine(uint8_t scene, int order, uint8_t speaker, bool aside) {
    if (scene > N::kBuuSceneLast) return 0;
    const ScriptLine* sl = ScriptOf(scene, order);
    coop::hero_chatter::EventLine row;
    const bool haveRow = FindRow(scene, order, row);
    const bool visitor = speaker == N::kStorySpeakerVisitor;
    const std::string role = visitor ? std::string("BUU") : RoleOf(scene, order);
    const std::string who = SpeakerName(!visitor && role == "BUU" ? std::string("GOKU") : role);
    const std::string text = haveRow && !row.text.empty() ? row.text : (sl ? sl->text : "");
    if (text.empty() && !(haveRow && row.hasClip)) return 0;
    int ms = haveRow && row.durMs > 0 ? row.durMs : 0;
    bool played = false;
    auto& reg = coop::players::Registry::Get();
    const bool localSpeaker = !visitor && speaker == reg.LocalPeerId();
    Pt at{g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestAboveFeet};
    if (!visitor && !BodyAt(speaker, at)) at = Pt{g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestAboveFeet};
    if (haveRow && row.hasClip) {
        const int clipMs = HV::ChatLoad(row.file, row.path);
        if (clipMs > 0) {
            if (ms <= 0) ms = clipMs;
            if (visitor) played = HV::ChatPlayAt(row.file, at.x, at.y, at.z);
            else if (aside) played = HV::ChatPlayAside(row.file, speaker, localSpeaker, kAsideGain);
            else played = HV::ChatPlay(row.file, speaker, localSpeaker, true);   // a story line
            if (visitor) g_c.placedVoice = played;
        }
    }
    if (ms <= 0) ms = std::clamp(static_cast<int>(text.size()) * 60 + 800, 1800, 9000);
    bool near = localSpeaker && !text.empty();
    if (!near && !text.empty()) {
        void* me = reg.Local();
        near = me && R::IsLive(me) && Dist3D(PlaceOf(me), at) <= kHearCm;
    }
    if (near) coop::chat_feed::Push(who + ": " + text, coop::chat_feed::Keep::Transient);
    UE_LOGI("majin_buu: %s line %d by %s (speaker %u)%s%s%s, %d ms", kSceneIds[scene], order, role.c_str(),
            static_cast<unsigned>(speaker), aside ? " [aside]" : "", played ? " (voiced)" : " (subtitle only)",
            near ? "" : ", too far to subtitle", ms);
    return ms;
}

// Every peer: a footstep at each foot contact of the walk clip showing on its copy (see kStepContactS).
void TickSteps() {
    const bool ground = g_c.phase == kPhApproach || g_c.phase == kPhEnter || g_c.phase == kPhEat ||
                        g_c.phase == kPhLeave;
    if (g_c.walkFrom == 0 || g_c.shownClip != kWalk || !ground || !ActorLive()) return;
    // clip seconds played since the walk started (it loops every kClipDefs[kWalk].seconds)
    const double c = static_cast<double>(NowMs() - g_c.walkFrom) / 1000.0 * kClipDefs[kWalk].rate;
    const double len = kClipDefs[kWalk].seconds;
    int64_t n = 0;
    for (float at : kStepContactS)
        if (c >= at) n += static_cast<int64_t>(std::floor((c - at) / len)) + 1;
    if (n <= g_c.stepsDone) return;
    g_c.stepsDone = n;
    const bool moved = Dist2D(g_c.pos, g_c.stepFrom) >= kStepMinMoveCm;
    g_c.stepFrom = g_c.pos;
    if (!moved) return;
    if (HV::WorldPlay(kStepChannel, kBuuSfx, HV::Event::Step, -1, false, g_c.pos.x, g_c.pos.y, g_c.pos.z + 10.f,
                      kStepGain, 0) >= 0)
        HV::WorldRange(kStepChannel, kStepRangeCm);
}

// Every peer: a chomp at each bob of the chew clip showing on its copy (see kChompChannel).
void TickChomp() {
    if (g_c.chewFrom == 0 || g_c.shownClip != kChew || !ActorLive()) return;
    const double c = static_cast<double>(NowMs() - g_c.chewFrom) / 1000.0 * kClipDefs[kChew].rate;
    if (c < kChompAtS) return;
    const int64_t n = static_cast<int64_t>(std::floor((c - kChompAtS) / kClipDefs[kChew].seconds)) + 1;
    if (n <= g_c.chompsDone) return;
    g_c.chompsDone = n;
    if (n > kChompsPerChew) return;
    if (HV::WorldPlay(kChompChannel, kBuuSfx, HV::Event::Chomp, -1, false, g_c.pos.x, g_c.pos.y,
                      g_c.pos.z + kMouthAboveFeet, kChompGain, 0) >= 0)
        HV::WorldRange(kChompChannel, kChompRangeCm);
}

// Every peer: the flight wind while his copy flies (see kFlyChannel). Kept apart from g_c, like the music, so the
// fade outlives the visit's end (EndLocal).
struct FlyTrack { bool on = false; int64_t from = 0, fadeFrom = 0; };
FlyTrack g_fly;

bool Flying() {
    if (!g_c.active || !ActorLive()) return false;
    switch (g_c.phase) {
    case kPhDescend:
    case kPhFlyUp: return true;
    case kPhApproach: return g_c.shownClip == kFloatDown;   // his landing
    case kPhLeave: return g_c.shownClip == kFloatF;         // floating out from the porch
    default: return false;
    }
}

void TickFly(int64_t now) {
    if (Flying()) {
        g_fly.fadeFrom = 0;
        if (g_fly.from == 0) g_fly.from = now;
        const float k = std::min(1.f, static_cast<float>(now - g_fly.from) / static_cast<float>(kFlyFadeInMs));
        const float z = g_c.pos.z + kChestAboveFeet;
        if (!HV::WorldPlaying(kFlyChannel)) {
            g_fly.on = HV::WorldPlay(kFlyChannel, kBuuSfx, HV::Event::FlyLoop, 0, false, g_c.pos.x, g_c.pos.y, z,
                                     kFlyGain * k, 0) >= 0;
            if (g_fly.on) HV::WorldRange(kFlyChannel, kFlyRangeCm);
            return;
        }
        g_fly.on = true;
        HV::WorldMove(kFlyChannel, g_c.pos.x, g_c.pos.y, z);
        HV::WorldGain(kFlyChannel, kFlyGain * k);
        return;
    }
    g_fly.from = 0;
    if (!g_fly.on) return;
    if (g_fly.fadeFrom == 0) g_fly.fadeFrom = now;
    const float k = 1.f - static_cast<float>(now - g_fly.fadeFrom) / static_cast<float>(kFlyFadeOutMs);
    if (k > 0.f) { HV::WorldGain(kFlyChannel, kFlyGain * k); return; }
    HV::WorldStop(kFlyChannel);
    g_fly = FlyTrack{};
}

// Every peer: his music (see kThemeChannel). Kept apart from g_c so a fade outlives the visit's end (EndLocal).
struct Track { bool on = false; int64_t from = 0, fadeFrom = 0, fadeInMs = 0; };
Track g_theme, g_dog;

// A track this peer no longer wants: faded to nothing over `ms` from the first tick it is unwanted, then stopped.
void FadeTrack(Track& t, int channel, int64_t now, int64_t ms) {
    t.from = 0;
    if (!t.on) return;
    if (t.fadeFrom == 0) t.fadeFrom = now;
    const float k = 1.f - static_cast<float>(now - t.fadeFrom) / static_cast<float>(ms);
    if (k > 0.f) { HV::WorldGain(channel, kMusicGain * k); return; }
    HV::WorldStop(channel);
    t = Track{};
}

// A track this peer wants: started (or started again, after a device reopen or a warm-up, as Cell's) `offsetMs` into
// it, at kMusicGain once `fadeInMs` (taken when it is first wanted) from then have passed.
void WantTrack(Track& t, int channel, int pick, int64_t now, int64_t offsetMs, int64_t fadeInMs) {
    t.fadeFrom = 0;
    if (t.from == 0) { t.from = now; t.fadeInMs = fadeInMs; }
    const float k = t.fadeInMs <= 0 ? 1.f
                                    : std::min(1.f, static_cast<float>(now - t.from) / static_cast<float>(t.fadeInMs));
    if (!HV::WorldPlaying(channel)) {
        HV::WorldWarm(kBuuSfx);
        t.on = HV::WorldPlay(channel, kBuuSfx, HV::Event::SleepLoop, pick, true, 0.f, 0.f, 0.f, kMusicGain * k,
                             static_cast<uint32_t>(std::max<int64_t>(0, offsetMs))) >= 0;
        return;
    }
    t.on = true;
    HV::WorldGain(channel, kMusicGain * k);
}

void TickMusic(int64_t now) {
    const bool on = g_c.active && g_c.phase >= kPhDescend && g_c.phase < kPhLeave;
    const bool walking = on && g_c.phase >= kPhApproach;
    if (on && !walking) WantTrack(g_theme, kThemeChannel, kThemePick, now, now - g_c.startAt, 0);
    else FadeTrack(g_theme, kThemeChannel, now, walking ? kCrossfadeMs : kMusicFadeMs);
    // crossfaded in under the theme's fade; a joiner who comes in mid-walk (no theme here) gets it at once
    if (walking) WantTrack(g_dog, kDogChannel, kDogPick, now, g_dog.from ? now - g_dog.from : 0,
                           g_theme.on ? kCrossfadeMs : 0);
    else FadeTrack(g_dog, kDogChannel, now, kMusicFadeMs);
}

// The copy follows its pose (a client eases toward the host's) and plays the clip the pose names.
void TickCopy(int64_t dtMs, bool host) {
    if (!g_c.active) return;
    coop::visitor_light::Tick();   // Kam 12-11: the night light follows him (on by night, off by day)
    if (!ActorLive() && g_c.actor) {   // gone under us (a level change)
        UE_LOGW("majin_buu: his copy is gone from the world -- made again once a player stands in one");
        g_c.actor = nullptr;
        g_c.comp = nullptr;
        g_c.eventSet = false;   // the event state went with the world; the new copy sets it again
        g_c.spawnTried = false;
        g_c.nextSpawnAt = 0;
    }
    if (!host) {
        const float d = Dist3D(g_c.pos, g_c.target);
        const float k = d > 1500.f ? 1.f : std::min(1.f, static_cast<float>(dtMs) / 1000.f * 10.f);
        g_c.pos.x += (g_c.target.x - g_c.pos.x) * k;
        g_c.pos.y += (g_c.target.y - g_c.pos.y) * k;
        g_c.pos.z += (g_c.target.z - g_c.pos.z) * k;
        const float dy = std::fmod(g_c.targetYaw - g_c.yaw + 540.f, 360.f) - 180.f;
        g_c.yaw += dy * k;
    }
    PlaceActor(g_c.pos, g_c.yaw);
    // Kam 12-11: his capsule on while he is on his feet (walking in, battering, inside, eating, walking out), off while
    // he floats down, hovers or flies -- nothing knocked off the roof on his way.
    {
        const bool floating = g_c.clip == kFloat || g_c.clip == kFloatF || g_c.clip == kFloatUp ||
                              g_c.clip == kFloatDown;
        const bool ground = (g_c.phase == kPhApproach || g_c.phase == kPhBatter || g_c.phase == kPhEnter ||
                             g_c.phase == kPhEat || g_c.phase == kPhLeave) && !floating;
        coop::visitor_body::Set(g_c.body, ground && ActorLive());
    }
    if (g_c.clip != g_c.shownClip || g_c.clipSeq != g_c.shownSeq) {
        const bool started = PlayClip(g_c.clip);
        if (started || !ActorLive()) {
            g_c.shownClip = g_c.clip;
            g_c.shownSeq = g_c.clipSeq;
            g_c.walkFrom = started && g_c.clip == kWalk ? NowMs() : 0;
            g_c.stepsDone = 0;
            g_c.stepFrom = g_c.pos;
            g_c.chewFrom = started && g_c.clip == kChew ? NowMs() : 0;
            g_c.chompsDone = 0;
        }
    }
    TickSteps();
    TickChomp();
    if (g_c.placedVoice) HV::ChatMoveAt(g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestAboveFeet);
}

// ---- the wire ----

N::StoryEventPayload PoseNow(uint8_t op) {
    N::StoryEventPayload p{};
    p.event = N::kStoryEventBuu;
    p.op = op;
    p.phase = g_c.phase;
    p.clip = g_c.clip;
    p.clipSeq = g_c.clipSeq;
    p.eventMs = static_cast<uint32_t>(std::max<int64_t>(0, EventMs()));
    p.x = g_c.pos.x;
    p.y = g_c.pos.y;
    p.z = g_c.pos.z;
    p.yaw = g_c.yaw;
    return p;
}

void Send(const N::StoryEventPayload& p, int onlySlot = -1) {
    auto* s = Sess();
    if (!s || !s->connected()) return;
    if (onlySlot >= 0) s->SendReliableToSlot(onlySlot, N::ReliableKind::StoryEvent, &p, sizeof(p));
    else s->SendReliable(N::ReliableKind::StoryEvent, &p, sizeof(p));
}

void SetClip(uint8_t clip, bool restart) {
    if (clip == g_c.clip && !restart) return;
    g_c.clip = clip;
    ++g_c.clipSeq;
    g_c.lastPoseAt = 0;   // sent at once
}

void SetPhase(uint8_t ph) {
    g_c.phase = ph;
    g_r.phaseAt = EventMs();
    g_r.pathIdx = 0;
    g_c.lastPoseAt = 0;
    UE_LOGI("majin_buu: phase %u at %lld ms", static_cast<unsigned>(ph), static_cast<long long>(g_r.phaseAt));
}

// HOST: a line here and on every peer; its length in ms.
int HostLine(const Step& st, bool aside = false) {
    const int ms = PlayLine(st.scene, st.order, st.speaker, aside);
    N::StoryEventPayload p = PoseNow(aside ? N::kStoryOpAside : N::kStoryOpLine);
    p.scene = st.scene;
    p.order = st.order;
    p.speaker = st.speaker;
    Send(p);
    return ms;
}

// HOST: the queue's next line once the last one is over. True while a line plays or waits.
bool TickLines(int64_t ms) {
    if (ms < g_r.lineFreeAt) return true;
    if (g_r.queue.empty()) return false;
    const Step st = g_r.queue.front();
    g_r.queue.erase(g_r.queue.begin());
    const int len = HostLine(st);
    g_r.lineFreeAt = ms + len + kLineGapMs;
    return true;
}
bool LineFree(int64_t ms) { return ms >= g_r.lineFreeAt && g_r.queue.empty(); }

void TickAsides(int64_t ms) {
    for (size_t i = 0; i < g_r.asides.size();) {
        if (ms >= g_r.asides[i].at) {
            HostLine(g_r.asides[i].st, true);
            g_r.asides.erase(g_r.asides.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
}

// HOST: one line of `scene` (lines `n` of it), never the last one twice, queued.
void QueueRandom(uint8_t scene, int& last) {
    const int n = SceneLines(scene);
    if (n <= 0) return;
    int pick = static_cast<int>(g_rng() % static_cast<unsigned>(n)) + 1;
    if (n > 1 && pick == last) pick = pick % n + 1;
    last = pick;
    g_r.queue.push_back(Step{scene, static_cast<uint8_t>(pick), N::kStorySpeakerVisitor});
}

// ---- the host's view of the players: the skin of a slot ----
const std::string& SkinOf(int slot, bool local) {
    return local ? coop::local_body::LocalSkinName() : coop::player_handshake::SkinForSlot(slot);
}

// HOST: the live Goku nearest him that is there (ThereFor: the perimeter or his earshot); -1 none. `onlySlot` >= 0
// checks just that slot (is the picked Goku still there?). Logs what it saw.
int PickGoku(const char* when, int onlySlot = -1) {
    int pick = -1, seen = 0;
    float best = 1e30f, farthest = -1.f;
    for (const Target& t : LivePlayers()) {
        if (onlySlot >= 0 && t.slot != onlySlot) continue;
        if (RoleOfSkin(SkinOf(t.slot, t.local)) != "GOKU") continue;
        ++seen;
        const float d = Dist3D(t.at, g_c.pos);
        if (!ThereFor(t.at, g_c.pos)) { farthest = std::max(farthest, d); continue; }
        if (d < best) { best = d; pick = t.slot; }
    }
    if (pick >= 0)
        UE_LOGI("majin_buu: %s -- Goku slot %d is there (%.0f cm from him; perimeter +%.0f cm or earshot %.0f cm)",
                when, pick, best, kPerimeterMarginCm, kBuuEarshotCm);
    else if (seen > 0)
        UE_LOGI("majin_buu: %s -- %d Goku in the session, none there (nearest out %.0f cm; perimeter +%.0f cm, "
                "earshot %.0f cm): no BUU_GOKU, kept for a later visit", when, seen, farthest, kPerimeterMarginCm,
                kBuuEarshotCm);
    else
        UE_LOGI("majin_buu: %s -- no Goku in the session", when);
    return pick;
}

// HOST, at the window: BUU_ARRIVE 1..n queued; the Goku nearest to him that is there (PickGoku) gets BUU_GOKU after
// it; every other hero within kHearCm of him an aside (BUU_REACT, one of their own lines at random) at a random
// moment of the speech.
void QueueArrival(int64_t ms) {
    const int nArrive = SceneLines(N::kBuuSceneArrive);
    int64_t total = 0;
    for (int i = 1; i <= nArrive; ++i) {
        g_r.queue.push_back(Step{N::kBuuSceneArrive, static_cast<uint8_t>(i), N::kStorySpeakerVisitor});
        coop::hero_chatter::EventLine row;
        const ScriptLine* sl = ScriptOf(N::kBuuSceneArrive, i);
        int len = FindRow(N::kBuuSceneArrive, i, row) && row.durMs > 0 ? row.durMs : 0;
        if (len <= 0 && sl) len = std::clamp(static_cast<int>(std::strlen(sl->text)) * 60 + 800, 1800, 9000);
        total += len + kLineGapMs;
    }
    g_r.speechEndAt = ms + total;
    // who is here
    struct Hero { int slot; std::string role; Pt at; };
    std::vector<Hero> heroes;
    for (const Target& t : LivePlayers()) {
        const std::string role = RoleOfSkin(SkinOf(t.slot, t.local));
        if (!role.empty()) heroes.push_back(Hero{t.slot, role, t.at});
    }
    g_r.gokuSlot = PickGoku("the window speech");
    // the asides' moments: spread over the speech, at least kAsideApartMs apart, in a random order of the heroes
    std::shuffle(heroes.begin(), heroes.end(), g_rng);
    const int64_t from = ms + kAsideFirstMs;
    const int64_t to = std::max(from, g_r.speechEndAt - kAsideTailMs);
    int64_t next = from;
    const int nReact = SceneLines(N::kBuuSceneReact);
    for (const Hero& h : heroes) {
        if (h.slot == g_r.gokuSlot) continue;   // Kam: that Goku never reacts; his BUU_GOKU follows the speech
        if (Dist3D(h.at, g_c.pos) > kHearCm) {   // Kam 12-11: a hero far off does not mutter
            UE_LOGI("majin_buu: slot %d (%s) is %.0f cm off (over %.0f) -- no BUU_REACT aside", h.slot,
                    h.role.c_str(), Dist3D(h.at, g_c.pos), kHearCm);
            continue;
        }
        std::vector<int> mine;
        for (int o = 1; o <= nReact; ++o)
            if (RoleOf(N::kBuuSceneReact, o) == h.role) mine.push_back(o);
        if (mine.empty()) continue;
        const int order = mine[g_rng() % mine.size()];
        const int64_t span = std::max<int64_t>(0, to - next);
        const int64_t at = next + (span > 0 ? static_cast<int64_t>(g_rng() % static_cast<unsigned>(std::min<int64_t>(span, 6000) + 1)) : 0);
        g_r.asides.push_back(Aside{std::min(at, to), Step{N::kBuuSceneReact, static_cast<uint8_t>(order),
                                                         static_cast<uint8_t>(h.slot)}});
        next = std::min(at, to) + kAsideApartMs;
        UE_LOGI("majin_buu: slot %d (%s) mutters BUU_REACT %d at +%lld ms", h.slot, h.role.c_str(), order,
                static_cast<long long>(std::min(at, to) - ms));
    }
    UE_LOGI("majin_buu: the window speech (%d lines, ~%lld ms)%s", nArrive, static_cast<long long>(total),
            g_r.gokuSlot >= 0 ? ", then BUU_GOKU with the nearest Goku" : ", no Goku there");
}

// HOST, a repeat visit with no speech: only pick the nearest Goku that is there for a BUU_GOKU he has not had yet.
void QueueArrivalGokuOnly(int64_t ms) {
    g_r.speechEndAt = ms;
    g_r.gokuSlot = PickGoku("a repeat visit");
}

// HOST: BUU_GOKU 1..n, each line by its role: BUU at his copy, GOKU and KAI at that Goku's body. Returns the lines
// queued (0: the scene has none here).
int QueueGoku() {
    const int n = SceneLines(N::kBuuSceneGoku);
    for (int i = 1; i <= n; ++i) {
        const std::string role = RoleOf(N::kBuuSceneGoku, i);
        const uint8_t sp = role == "BUU" ? N::kStorySpeakerVisitor : static_cast<uint8_t>(g_r.gokuSlot);
        g_r.queue.push_back(Step{N::kBuuSceneGoku, static_cast<uint8_t>(i), sp});
    }
    return std::max(n, 0);
}

// ---- the food (HOST) ----

std::vector<void*> g_foodClasses;
uint64_t g_foodClassVersion = ~uint64_t{0};

// prop_food_sync's walk: every live food of this world.
void CollectFood(std::vector<void*>& out) {
    struct Walk { void* world; std::vector<void*>* out; } walk{ue_wrap::world_identity::CurrentWorld(), &out};
    if (!walk.world) return;
    const uint64_t version = ue_wrap::object_index::ClassSetVersion();
    if (version != g_foodClassVersion) {
        g_foodClassVersion = version;
        g_foodClasses.clear();
        ue_wrap::object_index::ForEachClass(
            [](void*, void* cls, void*) {
                if (F::IsFoodClass(cls)) g_foodClasses.push_back(cls);
            },
            nullptr);
    }
    for (void* cls : g_foodClasses)
        ue_wrap::object_index::ForEachInstance(
            cls,
            [](void* ctx, void* obj, int32_t) {
                auto* w = static_cast<Walk*>(ctx);
                if (ue_wrap::world_identity::WorldOf(obj) == w->world) w->out->push_back(obj);
            },
            &walk);
}

// A food he may eat: live, not a class default, not a hand's own copy, on the base's ground floor.
bool Edible(void* f) {
    if (!f || !R::IsLive(f) || R::NameStartsWith(R::NameOf(f), L"Default__")) return false;
    if (coop::hand_item::IsHandAxisActor(f)) return false;
    for (const auto& s : g_r.skipped)
        if (s.first == f && R::IsLiveByIndex(f, s.second)) return false;
    const Pt p = PlaceOf(f);
    if (!std::isfinite(p.z) || p.z < kFoodZMin || p.z > kFoodZMax) return false;
    for (const Box& b : kBaseBoxes)
        if (p.x >= b.x0 - 60.f && p.x <= b.x1 + 60.f && p.y >= b.y0 - 60.f && p.y <= b.y1 + 60.f) return true;
    return false;
}

int CountFoodInBase() {
    std::vector<void*> all;
    CollectFood(all);
    int n = 0;
    for (void* f : all)
        if (Edible(f)) ++n;
    return n;
}

// The nearest food he may eat (in plan); false when none is left.
bool NearestFood(void*& out) {
    std::vector<void*> all;
    CollectFood(all);
    float best = 1e30f;
    out = nullptr;
    for (void* f : all) {
        if (!Edible(f)) continue;
        const float d = Dist2D(g_c.pos, PlaceOf(f));
        if (d < best) { best = d; out = f; }
    }
    return out != nullptr;
}

// The food in his hand goes: every hand on it lets go, then the host's own destroy (prop sync tells every peer).
void EatFood(void* f) {
    if (!f || !R::IsLiveByIndex(f, g_r.foodIdx)) return;
    const std::wstring cls = R::ClassNameOf(f);
    coop::remote_prop::ReleaseAnyHandOn(f);
    const bool gone = E::DestroyActor(f);
    ++g_r.eaten;
    UE_LOGI("majin_buu: he eats %ls (%d so far) -- %s", cls.c_str(), g_r.eaten, gone ? "gone" : "the destroy was REFUSED");
}

// ---- the shove (HOST; vegeta_drop's knock-back: a punch with no damage, on the player's own machine) ----

void Shove(const Target& t) {
    float dx = t.at.x - g_c.pos.x, dy = t.at.y - g_c.pos.y;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len > 1.f) { dx /= len; dy /= len; } else { dx = 1.f; dy = 0.f; }
    const ue_wrap::FVector body{dx * kShoveCmS, dy * kShoveCmS, 300.f};
    const ue_wrap::FVector bone{dx * kShoveCmS * 1.5f, dy * kShoveCmS * 1.5f, 400.f};
    const ue_wrap::FVector hitAt{t.at.x, t.at.y, t.at.z};
    bool ok = false;
    if (t.local) {
        ok = E::InvokePunch(t.body, body, bone, L"chest", 0.f, hitAt);
    } else {
        N::PlayerHitPayload p{};
        p.verb = N::kPlayerHitVerbPunch;
        p.bone = coop::player_hit::BoneIndex(L"chest");
        p.cue = N::kPlayerHitCueCell;   // the known cue of a mod visitor's punch (no damage, so nothing to scale)
        p.damage = 0.f;
        p.v0[0] = body.X; p.v0[1] = body.Y; p.v0[2] = body.Z;
        p.v1[0] = bone.X; p.v1[1] = bone.Y; p.v1[2] = bone.Z;
        p.v2[0] = hitAt.X; p.v2[1] = hitAt.Y; p.v2[2] = hitAt.Z;
        ok = coop::player_hit::Deliver(static_cast<uint8_t>(t.slot), p);
    }
    UE_LOGI("majin_buu: he shoves slot %d out of his way (no damage) -- %s", t.slot, ok ? "landed" : "NOT delivered");
}

// HOST, while he walks indoors: a player in his way is shoved aside. True while the shove holds him.
bool PushTick(int64_t ms) {
    if (ms < g_r.pushHoldUntil) return true;
    if (ms < g_r.nextPushLook) return false;
    g_r.nextPushLook = ms + kPushLookMs;
    const int64_t now = NowMs();
    for (const Target& t : LivePlayers()) {
        const Pt feet{t.at.x, t.at.y, t.at.z - 90.f};
        if (Dist2D(g_c.pos, feet) > kPushCm || std::fabs(feet.z - g_c.pos.z) > kPushDzCm) continue;
        if (t.slot < 0 || t.slot >= coop::players::kMaxPeers) continue;
        if (g_r.lastPushAt[t.slot] != 0 && now - g_r.lastPushAt[t.slot] < kPushSlotGapMs) continue;
        g_r.lastPushAt[t.slot] = now;
        g_c.yaw = YawTo(g_c.pos, feet);
        SetClip(kShove, true);
        g_r.pushHoldUntil = ms + kPushHoldMs;
        Shove(t);
        if (LineFree(ms) && ms >= g_r.nextPushLineAt) {
            g_r.nextPushLineAt = ms + kPushLineGapMs;
            QueueRandom(N::kBuuScenePush, g_r.lastPushLine);
        }
        return true;
    }
    return false;
}

// ---- the host's run ----

void StartLeave(const char* why) {
    if (g_c.phase == kPhLeave || g_c.phase == kPhFlyUp || g_c.phase == kPhEnded) return;
    const bool inside = InBase(g_c.pos) || g_c.phase >= kPhEnter;
    SetPhase(kPhLeave);
    g_r.queue.clear();
    g_r.asides.clear();
    const int n = SceneLines(N::kBuuSceneLeave);
    for (int i = 1; i <= n; ++i)
        g_r.queue.push_back(Step{N::kBuuSceneLeave, static_cast<uint8_t>(i), N::kStorySpeakerVisitor});
    SetClip(kTaunt, true);
    // Out through the door from inside (perfect_cell's StartLeave), from outside straight off.
    int bestI = static_cast<int>(sizeof(kPathOut) / sizeof(kPathOut[0])) - 1;
    if (inside && InBase(g_c.pos)) {
        bestI = g_c.pos.y < 1300.f && g_c.pos.x <= 100.f ? 1 : 0;
    } else if (inside) {
        float bestD = 1e30f;
        for (int i = 1; i < static_cast<int>(sizeof(kPathOut) / sizeof(kPathOut[0])); ++i) {
            const float d = Dist3D(g_c.pos, kPathOut[i]);
            if (d < bestD) { bestD = d; bestI = i; }
        }
    }
    g_r.pathIdx = bestI;
    g_r.leaveQueued = !inside;   // outside (at the window): he lifts off from where he is
    UE_LOGI("majin_buu: he leaves (%s) -- %d eaten", why, g_r.eaten);
}

// HOST: a BUU_IDLE line now and then while he walks (no line, aside or shove running); none without rows.
void IdleTick(int64_t ms) {
    const bool walking = g_c.clip == kWalk && ms >= g_r.pushHoldUntil &&
                         (g_c.phase == kPhApproach || g_c.phase == kPhEnter || g_c.phase == kPhEat ||
                          g_c.phase == kPhLeave);
    if (!walking) return;
    if (!LineFree(ms) || !g_r.asides.empty()) {
        g_r.nextIdleAt = std::max(g_r.nextIdleAt, g_r.lineFreeAt + kIdleAfterLineMs);
        return;
    }
    const auto roll = [] {
        return kIdleMinMs + static_cast<int64_t>(g_rng() % static_cast<unsigned>(kIdleMaxMs - kIdleMinMs + 1));
    };
    if (g_r.nextIdleAt == 0) g_r.nextIdleAt = ms + roll();
    if (ms < g_r.nextIdleAt) return;
    if (SceneLines(N::kBuuSceneIdle) <= 0) {
        static bool s_said = false;
        if (!s_said) {
            s_said = true;
            UE_LOGI("majin_buu: no BUU_IDLE rows in chatter.tsv -- he walks without idle lines");
        }
        g_r.nextIdleAt = ms + kIdleMaxMs;
        return;
    }
    QueueRandom(N::kBuuSceneIdle, g_r.lastIdleLine);
    TickLines(ms);
    g_r.nextIdleAt = std::max(ms + roll(), g_r.lineFreeAt + kIdleAfterLineMs);
}

void HostRun(int64_t dtMs) {
    const int64_t ms = EventMs();
    const int64_t inPhase = ms - g_r.phaseAt;
    TickLines(ms);
    TickAsides(ms);
    if (ms >= kVisitCapMs && g_c.phase < kPhFlyUp) {
        SetPhase(kPhFlyUp);
        g_r.flyStart = g_c.pos;
        SetClip(kFloatUp, true);
    }
    // Cell wins (as he does over Vegeta): Buu leaves when Perfect Cell comes.
    if (g_c.phase >= kPhDescend && g_c.phase < kPhLeave && coop::perfect_cell::Active()) StartLeave("Perfect Cell came");
    switch (g_c.phase) {
    case kPhDescend: {
        const float t = std::min(1.f, static_cast<float>(inPhase) / static_cast<float>(kDescendMs));
        const float s = t * t * (3.f - 2.f * t);
        const float feetZ = g_hover.z - kChestAboveFeet;
        g_c.pos = {g_hover.x, g_hover.y, kDescendFromZ + (feetZ - kDescendFromZ) * s};
        g_c.yaw = kHoverYaw;
        SetClip(t < 0.8f ? kFloatDown : kFloat);
        if (t >= 1.f) SetPhase(kPhStare);
        break;
    }
    case kPhStare: {
        g_c.yaw = kHoverYaw;
        if (!g_r.speechQueued) {
            if (inPhase < kSpeechDelayMs) break;
            g_r.speechQueued = true;
            // Kam 12-11: the window speech (with its asides) and the Goku talk only on his first visit in a save.
            if (!OnceDone("buu_arrive")) {
                OnceMark("buu_arrive");
                QueueArrival(ms);
                if (g_r.gokuSlot >= 0 && OnceDone("buu_goku")) g_r.gokuSlot = -1;
            } else {
                UE_LOGI("majin_buu: a repeat visit -- no window speech this time");
                if (!OnceDone("buu_goku")) QueueArrivalGokuOnly(ms);
            }
            break;
        }
        // BUU_GOKU once the speech (and every aside of it) is over: one line at a time, never over the speech.
        if (g_r.gokuSlot >= 0 && !g_r.gokuQueued) {
            if (!LineFree(ms) || !g_r.asides.empty() || ms < g_r.lineFreeAt + kGokuGapMs - kLineGapMs) break;
            g_r.gokuQueued = true;
            // the Goku picked at the speech's start: still live and there now? (else no talk, and it stays unsaid)
            if (PickGoku("BUU_GOKU's start", g_r.gokuSlot) < 0) {
                g_r.gokuSlot = -1;
                break;
            }
            if (QueueGoku() > 0) OnceMark("buu_goku");
            else UE_LOGW("majin_buu: BUU_GOKU has no lines here -- not marked as said");
            break;
        }
        if (!LineFree(ms) || !g_r.asides.empty()) {
            SetClip(kFloat);
            break;
        }
        if (!g_r.laughed) {
            g_r.laughed = true;
            SetClip(kPowerUpLoop, true);   // still airborne (the grounded Taunt would stand on nothing): a happy wiggle
            g_r.laughEnd = ms + kLaughMs;
            break;
        }
        if (ms >= g_r.laughEnd) SetPhase(kPhApproach);
        break;
    }
    case kPhApproach: {
        // perfect_cell's landing (FloatDown onto the ground a trace finds), then the walk round to the front door.
        if (!g_r.landed) {
            if (!g_r.landStarted) {
                g_r.landStarted = true;
                g_r.landFromZ = g_c.pos.z;
                float z = 0.f;
                g_r.landToZ = FloorZ(g_c.pos, z, kLandTraceDownCm) ? z : kPathToDoor[0].z;
            }
            const float landMs = kClipDefs[kFloatDown].seconds * 1000.f;
            const float t = std::min(1.f, static_cast<float>(inPhase) / landMs);
            const float s = t * t * (3.f - 2.f * t);
            g_c.pos.z = g_r.landFromZ + (g_r.landToZ - g_r.landFromZ) * s;
            SetClip(t < 1.f ? kFloatDown : kStand);
            if (t >= 1.f) {
                g_r.landed = true;
                g_r.pathIdx = 0;
            }
            break;
        }
        if (PushTick(ms)) break;
        SetClip(kWalk);
        if (WalkPath(kPathToDoor, static_cast<int>(sizeof(kPathToDoor) / sizeof(kPathToDoor[0])), dtMs)) {
            g_r.door = FindFrontDoor();
            g_r.doorIdx = g_r.door ? R::InternalIndexOf(g_r.door) : -1;
            bool open = false;
            const bool known = g_r.door && ue_wrap::door::TryReadOpen(g_r.door, open);
            SetPhase(known && open ? kPhEnter : kPhBatter);
            g_r.doorHits = 0;
            g_r.nextDoorHit = ms + 300;
        }
        break;
    }
    case kPhBatter: {
        // He pushes the front door open: a shove at it (the door's own hit), then doorOpen.
        g_c.yaw = YawTo(g_c.pos, kFrontDoor);
        if (ms < g_r.nextDoorHit) break;
        g_r.nextDoorHit = ms + kDoorHitEveryMs;
        if (g_r.doorHits < kDoorHits) {
            SetClip(kShove, true);
            if (g_r.door && R::IsLiveByIndex(g_r.door, g_r.doorIdx))
                ue_wrap::door::CallHit(g_r.door, ActorLive() ? g_c.actor : nullptr, kDoorHitDamage);
            ++g_r.doorHits;
        } else {
            if (g_r.door && R::IsLiveByIndex(g_r.door, g_r.doorIdx)) {
                const bool opened = ue_wrap::door::CallDoorOpen(g_r.door, true);
                UE_LOGI("majin_buu: he pushes the front door open (doorOpen %d)", opened ? 1 : 0);
            }
            SetPhase(kPhEnter);
        }
        break;
    }
    case kPhEnter: {
        if (BashDoors(ms) || ms < g_r.attackEnd) break;
        if (PushTick(ms)) break;
        SetClip(kWalk);
        if (WalkPath(kPathInside, static_cast<int>(sizeof(kPathInside) / sizeof(kPathInside[0])), dtMs)) {
            SetPhase(kPhEat);
            g_r.eatStart = ms;
            g_r.nextScan = 0;
        }
        break;
    }
    case kPhEat: {
        // a bite in progress: the food goes part-way through PickUp, then the chew
        if (g_r.grabAt != 0) {
            if (ms < g_r.grabAt) break;
            g_r.grabAt = 0;
            EatFood(g_r.food);
            g_r.food = nullptr;
            SetClip(kChew, true);
            g_r.chewEnd = ms + kChewMs;
            if (LineFree(ms) && ms >= g_r.nextEatLineAt && static_cast<int>(g_rng() % 100) < kEatLinePct) {
                g_r.nextEatLineAt = ms + kEatLineGapMs;
                QueueRandom(N::kBuuSceneEat, g_r.lastEatLine);
            }
            break;
        }
        if (ms < g_r.chewEnd) break;
        if (ms - g_r.eatStart >= kEatCapMs) { StartLeave("his time inside is up"); break; }
        if (BashDoors(ms) || ms < g_r.attackEnd) break;
        if (PushTick(ms)) break;
        // the food he goes for: still there and edible, else the nearest one now
        if (g_r.food && (!R::IsLiveByIndex(g_r.food, g_r.foodIdx) || !Edible(g_r.food))) g_r.food = nullptr;
        if (!g_r.food || ms >= g_r.nextScan) {
            g_r.nextScan = ms + kRescanMs;
            void* f = nullptr;
            if (!NearestFood(f)) {
                if (LineFree(ms)) StartLeave(g_r.eaten > 0 ? "no food left" : "no food here");
                else SetClip(kStand);
                break;
            }
            if (f != g_r.food) {
                g_r.food = f;
                g_r.foodIdx = R::InternalIndexOf(f);
                g_r.foodSince = ms;
            }
        }
        const Pt at = PlaceOf(g_r.food);
        if (ms - g_r.foodSince > kFoodGiveUpMs) {
            UE_LOGI("majin_buu: a food at (%.0f, %.0f, %.0f) is out of his reach -- left alone", at.x, at.y, at.z);
            g_r.skipped.push_back({g_r.food, g_r.foodIdx});
            g_r.food = nullptr;
            break;
        }
        const float dz = at.z - g_c.pos.z;
        if (Dist2D(g_c.pos, at) <= kEatReachCm && dz <= kEatReachUpCm && dz >= -kEatReachDownCm) {
            g_c.yaw = YawTo(g_c.pos, at);
            SetClip(kPickUp, true);
            g_r.grabAt = ms + static_cast<int64_t>(kClipDefs[kPickUp].seconds * 1000.f) * kGrabAtPct / 100;
            break;
        }
        SetClip(kWalk);
        NavWalk(ClampToBase(Pt{at.x, at.y, g_c.pos.z}), dtMs);
        g_c.pos = ClampToBase(g_c.pos);
        break;
    }
    case kPhLeave: {
        if (inPhase < kLaughMs) break;
        if (!g_r.leaveQueued && g_r.pathIdx < 3) {   // on foot while inside: the lobby, the door, the porch
            if (BashDoors(ms) || ms < g_r.attackEnd) break;
            if (PushTick(ms)) break;
            SetClip(kWalk);
            if (NavWalk(kPathOut[g_r.pathIdx], dtMs)) ++g_r.pathIdx;
            break;
        }
        if (!g_r.leaveQueued) {
            SetClip(kFloatF);
            if (!FollowPath(kPathOut, static_cast<int>(sizeof(kPathOut) / sizeof(kPathOut[0])), kFlySpeed, dtMs)) break;
        }
        if (!LineFree(ms)) { SetClip(g_r.leaveQueued ? kFloat : kStand); break; }   // BUU_LEAVE said before he lifts
        SetPhase(kPhFlyUp);
        g_r.flyStart = g_c.pos;
        SetClip(kFloatUp, true);
        break;
    }
    case kPhFlyUp: {
        const float t = std::min(1.f, static_cast<float>(inPhase) / static_cast<float>(kFlyUpMs));
        g_c.pos.z = g_r.flyStart.z + (kFlyAwayZ - g_r.flyStart.z) * t * t;
        if (inPhase > 1300) SetClip(kFloat);
        if (t >= 1.f) {
            SetPhase(kPhEnded);
            Send(PoseNow(N::kStoryOpEnd));
            EndLocal("he flew off");
        }
        break;
    }
    default:
        break;
    }
    if (g_c.active) IdleTick(ms);
}

// HOST: the visit begins here and on every peer.
void HostStart(const char* why) {
    if (g_c.active) return;
    g_hover = HoverPoint();
    const Pt top{g_hover.x, g_hover.y, kDescendFromZ};
    BeginLocal(top, 0);
    g_r = Run{};
    g_nav = Nav{};
    g_c.yaw = kHoverYaw;
    SetPhase(kPhDescend);
    SetClip(kFloatDown, true);
    Send(PoseNow(N::kStoryOpStart));
    UE_LOGI("majin_buu: Majin Buu's visit begins (%s), %d food in the base", why, CountFoodInBase());
}

// ---- the trigger (host) ----

int ReadDay(int* hourOut) {
    int32_t h = 0, m = 0, d = 0;
    if (ue_wrap::daynightcycle::ReadTimeZ(h, m, d) || ue_wrap::daynightcycle::ReadSavedTime(h, m, d)) {
        if (hourOut) *hourOut = h;
        return d;
    }
    return -1;
}

// His last visit's day, per save: <mod data dir>/majin_buu_days.txt, one "<save slot, UTF-8>\t<day>" line a save
// (perfect_cell's file shape). A New Game with no slot yet is kept in memory only.
std::wstring DaysFile() {
    const std::wstring dir = ue_wrap::paths::ModDataDir();
    return dir.empty() ? std::wstring() : dir + L"\\majin_buu_days.txt";
}

std::vector<std::string> ReadDayLines() {
    std::vector<std::string> lines;
    const std::wstring path = DaysFile();
    if (path.empty()) return lines;
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    std::string line;
    while (in && std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) lines.push_back(line);
    }
    return lines;
}

int LoadLastDay() {
    const std::wstring& slot = coop::save_transfer::HostSlot();
    if (slot.empty()) return -1000;
    const std::string key = coop::text::ToUtf8(slot) + "\t";
    for (const std::string& l : ReadDayLines())
        if (l.compare(0, key.size(), key) == 0) return std::atoi(l.c_str() + key.size());
    return -1000;
}

void StoreLastDay(int day) {
    const std::wstring& slot = coop::save_transfer::HostSlot();
    const std::wstring path = DaysFile();
    if (slot.empty() || path.empty()) return;
    const std::string key = coop::text::ToUtf8(slot) + "\t";
    std::string bytes;
    for (const std::string& l : ReadDayLines())
        if (l.compare(0, key.size(), key) != 0) bytes += l + "\n";
    bytes += key + std::to_string(day) + "\n";
    const coop::atomic_file::Result r = coop::atomic_file::Write(std::filesystem::path(path), bytes,
                                                                 coop::atomic_file::Mode::Replace,
                                                                 coop::atomic_file::Sync::ToDisk);
    if (!r.ok()) UE_LOGW("majin_buu: his visit's day was not kept on disk (%s)", coop::atomic_file::Describe(r).c_str());
}

// Both roles, every tick: a new world forgets the last one's day and roll and reads this one's, and arms the test.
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
    g_worldInAt = now;
    g_lastDay = LoadLastDay();
    g_rollDay = -1;
    g_rollHour = -1;
    g_testDone = false;
}

bool OtherStoryOn() {
    return coop::perfect_cell::Active() || coop::vegeta_drop::Active() || HV::StoryActive();
}

void PollTest(int64_t now) {
    if (g_testEnv < 0) {
        char* v = nullptr;
        size_t n = 0;
        g_testEnv = (_dupenv_s(&v, &n, "VOTVCOOP_BUU_TEST") == 0 && v && v[0] == '1') ? 1 : 0;
        std::free(v);
        if (g_testEnv) UE_LOGI("majin_buu: VOTVCOOP_BUU_TEST=1 -- he comes %lld s after a world loads",
                               static_cast<long long>(kTestAfterMs / 1000));
    }
    if (!g_testEnv || !g_worldIn || g_testDone || now - g_worldInAt < kTestAfterMs) return;
    if (coop::perfect_cell::Active() || coop::vegeta_drop::Active()) return;   // waits for them
    g_testDone = true;
    HostStart("VOTVCOOP_BUU_TEST");
}

// The daily roll (Kam 12-11 "small daily chance"): once a game day, kDailyChancePct to come at an hour in
// [kHourFrom, kHourTo); never within kMinDaysApart of his last visit, never with no food in the base, never while
// another story event runs (missed: that day's chance is gone), never with nobody there (ThereFor his window: asked
// again each game hour until kHourTo, then that day's chance is gone). VOTVCOOP_BUU_TEST (PollTest) skips all this.
void PollDay() {
    if (!g_worldIn) return;
    int hour = -1;
    const int day = ReadDay(&hour);
    if (day < 0 || hour < 0) return;
    if (day != g_rollDay) {
        g_rollDay = day;
        g_rollHour = -1;
        if (day - g_lastDay >= kMinDaysApart && static_cast<int>(g_rng() % 100) < kDailyChancePct)
            g_rollHour = kHourFrom + static_cast<int>(g_rng() % static_cast<unsigned>(kHourTo - kHourFrom));
        UE_LOGI("majin_buu: day %d's roll -- %s", day,
                g_rollHour >= 0 ? "he comes today" : (day - g_lastDay < kMinDaysApart ? "too soon after his last visit"
                                                                                        : "not today"));
        if (g_rollHour >= 0) UE_LOGI("majin_buu: ...at %02d:00", g_rollHour);
    }
    if (g_rollHour >= 0 && hour >= kHourTo) {   // a sleep or a wait that skipped past his hours
        UE_LOGI("majin_buu: day %d, %02d:00 -- past %02d:00 before he could come, so not today", day, hour, kHourTo);
        g_rollHour = -1;
        return;
    }
    if (g_rollHour < 0 || hour < g_rollHour) return;
    if (OtherStoryOn()) return;   // waits within the day for it to end
    // Kam 12-11: nobody home, no visit -- the day's try is kept, asked again each game hour until kHourTo.
    {
        const Pt window{kHoverX, kHoverY, kHoverZ};
        int there = 0, live = 0;
        for (const Target& t : LivePlayers()) {
            ++live;
            if (ThereFor(t.at, window)) ++there;
        }
        if (there == 0) {
            g_rollHour = hour + 1;
            if (g_rollHour >= kHourTo) {
                UE_LOGI("majin_buu: day %d, %02d:00 -- nobody at the base (%d live; perimeter +%.0f cm, earshot "
                        "%.0f cm) and his hours end at %02d:00, so not today", day, hour, live, kPerimeterMarginCm,
                        kBuuEarshotCm, kHourTo);
                g_rollHour = -1;
            } else {
                UE_LOGI("majin_buu: day %d, %02d:00 -- nobody at the base (%d live; perimeter +%.0f cm, earshot "
                        "%.0f cm), asking again at %02d:00", day, hour, live, kPerimeterMarginCm, kBuuEarshotCm,
                        g_rollHour);
            }
            return;
        }
        UE_LOGI("majin_buu: day %d, %02d:00 -- %d of %d live players at the base", day, hour, there, live);
    }
    const int food = CountFoodInBase();
    g_rollHour = -1;              // one try a day
    if (food <= 0) {
        UE_LOGI("majin_buu: day %d, %02d:00 -- no food in the base, so he does not come", day, hour);
        return;
    }
    g_lastDay = day;
    StoreLastDay(day);
    char why[64];
    std::snprintf(why, sizeof(why), "the daily roll, day %d %02d:00", day, hour);
    HostStart(why);
}

}  // namespace

void Install(coop::net::Session* session) { g_session.store(session, std::memory_order_release); }

void Tick() {
    HV::SetStory("buu", g_c.active);   // hero_voice's story priority: his visit owns the voices while it runs
    TickMusic(NowMs());                // before every early return: a fade goes on past the visit's end
    TickFly(NowMs());                  // the same for his flight wind
    auto* s = Sess();
    if (!s) return;
    const int64_t now = NowMs();
    const bool host = s->role() == N::Role::Host;
    static int64_t s_last = 0;
    const int64_t dt = s_last == 0 ? 0 : std::min<int64_t>(now - s_last, 200);
    s_last = now;
    TrackWorld(now);
    if (host) {
        if (!g_c.active) {
            if (now >= g_nextPoll) {
                g_nextPoll = now + kPollMs;
                PollTest(now);
                if (!g_c.active) PollDay();
            }
        } else {
            HostRun(dt);
            if (g_c.active && now - g_c.lastPoseAt >= kPoseEveryMs) {
                g_c.lastPoseAt = now;
                Send(PoseNow(N::kStoryOpPose));
            }
        }
    }
    if (!g_c.active) return;
    static int64_t s_noLocalSince = 0;
    if (!coop::players::Registry::Get().Local()) {
        if (s_noLocalSince == 0) s_noLocalSince = now;
        if (now - s_noLocalSince > 5000) {
            s_noLocalSince = 0;
            if (host) Send(PoseNow(N::kStoryOpEnd));
            EndLocal("the world unloaded");
        }
        return;
    }
    s_noLocalSince = 0;
    if (!ActorLive() && !g_c.spawnTried) SpawnCopy(g_c.pos);
    TickCopy(dt, host);
}

void OnCue(const coop::net::StoryEventPayload& p) {
    auto* s = Sess();
    if (!s || s->role() == N::Role::Host) return;   // host-authored only
    const bool placeOk = std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) && std::isfinite(p.yaw) &&
                         std::fabs(p.x) <= 1e7f && std::fabs(p.y) <= 1e7f && std::fabs(p.z) <= 1e7f;
    if (!placeOk || p.clip >= kClips) return;
    const Pt at{p.x, p.y, p.z};
    switch (p.op) {
    case N::kStoryOpEnd:
        EndLocal("the host's visit ended");
        return;
    case N::kStoryOpStart:
    case N::kStoryOpPose:
    case N::kStoryOpLine:
    case N::kStoryOpAside:
        break;
    default:
        return;
    }
    if (!g_c.active) {
        if (p.phase == kPhEnded) return;
        BeginLocal(at, p.eventMs);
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
    g_c.clip = p.clip;
    g_c.clipSeq = p.clipSeq;
    if (p.op == N::kStoryOpLine || p.op == N::kStoryOpAside) {
        if (p.speaker != N::kStorySpeakerVisitor && p.speaker >= coop::players::kMaxPeers) return;
        if (p.speaker == N::kStorySpeakerVisitor) g_c.pos = at;   // his line comes from where he is
        PlayLine(p.scene, p.order, p.speaker, p.op == N::kStoryOpAside);
    }
}

void QueueConnectBroadcastForSlot(int slot) {
    if (!IsHost() || !g_c.active || g_c.phase == kPhEnded) return;
    Send(PoseNow(N::kStoryOpStart), slot);
    UE_LOGI("majin_buu: joiner slot %d told of the visit in progress (phase %u, %u ms in)", slot,
            static_cast<unsigned>(g_c.phase), static_cast<unsigned>(EventMs()));
}

void OnDisconnect() {
    // A host whose last client left: the session lives on, and so does his visit.
    if (auto* s = Sess(); s && s->running() && s->role() == N::Role::Host) return;
    EndLocal("the session ended");
    g_r = Run{};
    g_nav = Nav{};
    g_session.store(nullptr, std::memory_order_release);
}

bool Active() { return g_c.active; }

}  // namespace coop::majin_buu
