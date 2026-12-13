// coop/player/goku_quirks.cpp -- Goku's punch and his once-a-day Super Saiyan save. See the header.

#include "coop/player/goku_quirks.h"

#include "coop/creatures/npc_sync.h"
#include "coop/creatures/wisp_grab_hold.h"
#include "coop/net/session.h"
#include "coop/player/hero_voice.h"
#include "coop/player/ki_fx.h"
#include "coop/player/local_body.h"
#include "coop/player/players_registry.h"
#include "coop/world/scare_fights.h"
#include "ue_wrap/actors/wisp.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/gc_pin.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/core/sdk_profile.h"
#include "ue_wrap/core/trace.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_pawn.h"
#include "ue_wrap/engine/hit_result.h"
#include "ue_wrap/facts/function_row.h"
#include "ue_wrap/world/daynightcycle.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace coop::goku_quirks {
namespace {

namespace R  = ue_wrap::reflection;
namespace E  = ue_wrap::engine;
namespace SG = ue_wrap::script_gate;
namespace P  = ue_wrap::profile;
using HV = coop::hero_voice::Event;

UE_FACT_FN(kRowAttack, "goku_quirks", L"mainPlayer_C", L"attack", Declared);
UE_FACT_FN(kRowKill, "goku_quirks", L"mainPlayer_C", L"kill", Declared);
UE_FACT_FN(kRowSpeed, "goku_quirks", L"mainPlayer_C", L"updateSpeed", Declared);
UE_FACT_FN(kRowFall, "goku_quirks", L"mainPlayer_C", L"calculateFallDamage", Declared);
UE_FACT_FN(kRowDamage, "goku_quirks", L"mainPlayer_C", L"Add Player Damage", Declared);
UE_FACT_FN(kRowRagdoll, "goku_quirks", L"mainPlayer_C", L"ragdollMode", Declared);
constexpr int kTagAttack  = 0x474B5041;  // 'GKPA'
constexpr int kTagKill    = 0x474B504B;  // 'GKPK'
constexpr int kTagSpeed   = 0x474B5053;  // 'GKPS'
constexpr int kTagFall    = 0x474B5046;  // 'GKPF'
constexpr int kTagDamage  = 0x474B5044;  // 'GKPD'
constexpr int kTagRagdoll = 0x474B5052;  // 'GKPR'

// Goku's fist against the stock one; Super Saiyan multiplies it (and jump, run and health) by kSsjMul.
constexpr float kDamageMul = 10.f;
constexpr float kForceMul  = 40.f;
constexpr float kSsjMul    = 50.f;   // punch and health
// Kam 12-10 after trying 50x: "maybe x2 jumps and x3 sprint".
constexpr float kSsjJumpMul = 2.f;
constexpr float kSsjRunMul  = 3.f;

constexpr const char* kBaseSkin = "goku_kakarot_skin01";
constexpr const char* kSsjSkin  = "goku_kakarot_ssj_01";
// The change follows Kam's two clips: Goku Rage (5.9 s) from the save, the Massive Aura Burst halfway through it
// (the moment he turns), free to move when the rage ends.
constexpr int64_t kBurstAtMs  = 2900;
constexpr int64_t kRageEndMs  = 5900;
constexpr int64_t kGraceMs    = 1500;              // still unhurtable after he moves, so the blow that started it can't
constexpr int64_t kSsjMs      = 5 * 60 * 1000;     // five real minutes

// The arm montage the empty-handed punch borrows. Why it is needed, from the game's own bytecode:
//  - mainPlayer's fire input (InpActEvt_Fire, ubergraph) reaches attack() only behind
//    IsValid(weaponData.montage), then reload <= 0, then weaponData.attack; with combat on it then plays
//    playFPanim("attack"/"hit", weaponData.montage, weaponData.reload), which is what arms the reload.
//  - better_holditem_mainhand writes the empty-hand weaponData as a StructConst whose montage is NoObject
//    (damage 10, reload 0.5, length 200, force 1000, attack true), so with nothing held the montage test
//    fails and attack() never runs, combat or not.
//  - fp_crowbar_skeleton_montage is the montage the game itself falls back to for the arms: the same
//    function passes it to beginArmAnim_main for any held prop that is not in list_weapons, and props call
//    playFPanim("attack", fp_crowbar_skeleton_montage, ...). mainPlayer_C references it, so it is loaded
//    whenever the player is, and it has the "attack" and "hit" sections the fire path asks for.
// So while Goku has empty hands, weaponData.montage is pointed at it and the stock fist's damage, reload and
// force stay as they are; attack()'s pre below scales damage and force, so the punch goes through the game's
// own trace, damageByPlayer, addDamage and impulse.
constexpr const wchar_t* kPunchMontage = L"fp_crowbar_skeleton_montage";
// Goku's own arm punch (sections idle/attack/hit), from the optional VOTVCoop pak. Preferred when it loads; the pak
// may be absent or removed, so it is tried at once and then every kPakRetryMs while it is not there, and the
// crowbar montage above stays the fallback.
constexpr const wchar_t* kGokuPunchPath = L"/Game/Mods/VOTVCoop/goku_punch_fp.goku_punch_fp";
constexpr int64_t kPakRetryMs = 10000;

// The small hit FX (Kam 12-10): the struck surface's own damage particles, else concrete dust. Super Saiyan's is
// bigger and adds the hard ground impact. Local only.
constexpr float kHitFxScale    = 0.5f;
constexpr float kHitFxSsjScale = 1.5f;
constexpr float kHitFxSsjImpactScale = 0.6f;

bool g_installed = false;
bool g_watchAttack = false, g_watchKill = false, g_watchSpeed = false, g_watchFall = false;
bool g_watchDamage = false, g_watchRagdoll = false;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool IsGoku() { return coop::local_body::LocalSkinName().rfind("goku_kakarot_", 0) == 0; }

// mainPlayer_C and CharacterMovementComponent member offsets, resolved once from the live classes.
struct Offs {
    void* cls = nullptr;
    int32_t combatByte = -1; uint8_t combatMask = 0;
    int32_t invincByte = -1; uint8_t invincMask = 0;
    int32_t deadByte = -1;   uint8_t deadMask = 0;
    int32_t runByte = -1;    uint8_t runMask = 0;
    int32_t health = -1, maxHealth = -1, holding = -1, weapon = -1;
    int32_t wDamage = -1, wForce = -1, wMontage = -1;
    // What a grab writes on him (killerwisp_C's capture, mainPlayer_C.unsit's undo).
    int32_t heldByte = -1;   uint8_t heldMask = 0;
    int32_t sittingOn = -1, meshVisible = -1;
    void* cmCls = nullptr;
    int32_t maxWalk = -1, jumpZ = -1, maxAccel = -1, moveMode = -1;
} g_o;

bool Resolve(void* player) {
    void* cls = R::ClassOf(player);
    if (!cls) return false;
    if (g_o.cls != cls) {
        Offs o;
        o.cls = cls;
        R::FindBoolProperty(cls, L"combat", o.combatByte, o.combatMask);
        R::FindBoolProperty(cls, L"startInvinc", o.invincByte, o.invincMask);
        R::FindBoolProperty(cls, L"dead", o.deadByte, o.deadMask);
        R::FindBoolProperty(cls, L"input_run", o.runByte, o.runMask);
        o.health = R::FindPropertyOffset(cls, L"save_health");
        o.maxHealth = R::FindPropertyOffset(cls, L"save_maxHealth");
        o.holding = R::FindPropertyOffset(cls, L"holdingActor_main");
        o.weapon = R::FindPropertyOffset(cls, L"weaponData");
        R::FindBoolProperty(cls, L"held", o.heldByte, o.heldMask);
        o.sittingOn = R::FindPropertyOffset(cls, L"sittingOn");
        o.meshVisible = R::FindPropertyOffset(cls, L"mesh_playerVisible");
        if (void* ws = R::PropertyInnerStruct(cls, L"weaponData")) {
            o.wDamage = R::FindPropertyOffsetByPrefix(ws, L"damage_");
            o.wForce = R::FindPropertyOffsetByPrefix(ws, L"force_");
            o.wMontage = R::FindPropertyOffsetByPrefix(ws, L"montage_");
        }
        UE_LOGI("goku_quirks: mainPlayer_C combat=%d invinc=%d dead=%d run=%d health=%d max=%d holding=%d weapon=%d "
                "(damage+%d force+%d montage+%d)", o.combatByte, o.invincByte, o.deadByte, o.runByte, o.health,
                o.maxHealth, o.holding, o.weapon, o.wDamage, o.wForce, o.wMontage);
        g_o = o;
    }
    void* cm = E::GetCharacterMovementComponent(player);
    if (cm && R::ClassOf(cm) != g_o.cmCls) {
        g_o.cmCls = R::ClassOf(cm);
        g_o.maxWalk = R::FindPropertyOffset(g_o.cmCls, L"MaxWalkSpeed");
        g_o.jumpZ = R::FindPropertyOffset(g_o.cmCls, L"JumpZVelocity");
        g_o.maxAccel = R::FindPropertyOffset(g_o.cmCls, L"MaxAcceleration");
        g_o.moveMode = R::FindPropertyOffset(g_o.cmCls, L"MovementMode");
        UE_LOGI("goku_quirks: movement maxWalk=%d jumpZ=%d maxAccel=%d mode=%d", g_o.maxWalk, g_o.jumpZ, g_o.maxAccel,
                g_o.moveMode);
    }
    return true;
}

bool GetBit(void* p, int32_t byte, uint8_t mask) { return p && byte >= 0 && (static_cast<uint8_t*>(p)[byte] & mask) != 0; }
void SetBit(void* p, int32_t byte, uint8_t mask, bool v) {
    if (!p || byte < 0) return;
    uint8_t& b = static_cast<uint8_t*>(p)[byte];
    b = v ? static_cast<uint8_t>(b | mask) : static_cast<uint8_t>(b & ~mask);
}
float* FloatAt(void* p, int32_t off) { return p && off >= 0 ? reinterpret_cast<float*>(static_cast<uint8_t*>(p) + off) : nullptr; }
void** PtrAt(void* p, int32_t off) { return p && off >= 0 ? reinterpret_cast<void**>(static_cast<uint8_t*>(p) + off) : nullptr; }

// Something in the main hand: then the held item's own weaponData is in charge and nothing here touches it.
bool HoldingSomething(void* me) {
    void** h = PtrAt(me, g_o.holding);
    return h && *h && R::IsLive(*h);
}

enum class Phase { None, Charging, Grace, Ssj };
Phase g_phase = Phase::None;
int64_t g_phaseAt = 0;
bool g_endNatural = false;   // the last EndSsj played Power Down (time up, the test End button)
bool g_burstDone = false, g_loopDone = false;
int g_usedDay = -1000;
std::atomic<int> g_formPhaseSnap{0};   // FormPhase() as of the last Tick, for the F1 pane (render thread)
bool g_combatSet = false, g_combatWas = false;
// What Super Saiyan changed, put back when it ends, and the pawn it was changed on: a respawn or a level
// change hands over a fresh pawn whose movement component carries the stock values again.
float g_baseJumpZ = 0.f, g_baseAccel = 0.f;
bool g_boosted = false;
void* g_boostPawn = nullptr;

bool SsjOn() { return g_boosted; }

// --- the punch -------------------------------------------------------------------------------------------------
float g_savedDamage = 0.f, g_savedForce = 0.f;
bool g_scaled = false;

// The arm montage the fist uses: the pak's own Goku punch when it loads, else the borrowed crowbar one. Held by
// slot so a stale pointer is never written.
void* g_montage = nullptr;
int32_t g_montageIdx = -1;
bool g_montageIsPak = false;
ue_wrap::GcPin g_pakPin;          // the pak montage, loaded by path: nothing in the game references it
bool g_pakTried = false;
int64_t g_pakTryAt = 0;
bool g_pakLogged = false, g_crowbarLogged = false, g_montageMissLogged = false;
bool g_montageSet = false;   // weaponData.montage is currently ours
void* g_written = nullptr;   // the montage last written into weaponData (compared only, never read through)

void* PunchMontage() {
    const bool live = g_montage && R::IsLiveByIndex(g_montage, g_montageIdx);
    if (live && g_montageIsPak) return g_montage;
    if (!live) { g_montage = nullptr; g_montageIsPak = false; }
    // The pak's punch first: once now, then every kPakRetryMs while it is not found (a synchronous load attempt).
    const int64_t now = NowMs();
    if (!g_pakTried || now - g_pakTryAt >= kPakRetryMs) {
        g_pakTried = true;
        g_pakTryAt = now;
        void* m = ue_wrap::asset_load::LoadObjectByPath(kGokuPunchPath);
        if (m && R::ClassNameOf(m) == L"AnimMontage") {
            g_pakPin.Pin(m);
            g_montage = m;
            g_montageIdx = R::InternalIndexOf(m);
            g_montageIsPak = true;
            if (!g_pakLogged) {
                g_pakLogged = true;
                UE_LOGI("goku_quirks: punch montage = the pak's goku_punch_fp (%p)", m);
            }
            return m;
        }
    }
    if (g_montage) return g_montage;   // the crowbar fallback, still live
    static int s_try = 0;
    if ((s_try++ % 600) != 0) return nullptr;   // an object-array walk: not every frame while it is missing
    g_montage = R::FindObject(kPunchMontage, L"AnimMontage");
    if (g_montage) {
        g_montageIdx = R::InternalIndexOf(g_montage);
        if (!g_crowbarLogged) {
            g_crowbarLogged = true;
            UE_LOGI("goku_quirks: punch montage = %ls (fallback: goku_punch_fp not loaded) (%p)", kPunchMontage,
                    g_montage);
        }
    } else if (!g_montageMissLogged) {
        g_montageMissLogged = true;
        UE_LOGW("goku_quirks: punch montage %ls not loaded -- empty-hand punch off until it is", kPunchMontage);
    }
    return g_montage;
}

// Empty hands + Goku: give the fist weaponData the montage the fire path insists on. Otherwise hand it back.
// Only a null montage (or our own earlier pick, when the pak's punch turns up later) is ever replaced and only our
// own pointer is ever cleared, so a real weapon's weaponData (written by better_holditem_mainhand when it is
// picked up) is never altered.
void UpdatePunchMontage(void* me, bool goku) {
    if (g_o.weapon < 0 || g_o.wMontage < 0) return;
    void** m = PtrAt(me, g_o.weapon + g_o.wMontage);
    if (!m) return;
    if (HoldingSomething(me)) {
        // Picking an item up rewrote weaponData wholesale; whatever is there now is the game's.
        if (g_montageSet) { g_montageSet = false; UE_LOGI("goku_quirks: punch montage dropped (item in hand)"); }
        return;
    }
    if (goku) {
        void* mont = PunchMontage();
        if (*m) {
            g_montageSet = g_montageSet && *m == g_written;
            if (g_montageSet && mont && mont != g_written) {   // the pak's punch arrived: it takes the crowbar's place
                *m = mont;
                g_written = mont;
                UE_LOGI("goku_quirks: punch montage swapped to goku_punch_fp on the empty-hand weaponData");
            }
            return;
        }
        if (mont) {
            *m = mont;
            g_written = mont;
            if (!g_montageSet) UE_LOGI("goku_quirks: punch montage set on the empty-hand weaponData");
            g_montageSet = true;
        }
        return;
    }
    if (g_montageSet) {
        if (*m && *m == g_written) *m = nullptr;   // back to the stock fist StructConst's NoObject
        g_montageSet = false;
        UE_LOGI("goku_quirks: punch montage cleared (not Goku)");
    }
}

// SceneComponent::SetHiddenInGame(hidden, propagate=false), as unsit() calls it on mesh and mesh_playerVisible.
// False when the call could not be made.
bool SetHiddenInGame(void* comp, bool hidden) {
    if (!comp || !R::IsLive(comp)) return false;
    static void* s_fn = nullptr;
    if (!s_fn) if (void* c = R::FindClass(L"SceneComponent")) s_fn = R::FindFunction(c, L"SetHiddenInGame");
    if (!s_fn) return false;
    ue_wrap::ParamFrame f(s_fn);
    if (!f.valid()) return false;
    f.Set<bool>(L"NewHidden", hidden);
    f.Set<bool>(L"bPropagateToChildren", false);
    return ue_wrap::Call(comp, f);
}

// SceneComponent::SetVisibility(visible, propagate=false), the native setter (it marks the render state dirty, which a
// raw bit write would not). False when the call could not be made.
bool SetVisibility(void* comp, bool visible) {
    if (!comp || !R::IsLive(comp)) return false;
    static void* s_fn = nullptr;
    if (!s_fn) if (void* c = R::FindClass(L"SceneComponent")) s_fn = R::FindFunction(c, L"SetVisibility");
    if (!s_fn) return false;
    ue_wrap::ParamFrame f(s_fn);
    if (!f.valid()) return false;
    f.Set<bool>(L"bNewVisibility", visible);
    f.Set<bool>(L"bPropagateToChildren", false);
    return ue_wrap::Call(comp, f);
}

// --- the first-person arms for the empty-hand punch (Kam 12-10: a FP punch mirroring the 3rd person one) -----------
// From the game's bytecode: better_holditem_mainhand only calls beginArmAnim_main(montage) when an item goes into the
// hand (list_weapons' montage, else fp_crowbar_skeleton_montage); for empty hands it writes the stock fist weaponData
// and calls destroyAndPutBackMainHandItem, which only puts the item away. Nothing in mainPlayer_C ever hides `arms`
// or stops their montage: beginArmAnim_main plays the montage's "idle" on `arms` and runs tl_pullOutHand_main,
// which lerps viewmodel_anim_pull_r from (-50,0,-50) rot (-45,-45,0) to the identity, where it then stays.
// FP_arms' reference pose is a T-pose about 1.25 m above the viewmodel origin (shoulders at +129, hands +-70 to the
// sides), out of the camera's view, and the arms' AnimBP is only a DefaultSlot over that pose (Kam 12-10 "Still no
// Goku first person": beginArmAnim_main was called and nothing showed, so a call alone proves nothing).
// The arms are HIDDEN, too (in-game probe 12-10, empty hands, goku_punch_fp playing: visible=0 hiddenInGame=1), and
// no bytecode in the game ever shows them: the whole dump (capture_0102) has no SetVisibility / SetHiddenInGame on
// `arms` or on any component of mainPlayer_C on their way up (arms_lag, viewmodel_anim_r/_l, viewmodel_anim_pull_r/_l,
// lag, lag_fl, crouchRoot, cameraRoot, camera), propagated or not, and none through a component array; `arms` is only
// ever handed to CreateProxyObjectForPlayMontage (beginArmAnim_main/_off, playFPanim, playFPanimScripted, receiveTick
// and the props' own playerHandUse/Release). mainPlayer_C's only component visibility writes are mesh /
// mesh_playerVisible (sit, unsit, ragdollMode, noclip, wakeUp, settingsApplied), light_R (flashlight), precMesh and
// eff_underwaterDirt; the one propagating write on a pawn capsule (mainGameMode_C photo) is on newBlueprint16_C. So
// the game's held item is drawn by its own actor on `weapon` while the arms stay a hidden rig: there is no
// "as the game does for an item" to copy. The game's crude FP_arms mesh is never shown here (Kam 12-10: not wanted);
// what shows is Goku's own forearms/wristbands/fists (goku_fp_arms, from the pak, on FP_arms_Skeleton), a second
// SkeletalMeshComponent that follows the hidden `arms` through SetMasterPoseComponent (see the Goku arms block below).
// So while Goku's empty-hand weaponData carries the pak's goku_punch_fp:
//  - beginArmAnim_main(goku_punch_fp) once per empty-hand spell, so his fists come up the way an item's arms do;
//  - every kArmsCheckMs, when goku_punch_fp is not playing on the arms and no other montage is, its "idle" is played
//    again straight on the arms AnimInstance (Montage_Play, no second pull-out). A Montage_Play that returns 0 was
//    rejected (a wrong skeleton): logged with both skeletons and not retried for the spell;
//  - the arms' VisibilityBasedAnimTickOption is held at AlwaysTickPoseAndRefreshBones, so bones are refreshed while
//    the mesh is still off screen in its reference pose (with "only refresh when rendered" an off-screen T-pose
//    would never be refreshed into view), and put back as the game had it when the spell ends;
//  - `arms` stays hidden as the game keeps it; Goku's own arms component (made once per pawn) is shown;
//  - one probe line kArmsProbeMs after the raise (and once while holding an item, to compare against the game's own
//    arms), plus two after each of the first kPunchProbesPerSpell local punches of a spell (kPunchProbeEarlyMs and
//    kPunchProbeLateMs after attack() returns), logs what the arms really do: montage playing, section, hand_R's
//    distance from the arms' origin (136 is the reference pose, 119 goku rest, 126 goku hit), visibility, rendering, both skeletons, the owner's
//    bHidden, every attach ancestor's bVisible / bHiddenInGame, and the Goku arms component's state.
// Picking an item up runs the game's own beginArmAnim_main over it (its Montage_Play replaces ours on the slot): the
// tick option is put back and Goku's arms are hidden, nothing of the game's is stopped. When he stops being Goku
// with empty hands only our montage is stopped on `arms` (the pull is already back at the identity, as the game leaves
// it after every pull-out) and Goku's arms are hidden. A new pawn starts fresh; the old arms' tick option is put back
// if they are still live, and the Goku arms component made on the old pawn is destroyed. Each put-back happens only
// while the value is still ours: a value the game wrote since is the game's.
constexpr int64_t kArmsCheckMs = 250;
constexpr int64_t kArmsProbeMs = 500;
constexpr int64_t kPunchProbeEarlyMs = 150;   // after attack() returns: the punch section should be under way
constexpr int64_t kPunchProbeLateMs = 500;
constexpr int kPunchProbesPerSpell = 3;
constexpr uint8_t kTickPoseAndRefreshBones = 0;   // EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones
// Goku's own first-person forearms, wristbands and fists, from the pak: a SkeletalMesh on the game's
// FP_arms_Skeleton (the same 22 bones), so it can follow the hidden `arms` bone for bone.
constexpr const wchar_t* kGokuArmsPath = L"/Game/Mods/VOTVCoop/goku_fp_arms/goku_fp_arms.goku_fp_arms";

void* g_armsPawn = nullptr;      // the pawn the arms were raised on (compared only)
void* g_armsMontage = nullptr;   // the montage beginArmAnim_main was given (compared only), null when not raised
int64_t g_armsCheckAt = 0, g_armsProbeAt = 0;
bool g_armsRejected = false;     // Montage_Play refused goku_punch_fp this spell: not retried until the next one
int g_armsReplays = 0;           // idle re-plays this spell
int g_armsPlayState = -1;        // the keep-alive state last logged: 1 playing, 0 rejected, 2 no AnimInstance
bool g_heldProbed = false;       // the held-item comparison probe, once per process
int64_t g_heldProbeAt = 0;
int g_punchProbes = 0;           // punches probed this spell (at most kPunchProbesPerSpell)
int64_t g_punchProbeEarlyAt = 0, g_punchProbeLateAt = 0;   // pending post-punch probes, 0 = none
// The arms' VisibilityBasedAnimTickOption as the game had it, while ours is written (compared/written by slot only).
void* g_tickComp = nullptr;
int32_t g_tickCompIdx = -1;
uint8_t g_tickSaved = 0;
bool g_tickSet = false;

void* ArmsComp(void* me) {
    static int32_t s_off = -2;
    static void* s_cls = nullptr;
    void* cls = R::ClassOf(me);
    if (!cls) return nullptr;
    if (cls != s_cls) { s_cls = cls; s_off = R::FindPropertyOffset(cls, L"arms"); }
    void** arms = PtrAt(me, s_off);
    return arms && *arms && R::IsLive(*arms) ? *arms : nullptr;
}

void* ArmsAnim(void* me) {
    void* arms = ArmsComp(me);
    if (!arms) return nullptr;
    void* anim = *reinterpret_cast<void**>(static_cast<uint8_t*>(arms) + P::off::USkeletalMesh_AnimScriptInstance);
    return anim && R::IsLive(anim) ? anim : nullptr;
}

void* AnimInstanceFn(const wchar_t* name) {
    static void* s_ai = nullptr;
    if (!s_ai) s_ai = R::FindClass(L"AnimInstance");
    return s_ai ? R::FindFunction(s_ai, name) : nullptr;
}

// 1 playing, 0 not, -1 unknown (no function or the call failed).
int MontageIsPlaying(void* anim, void* mont) {
    static void* s_fn = nullptr;
    if (!s_fn) s_fn = AnimInstanceFn(L"Montage_IsPlaying");
    if (!s_fn || !anim) return -1;
    ue_wrap::ParamFrame f(s_fn);
    if (!f.valid() || !f.Set<void*>(L"Montage", mont) || !ue_wrap::Call(anim, f)) return -1;
    return f.Get<bool>(L"ReturnValue") ? 1 : 0;
}

void* ActiveMontage(void* anim) {
    static void* s_fn = nullptr;
    if (!s_fn) s_fn = AnimInstanceFn(L"GetCurrentActiveMontage");
    if (!s_fn || !anim) return nullptr;
    ue_wrap::ParamFrame f(s_fn);
    if (!f.valid() || !ue_wrap::Call(anim, f)) return nullptr;
    void* m = f.Get<void*>(L"ReturnValue");
    return m && R::IsLive(m) ? m : nullptr;
}

// Montage_Play(mont) then its "idle" section, the way the game's PlayMontage proxy starts it. The montage length, 0
// when the AnimInstance refused it, -1 when the call could not be made.
float PlayIdle(void* anim, void* mont) {
    static void* s_play = nullptr;
    if (!s_play) s_play = AnimInstanceFn(L"Montage_Play");
    static void* s_jump = nullptr;
    if (!s_jump) s_jump = AnimInstanceFn(L"Montage_JumpToSection");
    if (!s_play || !anim) return -1.f;
    ue_wrap::ParamFrame f(s_play);
    if (!f.valid() || !f.Set<void*>(L"MontageToPlay", mont)) return -1.f;
    f.Set<float>(L"InPlayRate", 1.f);
    f.Set<uint8_t>(L"ReturnValueType", 0);   // EMontagePlayReturnType::MontageLength
    f.Set<float>(L"InTimeToStartMontageAt", 0.f);
    f.Set<bool>(L"bStopAllMontages", true);
    if (!ue_wrap::Call(anim, f)) return -1.f;
    const float len = f.Get<float>(L"ReturnValue");
    if (len > 0.f && s_jump) {
        const R::FName idle = ue_wrap::fname_utils::StringToFName(L"idle");
        ue_wrap::ParamFrame j(s_jump);
        if (j.valid()) {
            j.SetRaw(L"SectionName", &idle, sizeof(idle));
            j.Set<void*>(L"Montage", mont);
            ue_wrap::Call(anim, j);
        }
    }
    return len;
}

int32_t TickOptOffset(void* comp) {
    static void* s_cls = nullptr;
    static int32_t s_off = -1;
    void* cls = R::ClassOf(comp);
    if (!cls) return -1;
    if (cls != s_cls) { s_cls = cls; s_off = R::FindPropertyOffset(cls, L"VisibilityBasedAnimTickOption"); }
    return s_off;
}

// Holds the arms' bone refresh on while they are ours. What it did, for the log.
const char* ForceBoneRefresh(void* comp) {
    if (g_tickSet) return "already held";
    const int32_t off = TickOptOffset(comp);
    if (!comp || off < 0) return "option not found, left as is";
    uint8_t& v = static_cast<uint8_t*>(comp)[off];
    if (v == kTickPoseAndRefreshBones) return "already AlwaysTickPoseAndRefreshBones";
    g_tickComp = comp;
    g_tickCompIdx = R::InternalIndexOf(comp);
    g_tickSaved = v;
    v = kTickPoseAndRefreshBones;
    g_tickSet = true;
    return "set AlwaysTickPoseAndRefreshBones";
}

// Puts the game's tick option back: only on the same, still live component, and only if it still holds ours.
void RestoreBoneRefresh(const char* why) {
    if (!g_tickSet) return;
    g_tickSet = false;
    const bool live = g_tickComp && R::IsLiveByIndex(g_tickComp, g_tickCompIdx);
    const int32_t off = live ? TickOptOffset(g_tickComp) : -1;
    bool restored = false;
    if (off >= 0) {
        uint8_t& v = static_cast<uint8_t*>(g_tickComp)[off];
        if (v == kTickPoseAndRefreshBones) { v = g_tickSaved; restored = true; }
    }
    UE_LOGI("goku_quirks: fp arms tick option %s (%u) (%s)",
            restored ? "put back to the game's" : (live ? "left: the game changed it" : "left: arms gone"),
            static_cast<unsigned>(g_tickSaved), why);
    g_tickComp = nullptr;
    g_tickCompIdx = -1;
}

// bVisible / bHiddenInGame of a scene component: 1, 0, or -1 unread. The bool lookups are cached per class (a few
// classes only: the arms and their attach ancestors).
void ReadVisFlags(void* comp, int& visible, int& hidden) {
    visible = hidden = -1;
    if (!comp || !R::IsLive(comp)) return;
    struct Slot { void* cls; int32_t vByte, hByte; uint8_t vMask, hMask; };
    static Slot s_slots[12] = {};
    static int s_next = 0;
    void* cls = R::ClassOf(comp);
    if (!cls) return;
    Slot* s = nullptr;
    for (Slot& c : s_slots) if (c.cls == cls) { s = &c; break; }
    if (!s) {
        s = &s_slots[s_next];
        s_next = (s_next + 1) % 12;
        s->cls = cls;
        if (!R::FindBoolProperty(cls, L"bVisible", s->vByte, s->vMask)) s->vByte = -1;
        if (!R::FindBoolProperty(cls, L"bHiddenInGame", s->hByte, s->hMask)) s->hByte = -1;
    }
    if (s->vByte >= 0) visible = GetBit(comp, s->vByte, s->vMask) ? 1 : 0;
    if (s->hByte >= 0) hidden = GetBit(comp, s->hByte, s->hMask) ? 1 : 0;
}

std::wstring NameOrNone(void* o) { return o && R::IsLive(o) ? R::ToString(R::NameOf(o)) : std::wstring(L"none"); }

void* ObjectProp(void* o, const wchar_t* prop) {
    if (!o || !R::IsLive(o)) return nullptr;
    void** p = PtrAt(o, R::FindPropertyOffset(R::ClassOf(o), prop));
    return p && *p && R::IsLive(*p) ? *p : nullptr;
}

// --- Goku's own first-person arms (Kam 12-10) --------------------------------------------------------------------
// The game never draws `arms`; Goku's forearms are a second SkeletalMeshComponent on the pawn, made once per pawn the
// first time his empty-hand spell starts: AddComponentByClass(SkeletalMeshComponent, deferred) + FinishAddComponent
// (which registers it; the scs_rig light path), K2_AttachToComponent(arms, SnapToTarget x3), SetSkeletalMesh
// (goku_fp_arms), SetMasterPoseComponent(arms, true) so it copies the hidden rig's bones every frame (the arms' bone
// refresh is held on during the spell by ForceBoneRefresh), no shadow, only the owner sees it. Shown during the spell,
// hidden otherwise (item in hand, not Goku, crowbar fallback montage); Super Saiyan uses the same arms. Destroyed when
// the pawn changes (only while it is still live: it dies with its pawn otherwise). Local player only.
void* g_gaComp = nullptr;        // the component (compared/used by slot only)
int32_t g_gaCompIdx = -1;
void* g_gaPawn = nullptr;        // the pawn it was made on (compared only)
int32_t g_gaPawnIdx = -1;        // its internal index, for liveness checks
bool g_gaShown = false;
bool g_gaFailed = false;         // making it failed on this pawn: not retried until the next pawn
void* g_gaMesh = nullptr;
int32_t g_gaMeshIdx = -1;
ue_wrap::GcPin g_gaMeshPin;      // loaded by path: nothing in the game references it
bool g_gaMeshTried = false, g_gaMeshLogged = false, g_gaMeshMissLogged = false;
int64_t g_gaMeshTryAt = 0;

void* GokuArmsComp() { return g_gaComp && R::IsLiveByIndex(g_gaComp, g_gaCompIdx) ? g_gaComp : nullptr; }

// The pak's goku_fp_arms mesh: once now, then every kPakRetryMs while it is missing; logged once either way.
void* GokuArmsMesh() {
    if (g_gaMesh && R::IsLiveByIndex(g_gaMesh, g_gaMeshIdx)) return g_gaMesh;
    g_gaMesh = nullptr;
    const int64_t now = NowMs();
    if (g_gaMeshTried && now - g_gaMeshTryAt < kPakRetryMs) return nullptr;
    g_gaMeshTried = true;
    g_gaMeshTryAt = now;
    void* m = ue_wrap::asset_load::LoadObjectByPath(kGokuArmsPath);
    if (m && R::ClassNameOf(m) == L"SkeletalMesh") {
        g_gaMeshPin.Pin(m);
        g_gaMesh = m;
        g_gaMeshIdx = R::InternalIndexOf(m);
        if (!g_gaMeshLogged) {
            g_gaMeshLogged = true;
            UE_LOGI("goku_quirks: goku arms mesh = the pak's goku_fp_arms (%p, skeleton %ls)", m,
                    NameOrNone(ObjectProp(m, L"Skeleton")).c_str());
        }
        return m;
    }
    if (!g_gaMeshMissLogged) {
        g_gaMeshMissLogged = true;
        UE_LOGW("goku_quirks: goku arms mesh %ls not loaded (%ls) -- no first-person Goku arms until it is",
                kGokuArmsPath, m ? R::ClassNameOf(m).c_str() : L"not found");
    }
    return nullptr;
}

bool SetGokuArmsVisible(bool on, const char* why) {
    void* c = GokuArmsComp();
    if (!c || g_gaShown == on) return false;
    const bool ok = SetVisibility(c, on);
    g_gaShown = on;
    UE_LOGI("goku_quirks: goku arms %s (%s)%s", on ? "shown" : "hidden", why, ok ? "" : " -- SetVisibility FAILED");
    return true;
}

// Destroys the component made on an earlier pawn, if it is still live.
void DestroyGokuArms(const char* why) {
    void* c = GokuArmsComp();
    // K2_DestroyComponent only obeys its owner: with the old pawn gone the component went with it.
    if (c && g_gaPawn && R::IsLiveByIndex(g_gaPawn, g_gaPawnIdx)) {
        const bool ok = E::DestroyComponent(c, g_gaPawn);
        UE_LOGI("goku_quirks: goku arms destroyed=%d (%s)", ok ? 1 : 0, why);
    }
    g_gaComp = nullptr;
    g_gaCompIdx = -1;
    g_gaPawn = nullptr;
    g_gaPawnIdx = -1;
    g_gaShown = false;
    g_gaFailed = false;
}

// Makes the component on `me`, under `arms`. Null (logged) when any required step could not be made.
void* CreateGokuArms(void* me, void* arms, void* mesh) {
    static void* s_add = nullptr, *s_fin = nullptr, *s_att = nullptr, *s_master = nullptr, *s_shadow = nullptr,
                 *s_ownerSee = nullptr, *s_skmCls = nullptr;
    if (!s_add || !s_fin)
        if (void* ac = R::FindClass(P::name::ActorClassName)) {
            s_add = R::FindFunction(ac, P::name::AddComponentByClassFn);
            s_fin = R::FindFunction(ac, P::name::FinishAddComponentFn);
        }
    if (!s_att) if (void* sc = R::FindClass(L"SceneComponent")) s_att = R::FindFunction(sc, L"K2_AttachToComponent");
    if (!s_master) if (void* sk = R::FindClass(L"SkinnedMeshComponent")) s_master = R::FindFunction(sk, L"SetMasterPoseComponent");
    if (!s_shadow || !s_ownerSee)
        if (void* pc = R::FindClass(L"PrimitiveComponent")) {
            s_shadow = R::FindFunction(pc, L"SetCastShadow");
            s_ownerSee = R::FindFunction(pc, L"SetOnlyOwnerSee");
        }
    if (!s_skmCls) s_skmCls = R::FindClass(L"SkeletalMeshComponent");
    if (!s_add || !s_fin || !s_att || !s_master || !s_skmCls) {
        UE_LOGW("goku_quirks: goku arms not made: unresolved add=%p finish=%p attach=%p setMasterPose=%p class=%p",
                s_add, s_fin, s_att, s_master, s_skmCls);
        return nullptr;
    }
    ue_wrap::FTransform rel{};   // identity
    ue_wrap::ParamFrame add(s_add);
    if (!add.valid() || !add.Set<void*>(L"Class", s_skmCls)) return nullptr;
    add.Set<bool>(L"bManualAttachment", true);
    add.SetRaw(L"RelativeTransform", &rel, sizeof(rel));
    add.Set<bool>(L"bDeferredFinish", true);
    if (!ue_wrap::Call(me, add)) { UE_LOGW("goku_quirks: goku arms not made: AddComponentByClass failed"); return nullptr; }
    void* comp = add.Get<void*>(L"ReturnValue");
    if (!comp || !R::IsLive(comp)) { UE_LOGW("goku_quirks: goku arms not made: AddComponentByClass returned none"); return nullptr; }
    ue_wrap::ParamFrame fin(s_fin);
    fin.Set<void*>(L"Component", comp);
    fin.Set<bool>(L"bManualAttachment", true);
    fin.SetRaw(L"RelativeTransform", &rel, sizeof(rel));
    const bool finished = ue_wrap::Call(me, fin);   // registers the component
    const R::FName none{};
    ue_wrap::ParamFrame att(s_att);
    att.Set<void*>(L"Parent", arms);
    att.SetRaw(L"SocketName", &none, sizeof(none));
    att.Set<uint8_t>(L"LocationRule", 2);   // EAttachmentRule::SnapToTarget
    att.Set<uint8_t>(L"RotationRule", 2);
    att.Set<uint8_t>(L"ScaleRule", 2);
    att.Set<bool>(L"bWeldSimulatedBodies", false);
    const bool attached = ue_wrap::Call(comp, att) && att.Get<bool>(L"ReturnValue");
    const bool meshSet = E::SetSkeletalMesh(comp, mesh);
    ue_wrap::ParamFrame mp(s_master);
    const bool masterArgs = mp.valid() && mp.Set<void*>(L"NewMasterBoneComponent", arms);
    mp.Set<bool>(L"bForceUpdate", true);
    const bool mastered = masterArgs && ue_wrap::Call(comp, mp);
    bool shadowOff = false, ownerOnly = false;
    if (s_shadow) {
        ue_wrap::ParamFrame f(s_shadow);
        shadowOff = f.valid() && f.Set<bool>(L"NewCastShadow", false) && ue_wrap::Call(comp, f);
    }
    if (s_ownerSee) {
        ue_wrap::ParamFrame f(s_ownerSee);
        ownerOnly = f.valid() && f.Set<bool>(L"bNewOnlyOwnerSee", true) && ue_wrap::Call(comp, f);
    }
    UE_LOGI("goku_quirks: goku arms made (%p on %p, under arms %p): finish=%d attach=%d mesh=%d masterPose=%d "
            "noShadow=%d onlyOwnerSee=%d", comp, me, arms, finished ? 1 : 0, attached ? 1 : 0, meshSet ? 1 : 0,
            mastered ? 1 : 0, shadowOff ? 1 : 0, ownerOnly ? 1 : 0);
    if (!meshSet || !mastered) {   // a T-posed or meshless copy is worse than none
        E::DestroyComponent(comp, me);
        UE_LOGW("goku_quirks: goku arms dropped (mesh=%d masterPose=%d)", meshSet ? 1 : 0, mastered ? 1 : 0);
        return nullptr;
    }
    return comp;
}

// Makes (once per pawn) and shows Goku's arms on `me`.
void ShowGokuArms(void* me) {
    if (g_gaPawn != me || g_gaPawnIdx != R::InternalIndexOf(me)) DestroyGokuArms("pawn changed");
    if (!GokuArmsComp()) {
        if (g_gaFailed) return;
        void* arms = ArmsComp(me);
        void* mesh = arms ? GokuArmsMesh() : nullptr;
        if (!mesh) return;   // tried again on the next spell / every kPakRetryMs
        void* c = CreateGokuArms(me, arms, mesh);
        g_gaPawn = me;
        g_gaPawnIdx = R::InternalIndexOf(me);
        if (!c) { g_gaFailed = true; return; }
        g_gaComp = c;
        g_gaCompIdx = R::InternalIndexOf(c);
        g_gaShown = false;   // a new component is visible by default; the setter below still runs and logs
    }
    SetGokuArmsVisible(true, "empty-hand spell");
}

// Where Goku's fists sit (Kam 12-10 run 19:09: they rendered but hand_R was at depth 36 right 9 up -31, 42 deg off the
// view axis, below the screen). The hidden `arms` rig is left where the game puts it; only Goku's own component is
// moved, by a camera-space shift re-applied every tick (the arms hang off a lagging spring arm, not the camera, so a
// fixed relative offset would drift with pitch). Target: hand_R at depth ~45, right ~12, up ~-15 (fists low,
// centre-right, a vanilla held item's place), punches reaching toward the screen centre.
constexpr float kGaShiftFwd = 0.f, kGaShiftRight = 3.f, kGaShiftUp = 9.f;   // 12-11: was fwd 10 up 16; the cut shoulder end showed mid-punch   // cm, camera space
bool g_gaPlaceLogged = false;
// Kam 12-11 "Fists are in the way ... better down more hidden": the shift only lifts the fists while a punch plays.
// At rest they sit where the game's arms put them (low, mostly off screen); full lift for kGaLiftHoldMs after a
// punch, then easing back down over kGaLiftFadeMs.
int64_t g_lastPunchAt = 0;
constexpr int64_t kGaLiftHoldMs = 450, kGaLiftFadeMs = 250;
float GokuArmsLift() {
    if (!g_lastPunchAt) return 0.f;
    const int64_t dt = NowMs() - g_lastPunchAt;
    if (dt <= kGaLiftHoldMs) return 1.f;
    if (dt >= kGaLiftHoldMs + kGaLiftFadeMs) return 0.f;
    return 1.f - static_cast<float>(dt - kGaLiftHoldMs) / static_cast<float>(kGaLiftFadeMs);
}

void PlaceGokuArms(void* me) {
    void* c = GokuArmsComp();
    void* arms = ArmsComp(me);
    if (!c || !arms || !g_gaShown) return;
    static void* s_loc = nullptr, *s_set = nullptr;
    if (!s_loc || !s_set)
        if (void* sc = R::FindClass(L"SceneComponent")) {
            s_loc = R::FindFunction(sc, L"K2_GetComponentLocation");
            s_set = R::FindFunction(sc, L"K2_SetWorldLocation");
        }
    if (!s_loc || !s_set) return;
    ue_wrap::ParamFrame fl(s_loc);
    if (!fl.valid() || !ue_wrap::Call(arms, fl)) return;
    const ue_wrap::FVector base = fl.Get<ue_wrap::FVector>(L"ReturnValue");
    const ue_wrap::FRotator rot = ue_wrap::engine::GetCameraRotation();
    const float d2r = 3.14159265f / 180.f;
    const float sp = std::sin(rot.Pitch * d2r), cp = std::cos(rot.Pitch * d2r);
    const float sy = std::sin(rot.Yaw * d2r), cy = std::cos(rot.Yaw * d2r);
    const float w = GokuArmsLift();
    const float shF = kGaShiftFwd * w, shR = kGaShiftRight * w, shU = kGaShiftUp * w;
    // forward (cp cy, cp sy, sp), right (-sy, cy, 0), up (-sp cy, -sp sy, cp): the probe's camera space.
    const ue_wrap::FVector at{base.X + shF * cp * cy - shR * sy - shU * sp * cy,
                              base.Y + shF * cp * sy + shR * cy - shU * sp * sy,
                              base.Z + shF * sp + shU * cp};
    ue_wrap::ParamFrame fs(s_set);
    if (!fs.valid() || !fs.Set<ue_wrap::FVector>(L"NewLocation", at)) return;
    fs.Set<bool>(L"bSweep", false);
    fs.Set<bool>(L"bTeleport", true);
    const bool ok = ue_wrap::Call(c, fs);
    if (!g_gaPlaceLogged) {
        g_gaPlaceLogged = true;
        UE_LOGI("goku_quirks: goku arms placed by camera-space shift fwd %.0f right %.0f up %.0f (every tick)%s",
                kGaShiftFwd, kGaShiftRight, kGaShiftUp, ok ? "" : " -- K2_SetWorldLocation FAILED");
    }
}

// "exists=1 visible=1 master=<ptr> (arms)" for the probe line.
std::string GokuArmsState(void* me) {
    void* c = GokuArmsComp();
    if (!c) return "goku arms: none";
    int visible = -1, hidden = -1;
    ReadVisFlags(c, visible, hidden);
    void* master = nullptr;
    static void* s_cls = nullptr;
    static int32_t s_off = -1;
    if (R::ClassOf(c) != s_cls) { s_cls = R::ClassOf(c); s_off = R::FindPropertyOffset(s_cls, L"MasterPoseComponent"); }
    if (s_off >= 0) {
        const int32_t* w = reinterpret_cast<const int32_t*>(static_cast<uint8_t*>(c) + s_off);   // TWeakObjectPtr
        master = R::ResolveWeakObject(w[0], w[1]);
    }
    void* arms = ArmsComp(me);
    // Where Goku's own arms are on screen (12-10: the cooked punch keys were proven good offline, so "nothing seen" is
    // this component's rendering or placement): recentlyRendered, bOnlyOwnerSee / bOwnerNoSee, Bounds (centre and
    // radius), its hand_R and its bounds centre in camera space (depth along the view, right, up, degrees off the view
    // axis), and its own hand_R distance from its origin (rest 119, hit 126; 136 = reference pose).
    static void* s_sock = nullptr, *s_loc = nullptr, *s_rr = nullptr;
    if (!s_sock || !s_loc) {
        if (void* sc = R::FindClass(L"SceneComponent")) {
            s_sock = R::FindFunction(sc, L"GetSocketLocation");
            s_loc = R::FindFunction(sc, L"K2_GetComponentLocation");
        }
    }
    if (!s_rr) if (void* pc = R::FindClass(L"PrimitiveComponent")) s_rr = R::FindFunction(pc, L"WasRecentlyRendered");
    int rendered = -1;
    if (s_rr) {
        ue_wrap::ParamFrame f(s_rr);
        if (f.valid() && f.Set<float>(L"Tolerance", 0.2f) && ue_wrap::Call(c, f))
            rendered = f.Get<bool>(L"ReturnValue") ? 1 : 0;
    }
    bool haveHand = false;
    ue_wrap::FVector hand{}, origin{};
    if (s_sock && s_loc) {
        const R::FName bone = ue_wrap::fname_utils::StringToFName(L"hand_R");
        ue_wrap::ParamFrame fs(s_sock), fl(s_loc);
        if (fs.valid() && fl.valid() && fs.SetRaw(L"InSocketName", &bone, sizeof(bone)) && ue_wrap::Call(c, fs) &&
            ue_wrap::Call(c, fl)) {
            hand = fs.Get<ue_wrap::FVector>(L"ReturnValue");
            origin = fl.Get<ue_wrap::FVector>(L"ReturnValue");
            haveHand = true;
        }
    }
    static void* s_flagCls = nullptr;
    static int32_t s_onlyByte = -1, s_noSeeByte = -1, s_boundsOff = -1;
    static uint8_t s_onlyMask = 0, s_noSeeMask = 0;
    if (R::ClassOf(c) != s_flagCls) {
        s_flagCls = R::ClassOf(c);
        if (!R::FindBoolProperty(s_flagCls, L"bOnlyOwnerSee", s_onlyByte, s_onlyMask)) s_onlyByte = -1;
        if (!R::FindBoolProperty(s_flagCls, L"bOwnerNoSee", s_noSeeByte, s_noSeeMask)) s_noSeeByte = -1;
        s_boundsOff = R::FindPropertyOffset(s_flagCls, L"Bounds");   // FBoxSphereBounds: Origin, BoxExtent, SphereRadius
    }
    const int onlyOwner = s_onlyByte >= 0 ? (GetBit(c, s_onlyByte, s_onlyMask) ? 1 : 0) : -1;
    const int ownerNoSee = s_noSeeByte >= 0 ? (GetBit(c, s_noSeeByte, s_noSeeMask) ? 1 : 0) : -1;
    ue_wrap::FVector bc{};
    float br = -1.f;
    if (s_boundsOff >= 0) {
        const float* b = reinterpret_cast<const float*>(static_cast<uint8_t*>(c) + s_boundsOff);
        bc = {b[0], b[1], b[2]};
        br = b[6];
    }
    // Camera space: UE forward (cosP cosY, cosP sinY, sinP), right (-sinY, cosY, 0), up (-sinP cosY, -sinP sinY, cosP).
    const ue_wrap::FVector cam = ue_wrap::engine::GetCameraLocation();
    const ue_wrap::FRotator rot = ue_wrap::engine::GetCameraRotation();
    const float d2r = 3.14159265f / 180.f;
    const float sp = std::sin(rot.Pitch * d2r), cp = std::cos(rot.Pitch * d2r);
    const float sy = std::sin(rot.Yaw * d2r), cy = std::cos(rot.Yaw * d2r);
    auto toView = [&](const ue_wrap::FVector& p, float out[4]) {
        const float dx = p.X - cam.X, dy = p.Y - cam.Y, dz = p.Z - cam.Z;
        out[0] = dx * cp * cy + dy * cp * sy + dz * sp;           // depth along the view
        out[1] = -dx * sy + dy * cy;                              // right
        out[2] = -dx * sp * cy - dy * sp * sy + dz * cp;          // up
        out[3] = std::atan2(std::sqrt(out[1] * out[1] + out[2] * out[2]), out[0]) / d2r;   // degrees off the view axis
    };
    float hv[4] = {0, 0, 0, 0}, bv[4] = {0, 0, 0, 0};
    if (haveHand) toView(hand, hv);
    if (br >= 0.f) toView(bc, bv);
    float handDist = -1.f;
    if (haveHand) {
        const float dx = hand.X - origin.X, dy = hand.Y - origin.Y, dz = hand.Z - origin.Z;
        handDist = std::sqrt(dx * dx + dy * dy + dz * dz);
    }
    char buf[768];
    std::snprintf(buf, sizeof(buf),
                  "goku arms: exists=1 (%p) visible=%d hiddenInGame=%d masterPose=%p (%s) recentlyRendered=%d "
                  "onlyOwnerSee=%d ownerNoSee=%d hand_R %.0f from its origin (rest 119, hit 126, ref 136); "
                  "view: hand_R depth %.0f right %.0f up %.0f off-axis %.0f deg; bounds r=%.0f centre depth %.0f "
                  "right %.0f up %.0f off-axis %.0f deg; cam pitch %.0f; placed by shift fwd %.0f right %.0f up %.0f",
                  c, visible, hidden, master,
                  s_off < 0 ? "property not found" : (!master ? "none" : (master == arms ? "= arms" : "NOT arms")),
                  rendered, onlyOwner, ownerNoSee, handDist, hv[0], hv[1], hv[2], hv[3], br, bv[0], bv[1], bv[2], bv[3],
                  rot.Pitch, kGaShiftFwd, kGaShiftRight, kGaShiftUp);
    return buf;
}

// One line on what the arms really do (diagnostic only: reads, no writes). `mont` may be null (the held item's case,
// where the active montage is read instead).
void ProbeArms(void* me, const char* what, void* mont) {
    void* comp = ArmsComp(me);
    if (!comp) { UE_LOGW("goku_quirks: fp arms probe (%s): no live `arms` component", what); return; }
    void* anim = ArmsAnim(me);
    void* active = anim ? ActiveMontage(anim) : nullptr;
    if (!mont) mont = active;
    const int playing = anim && mont ? MontageIsPlaying(anim, mont) : -1;
    std::wstring section = L"?";
    if (anim && mont) {
        static void* s_sec = nullptr;
        if (!s_sec) s_sec = AnimInstanceFn(L"Montage_GetCurrentSection");
        ue_wrap::ParamFrame f(s_sec);
        if (s_sec && f.valid() && f.Set<void*>(L"Montage", mont) && ue_wrap::Call(anim, f))
            section = R::ToString(f.Get<R::FName>(L"ReturnValue"));
    }
    // hand_R against the arms' own origin (FK of the cooked keys, 12-10): reference pose 135.6, the game's crowbar
    // rest 116.8, goku_punch_fp rest 119.1 (idle and between punches), wind-up ~117.5, hit ~126. A posed fist is NOT
    // much closer than the reference: the difference is ~15 cm, so only ~136 means reference pose.
    static void* s_sock = nullptr, *s_loc = nullptr, *s_vis = nullptr, *s_rr = nullptr;
    if (!s_sock || !s_loc || !s_vis) {
        if (void* sc = R::FindClass(L"SceneComponent")) {
            s_sock = R::FindFunction(sc, L"GetSocketLocation");
            s_loc = R::FindFunction(sc, L"K2_GetComponentLocation");
            s_vis = R::FindFunction(sc, L"IsVisible");
        }
    }
    if (!s_rr) if (void* pc = R::FindClass(L"PrimitiveComponent")) s_rr = R::FindFunction(pc, L"WasRecentlyRendered");
    float handDist = -1.f;
    ue_wrap::FVector hand{}, origin{};
    if (s_sock && s_loc) {
        const R::FName bone = ue_wrap::fname_utils::StringToFName(L"hand_R");
        ue_wrap::ParamFrame fs(s_sock), fl(s_loc);
        if (fs.valid() && fl.valid() && fs.SetRaw(L"InSocketName", &bone, sizeof(bone)) && ue_wrap::Call(comp, fs) &&
            ue_wrap::Call(comp, fl)) {
            hand = fs.Get<ue_wrap::FVector>(L"ReturnValue");
            origin = fl.Get<ue_wrap::FVector>(L"ReturnValue");
            const float dx = hand.X - origin.X, dy = hand.Y - origin.Y, dz = hand.Z - origin.Z;
            handDist = std::sqrt(dx * dx + dy * dy + dz * dz);
        }
    }
    int visible = -1, rendered = -1;
    if (s_vis) {
        ue_wrap::ParamFrame f(s_vis);
        if (f.valid() && ue_wrap::Call(comp, f)) visible = f.Get<bool>(L"ReturnValue") ? 1 : 0;
    }
    if (s_rr) {
        ue_wrap::ParamFrame f(s_rr);
        if (f.valid() && f.Set<float>(L"Tolerance", 0.2f) && ue_wrap::Call(comp, f))
            rendered = f.Get<bool>(L"ReturnValue") ? 1 : 0;
    }
    static void* s_flagCls = nullptr;
    static int32_t s_hidByte = -1, s_noSeeByte = -1;
    static uint8_t s_hidMask = 0, s_noSeeMask = 0;
    if (R::ClassOf(comp) != s_flagCls) {
        s_flagCls = R::ClassOf(comp);
        if (!R::FindBoolProperty(s_flagCls, L"bHiddenInGame", s_hidByte, s_hidMask)) s_hidByte = -1;
        if (!R::FindBoolProperty(s_flagCls, L"bOwnerNoSee", s_noSeeByte, s_noSeeMask)) s_noSeeByte = -1;
    }
    const int hidden = s_hidByte >= 0 ? (GetBit(comp, s_hidByte, s_hidMask) ? 1 : 0) : -1;
    const int ownerNoSee = s_noSeeByte >= 0 ? (GetBit(comp, s_noSeeByte, s_noSeeMask) ? 1 : 0) : -1;
    const int32_t tickOff = TickOptOffset(comp);
    const int tickOpt = tickOff >= 0 ? static_cast<uint8_t*>(comp)[tickOff] : -1;
    void* mesh = ObjectProp(comp, L"SkeletalMesh");
    void* meshSkel = ObjectProp(mesh, L"Skeleton");
    void* montSkel = ObjectProp(mont, L"Skeleton");
    UE_LOGI("goku_quirks: fp arms probe (%s): anim=%ls montage=%ls playing=%d active=%ls section=%ls "
            "hand_R %.0f from the arms origin (dz %.0f; ref pose 136, crowbar rest 117, goku rest 119, goku hit 126) visible=%d hiddenInGame=%d "
            "ownerNoSee=%d recentlyRendered=%d tickOpt=%d mesh=%ls skeleton mesh=%ls(%p) montage=%ls(%p) %s",
            what, anim ? R::ClassNameOf(anim).c_str() : L"none", NameOrNone(mont).c_str(), playing,
            NameOrNone(active).c_str(), section.c_str(), handDist, hand.Z - origin.Z, visible, hidden, ownerNoSee,
            rendered, tickOpt, NameOrNone(mesh).c_str(), NameOrNone(meshSkel).c_str(), meshSkel,
            NameOrNone(montSkel).c_str(), montSkel,
            meshSkel && montSkel ? (meshSkel == montSkel ? "same skeleton" : "DIFFERENT skeleton objects") : "");
    // The way up: each attach ancestor's own flags (a hidden ancestor does not hide the arms by itself, only its
    // propagated setters would, but a parent the game hides is the place to look), and the owner's bHidden.
    std::wstring chain;
    void* up = comp;
    for (int depth = 0; depth < 12; ++depth) {
        up = *reinterpret_cast<void**>(static_cast<uint8_t*>(up) + P::off::USceneComponent_AttachParent);
        if (!up || !R::IsLive(up)) break;
        int v = -1, h = -1;
        ReadVisFlags(up, v, h);
        chain += L" <- " + NameOrNone(up) + L"(" + R::ClassNameOf(up) + L") v=" + std::to_wstring(v) + L" h=" +
                 std::to_wstring(h);
    }
    static void* s_actCls = nullptr;
    static int32_t s_actHidByte = -1;
    static uint8_t s_actHidMask = 0;
    if (R::ClassOf(me) != s_actCls) {
        s_actCls = R::ClassOf(me);
        if (!R::FindBoolProperty(s_actCls, L"bHidden", s_actHidByte, s_actHidMask)) s_actHidByte = -1;
    }
    const int actorHidden = s_actHidByte >= 0 ? (GetBit(me, s_actHidByte, s_actHidMask) ? 1 : 0) : -1;
    UE_LOGI("goku_quirks: fp arms probe (%s): owner bHidden=%d; arms%ls; %s", what, actorHidden,
            chain.empty() ? L" (no attach parent)" : chain.c_str(), GokuArmsState(me).c_str());
}

bool RaiseArms(void* me, void* mont) {
    static void* s_fn = nullptr;
    static void* s_cls = nullptr;
    void* cls = R::ClassOf(me);
    if (cls != s_cls) { s_cls = cls; s_fn = R::FindFunction(cls, L"beginArmAnim_main"); }
    if (!s_fn) return false;
    ue_wrap::ParamFrame f(s_fn);
    if (!f.valid() || !f.Set<void*>(L"montageToPlay", mont)) return false;
    return ue_wrap::Call(me, f);
}

void LowerArms(void* me, void* mont) {
    if (!mont || !R::IsLiveByIndex(g_montage, g_montageIdx) || mont != g_montage) return;   // never a stale pointer
    void* anim = ArmsAnim(me);
    static void* s_stop = nullptr;
    if (!s_stop) s_stop = AnimInstanceFn(L"Montage_Stop");
    if (!anim || !s_stop) return;
    ue_wrap::ParamFrame f(s_stop);
    if (!f.valid()) return;
    f.Set<float>(L"InBlendOutTime", 0.25f);
    f.Set<void*>(L"Montage", mont);   // only ours: a null here would stop every montage on the arms
    ue_wrap::Call(anim, f);
}

// Keeps goku_punch_fp's idle on the arms: re-played when it is not playing and nothing else is on them (an "idle" that
// does not loop, or a punch section that ends without going back to idle). Logged once per state change.
void KeepArmsUp(void* me) {
    void* anim = ArmsAnim(me);
    if (!anim) {
        if (g_armsPlayState != 2) {
            g_armsPlayState = 2;
            UE_LOGW("goku_quirks: fp arms have no AnimInstance -- nothing can pose them");
        }
        return;
    }
    if (MontageIsPlaying(anim, g_montage) != 0) return;   // playing (or unknown: left alone)
    void* active = ActiveMontage(anim);
    if (active && active != g_montage) return;   // another montage is on the arms: the game's, it wins
    const float len = PlayIdle(anim, g_montage);
    if (len < 0.f) return;   // the call could not be made: tried again next check
    ++g_armsReplays;
    const int st = len > 0.f ? 1 : 0;
    if (st != g_armsPlayState) {
        g_armsPlayState = st;
        if (st) {
            UE_LOGI("goku_quirks: fp arms -> goku_punch_fp was not playing; Montage_Play(idle) on the arms = %.2f s "
                    "(re-play %d)", len, g_armsReplays);
        } else {
            UE_LOGW("goku_quirks: fp arms -> Montage_Play(goku_punch_fp) REJECTED by the arms AnimInstance "
                    "(returned 0: "
                    "wrong skeleton?) -- not retried this spell");
        }
    }
    if (!st) {
        g_armsRejected = true;
        ProbeArms(me, "Montage_Play rejected", g_montage);
    }
}

void UpdatePunchArms(void* me, bool goku) {
    const int64_t now = NowMs();
    if (g_armsPawn != me) {   // a new pawn: its arms start fresh; the old arms only get their tick option back
        RestoreBoneRefresh("pawn changed");
        DestroyGokuArms("pawn changed");
        if (g_armsMontage) UE_LOGI("goku_quirks: fp arms reset (pawn changed)");
        g_armsPawn = me;
        g_armsMontage = nullptr;
        g_armsProbeAt = 0;
        g_punchProbeEarlyAt = g_punchProbeLateAt = 0;
    }
    if (HoldingSomething(me)) {
        // The game's own beginArmAnim_main for the item has replaced ours: only our tick option is taken back and
        // Goku's arms are hidden, before the held-item probe below reads the game's own arms.
        if (g_armsMontage) {
            g_armsMontage = nullptr;
            g_armsProbeAt = 0;
            g_punchProbeEarlyAt = g_punchProbeLateAt = 0;
            UE_LOGI("goku_quirks: fp arms handed to the held item (goku_punch_fp re-played %d time(s))", g_armsReplays);
            RestoreBoneRefresh("item in hand");
        }
        SetGokuArmsVisible(false, "item in hand");
        // Once, what the game's own arms look like with an item, to compare with the probe of ours.
        if (goku && !g_heldProbed) {
            if (!g_heldProbeAt) g_heldProbeAt = now + kArmsProbeMs * 2;   // after the pull-out
            else if (now >= g_heldProbeAt) {
                g_heldProbed = true;
                ProbeArms(me, "held item, the game's arms", nullptr);
            }
        }
        return;
    }
    if (!g_heldProbed) g_heldProbeAt = 0;
    const bool want = goku && g_montageSet && g_montageIsPak && g_written == g_montage &&
                      R::IsLiveByIndex(g_montage, g_montageIdx);
    if (want) {
        if (g_armsMontage != g_montage) {   // a new empty-hand spell
            const bool ok = RaiseArms(me, g_montage);
            g_armsMontage = g_montage;   // once per spell, called or not: KeepArmsUp plays it if this did not
            g_armsRejected = false;
            g_armsReplays = 0;
            g_armsPlayState = -1;
            g_punchProbes = 0;
            g_punchProbeEarlyAt = g_punchProbeLateAt = 0;
            const char* tick = ForceBoneRefresh(ArmsComp(me));
            g_armsCheckAt = now + kArmsCheckMs;
            g_armsProbeAt = now + kArmsProbeMs;
            UE_LOGI("goku_quirks: fp arms -> beginArmAnim_main(goku_punch_fp) %s (idle + pull-out, empty hands); "
                    "arms tick option: %s (the game's arms stay hidden)", ok ? "called" : "FAILED", tick);
            ShowGokuArms(me);
            PlaceGokuArms(me);
            return;
        }
        if (!GokuArmsComp() || !g_gaShown) ShowGokuArms(me);   // the mesh turned up late, or shown again
        PlaceGokuArms(me);
        if (g_armsProbeAt && now >= g_armsProbeAt) {
            g_armsProbeAt = 0;
            ProbeArms(me, "goku_punch_fp raised", g_montage);
        }
        if (g_punchProbeEarlyAt && now >= g_punchProbeEarlyAt) {
            g_punchProbeEarlyAt = 0;
            char what[64];
            std::snprintf(what, sizeof(what), "punch %d +%lldms", g_punchProbes, static_cast<long long>(kPunchProbeEarlyMs));
            ProbeArms(me, what, g_montage);
        }
        if (g_punchProbeLateAt && now >= g_punchProbeLateAt) {
            g_punchProbeLateAt = 0;
            char what[64];
            std::snprintf(what, sizeof(what), "punch %d +%lldms", g_punchProbes, static_cast<long long>(kPunchProbeLateMs));
            ProbeArms(me, what, g_montage);
        }
        if (g_armsRejected || now < g_armsCheckAt) return;
        g_armsCheckAt = now + kArmsCheckMs;
        KeepArmsUp(me);
        return;
    }
    SetGokuArmsVisible(false, goku ? "no goku_punch_fp on the empty hand" : "not Goku");
    if (g_armsMontage) {
        LowerArms(me, g_armsMontage);
        g_armsMontage = nullptr;
        g_armsProbeAt = 0;
        g_punchProbeEarlyAt = g_punchProbeLateAt = 0;
        UE_LOGI("goku_quirks: fp arms lowered (goku_punch_fp stopped on arms: %s; re-played %d time(s))",
                goku ? "montage changed" : "not Goku", g_armsReplays);
        RestoreBoneRefresh(goku ? "montage changed" : "not Goku");
    }
}

// After one of Goku's own empty-hand punches (attack() post): two probes, ~kPunchProbeEarlyMs and ~kPunchProbeLateMs
// later, for the first kPunchProbesPerSpell punches of a spell. Run from UpdatePunchArms while the spell lasts.
void RequestPunchProbe() {
    g_lastPunchAt = NowMs();   // lifts the fists into view (PlaceGokuArms)
    if (!g_armsMontage || g_punchProbes >= kPunchProbesPerSpell) return;
    ++g_punchProbes;
    const int64_t now = NowMs();
    g_punchProbeEarlyAt = now + kPunchProbeEarlyMs;
    g_punchProbeLateAt = now + kPunchProbeLateMs;
}

// --- the hit FX -------------------------------------------------------------------------------------------------
// attack(out hit, out OutputPin) -> class: the bool and the line trace's FHitResult, written before it returns.
R::ParamOffset g_atkHit{L"hit"};
R::ParamOffset g_atkOut{L"OutputPin"};

// A particle template: the /Game path first (once), then by name in the object array (at most every kPakRetryMs).
struct FxAsset {
    const wchar_t* path;
    const wchar_t* name;
    void* obj = nullptr;
    int32_t idx = -1;
    bool pathTried = false;
    int64_t findAt = 0;
    bool logged = false, missLogged = false;
    ue_wrap::GcPin pin;
};
FxAsset g_fxConcrete{L"/Game/particles/eff_concreteDamage.eff_concreteDamage", L"eff_concreteDamage"};
FxAsset g_fxImpact{L"/Game/particles/eff_hardGroundImpact.eff_hardGroundImpact", L"eff_hardGroundImpact"};

void* ResolveFx(FxAsset& f) {
    if (f.obj && R::IsLiveByIndex(f.obj, f.idx)) return f.obj;
    f.obj = nullptr;
    const char* how = nullptr;
    if (!f.pathTried) {
        f.pathTried = true;
        void* o = ue_wrap::asset_load::LoadObjectByPath(f.path);
        if (o && R::ClassNameOf(o) == L"ParticleSystem") { f.obj = o; f.pin.Pin(o); how = "by path"; }
    }
    if (!f.obj) {
        const int64_t now = NowMs();
        if (f.findAt != 0 && now - f.findAt < kPakRetryMs) return nullptr;
        f.findAt = now;
        f.obj = R::FindObject(f.name, L"ParticleSystem");
        if (f.obj) how = "by name";
    }
    if (f.obj) {
        f.idx = R::InternalIndexOf(f.obj);
        if (!f.logged) { f.logged = true; UE_LOGI("goku_quirks: hit FX %ls resolved %s (%p)", f.name, how, f.obj); }
    } else if (!f.missLogged) {
        f.missLogged = true;
        UE_LOGW("goku_quirks: hit FX %ls not found -- that part of the punch FX is off", f.name);
    }
    return f.obj;
}

// The struck surface's own damage particles: physMat_soundsAndParticles_C.particles_damaged, when the material is
// one (the property is found on its class) and it is set.
void* PhysMatParticles(void* pm) {
    if (!pm || !R::IsLive(pm)) return nullptr;
    static void* s_cls = nullptr;
    static int32_t s_off = -1;
    void* cls = R::ClassOf(pm);
    if (!cls) return nullptr;
    if (cls != s_cls) { s_cls = cls; s_off = R::FindPropertyOffset(cls, L"particles_damaged"); }
    void** p = PtrAt(pm, s_off);
    return p && *p && R::IsLive(*p) ? *p : nullptr;
}

void* g_gsCdo = nullptr;
void* g_spawnEmitterFn = nullptr;

// skin_effects' SpawnStepBurst, with a rotation and a scale.
void SpawnFx(void* worldContext, void* emitter, const ue_wrap::FVector& loc, const ue_wrap::FRotator& rot,
             float scale) {
    if (!emitter) return;
    if (!g_gsCdo || !g_spawnEmitterFn) {
        g_gsCdo = R::FindClassDefaultObject(L"GameplayStatics");
        if (g_gsCdo)
            if (void* cls = R::ClassOf(g_gsCdo)) g_spawnEmitterFn = R::FindFunction(cls, L"SpawnEmitterAtLocation");
        if (!g_gsCdo || !g_spawnEmitterFn) return;
    }
    ue_wrap::ParamFrame f(g_spawnEmitterFn);
    if (!f.valid()) return;
    f.Set<void*>(L"WorldContextObject", worldContext);
    f.Set<void*>(L"EmitterTemplate", emitter);
    f.SetRaw(L"Location", &loc, sizeof(loc));
    f.SetRaw(L"Rotation", &rot, sizeof(rot));
    const ue_wrap::FVector s{scale, scale, scale};
    f.SetRaw(L"Scale", &s, sizeof(s));
    f.Set<bool>(L"bAutoDestroy", true);
    f.Set<uint8_t>(L"PoolingMethod", 0);
    f.Set<bool>(L"bAutoActivateSystem", true);
    ue_wrap::Call(g_gsCdo, f);
}

// The FX at the impact point, facing the impact normal (Conv_VectorToRotator's pitch and yaw): the surface's own
// damage particles, else concrete dust; Super Saiyan's bigger, with the hard ground impact. Shared with another
// player's punch (puppet_punch, through SpawnPunchFx), so `ssj` is the puncher's form, not ours.
void PunchFx(void* worldCtx, const ue_wrap::FVector& at, const ue_wrap::FVector& normal, void* physMat, bool ssj) {
    if (!worldCtx || !std::isfinite(at.X) || !std::isfinite(at.Y) || !std::isfinite(at.Z)) return;
    ue_wrap::FRotator rot{};
    const float nx = normal.X, ny = normal.Y, nz = normal.Z;
    if (std::isfinite(nx) && std::isfinite(ny) && std::isfinite(nz) && (nx * nx + ny * ny + nz * nz) > 1e-6f) {
        constexpr float kRad2Deg = 57.2957795f;
        rot.Yaw = std::atan2(ny, nx) * kRad2Deg;
        rot.Pitch = std::atan2(nz, std::sqrt(nx * nx + ny * ny)) * kRad2Deg;
    }
    void* fx = PhysMatParticles(physMat);
    if (!fx) fx = ResolveFx(g_fxConcrete);
    SpawnFx(worldCtx, fx, at, rot, ssj ? kHitFxSsjScale : kHitFxScale);
    if (ssj) SpawnFx(worldCtx, ResolveFx(g_fxImpact), at, rot, kHitFxSsjImpactScale);
}

void SpawnHitFx(const SG::Call& c) {
    if (!c.function) return;
    const int32_t hOff = g_atkHit.Of(c.function);
    const int32_t oOff = g_atkOut.Of(c.function);
    if (hOff < 0 || oOff < 0) return;
    const uint8_t* hitFlag = SG::OutParamPtr(c, hOff);
    if (!hitFlag || *hitFlag == 0) return;
    const uint8_t* hr = SG::OutParamPtr(c, oOff);
    const int32_t bytes = R::FindParamSize(c.function, L"OutputPin");
    ue_wrap::hit_result::Hit h;
    if (!hr || bytes <= 0 || !ue_wrap::hit_result::Parse(hr, bytes, &h)) return;
    PunchFx(c.object, h.location, h.normal, h.physMaterial, SsjOn());
    // Kam 12-13 (the Krampus punched out of the upstairs hallway): a creature the fist struck is watched, so it is
    // never left in a wall or out of the world (scare_fights' safety net, the host's).
    if (h.actor) coop::scare_fights::OnHeroHit(h.actor);
}

// Is the fist about to land on a creature: the camera's line, as far as the swing reaches and a little more, against
// pawns only. Then Super Saiyan's x50 push stays off (the damage keeps it): a walking creature indoors was thrown
// through the walls by it (Kam 12-13).
constexpr float kAimCreatureCm = 400.f;
bool AimsAtCreature(void* me) {
    const ue_wrap::FVector eye = E::GetCameraLocation();
    const ue_wrap::FRotator r = E::GetCameraRotation();
    const float p = r.Pitch * 3.14159265f / 180.f, y = r.Yaw * 3.14159265f / 180.f;
    const ue_wrap::FVector end{eye.X + std::cos(p) * std::cos(y) * kAimCreatureCm,
                               eye.Y + std::cos(p) * std::sin(y) * kAimCreatureCm, eye.Z + std::sin(p) * kAimCreatureCm};
    const uint8_t pawn = 2;   // EObjectTypeQuery3: Pawn
    void* const ignore[1] = {me};
    ue_wrap::trace::Hit h;
    if (!ue_wrap::trace::LineHitForObjects(me, eye, end, &pawn, 1, ignore, 1, &h) || !h.blocked) return false;
    return coop::scare_fights::IsCreature(h.actor);
}

SG::Verdict OnAttackPre(const SG::Call& c) {
    void* me = coop::players::Registry::Get().Local();
    if (!me || c.object != me || !IsGoku() || !Resolve(me)) return SG::Verdict::Run;
    if (HoldingSomething(me)) return SG::Verdict::Run;   // held items hit as they always do
    float* d = g_o.weapon >= 0 && g_o.wDamage >= 0 ? FloatAt(me, g_o.weapon + g_o.wDamage) : nullptr;
    float* f = g_o.weapon >= 0 && g_o.wForce >= 0 ? FloatAt(me, g_o.weapon + g_o.wForce) : nullptr;
    if (!d || !f) return SG::Verdict::Run;
    const float m = SsjOn() ? kSsjMul : 1.f;
    const float fm = SsjOn() && AimsAtCreature(me) ? 1.f : m;   // no x50 push on a creature (Kam 12-13)
    g_savedDamage = *d; g_savedForce = *f; g_scaled = true;
    *d = g_savedDamage * kDamageMul * m;
    *f = g_savedForce * kForceMul * fm;
    // One of the skin's punch takes: normal Goku has four DBZ hits, Super Saiyan the two strong punches.
    // attack() runs once per swing (the fire loop re-enters it only after playFPanim's reload runs out).
    coop::hero_voice::PlayEvent(HV::Punch);
    return SG::Verdict::Run;
}

// The game picks the arm section by whether the swing landed ("hit") or not ("attack"). In our pak those are the light
// and the heavy Goku punch, so the next tick re-points the arms at the one his form calls for: light normally, the
// heavy straight in Super Saiyan.
int g_sectionFixTicks = 0;

void FixPunchSection(void* me) {
    static void* s_jump = nullptr;
    static int32_t s_armsOff = -2;
    if (!s_jump) if (void* ai = R::FindClass(L"AnimInstance")) s_jump = R::FindFunction(ai, L"Montage_JumpToSection");
    if (s_armsOff == -2) s_armsOff = R::FindPropertyOffset(R::ClassOf(me), L"arms");
    void* mont = PunchMontage();
    if (!s_jump || s_armsOff < 0 || !mont || R::ClassNameOf(mont) != L"AnimMontage") return;
    if (R::ToString(R::NameOf(mont)) != L"goku_punch_fp") return;   // the crowbar stand-in keeps the game's pick
    void* arms = *reinterpret_cast<void**>(static_cast<uint8_t*>(me) + s_armsOff);
    if (!arms || !R::IsLive(arms)) return;
    void* anim = *reinterpret_cast<void**>(static_cast<uint8_t*>(arms) + P::off::USkeletalMesh_AnimScriptInstance);
    if (!anim || !R::IsLive(anim)) return;
    const R::FName section = ue_wrap::fname_utils::StringToFName(SsjOn() ? L"hit" : L"attack");
    ue_wrap::ParamFrame f(s_jump);
    if (!f.valid()) return;
    f.SetRaw(L"SectionName", &section, sizeof(section));
    f.Set<void*>(L"Montage", mont);
    ue_wrap::Call(anim, f);
}

void OnAttackPost(const SG::Call& c) {
    if (!g_scaled) return;
    g_scaled = false;
    void* me = c.object;
    if (!me || !R::IsLive(me)) return;
    if (float* d = FloatAt(me, g_o.weapon + g_o.wDamage)) *d = g_savedDamage;
    if (float* f = FloatAt(me, g_o.weapon + g_o.wForce)) *f = g_savedForce;
    // g_scaled is only set for Goku's own empty-hand swing, so this is his punch landing (or missing).
    SpawnHitFx(c);
    g_sectionFixTicks = 2;   // playFPanim runs right after attack() returns: fix the section once it has started
    RequestPunchProbe();     // where hand_R really is mid-punch and after (first few punches of the spell)
}

// --- run speed: the game sets MaxWalkSpeed in updateSpeed; Super Saiyan's run is 50x of what it set ------------------
void OnSpeedPost(const SG::Call& c) {
    void* me = coop::players::Registry::Get().Local();
    if (!SsjOn() || !me || c.object != me) return;
    if (!GetBit(me, g_o.runByte, g_o.runMask)) return;   // walking stays as it is
    if (float* w = FloatAt(E::GetCharacterMovementComponent(me), g_o.maxWalk)) *w *= kSsjRunMul;
}

// --- no fall damage while Super Saiyan: the 50x jump comes down from a long way up ---------------------------------
// calculateFallDamage(inVec, out speed, out damage): damage is the health taken, and speed is what the landing
// compares to knock him over, so both are zeroed or a long fall still ragdolls him.
R::ParamOffset g_fallDamage{L"damage"};
R::ParamOffset g_fallSpeed{L"speed"};
int64_t g_fallGuardUntil = 0;   // goku_kit's safe landing out of a flight (HoldFallGuardUntil)

void OnFallPost(const SG::Call& c) {
    void* me = coop::players::Registry::Get().Local();
    if ((!SsjOn() && NowMs() >= g_fallGuardUntil) || !me || c.object != me || !c.function) return;
    const float z = 0.f;
    const int32_t dOff = g_fallDamage.Of(c.function);
    if (dOff >= 0) if (uint8_t* p = SG::OutParamPtr(c, dOff)) std::memcpy(p, &z, sizeof(z));
    const int32_t sOff = g_fallSpeed.Of(c.function);
    if (sOff >= 0) if (uint8_t* p = SG::OutParamPtr(c, sOff)) std::memcpy(p, &z, sizeof(z));
}

// --- Super Saiyan health: 50x by taking 1/50 of every blow, not by a bigger bar --------------------------------
// save_maxHealth is saved with the character, so writing 50x into it would outlive the form. Every hit on the
// player goes through Add Player Damage(damage, ...), whose first statement copies `damage` into its local
// `dmg`, so the value parameter is rewritten in the frame before the body runs.
R::ParamOffset g_dmgParam{L"damage"};

int g_cellHitDepth = 0;   // a Perfect Cell hit is being applied (CellHitScope)
bool SaveReady();

SG::Verdict OnDamagePre(const SG::Call& c) {
    void* me = coop::players::Registry::Get().Local();
    if (!me || c.object != me) return SG::Verdict::Run;
    if (g_phase == Phase::Charging || g_phase == Phase::Grace) return SG::Verdict::Cancel;   // mid-change: untouchable
    if (g_cellHitDepth > 0) {
        // Perfect Cell's hit (Kam 12-10): no 1/50 cut (his own numbers are the Super Saiyan's 60%), and the 30% floor
        // kept unless he is plain Goku with today's save still there (that blow is the one that turns him).
        if (IsGoku() && coop::local_body::LocalSkinName() != kSsjSkin && g_phase == Phase::None && SaveReady()) return SG::Verdict::Run;
        const int32_t o = g_dmgParam.Of(c.function);
        float* h = FloatAt(me, g_o.health);
        float* mx = FloatAt(me, g_o.maxHealth);
        if (o < 0 || !c.locals || !h || !mx || !(*mx > 0.f)) return SG::Verdict::Run;
        float d = 0.f;
        std::memcpy(&d, c.locals + o, sizeof(d));
        const float allowed = std::max(0.f, *h - kCellHitFloor * *mx);
        if (d > allowed) {
            UE_LOGI("goku_quirks: Perfect Cell's hit %.1f cut to %.1f (the 30%% floor)", d, allowed);
            d = allowed;
            std::memcpy(c.locals + o, &d, sizeof(d));
        }
        return SG::Verdict::Run;
    }
    if (g_phase == Phase::None || !SsjOn()) return SG::Verdict::Run;
    const int32_t o = g_dmgParam.Of(c.function);
    if (o < 0 || !c.locals) return SG::Verdict::Run;
    float d = 0.f;
    std::memcpy(&d, c.locals + o, sizeof(d));
    d /= kSsjMul;
    std::memcpy(c.locals + o, &d, sizeof(d));
    return SG::Verdict::Run;
}

// --- the Super Saiyan save ---------------------------------------------------------------------------------------
// The day NUMBER (timeZ.Z, copied each tick from saveSlot.savedtime.Z), not the within-day clock `day`, which
// wraps every midnight and is a time of day.
int GameDay() {
    int32_t h = 0, m = 0, d = 0;
    if (ue_wrap::daynightcycle::ReadTimeZ(h, m, d)) return d;
    if (ue_wrap::daynightcycle::ReadSavedTime(h, m, d)) return d;
    return -1;
}

void SetMovement(void* me, uint8_t mode) {
    void* cm = E::GetCharacterMovementComponent(me);
    if (!cm) return;
    static void* fn = nullptr;
    if (!fn) if (void* c = R::FindClass(L"CharacterMovementComponent")) fn = R::FindFunction(c, L"SetMovementMode");
    if (!fn) return;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return;
    f.Set<uint8_t>(L"NewMovementMode", mode);
    f.Set<uint8_t>(L"NewCustomMode", uint8_t{0});
    ue_wrap::Call(cm, f);
}

void RerunUpdateSpeed(void* me) {   // the game's own speed pick, so a boost on or off lands at once
    static void* fn = nullptr;
    if (!fn) fn = R::FindFunction(R::ClassOf(me), L"updateSpeed");
    if (!fn) return;
    ue_wrap::ParamFrame f(fn);
    if (f.valid()) ue_wrap::Call(me, f);
}

void FillHealth(void* me) {
    float* h = FloatAt(me, g_o.health);
    float* mx = FloatAt(me, g_o.maxHealth);
    if (h) *h = (mx && *mx > 0.f) ? *mx : 100.f;
}

// Jump and acceleration on `me`'s movement component, from what it holds now.
void ApplyMovementBoost(void* me) {
    void* cm = E::GetCharacterMovementComponent(me);
    float* jz = FloatAt(cm, g_o.jumpZ);
    float* ac = FloatAt(cm, g_o.maxAccel);
    // The base is read once per form (the first pawn), so a pawn that is already boosted never gets 50x on 50x.
    if (!g_boostPawn) { g_baseJumpZ = jz ? *jz : 0.f; g_baseAccel = ac ? *ac : 0.f; }
    if (jz) *jz = g_baseJumpZ * kSsjJumpMul;
    if (ac) *ac = g_baseAccel * kSsjRunMul;   // so the faster run is reached, not crawled toward
    g_boostPawn = me;
    RerunUpdateSpeed(me);
}

void BoostOn(void* me) {
    if (g_boosted) return;
    g_boosted = true;
    ApplyMovementBoost(me);
    FillHealth(me);
    UE_LOGI("goku_quirks: Super Saiyan boosts on (jump %.0f -> %.0f, damage taken /%.0f)", g_baseJumpZ,
            g_baseJumpZ * kSsjJumpMul, kSsjMul);
}

void BoostOff(void* me) {
    if (!g_boosted) return;
    g_boosted = false;
    void* pawn = g_boostPawn;
    g_boostPawn = nullptr;
    // Only the pawn that was boosted is put back: a newer pawn was never changed.
    if (!me || me != pawn || !R::IsLive(me)) return;
    void* cm = E::GetCharacterMovementComponent(me);
    if (float* jz = FloatAt(cm, g_o.jumpZ)) *jz = g_baseJumpZ;
    if (float* ac = FloatAt(cm, g_o.maxAccel)) *ac = g_baseAccel;
    RerunUpdateSpeed(me);
    UE_LOGI("goku_quirks: Super Saiyan boosts off");
}

// --- the save inside a grab (Kam 12-10: "Killer Wisp grabbed me as Goku, I transformed and now its bugged im stuck to
// it") -------------------------------------------------------------------------------------------------------------
// From the game's bytecode:
//  - killerwisp_C's capture sets player 0's movement to None, attaches him to its mesh at 'playerGrab', hides his
//    mesh, sets mainPlayer_C.held, clears bUseControllerRotationYaw and lag.bUsePawnControlRotation and points
//    sittingOn at the wisp. Its d1-d4 notifies hurt him through Add Player Damage, which reaches kill(), where the save
//    starts; the 'drop' notify's ragdollMode(death) is refused while charging; then the graph sets grab = false,
//    killed = true, so its releasePlayer (which runs only while grab is true) can never free him, and he is left
//    attached and held.
//  - mainPlayer_C.unsit() returns at once while held is true; with held false it detaches him (KeepWorld), sets
//    MOVE_Falling, puts the yaw and spring-arm flags back, unhides mesh and mesh_playerVisible and clears sittingOn.
//  - rufus_C (and the thiccfus) sets grabb, sets player 0's movement to None and drags him to its `grab` point every
//    tick while grabb is true; its loop hurts him (Add Player Damage 2) until mainPlayer_C.dead, and nothing in its
//    graph ever clears grabb (a cleared grabb would only let its 0.3 s overlap scan grab him again). Destroyed, its
//    latent loop and tick stop and its ReceiveDestroyed only takes its own widget away.
// So when the save starts the grab is ended from Tick (never from inside kill(), which runs mid-bytecode): held off,
// unsit(), and the holder is blasted. A killer wisp is destroyed only on the machine whose actor it is (host or single
// player); on a client it is a mirror whose grab wisp_grab_hold applied: he is freed here, wisp_grab_hold is
// disengaged (no later re-attach), and the mirror is left to the host's stream. rufus_C/thiccfus_C are not networked
// (each machine has its own), so a rufus that holds him is destroyed on every machine.
bool g_freePending = false;   // a save started: look for what holds him on the next Charging tick
bool g_freeLogged = false;    // the one line per save about it

bool IsClientMirrorWorld() {
    coop::net::Session* s = coop::npc_sync::GetSession();
    return s && s->connected() && s->role() == coop::net::Role::Client;
}

int MovementMode(void* me) {
    void* cm = E::GetCharacterMovementComponent(me);
    return cm && g_o.moveMode >= 0 ? static_cast<int>(static_cast<uint8_t*>(cm)[g_o.moveMode]) : -1;
}

bool CallUnsit(void* me) {
    static void* s_fn = nullptr;
    static void* s_cls = nullptr;
    void* cls = R::ClassOf(me);
    if (cls != s_cls) { s_cls = cls; s_fn = R::FindFunction(cls, L"unsit"); }
    if (!s_fn) return false;
    ue_wrap::ParamFrame f(s_fn);
    return f.valid() && ue_wrap::Call(me, f);
}

bool IsKillerWispActor(void* a) {
    if (!a || !R::IsLive(a)) return false;
    if (ue_wrap::wisp::IsKillerWisp(a)) return true;
    void* cls = R::ClassOf(a);
    return cls && R::NameEquals(R::NameOf(cls), L"killerwisp_C");
}

// A killer wisp (or whatever he is attached to while held) lets go of him. Returns what it did, for the log.
const char* FreeFromHolder(void* me, void*& holderOut) {
    holderOut = nullptr;
    const bool held = GetBit(me, g_o.heldByte, g_o.heldMask);
    void* parent = nullptr;
    E::GetAttachParentActor(me, parent);
    void** sit = PtrAt(me, g_o.sittingOn);
    void* sittingOn = sit && *sit && R::IsLive(*sit) ? *sit : nullptr;
    const bool wispParent = IsKillerWispActor(parent);
    // A chair or an ATV holds him without `held`: that is his own choice, and the save leaves it.
    if (!held && !wispParent) return nullptr;
    void* holder = parent ? parent : sittingOn;
    holderOut = holder;

    SetBit(me, g_o.heldByte, g_o.heldMask, false);   // unsit() returns at once while held
    const bool unsat = CallUnsit(me);
    void* still = nullptr;
    E::GetAttachParentActor(me, still);
    const char* how = "unsit()";
    if (!unsat || still) {
        // By hand, as unsit() would: detach KeepWorld, the yaw and spring-arm flags back (the wrapper does both),
        // the meshes shown, sittingOn cleared.
        SetBit(me, g_o.heldByte, g_o.heldMask, true);   // the wrapper frees only a held player or a wisp's ride
        ue_wrap::wisp::ReleaseGrabOnLocalPlayer(me);
        SetBit(me, g_o.heldByte, g_o.heldMask, false);
        if (still) ue_wrap::engine::DetachActorFromParent(me);
        void** mesh = PtrAt(me, static_cast<int32_t>(P::off::ACharacter_Mesh));
        if (mesh && *mesh) SetHiddenInGame(*mesh, false);
        void** vis = PtrAt(me, g_o.meshVisible);
        if (vis && *vis) SetHiddenInGame(*vis, false);
        if (sit) *sit = nullptr;
        how = unsat ? "unsit() left him attached; freed by hand" : "unsit() missing; freed by hand";
    }
    SetMovement(me, 0);   // unsit() set Falling: the charge keeps him still
    return how;
}

// The rufus_C (or thiccfus_C) whose grabb holds the local player, or null. An object-array walk per class: only
// when the save starts and when the charge ends.
void* HoldingRufus() {
    for (const wchar_t* cn : {L"rufus_C", L"thiccfus_C"}) {
        for (void* a : R::FindObjectsByClass(cn)) {
            if (!a || !R::IsLive(a)) continue;
            int32_t byte = -1; uint8_t mask = 0;
            if (!R::FindBoolProperty(R::ClassOf(a), L"grabb", byte, mask)) continue;
            if (GetBit(a, byte, mask)) return a;
        }
    }
    return nullptr;
}

// Everything that holds him lets go. `scanRufus` adds the object-array walk for a rufus.
void FreeFromGrab(void* me, bool scanRufus) {
    void* holder = nullptr;
    const char* how = FreeFromHolder(me, holder);
    const bool authority = !IsClientMirrorWorld();
    const char* wisp = "";
    if (how && IsKillerWispActor(holder)) {
        if (authority) {
            // grab off first: its ReceiveDestroyed runs releasePlayer, which with grab still on would ragdoll him
            // mid-charge -- so no destroy unless the mark landed.
            if (ue_wrap::wisp::MarkKilledAndReleased(holder))
                wisp = E::DestroyActor(holder) ? "; Goku blasts the killer wisp (destroyed)"
                                               : "; killer wisp destroy FAILED";
            else
                wisp = "; killer wisp grab mark FAILED -- wisp left alive (a destroy would run releasePlayer)";
        } else {
            wisp = "; the killer wisp is the host's (mirror left to its stream)";
        }
    }
    // A client's own ride on the mirror (wisp_grab_hold): forgotten, so its attach retry can't grab him again later.
    if (!authority) coop::wisp_grab_hold::Disengage();
    void* rufus = scanRufus ? HoldingRufus() : nullptr;
    const char* ruf = "";
    if (rufus) {   // not networked: every machine's rufus is its own, so it is blasted wherever it holds him
        ruf = E::DestroyActor(rufus) ? "; Goku blasts the rufus (destroyed)" : "; rufus destroy FAILED";
        SetMovement(me, 0);
    }
    if ((how || rufus) && !g_freeLogged) {
        g_freeLogged = true;
        UE_LOGI("goku_quirks: the save found him held -- %s%s%s (movement locked for the charge)",
                how ? how : "not attached", wisp, ruf);
    }
}

// --- the disintegrate's black screen ----------------------------------------------------------------------------
// comp_disintegrate_C's silent branch (from its bytecode): Add Player Damage(1e6) on its mainPlayer_C owner -- which
// reaches kill() and starts the save -- then a 0.1 s Delay, then blackscreen_C created and added to the viewport, then
// it destroys itself. The death is refused, but the black screen would stay for good. So the save destroys the local
// player's component at once (its pending Delay dies with it), and as a backup, for 1 s after the save starts, any
// blackscreen_C that was not there when it started is taken off the viewport.
constexpr int64_t kBlackWatchMs     = 1000;
constexpr int64_t kBlackScanEveryMs = 100;   // an object-array walk each look: ~10 in the window

bool g_disintLogged = false;   // one line per save each
bool g_blackLogged = false;
bool g_blackWatch = false;
int64_t g_blackNextScan = 0;   // ms into the save
std::vector<void*> g_blackBefore;   // blackscreen_C instances already there when the save started

void StopDisintegrate(void* me) {
    for (void* c : R::FindObjectsByClass(L"comp_disintegrate_C")) {
        if (!c || !R::IsLive(c) || R::OuterOf(c) != me) continue;   // only the local player's own
        const bool ok = E::DestroyComponent(c, me);
        if (!g_disintLogged) {
            g_disintLogged = true;
            UE_LOGI("goku_quirks: the save found a comp_disintegrate on him -- destroyed=%d (no black screen)",
                    ok ? 1 : 0);
        }
    }
}

void StartBlackscreenWatch() {
    g_blackBefore = R::FindObjectsByClass(L"blackscreen_C");
    g_blackWatch = true;
    g_blackNextScan = 0;
}

// Called on Charging ticks with `t` ms into the save.
void WatchBlackscreen(int64_t t) {
    if (!g_blackWatch || t < g_blackNextScan) return;
    g_blackNextScan = t + kBlackScanEveryMs;
    if (t >= kBlackWatchMs) g_blackWatch = false;   // this is the last look
    for (void* w : R::FindObjectsByClass(L"blackscreen_C")) {
        if (!w || !R::IsLive(w)) continue;
        if (std::find(g_blackBefore.begin(), g_blackBefore.end(), w) != g_blackBefore.end()) continue;
        const bool ok = E::RemoveWidgetFromViewport(w);
        if (!g_blackLogged) {
            g_blackLogged = true;
            UE_LOGI("goku_quirks: a black screen came up %lld ms into the save -- removed=%d",
                    static_cast<long long>(t), ok ? 1 : 0);
        }
    }
    if (!g_blackWatch) g_blackBefore.clear();
}

bool SaveReady() { return GameDay() != g_usedDay; }   // TryStartSave's own test

// The change itself: rage, burst, Super Saiyan. `day` is the game day whose save it spends, or -1 for the F1 test
// button (Kam 12-12), which spends nothing.
void StartChange(void* me, const char* why, int day) {
    if (day >= 0) g_usedDay = day;
    g_phase = Phase::Charging;
    g_phaseAt = NowMs();
    g_burstDone = false;
    g_loopDone = false;
    g_freePending = true;   // a grab is ended from Tick, never from inside kill()
    g_freeLogged = false;
    SetBit(me, g_o.invincByte, g_o.invincMask, true);
    FillHealth(me);
    SetMovement(me, 0);   // MOVE_None: he can't move while he charges
    coop::hero_voice::PlayEvent(HV::Rage);
    coop::hero_voice::PlayEvent(HV::Rumble);   // the ground shakes with it, heard around the world
    // The ki windstorm starts on the first Charging tick (not inside kill()); the others start it on the Rage cue.
    g_disintLogged = false;
    g_blackLogged = false;
    StartBlackscreenWatch();   // before the disintegrate's 0.1 s Delay could have made one
    StopDisintegrate(me);
    if (day >= 0) UE_LOGI("goku_quirks: Goku would have died (%s) -- refused; charging ki (game day %d's save)", why, day);
    else UE_LOGI("goku_quirks: charging ki (%s) -- today's save untouched", why);
}

// Today's save, if it is still there: the death is refused and the change begins. False when it was spent.
bool TryStartSave(void* me, const char* why) {
    const int day = GameDay();
    if (day == g_usedDay) return false;        // today's save is spent
    StartChange(me, why, day);
    return true;
}

SG::Verdict OnKillPre(const SG::Call& c) {
    void* me = coop::players::Registry::Get().Local();
    if (!me || c.object != me || !IsGoku() || !Resolve(me)) return SG::Verdict::Run;
    if (g_phase == Phase::Charging || g_phase == Phase::Grace) return SG::Verdict::Cancel;   // mid-change: can't die
    if (GetBit(me, g_o.deadByte, g_o.deadMask) || GetBit(me, g_o.invincByte, g_o.invincMask)) return SG::Verdict::Run;
    if (g_phase == Phase::Ssj) return SG::Verdict::Run;   // Super Saiyan already: this one is real
    return TryStartSave(me, "kill") ? SG::Verdict::Cancel : SG::Verdict::Run;
}

// ragdollMode(ragdoll, passout, death): scripted deaths (the killer wisp, prop_shake) reach the body this way without
// kill(). They are refused while charging (he is invulnerable then), but never start the daily save: their scripts go
// on after the call (prop_shake loads another level 2.5 s later), so a save there would be spent for nothing.
R::ParamOffset g_ragDeath{L"death"};

SG::Verdict OnRagdollPre(const SG::Call& c) {
    void* me = coop::players::Registry::Get().Local();
    if (!me || c.object != me || !IsGoku() || !Resolve(me) || !c.locals) return SG::Verdict::Run;
    const int32_t o = g_ragDeath.Of(c.function);
    if (o < 0 || c.locals[o] == 0) return SG::Verdict::Run;
    if (g_phase == Phase::Charging || g_phase == Phase::Grace) return SG::Verdict::Cancel;
    return SG::Verdict::Run;
}

void EndSsj(void* me, bool silent) {
    // The hum is a loop on every peer: stop it whatever ended the form (death, skin changed away, time up).
    coop::hero_voice::PlayEvent(HV::HumStop);
    if (!silent) coop::hero_voice::PlayEvent(HV::PowerDown);   // before the skin goes back: the clip is the SSJ skin's
    BoostOff(me);
    if (coop::local_body::LocalSkinName() == kSsjSkin) coop::local_body::RequestSkin(kBaseSkin, false);
    g_phase = Phase::None;
    g_endNatural = !silent;
    UE_LOGI("goku_quirks: Super Saiyan wore off");
}

}  // namespace

