// coop/player/hero_voice.cpp -- see coop/player/hero_voice.h.

#include "coop/player/hero_voice.h"

#include "coop/config/config.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/local_body.h"
#include "coop/player/ki_fx.h"
#include "coop/player/link_sword.h"
#include "coop/player/players_registry.h"
#include "coop/player/puppet_events.h"
#include "coop/player/puppet_punch.h"
#include "coop/player/remote_player.h"
#include "coop/player/skin_effects.h"
#include "coop/player/skin_registry.h"
#include "coop/session/player_handshake.h"
#include "coop/voice/mod_volume.h"

#include "ue_wrap/actors/vitals.h"
#include "ue_wrap/core/hot_path_guard.h"
#include "ue_wrap/core/log.h"

#include <miniaudio.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

namespace coop::hero_voice {
namespace {

namespace fs = std::filesystem;
namespace CFG = coop::config;

// 0..4 are inferred from the body; 5..11 are events a hero quirk plays (goku_quirks: the Super Saiyan change);
// 12..18 are miku_quirks' (the wake alarm, the music box while she sleeps, PoPiPo while she runs, and the blue glow).
// 19 is a hero's intro; 20 Miku's random hum (hero_passives); 21..26 Link's ocarina (link_ocarina).
// They are appended, so the older kinds keep their wire values.
// kHumStop, kSleepStop, kSongStop, kGlowOn and kGlowOff have no clip: they only end or switch something on the
// body, so they are never looked for beside the paks -- except glowon, which a world sound may have (WorldPlay: the
// Loader's command beeps, bl2_loader.glowon<N>.wav); a body still never plays it.
enum Kind : int { kHurt = 0, kDeath = 1, kJump = 2, kRagdoll = 3, kRareHurt = 4,
                  kRage = 5, kBurst = 6, kSsjLoop = 7, kPowerDown = 8, kPunch = 9, kRumble = 10, kHumStop = 11,
                  kWake = 12, kSleepLoop = 13, kSong = 14, kSleepStop = 15, kSongStop = 16, kGlowOn = 17,
                  kGlowOff = 18, kIntro = 19, kHum = 20,
                  kOcNote = 21, kOcSong = 22, kOcChime = 23, kOcSparkle = 24, kOcError = 25, kOcMusic = 26,
                  kStep = 27,   // a world event's footstep (majin_buu), WorldPlay only
                  kSwDraw = 28, kSwSheathe = 29, kSwSwing = 30, kSwHit = 31, kSwGrunt = 32,   // Link's sword (link_sword)
                  kChomp = 33, kFlyLoop = 34,   // a world event's bite and flight loop (majin_buu), WorldPlay only
                  kAppear = 35, kBark = 36, kWalk = 37, kIdle = 38, kAttack = 39, kEat = 40,   // roach_entity, WorldPlay only
                  kLullaby = 41, kLament = 42, kScream = 43, kPc = 44, kDay7 = 45, kDay7Start = 46,   // ls_entity, WorldPlay only
                  kWhisper = 47, kBreath = 48, kCrawl = 49,   // ls_entity's harassment, WorldPlay only
                  kKinds = 50 };
const wchar_t* const kKindName[kKinds] = {L"hurt", L"death", L"jump", L"ragdoll", L"rarehurt",
                                          L"rage", L"burst", L"ssjloop", L"powerdown", L"punch", L"rumble",
                                          L"humstop", L"wake", L"sleeploop", L"song", L"sleepstop", L"songstop",
                                          L"glowon", L"glowoff", L"intro", L"hum",
                                          L"ocnote", L"ocsong", L"occhime", L"ocsparkle", L"ocerror", L"ocmusic",
                                          L"step", L"swdraw", L"swsheathe", L"swswing", L"swhit", L"swgrunt",
                                          L"chomp", L"flyloop",
                                          L"appear", L"bark", L"walk", L"idle", L"attack", L"eat",
                                          L"lullaby", L"lament", L"scream", L"pc", L"day7_", L"day7_start",
                                          L"whisper", L"breath", L"crawl"};
bool WireOnly(int kind) {
    return kind == kHumStop || kind == kSleepStop || kind == kSongStop || kind == kGlowOn || kind == kGlowOff;
}
// Kam: the rage, the power-up burst and the ground rumble are ambience heard around the world: no fall-off, no pan.
bool WorldWide(int kind) { return kind == kRage || kind == kBurst || kind == kRumble; }
// A quirk event has its own voice per body, so the burst lands on top of the rage and a punch never cuts a line.
int OwnerOf(int kind, int idx) { return kind >= kRage ? ((kind << 12) | idx) : idx; }
constexpr int kLoopOwner = 0x200;          // | body: the looping aura hum, its own voice so no line cuts it
constexpr float kLoopGain = 0.2f;          // Kam: the Super Saiyan hum at 20%
// Miku's two held sounds have a voice of their own per body too, and follow the body like the hum.
constexpr int kSleepOwner = 0x400;         // | body: the music box while she sleeps
constexpr int kSongOwner  = 0x800;         // | body: PoPiPo while she runs
constexpr float kSleepGain = 0.2f;         // Kam: the music box quiet, at 20%
// A hero's first-pick speech (Kam 12-10: Goku's "I'm here because Chi-Chi..."): <skin>.intro<N>.wav, held like the
// song so it waits for its clips and follows the body, and heard by everyone: placed at the body but never quieter
// than kIntroFloor, however far away the listener stands.
constexpr int kIntroOwner = 0x1000;        // | body
constexpr float kIntroFloor = 0.35f;
// PoPiPo's level follows the time since it started, on every peer alike, so nothing but the start and the stop
// crosses the wire: a faint fade-in to 20% over the first 20 s, then 40% from the "WEEE" (20.0 s into the file).
constexpr float kSongRampS = 20.0f;
constexpr float kSongRampGain = 0.2f;
constexpr float kSongLoudGain = 0.4f;
float SongGainAt(float s) {
    if (!(s > 0.0f)) return 0.0f;
    return s < kSongRampS ? kSongRampGain * s / kSongRampS : kSongLoudGain;
}
constexpr unsigned kRareOneIn = 12;       // a rare hurt line takes the place of a hurt clip this seldom
constexpr int64_t kCooldownMs[kKinds] = {1200, 3000, 500, 2000, 1200, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                         0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
// Miku's random hum (hero_passives, Kam 12-10): <skin>.hum<N>.wav, a one-shot at her body heard within the voices'
// range. A skin with no hum clip hums its music box (<skin>.sleeploop<N>.wav) once through instead.
constexpr float kHumGain = 0.6f;
// The music-box stand-in is a whole track: only its first kHumFallbackMs play, quieter, fading out over the last
// kHumFallbackFadeMs, so a hum never turns into minutes of music box.
constexpr float   kHumFallbackGain = 0.25f;
constexpr int64_t kHumFallbackMs = 4000;
constexpr int64_t kHumFallbackFadeMs = 1000;
// A hum that arrives before its skin's clips (or the device) are ready waits this long for them, then gives up.
constexpr int64_t kHumWarmMaxMs = 30000;
constexpr int     kLocalHumWaitTicks = 600;  // the own hum's retries while its clip warms

constexpr int     kSampleRate = 48000;
constexpr int     kMaxVoices = 32;   // 16, plus room for goku_kit's lanes (KitPlay: up to 8 per Goku)
constexpr int     kMaxVariants = 10;   // ls_entity's whisper1-9
constexpr float   kRangeCm = 3000.0f;        // silent at 30 m, linear
constexpr float   kPi = 3.14159265358979f;
constexpr int     kHurtSteps = 2;            // of 255: smaller drops stay silent
constexpr float   kJumpRiseCm = 6.0f;
constexpr float   kJumpRiseMaxCm = 150.0f;   // more than a jump: a lift, a launch, a teleport
constexpr float   kJumpSpeedMaxCmS = 1200.0f;
constexpr int64_t kJumpWindowMs = 200;
constexpr int64_t kFullSuspectMs = 3000;     // a jump to 255 may be a missed vitals read
constexpr int64_t kUnprovenMs = 10000;       // a first-pose 255 may be the value sent before the save resolves
constexpr int64_t kUnprovenLocalMs = 3000;   // the own body is fed only after a real read: a short settle
constexpr int64_t kAliveProofMs = 1500;      // health above zero this long ends a death
constexpr int64_t kPoseGapMs = 2000;         // a body silent this long starts over
constexpr int64_t kSessionGapMs = 5000;      // no Tick this long: the session ended
// The arrival sound: a body that moves this far between two poses a moment apart was teleported,
// and when it lands beside another player the sound plays where it landed.
constexpr float   kTeleportJumpCm = 1500.0f;   // Kam 12-13: small re-places are no Instant Transmission
constexpr float   kTeleportSpeedCmS = 6000.0f; // faster than anything that moves by itself
constexpr int64_t kTeleportGapMs = 500;      // poses further apart than this are a stall, not a jump
constexpr int64_t kTeleportSettleMs = 150;   // an own teleport waits for the pose that shows where it landed
constexpr float   kTeleportNearCm = 500.0f;  // "beside": a teleport to a player lands a metre behind them
constexpr int64_t kTeleportCooldownMs = 1500;
constexpr int     kTeleportOwner = 0x100;    // its own voice per body, so it never cuts a spoken line
constexpr size_t  kMaxFileBytes = 8u * 1024u * 1024u;
constexpr size_t  kMaxClipFrames = 20u * kSampleRate;
// Miku's song is a whole track (178.8 s, about 17 MB as 48 kHz mono s16), and her music box and alarm may run
// long too, so those kinds alone get the bigger limits; every other clip keeps the 20 s / 8 MB guard. Link's song music
// (OcMusic, Kam 12-11 "play the full songs") is a whole OoT track too (30-130 s).
constexpr size_t  kMaxLongFileBytes = 24u * 1024u * 1024u;
constexpr size_t  kMaxLongClipFrames = 190u * kSampleRate;
bool LongKind(int kind) {
    return kind == kSong || kind == kSleepLoop || kind == kWake || kind == kIntro || kind == kOcMusic || kind == kEat ||
           kind == kLullaby || kind == kLament || kind == kDay7 || kind == kDay7Start;   // ls_entity's tracks run 17-37 s
}
bool LoopKind(int kind) {
    return kind == kSsjLoop || kind == kSleepLoop || kind == kFlyLoop || kind == kWalk || kind == kIdle || kind == kEat;
}

int64_t NowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

// ---- the rows ----
std::atomic<bool>  g_enabled{true};
std::atomic<float> g_volume{1.0f};
std::atomic<bool>  g_reopen{false};
std::once_flag     g_loadOnce;

void LoadRows() {
    g_enabled.store(CFG::ResolveFlag(coop::config_registry::rows::voice_hero_enabled));
    g_volume.store(CFG::ResolveFloat(coop::config_registry::rows::voice_hero_volume));
}
void EnsureLoaded() { std::call_once(g_loadOnce, &LoadRows); }
// The lazy load runs first, so a call_once still resolving on another thread cannot store an
// older read after these.
void OnEnabledRow() {
    EnsureLoaded();
    g_enabled.store(CFG::ResolveFlag(coop::config_registry::rows::voice_hero_enabled));
}
void OnVolumeRow() {
    EnsureLoaded();
    g_volume.store(CFG::ResolveFloat(coop::config_registry::rows::voice_hero_volume));
}
void OnDeviceRow() { g_reopen.store(true); }

// ---- the mixer (the callback thread reads; the game thread starts voices) ----
// Each voice plays at its mod_volume group's level (Kam 12-12: the mod's sounds follow the game's master and effects
// sliders, and each player's own "Hero lines" / "Mod effects" sliders): spoken lines, or everything else.
constexpr uint8_t kGroupLines = 0, kGroupEffects = 1;
constexpr int kMixGroups = 2;
// The kinds a hero says: shouts, yells, grunts, the wake line, the intro and the hum. Everything else a skin plays (an
// aura, a burst, a rumble, the music box and song, the ocarina, the sword's swings and hits) is an effect.
bool LineKind(int kind) {
    return kind == kHurt || kind == kDeath || kind == kJump || kind == kRagdoll || kind == kRareHurt ||
           kind == kRage || kind == kPunch || kind == kWake || kind == kIntro || kind == kHum || kind == kSwGrunt;
}
struct Voice {
    std::atomic<bool> active{false};
    std::atomic<bool> stop{false};  // the game thread asks; the callback fades the clip out and frees the voice
    // Written by the game thread before active goes true; cursor is the callback's afterwards.
    const int16_t* pcm = nullptr;
    uint32_t frames = 0;
    uint32_t cursor = 0;
    bool  spatial = false;
    float minAtt = 0.0f;  // a spatial voice's floor: the intro is heard at any distance
    float range = kRangeCm;  // a spatial voice's silent distance (vegeta_drop's yells reach further)
    bool  limit = false;  // a boosted voice (gain > 1): its own peaks soft-limited under kLimitCeil
    float x = 0, y = 0, z = 0;
    float gain = 1.0f;
    bool  loop = false;  // starts over at the end until stopped
    uint32_t fadeOut = 0;  // a one-shot's last this many frames fade to silence (the capped hum fallback); 0 none
    int   owner = -1;  // the body it speaks for; game thread only
    bool  story = false;  // a story event's line on a body (ChatPlay's `story`): StopNonStory / ChatStop leave it
    uint8_t group = 0;    // its mod_volume group: kGroupLines or kGroupEffects (the player's own level for each)
};
Voice g_voices[kMaxVoices];

// ---- story priority (Kam 12-11 "Voice Log Priority"): the story events running now (SetStory's keys). Game thread.
std::vector<std::string> g_story;
bool StoryOn() { return !g_story.empty(); }
// The kinds a story event silences: Miku's random hum, her wake line, music box and song, a hero's intro.
bool NonStoryKind(int kind) {
    return kind == kHum || kind == kWake || kind == kSleepLoop || kind == kSong || kind == kIntro;
}

// A boosted voice's own peak limit (Kam 12-11: louder "but not complete ear rape"): linear up to kLimitKnee, then a
// soft knee that never passes kLimitCeil (0.9 full scale), before the mix's own knee.
constexpr float kLimitKnee = 0.6f, kLimitCeil = 0.9f;
inline float SoftLimit(float s) {
    float a = std::fabs(s);
    if (!(a > kLimitKnee)) return a == a ? s : 0.0f;
    const float room = kLimitCeil - kLimitKnee;
    a = kLimitKnee + (a - kLimitKnee) / (1.0f + (a - kLimitKnee) / room);
    return s < 0.0f ? -a : a;
}
std::atomic<float> g_lx{0}, g_ly{0}, g_lz{0}, g_lyaw{0};
float g_prevMaster[kMixGroups] = {0.0f, 0.0f};  // callback thread only

void Mix(float* out, uint32_t frameCount) {
    std::memset(out, 0, sizeof(float) * 2 * frameCount);
    if (frameCount == 0) return;
    const float master = g_enabled.load(std::memory_order_relaxed)
                             ? g_volume.load(std::memory_order_relaxed) : 0.0f;
    // Each group's level: the hero voices' own row, times the game's master and effects sliders and the player's
    // slider for the group (mod_volume). It moves across the block, so the off switch and the sliders never click.
    float groupM0[kMixGroups], groupStep[kMixGroups];
    for (int g = 0; g < kMixGroups; ++g) {
        const float level = master * coop::mod_volume::Gain(g == kGroupLines ? coop::mod_volume::Group::HeroLines
                                                                             : coop::mod_volume::Group::Effects);
        groupM0[g] = g_prevMaster[g];
        groupStep[g] = (level - groupM0[g]) / static_cast<float>(frameCount);
        g_prevMaster[g] = level;
    }
    const float lx = g_lx.load(std::memory_order_relaxed);
    const float ly = g_ly.load(std::memory_order_relaxed);
    const float lz = g_lz.load(std::memory_order_relaxed);
    const float yawRad = g_lyaw.load(std::memory_order_relaxed) * kPi / 180.0f;
    for (Voice& v : g_voices) {
        if (!v.active.load(std::memory_order_acquire)) continue;
        float gainL = 1.0f, gainR = 1.0f;
        if (v.spatial) {
            // The voice chat mixer's maths: 1 - distance / range, and a pan held within +-0.5.
            const float dx = v.x - lx, dy = v.y - ly, dz = v.z - lz;
            const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            float att = 1.0f - dist / (v.range > 1.0f ? v.range : kRangeCm);
            if (!(att > 0.0f)) att = 0.0f;  // also a NaN
            if (att < v.minAtt) att = v.minAtt;
            const float fwd = dx * std::cos(yawRad) + dy * std::sin(yawRad);
            const float lat = -dx * std::sin(yawRad) + dy * std::cos(yawRad);
            float pan = 0.0f;
            if (dist > 1.0f) {
                pan = std::atan2(lat, fwd) / kPi;
                if (pan > 0.5f) pan = 0.5f;
                if (pan < -0.5f) pan = -0.5f;
            }
            float volL = 1.0f - pan * 1.4f, volR = 1.0f + pan * 1.4f;
            if (volL > 1) volL = 1;
            if (volL < 0.3f) volL = 0.3f;
            if (volR > 1) volR = 1;
            if (volR < 0.3f) volR = 0.3f;
            gainL = att * volL;
            gainR = att * volR;
        }
        gainL *= v.gain;
        gainR *= v.gain;
        const int grp = v.group < kMixGroups ? v.group : kGroupEffects;
        const float m0 = groupM0[grp];
        const float mStep = groupStep[grp];
        const bool stopping = v.stop.load(std::memory_order_relaxed);
        if (v.frames == 0) { v.active.store(false, std::memory_order_release); continue; }
        // A hum fills the whole block, going on from frame 0 where it wraps, so the seam has no silent gap.
        // A one-shot fills what it has left. A stop fades across exactly what this block plays.
        const uint32_t left0 = v.frames - v.cursor;
        const uint32_t span = v.loop ? frameCount : (left0 < frameCount ? left0 : frameCount);
        uint32_t i = 0;
        while (i < span) {
            if (v.cursor >= v.frames) v.cursor = 0;  // only a hum gets here
            const uint32_t left = v.frames - v.cursor;
            const uint32_t take = left < span - i ? left : span - i;
            const int16_t* src = v.pcm + v.cursor;
            for (uint32_t j = 0; j < take; ++j, ++i) {
                float s = static_cast<float>(src[j]) / 32768.0f;
                s *= m0 + mStep * static_cast<float>(i);
                if (stopping) s *= 1.0f - static_cast<float>(i) / static_cast<float>(span);
                if (v.fadeOut != 0 && !v.loop) {
                    const uint32_t rem = v.frames - (v.cursor + j);
                    if (rem < v.fadeOut) s *= static_cast<float>(rem) / static_cast<float>(v.fadeOut);
                }
                if (v.limit) {
                    out[2 * i + 0] += SoftLimit(s * gainL);
                    out[2 * i + 1] += SoftLimit(s * gainR);
                } else {
                    out[2 * i + 0] += s * gainL;
                    out[2 * i + 1] += s * gainR;
                }
            }
            v.cursor += take;
        }
        if (stopping || (!v.loop && v.cursor >= v.frames)) v.active.store(false, std::memory_order_release);
    }
    // A soft knee above 0.7 that never passes 1, so layered clips do not clip hard.
    const uint32_t n = 2 * frameCount;
    for (uint32_t i = 0; i < n; ++i) {
        float a = std::fabs(out[i]);
        if (!(a == a)) { out[i] = 0.0f; continue; }
        if (a > 0.7f) {
            a = 0.7f + (a - 0.7f) / (1.0f + (a - 0.7f) / 0.3f);
            out[i] = out[i] < 0.0f ? -a : a;
        }
    }
}

void DataCallback(ma_device* /*dev*/, void* out, const void* /*in*/, ma_uint32 frameCount) {
    if (out) Mix(static_cast<float*>(out), frameCount);
}

// ---- the device (game thread) ----
ma_context* g_ctx = nullptr;
ma_device*  g_dev = nullptr;
bool g_deviceFailed = false;  // one try per session, or per change of the device row

// Every voice is dropped here; a hum that was on is started again by RewantHums once the device is back.
void StopDevice() {
    if (g_dev) { ma_device_uninit(g_dev); delete g_dev; g_dev = nullptr; }  // joins the callback
    if (g_ctx) { ma_context_uninit(g_ctx); delete g_ctx; g_ctx = nullptr; }
    for (Voice& v : g_voices) {
        v.active.store(false, std::memory_order_release);
        v.stop.store(false, std::memory_order_relaxed);
        v.owner = -1;
    }
}

bool EnsureDevice() {
    if (g_dev) return true;
    if (g_deviceFailed) return false;
    const std::string want = CFG::ResolveString(coop::config_registry::rows::voice_output_device);
    auto* ctx = new ma_context();
    if (ma_context_init(nullptr, 0, nullptr, ctx) != MA_SUCCESS) {
        UE_LOGW("hero_voice: ma_context_init failed -- hero voices are silent this session");
        delete ctx;
        g_deviceFailed = true;
        return false;
    }
    ma_device_id chosen{};
    bool haveId = false;
    if (!want.empty()) {
        ma_device_info* outs = nullptr;
        ma_uint32 outCount = 0;
        if (ma_context_get_devices(ctx, &outs, &outCount, nullptr, nullptr) == MA_SUCCESS) {
            for (ma_uint32 i = 0; i < outCount; ++i) {
                if (std::strstr(outs[i].name, want.c_str())) { chosen = outs[i].id; haveId = true; break; }
            }
        }
    }
    ma_device_config dc = ma_device_config_init(ma_device_type_playback);
    dc.playback.format = ma_format_f32;
    dc.playback.channels = 2;
    dc.sampleRate = kSampleRate;
    dc.dataCallback = &DataCallback;
    if (haveId) dc.playback.pDeviceID = &chosen;
    auto* dev = new ma_device();
    if (ma_device_init(ctx, &dc, dev) != MA_SUCCESS) {
        UE_LOGW("hero_voice: output device did not open -- hero voices are silent this session");
        delete dev;
        ma_context_uninit(ctx);
        delete ctx;
        g_deviceFailed = true;
        return false;
    }
    if (ma_device_start(dev) != MA_SUCCESS) {
        UE_LOGW("hero_voice: output device did not start -- hero voices are silent this session");
        ma_device_uninit(dev);
        delete dev;
        ma_context_uninit(ctx);
        delete ctx;
        g_deviceFailed = true;
        return false;
    }
    g_ctx = ctx;
    g_dev = dev;
    UE_LOGI("hero_voice: output running (48 kHz stereo f32)");
    return true;
}

// ---- the clips (game thread) ----
struct SkinClips {
    std::vector<std::unique_ptr<std::vector<int16_t>>> k[kKinds];
    int last[kKinds];
    SkinClips() { for (int& l : last) l = -1; }
};
struct SkinFiles { std::vector<fs::path> k[kKinds]; };
// Both keyed by the lowercase skin name. The index is one listing of the pak folders per session;
// a skin gets a clips entry only when the index names files for it, so a name from the wire that
// no file matches costs one lookup and keeps nothing.
std::unordered_map<std::string, SkinClips> g_clips;
std::unordered_map<std::string, SkinFiles> g_index;
bool g_indexed = false;
std::vector<std::string> g_warmQueue;  // skins whose files are still to load
bool g_deviceWanted = false;           // some loaded skin has a clip
std::minstd_rand g_rng{std::random_device{}()};

uint32_t RdU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
uint16_t RdU16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

// RIFF/WAVE, PCM 16-bit, 1 or 2 channels, 8..96 kHz -> mono s16 at 48 kHz with 5 ms fades.
// A looping clip gets no fades: they would dip the sound at every seam.
bool LoadWav(const fs::path& path, std::vector<int16_t>& out, bool fades = true, bool longClip = false) {
    const size_t maxBytes = longClip ? kMaxLongFileBytes : kMaxFileBytes;
    const size_t maxFrames = longClip ? kMaxLongClipFrames : kMaxClipFrames;
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamoff len = f.tellg();
    if (len < 44 || static_cast<size_t>(len) > maxBytes) return false;
    std::vector<uint8_t> b(static_cast<size_t>(len));
    f.seekg(0);
    if (!f.read(reinterpret_cast<char*>(b.data()), len)) return false;
    if (std::memcmp(b.data(), "RIFF", 4) != 0 || std::memcmp(b.data() + 8, "WAVE", 4) != 0) return false;
    uint16_t tag = 0, ch = 0, bits = 0;
    uint32_t rate = 0;
    const uint8_t* data = nullptr;
    size_t dataBytes = 0;
    size_t at = 12;
    while (at + 8 <= b.size()) {
        const uint8_t* c = b.data() + at;
        size_t sz = RdU32(c + 4);
        if (sz > b.size() - at - 8) sz = b.size() - at - 8;  // a truncated last chunk
        if (std::memcmp(c, "fmt ", 4) == 0 && sz >= 16) {
            tag = RdU16(c + 8);
            ch = RdU16(c + 10);
            rate = RdU32(c + 12);
            bits = RdU16(c + 22);
            if (tag == 0xFFFE && sz >= 26) tag = RdU16(c + 8 + 24);  // extensible: the sub-format
        } else if (std::memcmp(c, "data", 4) == 0) {
            data = c + 8;
            dataBytes = sz;
        }
        at += 8 + sz + (sz & 1);
    }
    if (!data || tag != 1 || bits != 16 || ch < 1 || ch > 2 || rate < 8000 || rate > 96000) return false;
    const size_t inFrames = dataBytes / (2u * ch);
    if (inFrames < 2) return false;
    std::vector<float> mono(inFrames);
    for (size_t i = 0; i < inFrames; ++i) {
        float s = 0;
        for (uint16_t c2 = 0; c2 < ch; ++c2)
            s += static_cast<float>(static_cast<int16_t>(RdU16(data + (i * ch + c2) * 2)));
        mono[i] = s / static_cast<float>(ch);
    }
    size_t outFrames = static_cast<size_t>(static_cast<uint64_t>(inFrames) * kSampleRate / rate);
    if (outFrames > maxFrames) outFrames = maxFrames;
    if (outFrames < 2) return false;
    out.resize(outFrames);
    const double step = static_cast<double>(rate) / kSampleRate;
    const size_t fade = fades ? std::min<size_t>(kSampleRate / 200, outFrames / 2) : 0;
    for (size_t i = 0; i < outFrames; ++i) {
        const double pos = static_cast<double>(i) * step;
        size_t i0 = static_cast<size_t>(pos);
        if (i0 >= inFrames - 1) i0 = inFrames - 2;
        const float fr = static_cast<float>(pos - static_cast<double>(i0));
        float s = mono[i0] + (mono[i0 + 1] - mono[i0]) * fr;
        if (i < fade) s *= static_cast<float>(i) / static_cast<float>(fade);
        if (outFrames - 1 - i < fade) s *= static_cast<float>(outFrames - 1 - i) / static_cast<float>(fade);
        if (s > 32767.f) s = 32767.f;
        if (s < -32768.f) s = -32768.f;
        out[i] = static_cast<int16_t>(s);
    }
    return true;
}

std::wstring Lower(std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

// The map key of a skin name: lowercase, or empty when the name is not a valid skin name.
std::string Key(const std::string& skin) {
    if (!coop::skins::IsValidSkinName(skin)) return {};
    std::string key = skin;
    for (char& c : key)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return key;
}

// <skin>.<kind>[digits].wav in every pak folder, listed once per session. The iterator is stepped
// with an error code, so a folder that changes under the listing ends it instead of throwing.
void BuildIndex() {
    g_indexed = true;
    for (const std::wstring& dir : coop::skins::PakDirs()) {
        std::error_code ec;
        fs::directory_iterator it(fs::path(dir), ec);
        const fs::directory_iterator end;
        for (; !ec && it != end; it.increment(ec)) {
            std::error_code fe;
            if (!it->is_regular_file(fe) || fe) continue;
            const fs::path p = it->path();
            if (Lower(p.extension().wstring()) != L".wav") continue;
            const std::wstring stem = Lower(p.stem().wstring());  // "<skin>.<kind><n>"
            const size_t dot = stem.rfind(L'.');
            if (dot == std::wstring::npos || dot == 0 || dot > 48) continue;
            std::string skin;
            bool ascii = true;
            for (size_t i = 0; i < dot; ++i) {
                if (stem[i] > 0x7F) { ascii = false; break; }
                skin.push_back(static_cast<char>(stem[i]));
            }
            if (!ascii || !coop::skins::IsValidSkinName(skin)) continue;
            const std::wstring rest = stem.substr(dot + 1);
            for (int k = 0; k < kKinds; ++k) {
                if (WireOnly(k) && k != kGlowOn) continue;  // not a clip (glowon: the Loader's beeps, WorldPlay)
                const std::wstring name = kKindName[k];
                if (rest.compare(0, name.size(), name) != 0) continue;
                const std::wstring digits = rest.substr(name.size());
                if (digits.size() > 2 || !std::all_of(digits.begin(), digits.end(),
                                                      [](wchar_t d) { return d >= L'0' && d <= L'9'; }))
                    continue;
                auto& list = g_index[skin].k[k];
                if (list.size() < 64) list.push_back(p);
            }
        }
    }
    UE_LOGI("hero_voice: %d skin(s) have voice clips beside their paks", static_cast<int>(g_index.size()));
}

void QueueWarm(const std::string& key) {
    if (key.empty() || g_clips.count(key)) return;
    if (g_indexed && !g_index.count(key)) return;  // no files for it
    if (std::find(g_warmQueue.begin(), g_warmQueue.end(), key) == g_warmQueue.end())
        g_warmQueue.push_back(key);
}

void LoadSkin(const std::string& key) {
    auto fi = g_index.find(key);
    if (fi == g_index.end() || g_clips.count(key)) return;
    SkinClips& sc = g_clips[key];
    for (int k = 0; k < kKinds; ++k) {
        std::sort(fi->second.k[k].begin(), fi->second.k[k].end());
        for (const fs::path& p : fi->second.k[k]) {
            if (static_cast<int>(sc.k[k].size()) >= kMaxVariants) break;
            auto clip = std::make_unique<std::vector<int16_t>>();
            if (LoadWav(p, *clip, !LoopKind(k), LongKind(k))) { sc.k[k].push_back(std::move(clip)); g_deviceWanted = true; }
            else UE_LOGW("hero_voice: a clip of '%s' is not 16-bit PCM WAV (or is too long) -- skipped", key.c_str());
        }
    }
    UE_LOGI("hero_voice: skin '%s' -> %d hurt, %d death, %d jump, %d ragdoll, %d rare hurt clip(s)", key.c_str(),
            static_cast<int>(sc.k[kHurt].size()), static_cast<int>(sc.k[kDeath].size()),
            static_cast<int>(sc.k[kJump].size()), static_cast<int>(sc.k[kRagdoll].size()),
            static_cast<int>(sc.k[kRareHurt].size()));
    if (!sc.k[kWake].empty() || !sc.k[kSleepLoop].empty() || !sc.k[kSong].empty())
        UE_LOGI("hero_voice: skin '%s' -> %d wake, %d sleeploop, %d song clip(s) (song %.1f s)", key.c_str(),
                static_cast<int>(sc.k[kWake].size()), static_cast<int>(sc.k[kSleepLoop].size()),
                static_cast<int>(sc.k[kSong].size()),
                sc.k[kSong].empty() ? 0.0 : static_cast<double>(sc.k[kSong][0]->size()) / kSampleRate);
}

// ---- the detector (game thread). Index kMaxPeers is the own body. ----
constexpr int kLocalIdx = coop::players::kMaxPeers;
struct Body {
    bool    seeded = false;
    uint8_t health = 255;
    bool    unproven = false;  // health has read 255 since the first pose
    int64_t seededAt = 0;
    uint8_t preFull = 255;
    int64_t fullSuspectUntil = 0;
    bool    deadSaid = false;
    int64_t aliveAt = 0;
    bool    inAir = false;
    bool    jumpArmed = false;
    float   airZ = 0;
    int64_t airAt = 0;
    int64_t lastFeedMs = 0;
    int64_t lastMs[kKinds] = {};
    bool    ragdoll = false;
    uint8_t pending = 0;  // bit per Kind
    bool    teleported = false;
    int64_t lastTeleportMs = 0;
    float   x = 0, y = 0, z = 0;
};
Body g_body[coop::players::kMaxPeers + 1];
// Cues another player's peer sent for its own body, kept until Tick plays them: kind + 1 (0 none) and the take.
// A few per body, so cues sent in one moment (the rage and the rumble) all play.
constexpr int kCueQ = 4;
uint8_t g_cueKind[coop::players::kMaxPeers][kCueQ] = {};
uint8_t g_cuePick[coop::players::kMaxPeers][kCueQ] = {};
uint8_t g_cueN[coop::players::kMaxPeers] = {};
// A hum cue that has not started yet. It is kept until the hum starts, a HumStop or PowerDown arrives, the body
// resets or its skin changes; only a wait on clips that are still warming is cut short (kHumWarmMaxMs).
int64_t g_loopRetry[coop::players::kMaxPeers] = {};  // when the hum began waiting for its clips to warm; 0 none
bool g_loopWant[coop::players::kMaxPeers] = {};
int  g_loopPick[coop::players::kMaxPeers] = {};       // the sender's take, so every peer hums the same one; -1 any
int g_localLoopWait = 0;   // ticks left to retry the own hum while its clip warms
int g_localLoopPick = -1;  // the take the own hum retries with; -1 any
// Per body (index kLocalIdx is the own): its hum voice was started and not stopped since, and with which take.
// A device reopen drops every voice; these say which hums to start again.
bool g_humOn[coop::players::kMaxPeers + 1] = {};
int  g_humPick[coop::players::kMaxPeers + 1] = {};
// Miku's held sounds per body (index kLocalIdx is the own): the music box and the song. Wanted until started (its
// clips or the device may still be warming), on until stopped or, for the song, until it plays out. The song keeps
// when it began, so a late start (a warm-up, a device reopen) joins it where it is and its level follows that time.
struct Held {
    bool    want = false;
    bool    on = false;
    int64_t since = 0;      // the wish's first try with voices on: the warm-up wait is capped from here; 0 none yet
    int64_t startedAt = 0;  // the song's own start, on this peer's clock
    int     pick = -1;      // the sender's take; -1 any
};
Held g_sleepHeld[coop::players::kMaxPeers + 1];
Held g_songHeld[coop::players::kMaxPeers + 1];
Held g_introHeld[coop::players::kMaxPeers + 1];   // a hero's first-pick speech
// Another player's intro is played only as the hero's: the skin the slot wore when the cue came, and whether the cue
// is already the new hero's (the skin changed within kHumWarmMaxMs before it). A cue whose skin never changes after
// (the host refused that hero) is dropped, so the old skin's speech is never heard in its place.
std::string g_introCueSkin[coop::players::kMaxPeers];
bool        g_introReady[coop::players::kMaxPeers] = {};
int64_t     g_skinChangedAt[coop::players::kMaxPeers + 1] = {};   // the slot's last skin change here; 0 none
bool g_glowOn[coop::players::kMaxPeers] = {};   // another player's blue glow, put back if their puppet is rebuilt
bool g_wasOn = false;  // hero voices were on at the last Tick: the skins seen while off are queued when they come on
std::atomic<coop::net::Session*> g_session{nullptr};
std::string g_lastSkin[coop::players::kMaxPeers + 1];
bool    g_installed = false;
int64_t g_lastTickMs = 0;

// Ends body idx's hum and any wish to start one. No key, range, clip or on/off check: a stop must always land,
// and the callback fades the voice out, so it never clicks. Game thread.
// Miku's random hum (kHum, or its music-box stand-in) has its own voice: it ends here too, so a skin change or a
// forgotten slot never leaves it playing.
void StopMikuHum(int idx) {
    for (Voice& v : g_voices)
        if (v.owner == OwnerOf(kHum, idx) && v.active.load(std::memory_order_acquire))
            v.stop.store(true, std::memory_order_relaxed);
}
void StopHum(int idx) {
    for (Voice& v : g_voices)
        if (v.owner == (kLoopOwner | idx) && v.active.load(std::memory_order_acquire))
            v.stop.store(true, std::memory_order_relaxed);
    StopMikuHum(idx);
    g_humOn[idx] = false;
    if (idx == kLocalIdx) {
        g_localLoopWait = 0;
        g_localLoopPick = -1;
    } else {
        g_loopWant[idx] = false;
        g_loopRetry[idx] = 0;
        g_loopPick[idx] = -1;
    }
}

// Ends one of body idx's held sounds (the music box or the song) and any wish to start it. Like StopHum, it always
// lands and the callback fades the voice out. Game thread.
void StopHeld(Held* held, int ownerBase, int idx) {
    for (Voice& v : g_voices)
        if (v.owner == (ownerBase | idx) && v.active.load(std::memory_order_acquire))
            v.stop.store(true, std::memory_order_relaxed);
    held[idx] = Held{};
}

const std::string& SkinOf(int idx);   // below

// Ends body idx's Link song music (a new song's fanfare, a skin change, the slot forgotten). Always lands. Game thread.
void StopOcMusic(int idx) {
    for (Voice& v : g_voices)
        if (v.owner == OwnerOf(kOcMusic, idx) && v.active.load(std::memory_order_acquire))
            v.stop.store(true, std::memory_order_relaxed);
}

// Another player's state glow, on or off, on whatever puppet their slot has now: a Link's green (Saria's Song), else
// Miku's blue. Off puts out both. Game thread.
void SetRemoteGlow(int idx, bool on) {
    if (idx < 0 || idx >= coop::players::kMaxPeers) return;
    const bool was = g_glowOn[idx];
    g_glowOn[idx] = on;
    if (!on && !was) return;
    if (coop::RemotePlayer* rp = coop::players::Registry::Get().Puppet(static_cast<uint8_t>(idx)))
        if (void* a = rp->GetActor()) {
            const bool link = coop::skins::HeroFamily(SkinOf(idx)) == "link";
            if (!on || !link) coop::skin_effects::SetMikuGlow(a, on);
            if (!on || link) coop::skin_effects::SetLinkGlow(a, on);
        }
}

// Another player's slot changed hands or skins: the next one there inherits no hum and no queued cue.
constexpr int64_t kLeaveGapMs = 15000;   // no pose this long: the player is gone, not stalled
void ForgetSlot(int idx) {
    StopHum(idx);
    StopOcMusic(idx);
    StopHeld(g_sleepHeld, kSleepOwner, idx);
    StopHeld(g_songHeld, kSongOwner, idx);
    StopHeld(g_introHeld, kIntroOwner, idx);
    if (idx != kLocalIdx) {
        g_cueN[idx] = 0;
        SetRemoteGlow(idx, false);
        g_introCueSkin[idx].clear();
        g_introReady[idx] = false;
    }
}

void Feed(int idx, const coop::net::PoseSnapshot& pose, bool seated, int64_t unprovenMs) {
    if (!std::isfinite(pose.x) || !std::isfinite(pose.y) || !std::isfinite(pose.z)) return;
    Body& b = g_body[idx];
    const int64_t now = NowMs();
    // A rebuilt puppet, a long stall, a loading screen: only the detector starts over. The hum, the music box, the
    // song and the glow are kept (a stall is not a new player); the leave (kLeaveGapMs, in Tick) and a skin change
    // forget the slot. The voices that follow this body jump to its new place below, before this pose returns.
    if (b.seeded && now - b.lastFeedMs > kPoseGapMs) b = Body{};
    if (b.seeded && now - b.lastFeedMs < kTeleportGapMs) {
        const float jx = pose.x - b.x, jy = pose.y - b.y, jz = pose.z - b.z;
        const float j2 = jx * jx + jy * jy + jz * jz;
        const float dtS = static_cast<float>(now - b.lastFeedMs > 1 ? now - b.lastFeedMs : 1) / 1000.0f;
        const float reach = kTeleportSpeedCmS * dtS;
        if (j2 > kTeleportJumpCm * kTeleportJumpCm && j2 > reach * reach) b.teleported = true;
    }
    b.lastFeedMs = now;
    const bool air = (pose.stateBits & coop::net::kStateBitInAir) != 0;
    const bool ragdoll = (pose.stateBits & coop::net::kStateBitRagdoll) != 0;
    b.x = pose.x; b.y = pose.y; b.z = pose.z;
    const uint8_t h = pose.healthFrac;
    if (!b.seeded) {  // the first pose only sets the state
        b.seeded = true;
        b.health = h;
        b.inAir = air;
        b.ragdoll = ragdoll;
        b.unproven = (h == 255);
        b.seededAt = now;
        b.deadSaid = (h == 0);
        return;
    }
    const uint8_t was = b.health;
    b.health = h;
    // A sender packs 255 until its save resolves, so the first drop from a first-pose 255 is the
    // real value arriving, not a hit.
    const bool placeholder = was == 255 && b.unproven && now - b.seededAt < unprovenMs;
    if (h == 0) {
        b.aliveAt = 0;
        if (was != 0) {
            b.unproven = false;
            b.fullSuspectUntil = 0;
            if (!placeholder && !b.deadSaid) b.pending |= 1u << kDeath;
            b.deadSaid = true;  // until health has stayed above zero: a flicker does not die twice
        }
    } else {
        if (b.deadSaid) {
            if (b.aliveAt == 0) b.aliveAt = now;
            else if (now - b.aliveAt > kAliveProofMs) b.deadSaid = false;
        }
        if (h < was) {
            const bool restore = was == 255 && now < b.fullSuspectUntil && h + 1 >= b.preFull;
            b.unproven = false;
            b.fullSuspectUntil = 0;
            if (!placeholder && !restore && was - h >= kHurtSteps) b.pending |= 1u << kHurt;
        } else if (h > was && h == 255) {
            b.preFull = was;
            b.fullSuspectUntil = now + kFullSuspectMs;
        }
    }
    // Going down: the edge into the ragdoll, while alive (a death has its own cue).
    if (ragdoll && !b.ragdoll && h > 0) b.pending |= 1u << kRagdoll;
    b.ragdoll = ragdoll;
    if (air && !b.inAir) {
        b.jumpArmed = !ragdoll && !seated && h > 0;
        b.airZ = pose.z;
        b.airAt = now;
    } else if (air && b.jumpArmed) {
        const int64_t dt = now - b.airAt;
        const float rise = pose.z - b.airZ;
        if (ragdoll || seated || dt > kJumpWindowMs || rise > kJumpRiseMaxCm) {
            b.jumpArmed = false;
        } else if (rise > kJumpRiseCm && dt > 0 &&
                   rise * 1000.0f / static_cast<float>(dt) < kJumpSpeedMaxCmS) {
            b.pending |= 1u << kJump;
            b.jumpArmed = false;
        }
    } else if (!air) {
        b.jumpArmed = false;
    }
    b.inAir = air;
}

// The pose listener: it only records, as the listener contract asks.
void OnPuppetPose(uint8_t slot, const coop::net::PoseSnapshot& pose) {
    if (slot >= coop::players::kMaxPeers) return;
    coop::RemotePlayer* rp = coop::players::Registry::Get().Puppet(slot);
    Feed(slot, pose, rp && rp->IsSeated(), kUnprovenMs);
}

const std::string& SkinOf(int idx) {
    return idx == kLocalIdx ? coop::local_body::LocalSkinName()
                            : coop::player_handshake::SkinForSlot(idx);
}

// Starts a clip. It never reads a file or opens a device: a skin not loaded yet is queued and
// this one cue stays silent.
// Whether the body's skin has a loaded clip of this kind.
bool HasClip(int idx, Kind kind) {
    const std::string key = Key(SkinOf(idx));
    if (key.empty()) return false;
    const auto it = g_clips.find(key);
    return it != g_clips.end() && !it->second.k[kind].empty();
}

// Returns the take played, or -1. `forced` (a sender's take) wins when the skin has it.
// A skin without the asked kind falls back: going down and the rare hit to its hurt clip. `playedOut` gets the kind
// actually played. The take, or -1.
// `startFrame` starts the clip part of the way in (a song joined late); a clip shorter than that does not play.
int Play(int idx, Kind kind, int forced = -1, Kind* playedOut = nullptr, uint32_t startFrame = 0) {
    const bool local = idx == kLocalIdx;
    if (StoryOn() && NonStoryKind(kind)) return -1;   // a story event owns the voices (StopNonStory)
    const std::string key = Key(SkinOf(idx));
    if (key.empty() || WireOnly(kind)) return -1;
    const Body& b = g_body[idx];
    const bool loop = LoopKind(kind);
    const bool held = kind == kSsjLoop || kind == kSleepLoop || kind == kSong || kind == kIntro;
    // The hum (and Miku's music box and song) starts at any distance: it lasts minutes and the body may walk into
    // earshot. The spatial gain is 0 beyond the range and comes back inside it, as its position follows the body
    // each Tick.
    // Link's song music too (up to two minutes): the gain follows the body like the hum's (Tick).
    if (!local && !WorldWide(kind) && !held && kind != kOcMusic) {
        const float dx = b.x - g_lx.load(std::memory_order_relaxed);
        const float dy = b.y - g_ly.load(std::memory_order_relaxed);
        const float dz = b.z - g_lz.load(std::memory_order_relaxed);
        if (!(dx * dx + dy * dy + dz * dz < kRangeCm * kRangeCm)) return -1;  // out of earshot, or a NaN
    }
    // The power-down's stop of the hum is the callers' (StopHum), before any of these checks.
    auto it = g_clips.find(key);
    if (it == g_clips.end()) { QueueWarm(key); return -1; }
    SkinClips& sc = it->second;
    const Kind asked = kind;
    if (sc.k[kind].empty() && (kind == kRagdoll || kind == kRareHurt)) kind = kHurt;
    // No hum clip: silence. The music box is her SLEEP sound only (Kam 12-12: the lullaby played while she was awake).
    auto& list = sc.k[kind];
    if (list.empty() || !g_dev) return -1;
    if (playedOut) *playedOut = kind;
    int pick = 0;
    const int n = static_cast<int>(list.size());
    if (forced >= 0 && forced < n) {
        pick = forced;
    } else if (n > 1) {
        pick = static_cast<int>(g_rng() % static_cast<unsigned>(n - (sc.last[kind] >= 0 ? 1 : 0)));
        if (sc.last[kind] >= 0 && pick >= sc.last[kind]) ++pick;  // never the same take twice running
    }
    const std::vector<int16_t>& clip = *list[pick];
    if (startFrame >= clip.size()) return -1;
    sc.last[kind] = pick;
    const int owner = asked == kHum ? OwnerOf(kHum, idx)   // its own voice: never the music box's or a line's
                    : kind == kSsjLoop ? (kLoopOwner | idx) : kind == kSleepLoop ? (kSleepOwner | idx)
                    : kind == kSong ? (kSongOwner | idx) : kind == kIntro ? (kIntroOwner | idx)
                    : OwnerOf(kind, idx);
    // One voice per body (and one hum): the running clip is faded out by the callback, never cut from here.
    for (Voice& v : g_voices)
        if (v.owner == owner && v.active.load(std::memory_order_acquire))
            v.stop.store(true, std::memory_order_relaxed);
    for (Voice& v : g_voices) {
        if (v.active.load(std::memory_order_acquire)) continue;
        v.stop.store(false, std::memory_order_relaxed);
        v.loop = loop;
        v.owner = owner;
        v.group = LineKind(kind) ? kGroupLines : kGroupEffects;
        v.pcm = clip.data();
        v.frames = static_cast<uint32_t>(clip.size());
        v.fadeOut = 0;
        const bool humFallback = asked == kHum && kind == kSleepLoop;
        if (humFallback) {   // the music box as her hum: its first few seconds, fading out
            const uint32_t cap = static_cast<uint32_t>(kHumFallbackMs * kSampleRate / 1000);
            if (v.frames > cap) v.frames = cap;
            const uint32_t fade = static_cast<uint32_t>(kHumFallbackFadeMs * kSampleRate / 1000);
            v.fadeOut = fade < v.frames ? fade : v.frames;
        }
        v.cursor = startFrame;
        v.spatial = !local && !WorldWide(kind);
        v.minAtt = kind == kIntro ? kIntroFloor : 0.0f;
        v.range = kRangeCm;
        v.limit = false;
        v.x = b.x; v.y = b.y; v.z = b.z;
        // The song's level is the ramp's at the frame it starts from; Tick moves it on from there.
        const float kindGain = humFallback ? kHumFallbackGain : asked == kHum ? kHumGain : kind == kSsjLoop ? kLoopGain : kind == kSleepLoop ? kSleepGain
                             : kind == kSong ? SongGainAt(static_cast<float>(startFrame) / kSampleRate) : 1.0f;
        v.gain = (local ? 0.8f : 1.0f) * kindGain;
        v.active.store(true, std::memory_order_release);
        if (kind == kSsjLoop) { g_humOn[idx] = true; g_humPick[idx] = pick; }
        return pick;
    }
    return -1;
}

// Why body idx's hum did not start. Warm: its clips or the device are still on the way (a capped wait).
// Busy: everything is there but every voice is taken (keep trying). Never: this skin has no hum here.
enum class HumWait { Warm, Busy, Never };
HumWait WhyNoHum(int idx) {
    const std::string key = Key(SkinOf(idx));
    if (key.empty() || g_deviceFailed) return HumWait::Never;
    const auto it = g_clips.find(key);
    if (it == g_clips.end()) {
        if (!g_indexed) return HumWait::Warm;
        const auto fi = g_index.find(key);
        return fi != g_index.end() && !fi->second.k[kSsjLoop].empty() ? HumWait::Warm : HumWait::Never;
    }
    if (it->second.k[kSsjLoop].empty()) return HumWait::Never;  // its files did not load
    return g_dev ? HumWait::Busy : HumWait::Warm;
}

// The device was reopened, which dropped every voice: each hum that was on is wanted again, with its own take.
void RewantHums() {
    for (int i = 0; i <= kLocalIdx; ++i) {
        if (!g_humOn[i]) continue;
        g_humOn[i] = false;
        if (i == kLocalIdx) {
            g_localLoopWait = kLocalHumWaitTicks;
            g_localLoopPick = g_humPick[i];
        } else {
            g_loopWant[i] = true;
            g_loopRetry[i] = 0;
            g_loopPick[i] = g_humPick[i];
        }
    }
    // Miku's music box and song too, and a hero's intro; the song goes on from where its own clock says it is.
    for (Held* held : {g_sleepHeld, g_songHeld, g_introHeld})
        for (int i = 0; i <= kLocalIdx; ++i)
            if (held[i].on) { held[i].on = false; held[i].want = true; held[i].since = 0; }
}

// The held sounds, once per Tick per body: a wish is tried until it starts (capped at kHumWarmMaxMs of warm-up),
// a running one follows its body, and the song's level follows its time. Game thread.
void TickHeld(Held* held, int ownerBase, Kind kind, int idx, const Body& b, bool on, int64_t now) {
    Held& h = held[idx];
    // The cap counts only tries made with voices on: a wish that waited with them off starts its count when they
    // come on, so a cue that arrived long before is not given up at once.
    // A story event holds the wish (it starts once the event is over), its warm-up count too.
    if (h.want && (!on || StoryOn())) h.since = 0;
    if (h.want && on && !StoryOn()) {
        if (h.since == 0) h.since = now;
        uint32_t from = 0;
        if (kind == kSong) {
            const int64_t ms = now - h.startedAt;
            from = ms > 0 ? static_cast<uint32_t>(static_cast<uint64_t>(ms) * kSampleRate / 1000u) : 0u;
        }
        const int pick = Play(idx, kind, h.pick, nullptr, from);
        if (pick >= 0) {
            h.want = false;
            h.on = true;
            h.pick = pick;
        } else if (now - h.since > kHumWarmMaxMs) {
            UE_LOGW("hero_voice: body %d's %ls never started -- it stays silent", idx, kKindName[kind]);
            h.want = false;
        }
    }
    if (!h.on) return;
    bool any = false;
    const float s = static_cast<float>(now - h.startedAt) / 1000.0f;
    for (Voice& v : g_voices) {
        if (v.owner != (ownerBase | idx) || !v.active.load(std::memory_order_acquire)) continue;
        any = true;
        v.x = b.x; v.y = b.y; v.z = b.z;
        if (kind == kSong) v.gain = (idx == kLocalIdx ? 0.8f : 1.0f) * SongGainAt(s);
    }
    if (!any) h.on = false;   // the song played out (a stop clears the whole entry itself)
}

// teleport.wav in a pak folder: one clip for every player, looked for once per session.
std::unique_ptr<std::vector<int16_t>> g_teleportClip;
std::atomic<int64_t> g_localTeleportAt{0};  // an own teleport was applied at this time; 0 none
bool g_teleportTried = false;
void LoadTeleportClip() {
    g_teleportTried = true;
    for (const std::wstring& dir : coop::skins::PakDirs()) {
        const fs::path p = fs::path(dir) / L"teleport.wav";
        std::error_code ec;
        if (!fs::is_regular_file(p, ec) || ec) continue;
        auto clip = std::make_unique<std::vector<int16_t>>();
        if (!LoadWav(p, *clip)) { UE_LOGW("hero_voice: teleport.wav is not 16-bit PCM WAV -- skipped"); continue; }
        g_teleportClip = std::move(clip);
        g_deviceWanted = true;
        UE_LOGI("hero_voice: the teleport arrival sound is loaded");
        return;
    }
}

// The arrival sound for body idx, if it landed beside another player.
void PlayTeleport(int idx, int64_t now) {
    Body& b = g_body[idx];
    if (!g_teleportClip || !g_dev || now - b.lastTeleportMs < kTeleportCooldownMs) return;
    bool beside = false;
    for (int j = 0; j <= kLocalIdx && !beside; ++j) {
        const Body& o = g_body[j];
        if (j == idx || !o.seeded || now - o.lastFeedMs > kPoseGapMs) continue;
        const float dx = o.x - b.x, dy = o.y - b.y, dz = o.z - b.z;
        beside = dx * dx + dy * dy + dz * dz < kTeleportNearCm * kTeleportNearCm;
    }
    if (!beside) return;
    const bool local = idx == kLocalIdx;
    if (!local) {
        const float dx = b.x - g_lx.load(std::memory_order_relaxed);
        const float dy = b.y - g_ly.load(std::memory_order_relaxed);
        const float dz = b.z - g_lz.load(std::memory_order_relaxed);
        if (!(dx * dx + dy * dy + dz * dz < kRangeCm * kRangeCm)) return;
    }
    b.lastTeleportMs = now;
    for (Voice& v : g_voices) {
        if (v.active.load(std::memory_order_acquire)) continue;
        v.stop.store(false, std::memory_order_relaxed);
        v.owner = kTeleportOwner + idx;
        v.group = kGroupEffects;
        v.pcm = g_teleportClip->data();
        v.frames = static_cast<uint32_t>(g_teleportClip->size());
        v.fadeOut = 0;
        v.cursor = 0;
        v.spatial = !local;
        v.minAtt = 0.0f;
        v.range = kRangeCm;
        v.limit = false;
        v.x = b.x; v.y = b.y; v.z = b.z;
        v.gain = local ? 0.8f : 1.0f;
        v.active.store(true, std::memory_order_release);
        UE_LOGI("hero_voice: teleport arrival sound for body %d", idx);
        return;
    }
}

// Hero chatter's lines, by name (hero_chatter's clip names). One chatter voice at a time; its owner is kChatOwner | the
// body it speaks from, so it never cuts that body's own hurt line or hum. Freed only after the device is stopped.
constexpr int kChatOwner = 0x2000;   // | body; between the intro's 0x1000 and the quirk owners (kind << 12, kind >= 5)
std::unordered_map<std::string, std::unique_ptr<std::vector<int16_t>>> g_chatClips;
bool IsChatOwner(int owner) { return owner >= kChatOwner && owner <= (kChatOwner | kLocalIdx); }
// A chatter line spoken at a place by no body (ChatPlayAt): past every body and world-channel owner.
constexpr int kChatPlaceOwner = 0x200000;
// A story aside on a body (ChatPlayAside, majin_buu's reactions): | body, past the place owner. Several bodies' asides
// play at once; one per body, and a body's own chatter line (ChatPlay) cuts its aside (one voice per speaker).
constexpr int kChatAsideOwner = 0x400000;
bool IsAsideOwner(int owner) { return owner >= kChatAsideOwner && owner <= (kChatAsideOwner | kLocalIdx); }
// goku_kit's sounds (KitPlay): kKitOwner | lane << 4 | body, past the aside owner. Its clips by name, freed with the
// chatter's (after the device is stopped); a name that did not load is remembered so it is looked for once.
constexpr int kKitOwner = 0x800000;
int KitOwner(int lane, int idx) { return kKitOwner | (lane << 4) | idx; }
bool IsKitOwnerOf(int owner, int idx) { return (owner & ~0xF0) == (kKitOwner | idx) && owner >= kKitOwner && owner < 2 * kKitOwner; }
std::unordered_map<std::string, std::unique_ptr<std::vector<int16_t>>> g_kitClips;
std::unordered_map<std::string, bool> g_kitMissing;

// A session ended and another began: nothing of the old one is kept, and the folder is listed again.
void ResetSession() {
    StopDevice();  // the callback is joined before any clip is freed
    g_clips.clear();
    g_chatClips.clear();
    g_kitClips.clear();
    g_kitMissing.clear();
    g_teleportClip.reset();
    g_teleportTried = false;
    g_index.clear();
    g_indexed = false;
    g_warmQueue.clear();
    g_deviceWanted = false;
    g_deviceFailed = false;
    for (Body& b : g_body) b = Body{};
    for (std::string& s : g_lastSkin) s.clear();
    for (uint8_t& n : g_cueN) n = 0;
    for (bool& l : g_loopWant) l = false;
    for (int64_t& r : g_loopRetry) r = 0;
    for (int& p : g_loopPick) p = -1;
    for (bool& h : g_humOn) h = false;  // the voices went with the device: nothing to start again
    for (int& p : g_humPick) p = -1;
    for (Held& h : g_sleepHeld) h = Held{};
    for (Held& h : g_songHeld) h = Held{};
    for (Held& h : g_introHeld) h = Held{};
    for (std::string& s : g_introCueSkin) s.clear();
    for (bool& r : g_introReady) r = false;
    for (int64_t& t : g_skinChangedAt) t = 0;
    for (bool& g : g_glowOn) g = false;   // the puppets went with the old session
    g_localLoopWait = 0;
    g_localLoopPick = -1;
    g_wasOn = false;
}

// Every non-story voice stops now (a story event began): chatter lines on bodies (not a story event's own), Miku's
// hum and wake line, and the held sounds (music box, song, intro), whose wishes are kept so they come back once
// the story is over (TickHeld holds them meanwhile). Hurts, jumps, deaths, the quirks' sounds and the world channels
// play on. Game thread.
void StopNonStoryVoices() {
    for (Voice& v : g_voices) {
        if (!v.active.load(std::memory_order_acquire)) continue;
        bool stop = IsChatOwner(v.owner) && !v.story;
        for (int i = 0; i <= kLocalIdx && !stop; ++i)
            stop = v.owner == OwnerOf(kHum, i) || v.owner == OwnerOf(kWake, i);
        if (stop) v.stop.store(true, std::memory_order_relaxed);
    }
    const struct { Held* held; int ownerBase; } helds[] = {
        {g_sleepHeld, kSleepOwner}, {g_songHeld, kSongOwner}, {g_introHeld, kIntroOwner}};
    for (const auto& hb : helds)
        for (int i = 0; i <= kLocalIdx; ++i) {
            Held& h = hb.held[i];
            if (!h.on && !h.want) continue;
            for (Voice& v : g_voices)
                if (v.owner == (hb.ownerBase | i) && v.active.load(std::memory_order_acquire))
                    v.stop.store(true, std::memory_order_relaxed);
            h.on = false;
            h.want = true;   // again once the story is over
            h.since = 0;
        }
}

}  // namespace

void SetStory(const char* key, bool on) {
    UE_ASSERT_GAME_THREAD("hero_voice::SetStory");
    if (!key) return;
    const auto it = std::find(g_story.begin(), g_story.end(), std::string(key));
    if (on == (it != g_story.end())) return;
    const bool was = StoryOn();
    if (on) g_story.emplace_back(key);
    else g_story.erase(it);
    if (!was && StoryOn()) {
        StopNonStoryVoices();
        UE_LOGI("hero_voice: story event '%s' began -- every non-story voice stopped and held until it ends", key);
    } else if (was && !StoryOn()) {
        UE_LOGI("hero_voice: story event '%s' ended -- the other voices may play again", key);
    } else {
        UE_LOGI("hero_voice: story event '%s' %s (%zu running)", key, on ? "began" : "ended", g_story.size());
    }
}

bool StoryActive() { return StoryOn(); }

void StopNonStory() {
    UE_ASSERT_GAME_THREAD("hero_voice::StopNonStory");
    StopNonStoryVoices();
}

void SubscribeRows() {
    CFG::Subscribe(::coop::config_registry::rows::voice_hero_enabled, &OnEnabledRow);
    CFG::Subscribe(::coop::config_registry::rows::voice_hero_volume, &OnVolumeRow);
    CFG::Subscribe(::coop::config_registry::rows::voice_output_device, &OnDeviceRow);
}

void FeedLocalPose(const coop::net::PoseSnapshot& pose) {
    if (!g_installed) return;
    if (!std::isfinite(pose.x) || !std::isfinite(pose.y) || !std::isfinite(pose.z) ||
        !std::isfinite(pose.yaw))
        return;
    g_lx.store(pose.x, std::memory_order_relaxed);
    g_ly.store(pose.y, std::memory_order_relaxed);
    g_lz.store(pose.z, std::memory_order_relaxed);
    g_lyaw.store(pose.yaw, std::memory_order_relaxed);
    // The pose packs 255 while the vitals do not read; seeding from that would mute the first real hit.
    float hp = 0.f;
    if (!ue_wrap::vitals::Read(ue_wrap::vitals::Field::Health, &hp)) return;
    static bool sSaid = false;
    if (!sSaid) {
        sSaid = true;
        UE_LOGI("hero_voice: own body fed after a real vitals read (h=%u)",
                static_cast<unsigned>(pose.healthFrac));
    }
    Feed(kLocalIdx, pose, false, kUnprovenLocalMs);
}

void SetSession(coop::net::Session* s) { g_session.store(s, std::memory_order_release); }

bool IsHumCue(uint8_t kind) { return kind == kHum; }

void OnCue(uint8_t slot, uint8_t kind, uint8_t pick) {
    UE_ASSERT_GAME_THREAD("hero_voice::OnCue");
    if (slot >= coop::players::kMaxPeers || kind >= kKinds) return;
    if (kind >= kRage && kind != kSwSwing && kind != kSwHit && kind != kSwGrunt)   // the quirk events are rare: each one is logged
        UE_LOGI("hero_voice: slot %u cue %ls (take %u)", (unsigned)slot, kKindName[kind], (unsigned)pick);
    uint8_t& n = g_cueN[slot];
    if (n >= kCueQ) {   // full: the oldest goes
        for (int q = 1; q < kCueQ; ++q) { g_cueKind[slot][q - 1] = g_cueKind[slot][q]; g_cuePick[slot][q - 1] = g_cuePick[slot][q]; }
        n = kCueQ - 1;
    }
    g_cueKind[slot][n] = static_cast<uint8_t>(kind + 1);
    g_cuePick[slot][n] = pick;
    ++n;
}

void PlayEvent(Event e) {
    UE_ASSERT_GAME_THREAD("hero_voice::PlayEvent");
    EnsureLoaded();
    Kind kind = kPowerDown;
    switch (e) {
    case Event::Rage:      kind = kRage; break;
    case Event::Burst:     kind = kBurst; break;
    case Event::SsjLoop:   kind = kSsjLoop; break;
    case Event::PowerDown: kind = kPowerDown; break;
    case Event::Punch:     kind = kPunch; break;
    case Event::Rumble:    kind = kRumble; break;
    case Event::HumStop:   kind = kHumStop; break;
    case Event::Wake:      kind = kWake; break;
    case Event::SleepLoop: kind = kSleepLoop; break;
    case Event::Song:      kind = kSong; break;
    case Event::SleepStop: kind = kSleepStop; break;
    case Event::SongStop:  kind = kSongStop; break;
    case Event::GlowOn:    kind = kGlowOn; break;
    case Event::GlowOff:   kind = kGlowOff; break;
    case Event::Intro:     kind = kIntro; break;
    case Event::Hum:       kind = kHum; break;
    case Event::OcNote:    kind = kOcNote; break;
    case Event::OcSong:    kind = kOcSong; break;
    case Event::OcChime:   kind = kOcChime; break;
    case Event::OcSparkle: kind = kOcSparkle; break;
    case Event::OcError:   kind = kOcError; break;
    case Event::OcMusic:   kind = kOcMusic; break;
    case Event::Step:      kind = kStep; break;
    case Event::SwDraw:    kind = kSwDraw; break;
    case Event::SwSheathe: kind = kSwSheathe; break;
    case Event::SwSwing:   kind = kSwSwing; break;
    case Event::SwHit:     kind = kSwHit; break;
    case Event::SwGrunt:   kind = kSwGrunt; break;
    case Event::Chomp:     kind = kChomp; break;
    case Event::FlyLoop:   kind = kFlyLoop; break;
    case Event::Appear: case Event::Bark: case Event::Walk: case Event::Idle: case Event::Attack: case Event::Eat:
    case Event::WHurt: case Event::WDeath:
    case Event::Lullaby: case Event::Lament: case Event::Scream: case Event::Pc: case Event::Day7: case Event::Day7Start:
    case Event::Whisper: case Event::Breath: case Event::Crawl:
        return;   // a world creature's (roach_entity), WorldPlay only: never a body's
    }
    // The hum ends with the power-down (or a bare HumStop) whether or not anything else here can play.
    if (kind == kPowerDown || kind == kHumStop) StopHum(kLocalIdx);
    const bool on = g_enabled.load(std::memory_order_relaxed);
    const int64_t now = NowMs();
    int pick = -1;
    // Miku's held sounds: a start replaces whatever ran before and is then the Tick's to start, follow and fade;
    // a stop always lands. Tried once here so the own sound starts in this frame when it is warm.
    if (kind == kSleepLoop || kind == kSong) StopMikuHum(kLocalIdx);   // the music box or the song takes over
    if (kind == kSleepLoop || kind == kSleepStop) StopHeld(g_sleepHeld, kSleepOwner, kLocalIdx);
    if (kind == kSong || kind == kSongStop) StopHeld(g_songHeld, kSongOwner, kLocalIdx);
    if (kind == kIntro) StopHeld(g_introHeld, kIntroOwner, kLocalIdx);
    if (kind == kSleepLoop || kind == kSong || kind == kIntro) {
        Held* held = kind == kSong ? g_songHeld : kind == kIntro ? g_introHeld : g_sleepHeld;
        const int ownerBase = kind == kSong ? kSongOwner : kind == kIntro ? kIntroOwner : kSleepOwner;
        Held& h = held[kLocalIdx];
        h.want = true;
        h.since = 0;   // TickHeld starts the warm-up count at its first try with voices on
        h.startedAt = now;
        if (on) QueueWarm(Key(SkinOf(kLocalIdx)));
        TickHeld(held, ownerBase, kind, kLocalIdx, g_body[kLocalIdx], on, now);
        pick = h.on ? h.pick : -1;
    } else if (!WireOnly(kind)) {
        if (on) QueueWarm(Key(SkinOf(kLocalIdx)));
        if (kind == kSsjLoop) g_localLoopPick = -1;  // a fresh hum: any take
        pick = on ? Play(kLocalIdx, kind) : -1;
        if (on && pick < 0 && kind == kSsjLoop) g_localLoopWait = kLocalHumWaitTicks;  // not warm yet: Tick retries it
    }
    if (auto* s = g_session.load(std::memory_order_acquire); s && s->running() && s->connected()) {
        coop::net::HeroCuePayload p{};
        p.kind = static_cast<uint8_t>(kind);
        p.pick = pick >= 0 ? static_cast<uint8_t>(pick) : static_cast<uint8_t>(0xFF);
        s->SendReliable(coop::net::ReliableKind::HeroCue, &p, sizeof(p));
    }
}

// Link's ocarina: a one-shot with the caller's take (the note or the song), played here and sent with that take, so
// every peer plays the same one. With voices off here the cue still goes out.
void PlayEventPick(Event e, int pick) {
    UE_ASSERT_GAME_THREAD("hero_voice::PlayEventPick");
    EnsureLoaded();
    Kind kind = kOcNote;
    switch (e) {
    case Event::OcNote:    kind = kOcNote; break;
    case Event::OcSong:    kind = kOcSong; break;
    case Event::OcChime:   kind = kOcChime; break;
    case Event::OcSparkle: kind = kOcSparkle; break;
    case Event::OcError:   kind = kOcError; break;
    case Event::OcMusic:   kind = kOcMusic; break;
    default: PlayEvent(e); return;   // every older kind keeps its own path
    }
    const bool on = g_enabled.load(std::memory_order_relaxed);
    int played = -1;
    if (kind == kOcSong) StopOcMusic(kLocalIdx);   // a new song replaces the last one's music
    if (on) {
        QueueWarm(Key(SkinOf(kLocalIdx)));
        played = Play(kLocalIdx, kind, pick);
    }
    if (auto* s = g_session.load(std::memory_order_acquire); s && s->running() && s->connected()) {
        coop::net::HeroCuePayload p{};
        p.kind = static_cast<uint8_t>(kind);
        const int take = played >= 0 ? played : pick;
        p.pick = take >= 0 && take < 0xFF ? static_cast<uint8_t>(take) : static_cast<uint8_t>(0xFF);
        s->SendReliable(coop::net::ReliableKind::HeroCue, &p, sizeof(p));
    }
}

bool PlayIntro() {
    UE_ASSERT_GAME_THREAD("hero_voice::PlayIntro");
    // Looked for on disk here, not in the index: the index is built lazily on Tick and only with voices on, and
    // whether the speech exists decides whether it counts as said. A rare call (one per hero pick).
    const std::string key = Key(SkinOf(kLocalIdx));
    if (key.empty()) return false;
    bool found = false;
    fs::path clipPath;
    for (const std::wstring& dir : coop::skins::PakDirs()) {
        std::error_code ec;
        fs::directory_iterator it(fs::path(dir), ec);
        const fs::directory_iterator end;
        for (; !ec && it != end && !found; it.increment(ec)) {
            std::error_code fe;
            if (!it->is_regular_file(fe) || fe) continue;
            const fs::path p = it->path();
            if (Lower(p.extension().wstring()) != L".wav") continue;
            const std::wstring stem = Lower(p.stem().wstring());   // "<skin>.intro<n>"
            const std::wstring want = std::wstring(key.begin(), key.end()) + L".intro";
            if (stem.compare(0, want.size(), want) != 0) continue;
            const std::wstring digits = stem.substr(want.size());
            found = digits.size() <= 2 && std::all_of(digits.begin(), digits.end(),
                                                      [](wchar_t d) { return d >= L'0' && d <= L'9'; });
            if (found) clipPath = p;
        }
        if (found) break;
    }
    if (!found) {
        UE_LOGI("hero_voice: '%s' has no intro clip yet (<skin>.intro1.wav beside the pak) -- no speech", key.c_str());
        return false;
    }
    // A clip that landed after the folder was listed: the listing is taken again (paths only), and a skin whose
    // other clips are already loaded gets this one added. Nothing loaded is freed -- a voice may be playing it.
    if (g_indexed && (!g_index.count(key) || g_index[key].k[kIntro].empty())) {
        g_index.clear();
        g_indexed = false;
    }
    if (auto it = g_clips.find(key); it != g_clips.end() && it->second.k[kIntro].empty()) {
        auto clip = std::make_unique<std::vector<int16_t>>();
        if (LoadWav(clipPath, *clip, true, true)) { it->second.k[kIntro].push_back(std::move(clip)); g_deviceWanted = true; }
        else UE_LOGW("hero_voice: the intro clip of '%s' is not 16-bit PCM WAV (or is too long) -- skipped", key.c_str());
    }
    PlayEvent(Event::Intro);
    UE_LOGI("hero_voice: '%s' intro played and sent", key.c_str());
    return true;
}

void StopIntro() {
    UE_ASSERT_GAME_THREAD("hero_voice::StopIntro");
    StopHeld(g_introHeld, kIntroOwner, kLocalIdx);
}

void NoteLocalTeleport() { g_localTeleportAt.store(NowMs(), std::memory_order_relaxed); }

void Tick() {
    UE_ASSERT_GAME_THREAD("hero_voice::Tick");
    const int64_t now = NowMs();
    if (!g_installed) {
        g_installed = true;
        EnsureLoaded();
        if (!coop::puppet_events::AddPoseListener(&OnPuppetPose))
            UE_LOGW("hero_voice: the pose listener list is full -- other players' hero voices are silent");
    }
    if (g_lastTickMs != 0 && now - g_lastTickMs > kSessionGapMs) ResetSession();
    g_lastTickMs = now;
    coop::ki_fx::Tick();          // charge timeouts and the burst wave's fade, local and remote
    coop::puppet_punch::Tick();   // other players' punch dust, when their fist lands
    if (g_reopen.exchange(false)) {  // reopened below; the hums that were on start again once it is back
        StopDevice();
        g_deviceFailed = false;
        RewantHums();
    }
    const bool on = Enabled();
    // A skin change ends the body's hum (the hum is the old skin's) and, for another player's slot, whatever it had
    // queued: a new player in the slot inherits nothing. Watched with voices off too, so a stop is never missed.
    for (int i = 0; i <= kLocalIdx; ++i) {
        const std::string& s = SkinOf(i);
        const bool changed = s != g_lastSkin[i];
        // A skin change stops the hum but keeps queued cues: the Burst and the PowerDown are sent a frame before the
        // Super Saiyan skin change and its undo, and both skins carry the same clips.
        // Miku's music box, song and glow are the old skin's too.
        if (changed) {
            g_lastSkin[i] = s;
            g_skinChangedAt[i] = now;   // an intro cue that came just after this is the new hero's (Kind kIntro below)
            StopHum(i);
            StopHeld(g_sleepHeld, kSleepOwner, i);
            StopHeld(g_songHeld, kSongOwner, i);
            StopOcMusic(i);   // Link's song music is the old hero's (Kam 12-11: a character swap stops it)
            if (i != kLocalIdx) SetRemoteGlow(i, false);
        }
        // A new or changed skin is queued (or every skin, when voices have just come on), then one step per
        // tick: the folder listing, one skin's files, the device. All of it happens when a player appears.
        if (on && (changed || !g_wasOn)) QueueWarm(Key(s));
    }
    g_wasOn = on;
    if (on) {
        if (!g_teleportTried) {
            LoadTeleportClip();
        } else if (!g_warmQueue.empty()) {
            if (!g_indexed) {
                BuildIndex();
            } else {
                const std::string key = g_warmQueue.back();
                g_warmQueue.pop_back();
                LoadSkin(key);
            }
        } else if (g_deviceWanted && !g_dev && !g_deviceFailed) {
            EnsureDevice();
        }
    }
    if (g_localLoopWait > 0) {
        --g_localLoopWait;
        if (on && Play(kLocalIdx, kSsjLoop, g_localLoopPick) >= 0) g_localLoopWait = 0;
    }
    for (int i = 0; i <= kLocalIdx; ++i) {
        Body& b = g_body[i];
        for (Voice& v : g_voices)   // the hums and a chatter line go where their body goes
            if ((v.owner == (kLoopOwner | i) || v.owner == OwnerOf(kHum, i) || v.owner == OwnerOf(kOcMusic, i) ||
                 v.owner == (kChatOwner | i) ||
                 v.owner == (kChatAsideOwner | i) || IsKitOwnerOf(v.owner, i)) &&
                v.active.load(std::memory_order_acquire)) {
                v.x = b.x; v.y = b.y; v.z = b.z;
            }
        if (i == kLocalIdx) {
            const int64_t at = g_localTeleportAt.load(std::memory_order_relaxed);
            if (at != 0 && now - at >= kTeleportSettleMs) {
                g_localTeleportAt.store(0, std::memory_order_relaxed);
                b.teleported = true;
            }
        }
        if (b.teleported) {
            b.teleported = false;
            if (on) PlayTeleport(i, now);
        }
        if (i != kLocalIdx) {
            // A player who left sends no more poses: the slot is forgotten now, not when the next one's first
            // pose arrives, so a hum never outlives its player.
            if (b.seeded && now - b.lastFeedMs > kLeaveGapMs) {   // longer than a loading-screen stall
                b = Body{};
                ForgetSlot(i);
                for (Voice& v : g_voices)   // goku_kit's flight wind and lines go with the player too
                    if (IsKitOwnerOf(v.owner, i) && v.active.load(std::memory_order_acquire))
                        v.stop.store(true, std::memory_order_relaxed);
            }
            // Another player's body: only the cues its own peer sent play here, so every peer hears the same take
            // at the same moment. The pose-read edges stay unused for it.
            b.pending = 0;
            const uint8_t n = g_cueN[i];
            g_cueN[i] = 0;
            for (uint8_t q = 0; q < n; ++q) {
                const uint8_t k = g_cueKind[i][q];
                const uint8_t pk = g_cuePick[i][q];
                if (k == 0 || k > kKinds) continue;
                const int forced = pk == 0xFF ? -1 : pk;
                if (k - 1 == kHumStop) { StopHum(i); continue; }  // voices off or far away: it still stops
                if (k - 1 == kSsjLoop) {   // started below, with the sender's take
                    g_loopWant[i] = true;
                    g_loopRetry[i] = 0;
                    g_loopPick[i] = forced;
                    continue;
                }
                // Miku's held sounds and glow: starts are wanted (and started below with the sender's take), stops
                // and the glow land whether voices are on or not, at any distance.
                if (k - 1 == kSleepLoop || k - 1 == kSong) {
                    Held* held = k - 1 == kSong ? g_songHeld : g_sleepHeld;
                    StopMikuHum(i);   // the music box or the song takes over from her hum
                    StopHeld(held, k - 1 == kSong ? kSongOwner : kSleepOwner, i);
                    held[i].want = true;
                    held[i].since = 0;          // the warm-up count starts at the first try with voices on
                    held[i].startedAt = now;   // the song's ramp runs from its arrival here
                    held[i].pick = forced;
                    continue;
                }
                // A hero's intro: wanted until it starts. It arrives beside the SkinChange that made them the hero,
                // in either order, so it waits (capped) for that skin and its clips here; a skin change does not
                // end it, and it is never cut short by distance.
                if (k - 1 == kIntro) {
                    StopHeld(g_introHeld, kIntroOwner, i);
                    g_introHeld[i].want = true;
                    g_introHeld[i].since = 0;
                    g_introHeld[i].startedAt = now;
                    g_introHeld[i].pick = forced;
                    // The SkinChange came first (within the warm cap): it is the hero's skin now. Otherwise the
                    // skin worn now is kept, and the intro waits below for the slot to leave it.
                    g_introCueSkin[i] = SkinOf(i);
                    g_introReady[i] = g_skinChangedAt[i] != 0 && now - g_skinChangedAt[i] <= kHumWarmMaxMs;
                    continue;
                }
                if (k - 1 == kSleepStop) { StopHeld(g_sleepHeld, kSleepOwner, i); continue; }
                if (k - 1 == kSongStop) { StopHeld(g_songHeld, kSongOwner, i); continue; }
                if (k - 1 == kGlowOn || k - 1 == kGlowOff) { SetRemoteGlow(i, k - 1 == kGlowOn); continue; }
                if (k - 1 == kPowerDown) StopHum(i);   // before the checks that may keep its clip silent
                if (k - 1 == kOcSong) StopOcMusic(i);  // a new song replaces the last one's music, near or far
                // The punch is also seen: their puppet throws it, voices on or off, near or far. The sender's
                // Super Saiyan skin (goku_kakarot_ssj_01) makes it the heavy one.
                if (k - 1 == kPunch) {
                    const bool heavy = SkinOf(i).find("_ssj") != std::string::npos;
                    if (coop::RemotePlayer* rp = coop::players::Registry::Get().Puppet(static_cast<uint8_t>(i)))
                        coop::puppet_punch::PlayPunch(rp->GetActor(), heavy);
                    coop::puppet_punch::QueueDust(static_cast<uint8_t>(i), heavy);   // and its dust, where it lands
                }
                // Link's swing is seen too: his puppet slashes with OoT's own forward slash (link_sword).
                if (k - 1 == kSwSwing) coop::link_sword::OnPeerSwing(static_cast<uint8_t>(i));
                // Goku's change is seen too: the Rage starts the ki windstorm on their puppet, the Burst bursts it.
                if (k - 1 == kRage || k - 1 == kBurst) {
                    if (coop::RemotePlayer* rp = coop::players::Registry::Get().Puppet(static_cast<uint8_t>(i))) {
                        if (void* a = rp->GetActor()) {
                            if (k - 1 == kRage) coop::ki_fx::KiCharge(a, nullptr, true);
                            else coop::ki_fx::KiBurst(a);
                        }
                    }
                }
                if (on) Play(i, static_cast<Kind>(k - 1), forced);
            }
            TickHeld(g_sleepHeld, kSleepOwner, kSleepLoop, i, b, on, now);
            TickHeld(g_songHeld, kSongOwner, kSong, i, b, on, now);
            // The intro plays only once the slot wears the skin it was sent for: a skin that never moves off the
            // one worn at the cue (the host refused that hero) drops it after the warm cap, unheard.
            Held& intro = g_introHeld[i];
            if (intro.want && !g_introReady[i]) {
                if (SkinOf(i) != g_introCueSkin[i]) {
                    g_introReady[i] = true;
                } else if (now - intro.startedAt > kHumWarmMaxMs) {
                    UE_LOGI("hero_voice: slot %d's intro came with no skin change -- dropped", i);
                    intro.want = false;
                }
            }
            if (!intro.want || g_introReady[i]) TickHeld(g_introHeld, kIntroOwner, kIntro, i, b, on, now);
            // A rebuilt puppet is a new actor with no glow: SetMikuGlow puts it on (it does nothing while it is lit).
            if (g_glowOn[i]) SetRemoteGlow(i, true);
            // The hum arrives right after a skin change, before that skin's clips are warm, so it is wanted until it
            // starts. Only the warm-up wait is capped; with voices off it waits for them to come on.
            if (g_loopWant[i] && on) {
                if (Play(i, kSsjLoop, g_loopPick[i]) >= 0) {
                    g_loopWant[i] = false;
                    g_loopRetry[i] = 0;
                } else {
                    switch (WhyNoHum(i)) {
                    case HumWait::Never:
                        g_loopWant[i] = false;
                        g_loopRetry[i] = 0;
                        break;
                    case HumWait::Warm:
                        if (g_loopRetry[i] == 0) {
                            g_loopRetry[i] = now;
                        } else if (now - g_loopRetry[i] > kHumWarmMaxMs) {
                            UE_LOGW("hero_voice: slot %d's hum clip never warmed -- that hum stays silent", i);
                            g_loopWant[i] = false;
                            g_loopRetry[i] = 0;
                        }
                        break;
                    case HumWait::Busy:
                        g_loopRetry[i] = 0;   // all there, only no free voice: the next Tick tries again
                        break;
                    }
                }
            }
            continue;
        }
        TickHeld(g_sleepHeld, kSleepOwner, kSleepLoop, i, b, on, now);
        TickHeld(g_songHeld, kSongOwner, kSong, i, b, on, now);
        TickHeld(g_introHeld, kIntroOwner, kIntro, i, b, on, now);
        const uint8_t pend = b.pending;
        if (!pend) continue;
        b.pending = 0;
        // One cue per tick: a death first, then going down (a skin without those clips falls
        // through to its hurt clip), then a hit, then a jump.
        // Chosen from the bits alone, not from this peer's loaded clips: with voices off here, or the clips still
        // warming, the others still get the cue, and each side's Play falls back to hurt where a skin lacks the kind.
        const Kind kind = (pend & (1u << kDeath)) ? kDeath
                        : (pend & (1u << kRagdoll)) ? kRagdoll
                        : (pend & (1u << kHurt)) ? kHurt : kJump;
        if (now - b.lastMs[kind] < kCooldownMs[kind]) continue;
        b.lastMs[kind] = now;
        const bool rare = kind == kHurt && g_rng() % kRareOneIn == 0;
        Kind played = rare ? kRareHurt : kind;
        // Played here only when this peer's voices are on; the cue goes out regardless, so the others hear it.
        const int pick = on ? Play(i, played, -1, &played) : -1;
        if (auto* s = g_session.load(std::memory_order_acquire); s && s->running() && s->connected()) {
            coop::net::HeroCuePayload p{};
            p.kind = static_cast<uint8_t>(played);
            p.pick = pick >= 0 ? static_cast<uint8_t>(pick) : static_cast<uint8_t>(0xFF);
            s->SendReliable(coop::net::ReliableKind::HeroCue, &p, sizeof(p));
        }
    }
}

bool Enabled() { EnsureLoaded(); return g_enabled.load(std::memory_order_relaxed); }
float Volume() { EnsureLoaded(); return g_volume.load(std::memory_order_relaxed); }
void PreviewVolume(float v) { EnsureLoaded(); g_volume.store(v, std::memory_order_relaxed); }

float LocalSongGain() {
    for (const Voice& v : g_voices)
        if (v.owner == (kSongOwner | kLocalIdx) && v.active.load(std::memory_order_acquire)) return v.gain;
    return -1.0f;
}
bool LocalSleepLoopOn() {
    for (const Voice& v : g_voices)
        if (v.owner == (kSleepOwner | kLocalIdx) && v.active.load(std::memory_order_acquire)) return true;
    return false;
}

// ---- hero chatter's lines ----
int ChatLoad(const std::string& name, const std::wstring& path) {
    UE_ASSERT_GAME_THREAD("hero_voice::ChatLoad");
    if (name.empty()) return -1;
    auto it = g_chatClips.find(name);
    if (it == g_chatClips.end()) {
        auto clip = std::make_unique<std::vector<int16_t>>();
        // A chatter line may run past the 20 s guard (YAM_TALK_1 4 is 26.9 s): the long limits, its fades kept.
        if (!LoadWav(fs::path(path), *clip, true, true)) {
            UE_LOGW("hero_voice: chatter clip '%s' is not 16-bit PCM WAV (or is too long) -- skipped", name.c_str());
            return -1;
        }
        it = g_chatClips.emplace(name, std::move(clip)).first;
        g_deviceWanted = true;
    }
    return static_cast<int>(static_cast<uint64_t>(it->second->size()) * 1000u / kSampleRate);
}

bool ChatPlay(const std::string& name, int slot, bool local, bool story) {
    UE_ASSERT_GAME_THREAD("hero_voice::ChatPlay");
    EnsureLoaded();
    if (!g_enabled.load(std::memory_order_relaxed)) return false;
    if (!story && StoryOn()) return false;   // a story event owns the voices
    if (!local && (slot < 0 || slot >= coop::players::kMaxPeers)) return false;
    const int idx = local ? kLocalIdx : slot;
    const Body& b = g_body[idx];
    if (!local && !b.seeded) return false;   // no pose of that body yet: nowhere to place it
    const auto it = g_chatClips.find(name);
    if (it == g_chatClips.end() || it->second->empty() || !g_dev) return false;
    for (Voice& v : g_voices)   // one chatter line at a time (and this body's aside): the running one fades out
        if ((IsChatOwner(v.owner) || v.owner == (kChatAsideOwner | idx)) && v.active.load(std::memory_order_acquire))
            v.stop.store(true, std::memory_order_relaxed);
    for (Voice& v : g_voices) {
        if (v.active.load(std::memory_order_acquire)) continue;
        v.stop.store(false, std::memory_order_relaxed);
        v.loop = false;
        v.owner = kChatOwner | idx;
        v.group = kGroupLines;
        v.story = story;
        v.pcm = it->second->data();
        v.frames = static_cast<uint32_t>(it->second->size());
        v.fadeOut = 0;
        v.cursor = 0;
        v.spatial = !local;
        v.minAtt = 0.0f;
        v.range = kRangeCm;
        v.limit = false;
        v.x = b.x; v.y = b.y; v.z = b.z;
        v.gain = local ? 0.8f : 1.0f;
        v.active.store(true, std::memory_order_release);
        return true;
    }
    return false;
}

void ChatStop() {
    for (Voice& v : g_voices)   // hero chatter's own lines only: a story event's (story, or placed) play on
        if (IsChatOwner(v.owner) && !v.story && v.active.load(std::memory_order_acquire))
            v.stop.store(true, std::memory_order_relaxed);
}

void ChatStopStory() {
    for (Voice& v : g_voices)
        if (((IsChatOwner(v.owner) && v.story) || v.owner == kChatPlaceOwner || IsAsideOwner(v.owner)) &&
            v.active.load(std::memory_order_acquire))
            v.stop.store(true, std::memory_order_relaxed);
}

bool ChatPlayAside(const std::string& name, int slot, bool local, float gain) {
    UE_ASSERT_GAME_THREAD("hero_voice::ChatPlayAside");
    EnsureLoaded();
    if (!g_enabled.load(std::memory_order_relaxed)) return false;
    if (!local && (slot < 0 || slot >= coop::players::kMaxPeers)) return false;
    const int idx = local ? kLocalIdx : slot;
    const Body& b = g_body[idx];
    if (!local && !b.seeded) return false;
    const auto it = g_chatClips.find(name);
    if (it == g_chatClips.end() || it->second->empty() || !g_dev) return false;
    for (Voice& v : g_voices)   // never two lines on one speaker: this body's chatter line and aside fade out
        if ((v.owner == (kChatOwner | idx) || v.owner == (kChatAsideOwner | idx)) && v.active.load(std::memory_order_acquire))
            v.stop.store(true, std::memory_order_relaxed);
    for (Voice& v : g_voices) {
        if (v.active.load(std::memory_order_acquire)) continue;
        v.stop.store(false, std::memory_order_relaxed);
        v.loop = false;
        v.owner = kChatAsideOwner | idx;
        v.group = kGroupLines;
        v.story = true;
        v.pcm = it->second->data();
        v.frames = static_cast<uint32_t>(it->second->size());
        v.fadeOut = 0;
        v.cursor = 0;
        v.spatial = !local;
        v.minAtt = 0.0f;
        v.range = kRangeCm;
        v.limit = false;
        v.x = b.x; v.y = b.y; v.z = b.z;
        const float g = std::isfinite(gain) && gain > 0.0f ? std::min(gain, 1.0f) : 1.0f;
        v.gain = (local ? 0.8f : 1.0f) * g;
        v.active.store(true, std::memory_order_release);
        return true;
    }
    return false;
}

bool LinePlaying(int slot, bool local) {
    if (!local && (slot < 0 || slot >= coop::players::kMaxPeers)) return false;
    const int idx = local ? kLocalIdx : slot;
    for (const Voice& v : g_voices) {
        if (!v.active.load(std::memory_order_acquire) || v.stop.load(std::memory_order_relaxed)) continue;
        if (v.owner == (kChatOwner | idx) || v.owner == (kChatAsideOwner | idx) || v.owner == idx ||
            v.owner == OwnerOf(kRage, idx) || v.owner == OwnerOf(kBurst, idx) || v.owner == OwnerOf(kPowerDown, idx))
            return true;
    }
    return false;
}

bool ChatPlayAt(const std::string& name, float x, float y, float z, float gain, float rangeCm) {
    UE_ASSERT_GAME_THREAD("hero_voice::ChatPlayAt");
    EnsureLoaded();
    if (!g_enabled.load(std::memory_order_relaxed)) return false;
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    const auto it = g_chatClips.find(name);
    if (it == g_chatClips.end() || it->second->empty() || !g_dev) return false;
    for (Voice& v : g_voices)   // one placed line at a time: the running one fades out in the callback
        if (v.owner == kChatPlaceOwner && v.active.load(std::memory_order_acquire)) v.stop.store(true, std::memory_order_relaxed);
    for (Voice& v : g_voices) {
        if (v.active.load(std::memory_order_acquire)) continue;
        v.stop.store(false, std::memory_order_relaxed);
        v.loop = false;
        v.owner = kChatPlaceOwner;
        v.group = kGroupLines;
        v.pcm = it->second->data();
        v.frames = static_cast<uint32_t>(it->second->size());
        v.fadeOut = 0;
        v.cursor = 0;
        v.spatial = true;
        v.minAtt = 0.0f;
        v.range = kRangeCm;
        v.limit = false;
        v.x = x; v.y = y; v.z = z;
        v.gain = std::isfinite(gain) && gain > 0.0f ? gain : 1.0f;
        v.range = std::isfinite(rangeCm) && rangeCm > 1.0f ? rangeCm : kRangeCm;
        v.limit = v.gain > 1.0f;
        v.active.store(true, std::memory_order_release);
        return true;
    }
    return false;
}

void ChatMoveAt(float x, float y, float z) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return;
    for (Voice& v : g_voices)
        if (v.owner == kChatPlaceOwner && v.active.load(std::memory_order_acquire)) { v.x = x; v.y = y; v.z = z; }
}

void ChatStopAt() {
    UE_ASSERT_GAME_THREAD("hero_voice::ChatStopAt");
    for (Voice& v : g_voices)
        if (v.owner == kChatPlaceOwner && v.active.load(std::memory_order_acquire))
            v.stop.store(true, std::memory_order_relaxed);
}

bool ChatPlaySelf(const std::string& name, float gain) {
    UE_ASSERT_GAME_THREAD("hero_voice::ChatPlaySelf");
    EnsureLoaded();
    if (!g_enabled.load(std::memory_order_relaxed)) return false;
    const auto it = g_chatClips.find(name);
    if (it == g_chatClips.end() || it->second->empty() || !g_dev) return false;
    for (Voice& v : g_voices)   // the placed line's one voice: the running one fades out
        if (v.owner == kChatPlaceOwner && v.active.load(std::memory_order_acquire)) v.stop.store(true, std::memory_order_relaxed);
    for (Voice& v : g_voices) {
        if (v.active.load(std::memory_order_acquire)) continue;
        v.stop.store(false, std::memory_order_relaxed);
        v.loop = false;
        v.owner = kChatPlaceOwner;
        v.group = kGroupLines;
        v.story = false;
        v.pcm = it->second->data();
        v.frames = static_cast<uint32_t>(it->second->size());
        v.fadeOut = 0;
        v.cursor = 0;
        v.spatial = false;
        v.minAtt = 0.0f;
        v.range = kRangeCm;
        v.x = v.y = v.z = 0.0f;
        v.gain = std::isfinite(gain) && gain > 0.0f ? std::min(gain, 1.0f) : 0.8f;
        v.limit = false;
        v.active.store(true, std::memory_order_release);
        return true;
    }
    return false;
}

// ---- goku_kit's sounds ----
int KitLoad(const char* name) {
    UE_ASSERT_GAME_THREAD("hero_voice::KitLoad");
    if (!name || !coop::skins::IsValidSkinName(name)) return -1;
    auto it = g_kitClips.find(name);
    if (it == g_kitClips.end()) {
        if (g_kitMissing.count(name)) return -1;
        const std::wstring file = std::wstring(name, name + std::strlen(name)) + L".wav";
        for (const std::wstring& dir : coop::skins::PakDirs()) {
            const fs::path p = fs::path(dir) / file;
            std::error_code ec;
            if (!fs::is_regular_file(p, ec) || ec) continue;
            auto clip = std::make_unique<std::vector<int16_t>>();
            // No fades on a loop's ends (they would dip at every seam); a one-shot keeps its 5 ms.
            const bool loop = std::strstr(name, "_loop") != nullptr;
            if (!LoadWav(p, *clip, !loop, false)) {
                UE_LOGW("hero_voice: kit clip '%s' is not 16-bit PCM WAV (or is too long) -- skipped", name);
                break;
            }
            it = g_kitClips.emplace(name, std::move(clip)).first;
            g_deviceWanted = true;
            break;
        }
        if (it == g_kitClips.end()) {
            g_kitMissing[name] = true;
            UE_LOGW("hero_voice: kit clip %s.wav is not beside the paks -- that sound stays silent", name);
            return -1;
        }
    }
    return static_cast<int>(static_cast<uint64_t>(it->second->size()) * 1000u / kSampleRate);
}

bool KitPlay(int lane, int slot, bool local, const char* name, float gain, bool line, bool loop, float rangeCm) {
    UE_ASSERT_GAME_THREAD("hero_voice::KitPlay");
    EnsureLoaded();
    if (lane < 0 || lane >= kKitLanes || !g_enabled.load(std::memory_order_relaxed)) return false;
    if (!local && (slot < 0 || slot >= coop::players::kMaxPeers)) return false;
    const int idx = local ? kLocalIdx : slot;
    const Body& b = g_body[idx];
    if (!local && !b.seeded) return false;   // no pose of that body yet: nowhere to place it
    if (KitLoad(name) < 0) return false;
    const auto it = g_kitClips.find(name);
    if (it == g_kitClips.end() || it->second->empty() || !g_dev) return false;
    const int owner = KitOwner(lane, idx);
    for (Voice& v : g_voices)   // one voice per body and lane: the running one fades out
        if (v.owner == owner && v.active.load(std::memory_order_acquire)) v.stop.store(true, std::memory_order_relaxed);
    for (Voice& v : g_voices) {
        if (v.active.load(std::memory_order_acquire)) continue;
        v.stop.store(false, std::memory_order_relaxed);
        v.loop = loop;
        v.owner = owner;
        v.group = line ? kGroupLines : kGroupEffects;
        v.story = false;
        v.pcm = it->second->data();
        v.frames = static_cast<uint32_t>(it->second->size());
        v.fadeOut = 0;
        v.cursor = 0;
        v.spatial = !local;
        v.minAtt = 0.0f;
        v.range = std::isfinite(rangeCm) && rangeCm > 1.0f ? rangeCm : kRangeCm;
        v.limit = false;
        v.x = b.x; v.y = b.y; v.z = b.z;
        const float g = std::isfinite(gain) && gain > 0.0f ? std::min(gain, 1.0f) : 1.0f;
        v.gain = (local ? 0.8f : 1.0f) * g;
        v.active.store(true, std::memory_order_release);
        return true;
    }
    return false;
}

void KitStop(int lane, int slot, bool local) {
    if (lane < 0 || lane >= kKitLanes || (!local && (slot < 0 || slot >= coop::players::kMaxPeers))) return;
    const int owner = KitOwner(lane, local ? kLocalIdx : slot);
    for (Voice& v : g_voices)
        if (v.owner == owner && v.active.load(std::memory_order_acquire)) v.stop.store(true, std::memory_order_relaxed);
}

void KitRange(int lane, int slot, bool local, float rangeCm) {
    if (lane < 0 || lane >= kKitLanes || (!local && (slot < 0 || slot >= coop::players::kMaxPeers))) return;
    if (!std::isfinite(rangeCm) || rangeCm <= 1.0f) return;
    const int owner = KitOwner(lane, local ? kLocalIdx : slot);
    for (Voice& v : g_voices)
        if (v.owner == owner && v.active.load(std::memory_order_acquire)) v.range = rangeCm;
}

void KitGain(int lane, int slot, bool local, float gain) {
    if (lane < 0 || lane >= kKitLanes || (!local && (slot < 0 || slot >= coop::players::kMaxPeers))) return;
    if (!std::isfinite(gain) || gain <= 0.0f) return;
    const float g = (local ? 0.8f : 1.0f) * std::min(gain, 1.0f);   // KitPlay's own scale
    const int owner = KitOwner(lane, local ? kLocalIdx : slot);
    for (Voice& v : g_voices)
        if (v.owner == owner && v.active.load(std::memory_order_acquire)) v.gain = g;
}

bool KitPlaying(int lane, int slot, bool local) {
    if (lane < 0 || lane >= kKitLanes || (!local && (slot < 0 || slot >= coop::players::kMaxPeers))) return false;
    const int owner = KitOwner(lane, local ? kLocalIdx : slot);
    for (const Voice& v : g_voices)
        if (v.owner == owner && v.active.load(std::memory_order_acquire) && !v.stop.load(std::memory_order_relaxed))
            return true;
    return false;
}

// ---- a world event's own sounds (perfect_cell) ----
namespace {
constexpr int kWorldOwner = 0x100000;   // | channel: past every body owner (kind << 12 | idx stays under 0x23000)

Kind KindOfEvent(Event e) {
    switch (e) {
    case Event::Rage:      return kRage;
    case Event::Burst:     return kBurst;
    case Event::SsjLoop:   return kSsjLoop;
    case Event::PowerDown: return kPowerDown;
    case Event::Punch:     return kPunch;
    case Event::Rumble:    return kRumble;
    case Event::HumStop:   return kHumStop;
    case Event::Wake:      return kWake;
    case Event::SleepLoop: return kSleepLoop;
    case Event::Song:      return kSong;
    case Event::SleepStop: return kSleepStop;
    case Event::SongStop:  return kSongStop;
    case Event::GlowOn:    return kGlowOn;
    case Event::GlowOff:   return kGlowOff;
    case Event::Intro:     return kIntro;
    case Event::Hum:       return kHum;
    case Event::OcNote:    return kOcNote;
    case Event::OcSong:    return kOcSong;
    case Event::OcChime:   return kOcChime;
    case Event::OcSparkle: return kOcSparkle;
    case Event::OcError:   return kOcError;
    case Event::OcMusic:   return kOcMusic;
    case Event::Step:      return kStep;
    case Event::SwDraw:    return kSwDraw;
    case Event::SwSheathe: return kSwSheathe;
    case Event::SwSwing:   return kSwSwing;
    case Event::SwHit:     return kSwHit;
    case Event::SwGrunt:   return kSwGrunt;
    case Event::Chomp:     return kChomp;
    case Event::FlyLoop:   return kFlyLoop;
    case Event::Appear:    return kAppear;
    case Event::Bark:      return kBark;
    case Event::Walk:      return kWalk;
    case Event::Idle:      return kIdle;
    case Event::Attack:    return kAttack;
    case Event::Eat:       return kEat;
    case Event::WHurt:     return kHurt;
    case Event::WDeath:    return kDeath;
    case Event::Lullaby:   return kLullaby;
    case Event::Lament:    return kLament;
    case Event::Scream:    return kScream;
    case Event::Pc:        return kPc;
    case Event::Day7:      return kDay7;
    case Event::Day7Start: return kDay7Start;
    case Event::Whisper:   return kWhisper;
    case Event::Breath:    return kBreath;
    case Event::Crawl:     return kCrawl;
    }
    return kHumStop;
}

// The loaded takes of `name`'s `kind`, or null.
std::vector<std::unique_ptr<std::vector<int16_t>>>* WorldList(const char* name, Kind kind, SkinClips** scOut = nullptr) {
    const std::string key = name ? Key(name) : std::string();
    if (key.empty() || (WireOnly(kind) && kind != kGlowOn)) return nullptr;
    const auto it = g_clips.find(key);
    if (it == g_clips.end()) return nullptr;
    if (scOut) *scOut = &it->second;
    return &it->second.k[kind];
}
}  // namespace

void WorldWarm(const char* name) {
    UE_ASSERT_GAME_THREAD("hero_voice::WorldWarm");
    EnsureLoaded();
    if (name) QueueWarm(Key(name));
}

int WorldPlay(int channel, const char* name, Event e, int pick, bool worldWide, float x, float y, float z, float gain,
              uint32_t startMs, bool line) {
    UE_ASSERT_GAME_THREAD("hero_voice::WorldPlay");
    EnsureLoaded();
    if (channel < 0 || channel >= kWorldChannels || !g_enabled.load(std::memory_order_relaxed)) return -1;
    const Kind kind = KindOfEvent(e);
    SkinClips* sc = nullptr;
    auto* list = WorldList(name, kind, &sc);
    if (!list) { if (name) QueueWarm(Key(name)); return -1; }
    if (list->empty() || !g_dev) return -1;
    const int n = static_cast<int>(list->size());
    int take = 0;
    if (pick >= 0 && pick < n) {
        take = pick;
    } else if (n > 1) {
        take = static_cast<int>(g_rng() % static_cast<unsigned>(n - (sc->last[kind] >= 0 ? 1 : 0)));
        if (sc->last[kind] >= 0 && take >= sc->last[kind]) ++take;  // never the same take twice running
    }
    const std::vector<int16_t>& clip = *(*list)[take];
    if (clip.empty()) return -1;
    const bool loop = LoopKind(kind);
    uint64_t from = static_cast<uint64_t>(startMs) * kSampleRate / 1000u;
    if (loop) from %= clip.size();
    else if (from >= clip.size()) return -1;
    const int owner = kWorldOwner | channel;
    for (Voice& v : g_voices)   // the channel's running clip fades out in the callback
        if (v.owner == owner && v.active.load(std::memory_order_acquire)) v.stop.store(true, std::memory_order_relaxed);
    for (Voice& v : g_voices) {
        if (v.active.load(std::memory_order_acquire)) continue;
        v.stop.store(false, std::memory_order_relaxed);
        v.loop = loop;
        v.owner = owner;
        v.group = line ? kGroupLines : kGroupEffects;
        v.pcm = clip.data();
        v.frames = static_cast<uint32_t>(clip.size());
        v.fadeOut = 0;
        v.cursor = static_cast<uint32_t>(from);
        v.spatial = !worldWide;
        v.minAtt = 0.0f;
        v.range = kRangeCm;
        v.limit = false;
        v.x = x; v.y = y; v.z = z;
        v.gain = gain;
        v.active.store(true, std::memory_order_release);
        sc->last[kind] = take;
        return take;
    }
    return -1;
}

void WorldMove(int channel, float x, float y, float z) {
    if (channel < 0 || channel >= kWorldChannels || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return;
    for (Voice& v : g_voices)
        if (v.owner == (kWorldOwner | channel) && v.active.load(std::memory_order_acquire)) { v.x = x; v.y = y; v.z = z; }
}

void WorldRange(int channel, float rangeCm) {
    if (channel < 0 || channel >= kWorldChannels || !std::isfinite(rangeCm) || rangeCm <= 1.0f) return;
    for (Voice& v : g_voices)
        if (v.owner == (kWorldOwner | channel) && v.active.load(std::memory_order_acquire)) v.range = rangeCm;
}

void WorldGain(int channel, float gain) {
    if (channel < 0 || channel >= kWorldChannels || !std::isfinite(gain)) return;
    for (Voice& v : g_voices)
        if (v.owner == (kWorldOwner | channel) && v.active.load(std::memory_order_acquire)) v.gain = gain;
}

void WorldStop(int channel) {
    if (channel < 0 || channel >= kWorldChannels) return;
    for (Voice& v : g_voices)
        if (v.owner == (kWorldOwner | channel) && v.active.load(std::memory_order_acquire))
            v.stop.store(true, std::memory_order_relaxed);
}

bool WorldPlaying(int channel) {
    if (channel < 0 || channel >= kWorldChannels) return false;
    for (const Voice& v : g_voices)
        if (v.owner == (kWorldOwner | channel) && v.active.load(std::memory_order_acquire) &&
            !v.stop.load(std::memory_order_relaxed))
            return true;
    return false;
}

int WorldClipMs(const char* name, Event e, int pick) {
    auto* list = WorldList(name, KindOfEvent(e));
    if (!list || pick < 0 || pick >= static_cast<int>(list->size())) return -1;
    return static_cast<int>(static_cast<uint64_t>((*list)[pick]->size()) * 1000u / kSampleRate);
}

int WorldClipCount(const char* name, Event e) {
    auto* list = WorldList(name, KindOfEvent(e));
    return list ? static_cast<int>(list->size()) : 0;
}

}  // namespace coop::hero_voice
