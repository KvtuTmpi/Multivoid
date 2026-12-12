// coop/voice/mod_volume.cpp -- see coop/voice/mod_volume.h.

#include "coop/voice/mod_volume.h"

#include "coop/config/config.h"

#include "ue_wrap/core/hot_path_guard.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/engine/engine_audio.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>

namespace coop::mod_volume {
namespace {

namespace CFG = coop::config;

// The game's own classes (VotV /Game/audio/classes): its settings write cl_effects (and the rest) through LowEntry's
// SoundClass_SetVolume. cl_master is read too: if the game ever sets the master there instead of folding it into
// each class, the product still follows it; left at its asset value 1 it changes nothing.
const wchar_t* const kMasterClass = L"SoundClass /Game/audio/classes/cl_master.cl_master";
const wchar_t* const kEffectsClass = L"SoundClass /Game/audio/classes/cl_effects.cl_effects";
constexpr int64_t kPollMs = 250;   // a slider moved in the game's menu is heard within a quarter second

std::atomic<float> g_row[kGroups] = {1.0f, 1.0f, 1.0f};
std::atomic<float> g_game{1.0f};
std::once_flag g_loadOnce;
int64_t g_nextPollMs = 0;   // game thread
float g_loggedMaster = -2.f, g_loggedEffects = -2.f;   // game thread

const coop::config_registry::FloatRow& RowOf(int g) {
    switch (g) {
        case 0: return coop::config_registry::rows::voice_hero_lines_volume;
        case 1: return coop::config_registry::rows::voice_radio_volume;
        default: return coop::config_registry::rows::voice_mod_effects_volume;
    }
}

float Clamp01(float v) { return std::isfinite(v) ? (v < 0.f ? 0.f : (v > 1.f ? 1.f : v)) : 1.f; }

void LoadRow(int g) { g_row[g].store(Clamp01(CFG::ResolveFloat(RowOf(g))), std::memory_order_relaxed); }
void LoadRows() { for (int g = 0; g < kGroups; ++g) LoadRow(g); }
void EnsureLoaded() { std::call_once(g_loadOnce, &LoadRows); }
// The lazy load runs first, so a call_once still resolving on another thread cannot store an older read after these.
void OnLinesRow() { EnsureLoaded(); LoadRow(0); }
void OnRadioRow() { EnsureLoaded(); LoadRow(1); }
void OnEffectsRow() { EnsureLoaded(); LoadRow(2); }

int64_t NowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

int Index(Group g) {
    const int i = static_cast<int>(g);
    return i >= 0 && i < kGroups ? i : kGroups - 1;
}

}  // namespace

void SubscribeRows() {
    CFG::Subscribe(::coop::config_registry::rows::voice_hero_lines_volume, &OnLinesRow);
    CFG::Subscribe(::coop::config_registry::rows::voice_radio_volume, &OnRadioRow);
    CFG::Subscribe(::coop::config_registry::rows::voice_mod_effects_volume, &OnEffectsRow);
}

void Tick() {
    UE_ASSERT_GAME_THREAD("mod_volume::Tick");
    EnsureLoaded();
    const int64_t now = NowMs();
    if (now < g_nextPollMs) return;
    g_nextPollMs = now + kPollMs;
    // A class not loaded yet (or a field not found) keeps the last level read: the mod's sounds never jump to full.
    const float master = ue_wrap::engine::SoundClassVolume(kMasterClass);
    const float effects = ue_wrap::engine::SoundClassVolume(kEffectsClass);
    if (effects < 0.f) return;
    const float m = master < 0.f ? 1.f : (master > 1.f ? 1.f : master);
    const float e = effects > 1.f ? 1.f : effects;
    g_game.store(m * e, std::memory_order_relaxed);
    if (std::fabs(master - g_loggedMaster) > 0.005f || std::fabs(effects - g_loggedEffects) > 0.005f) {
        g_loggedMaster = master;
        g_loggedEffects = effects;
        UE_LOGI("mod_volume: the game's sliders read cl_master=%.2f cl_effects=%.2f -> the mod's sounds at %.2f "
                "(rows: lines %.2f, radio %.2f, effects %.2f)", master, effects, m * e,
                g_row[0].load(std::memory_order_relaxed), g_row[1].load(std::memory_order_relaxed),
                g_row[2].load(std::memory_order_relaxed));
    }
}

// Read on the mixers' callback threads: no row resolve here (Tick's EnsureLoaded loads the rows; 1 until then).
float Gain(Group g) {
    return g_game.load(std::memory_order_relaxed) * g_row[Index(g)].load(std::memory_order_relaxed);
}

float RowValue(Group g) {
    EnsureLoaded();
    return g_row[Index(g)].load(std::memory_order_relaxed);
}

void Preview(Group g, float v) {
    EnsureLoaded();
    g_row[Index(g)].store(Clamp01(v), std::memory_order_relaxed);
}

float GameLevel() { return g_game.load(std::memory_order_relaxed); }

}  // namespace coop::mod_volume