bool SaveReadyToday() { return SaveReady(); }
int FormPhase() {
    switch (g_phase) {
    case Phase::Charging: return 1;
    case Phase::Grace: return 2;
    case Phase::Ssj: return 3;
    default: return 0;
    }
}
int64_t FormPhaseMs() { return g_phase == Phase::None ? 0 : NowMs() - g_phaseAt; }
void HoldFallGuardUntil(int64_t untilMs) { g_fallGuardUntil = std::max(g_fallGuardUntil, untilMs); }
bool LastEndNatural() { return g_endNatural; }

bool LocalIsGokuCopy() { return coop::local_body::LocalSkinNameCopy().rfind("goku_kakarot_", 0) == 0; }
int FormPhaseCopy() { return g_formPhaseSnap.load(std::memory_order_relaxed); }

namespace {
void TestStartNow() {
    void* me = coop::players::Registry::Get().Local();
    if (!me || !R::IsLive(me) || !IsGoku() || !Resolve(me)) return;
    if (g_phase != Phase::None || coop::local_body::LocalSkinName() == kSsjSkin) return;
    if (GetBit(me, g_o.deadByte, g_o.deadMask)) return;
    StartChange(me, "F1 test button", -1);
}

void TestEndNow() {
    if (g_phase == Phase::None) return;
    void* me = coop::players::Registry::Get().Local();
    if (!me || !R::IsLive(me) || !Resolve(me)) return;
    if (g_phase == Phase::Charging) {   // as when the skin changes away mid-change: let him go
        FreeFromGrab(me, g_freePending);
        g_freePending = false;
        SetBit(me, g_o.invincByte, g_o.invincMask, false);
        SetMovement(me, 1);
        coop::ki_fx::KiCharge(me, nullptr, false);
        EndSsj(me, !g_burstDone);       // Power Down is the gold skin's clip: only once he wears it
    } else {
        if (g_phase == Phase::Grace) SetBit(me, g_o.invincByte, g_o.invincMask, false);
        EndSsj(me, false);   // the time-up path
    }
    UE_LOGI("goku_quirks: Super Saiyan ended by the F1 test button");
}
}  // namespace

void TestStartSsj() { ue_wrap::game_thread::Post([] { TestStartNow(); }); }
void TestEndSsj() { ue_wrap::game_thread::Post([] { TestEndNow(); }); }

CellHitScope::CellHitScope() { ++g_cellHitDepth; }
CellHitScope::~CellHitScope() { --g_cellHitDepth; }

void SpawnPunchFx(void* worldCtx, const ue_wrap::FVector& at, const ue_wrap::FVector& normal, void* physMat, bool ssj) {
    if (!worldCtx || !R::IsLive(worldCtx)) return;
    PunchFx(worldCtx, at, normal, physMat, ssj);
}

void SpawnFxAt(void* worldCtx, void* emitter, const ue_wrap::FVector& loc, const ue_wrap::FRotator& rot, float scale) {
    if (!worldCtx || !R::IsLive(worldCtx) || !emitter || !R::IsLive(emitter)) return;
    if (!std::isfinite(loc.X) || !std::isfinite(loc.Y) || !std::isfinite(loc.Z)) return;
    SpawnFx(worldCtx, emitter, loc, rot, scale);
}

void* HardGroundImpactFx() { return ResolveFx(g_fxImpact); }

void Install() {
    if (!g_watchAttack) g_watchAttack = SG::WatchName(kRowAttack, kTagAttack, &OnAttackPre, &OnAttackPost);
    if (!g_watchKill) g_watchKill = SG::WatchName(kRowKill, kTagKill, &OnKillPre, nullptr);
    if (!g_watchSpeed) g_watchSpeed = SG::WatchName(kRowSpeed, kTagSpeed, nullptr, &OnSpeedPost);
    if (!g_watchFall) g_watchFall = SG::WatchName(kRowFall, kTagFall, nullptr, &OnFallPost);
    if (!g_watchDamage) g_watchDamage = SG::WatchName(kRowDamage, kTagDamage, &OnDamagePre, nullptr);
    if (!g_watchRagdoll) g_watchRagdoll = SG::WatchName(kRowRagdoll, kTagRagdoll, &OnRagdollPre, nullptr);
    g_installed = g_watchAttack && g_watchKill && g_watchSpeed && g_watchFall && g_watchDamage && g_watchRagdoll;
    static int s_logged = 0;
    if (!g_installed && s_logged++ == 0)
        UE_LOGW("goku_quirks: the script gate refused a watch (attack=%d kill=%d speed=%d fall=%d damage=%d "
                "ragdoll=%d) -- retried", g_watchAttack, g_watchKill, g_watchSpeed, g_watchFall, g_watchDamage,
                g_watchRagdoll);
}

// VOTVCOOP_GOKU_TEST=1 (two-copy test only): the client puts on Goku at ~80 s and is "killed" at ~95 s (after the ATV test), then the
// whole change runs; every phase is in the log. Once Super Saiyan is on it also hits him for 50 through Add Player
// Damage, so the log shows the 1/50 scale working (health before/after).
void TestStep(void* me) {
    static int s_on = -1, s_frames = 0;
    static bool s_dmgDone = false;
    if (s_on < 0) { const char* e = std::getenv("VOTVCOOP_GOKU_TEST"); s_on = (e && e[0] == '1') ? 1 : 0; }
    if (!s_on) return;
    const int t = ++s_frames;
    if (t == 120 * 80) { coop::local_body::RequestSkin(kBaseSkin); UE_LOGI("goku_test: put on Goku"); }
    if (t == 120 * 90) {
        void** m = g_o.weapon >= 0 && g_o.wMontage >= 0 ? PtrAt(me, g_o.weapon + g_o.wMontage) : nullptr;
        UE_LOGI("goku_test: punch path holding=%d montageOffset=%d montage=%p ours=%d (set=%d)",
                HoldingSomething(me) ? 1 : 0, g_o.wMontage, m ? *m : nullptr,
                (m && *m && *m == g_montage) ? 1 : 0, g_montageSet ? 1 : 0);
    }
    if (t == 120 * 95) {
        static void* fn = nullptr;
        if (!fn) fn = R::FindFunction(R::ClassOf(me), L"kill");
        ue_wrap::ParamFrame f(fn);
        UE_LOGI("goku_test: kill -> %d", fn && f.valid() && ue_wrap::Call(me, f) ? 1 : 0);
    }
    if (!s_dmgDone && g_phase == Phase::Ssj && NowMs() - g_phaseAt >= kGraceMs + 1000) {
        s_dmgDone = true;
        static void* fn = nullptr;
        if (!fn) fn = R::FindFunction(R::ClassOf(me), L"Add Player Damage");
        float* h = FloatAt(me, g_o.health);
        const float before = h ? *h : -1.f;
        bool ok = false;
        if (fn) {
            ue_wrap::ParamFrame f(fn);
            ok = f.valid() && f.Set<float>(L"damage", 50.f) && ue_wrap::Call(me, f);
        }
        UE_LOGI("goku_test: SSJ damage scale: Add Player Damage(50) called=%d health %.2f -> %.2f "
                "(expect ~1 taken, 0.75 if strong)", ok ? 1 : 0, before, h ? *h : -1.f);
    }
    if (t % (120 * 2) == 0 && t >= 120 * 90 && t <= 120 * 125) {
        float* h = FloatAt(me, g_o.health); float* mx = FloatAt(me, g_o.maxHealth);
        void* cm = E::GetCharacterMovementComponent(me);
        float* jz = FloatAt(cm, g_o.jumpZ);
        UE_LOGI("goku_test: skin=%s phase=%d health=%.0f/%.0f jumpZ=%.0f invinc=%d dead=%d combat=%d punchMontage=%d",
                coop::local_body::LocalSkinName().c_str(), static_cast<int>(g_phase), h ? *h : -1.f, mx ? *mx : -1.f,
                jz ? *jz : -1.f, GetBit(me, g_o.invincByte, g_o.invincMask), GetBit(me, g_o.deadByte, g_o.deadMask),
                GetBit(me, g_o.combatByte, g_o.combatMask), g_montageSet ? 1 : 0);
    }
    if (t == 120 * 127) UE_LOGI("goku_test: TEST DONE");
}

void Tick() {
    // The form is never saved: an ini still naming the Super Saiyan skin (an older build, or a quit mid-form)
    // starts as normal Goku. Once per process, before anything else reads the skin.
    static bool s_skinChecked = false;
    if (!s_skinChecked) {
        s_skinChecked = true;
        if (coop::local_body::LocalSkinName() == kSsjSkin) {
            UE_LOGI("goku_quirks: saved skin was the Super Saiyan form -- back to %s", kBaseSkin);
            coop::local_body::RequestSkin(kBaseSkin, true);
        }
    }
    static int s_retry = 0;
    if (!g_installed && (s_retry++ % 600) == 0) Install();
    void* me = coop::players::Registry::Get().Local();
    if (!me || !R::IsLive(me) || !Resolve(me)) return;
    const bool goku = IsGoku();
    TestStep(me);
    if (g_sectionFixTicks > 0 && --g_sectionFixTicks == 0) FixPunchSection(me);

    // Combat stays on while he is Goku; what the world's rule had is put back when he isn't.
    if (goku && g_o.combatByte >= 0) {
        if (!g_combatSet) { g_combatWas = GetBit(me, g_o.combatByte, g_o.combatMask); g_combatSet = true; }
        SetBit(me, g_o.combatByte, g_o.combatMask, true);
    } else if (g_combatSet) {
        SetBit(me, g_o.combatByte, g_o.combatMask, g_combatWas);
        g_combatSet = false;
    }
    UpdatePunchMontage(me, goku);
    UpdatePunchArms(me, goku);

    // A new pawn while boosted (respawn, level change): its movement is stock again, so take its values as the
    // new base and boost it.
    if (g_boosted && me != g_boostPawn) {
        ApplyMovementBoost(me);
        UE_LOGI("goku_quirks: new pawn while Super Saiyan -- boosts re-applied (jump base %.0f)", g_baseJumpZ);
    }

    const int64_t now = NowMs();
    const int64_t t = now - g_phaseAt;
    switch (g_phase) {
    case Phase::None: break;
    case Phase::Charging:
        if (!goku) {   // the skin was changed away mid-change: let him go
            FreeFromGrab(me, g_freePending);
            g_freePending = false;
            SetBit(me, g_o.invincByte, g_o.invincMask, false);
            SetMovement(me, 1);
            coop::ki_fx::KiCharge(me, nullptr, false);
            EndSsj(me, true);
            break;
        }
        FillHealth(me);
        SetBit(me, g_o.invincByte, g_o.invincMask, true);
        // Whatever grabbed him lets go (the first tick of the save also looks for a rufus), and nothing else moves him
        // while he charges (a grab's own release, or the client's wisp_grab_hold, sets Walking).
        if (g_freePending) coop::ki_fx::KiCharge(me, nullptr, true);   // the ki windstorm: out of kill(), first tick
        FreeFromGrab(me, g_freePending);
        g_freePending = false;
        if (MovementMode(me) > 0) SetMovement(me, 0);
        WatchBlackscreen(t);   // the disintegrate's black screen, if its component got past StopDisintegrate
        if (!g_burstDone && t >= kBurstAtMs) {
            g_burstDone = true;
            coop::hero_voice::PlayEvent(HV::Burst);          // the base skin's clip: played before the change
            coop::ki_fx::KiBurst(me);                        // the others burst on the Burst cue
            coop::local_body::RequestSkin(kSsjSkin, false);  // the gold hair and the glow, on every screen; not saved
            UE_LOGI("goku_quirks: Super Saiyan");
        }
        if (t >= kRageEndMs) {
            coop::ki_fx::KiCharge(me, nullptr, false);   // the wind fades as he moves
            BoostOn(me);
            FreeFromGrab(me, true);   // never Walking while still attached; a rufus that grabbed him mid-charge too
            SetMovement(me, 1);   // MOVE_Walking
            g_phase = Phase::Grace;
            g_phaseAt = now;
        }
        break;
    case Phase::Grace:
        if (!g_loopDone && t >= 300) { g_loopDone = true; coop::hero_voice::PlayEvent(HV::SsjLoop); }   // the skin has landed: its own clip
        if (t >= kGraceMs || !goku) {
            SetBit(me, g_o.invincByte, g_o.invincMask, false);
            g_phase = Phase::Ssj;
        }
        break;
    case Phase::Ssj:
        if (now - g_phaseAt >= kSsjMs + kGraceMs || !goku) EndSsj(me, !goku);
        break;
    }
    // Death in Super Saiyan (the save is spent) ends it too.
    if (g_phase == Phase::Ssj && GetBit(me, g_o.deadByte, g_o.deadMask)) EndSsj(me, true);
    g_formPhaseSnap.store(FormPhase(), std::memory_order_relaxed);
}

}  // namespace coop::goku_quirks
