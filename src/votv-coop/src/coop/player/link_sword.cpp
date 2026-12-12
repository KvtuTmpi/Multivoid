// coop/player/link_sword.cpp -- Link's Master Sword: a crowbar in his hand with the sword's look and OoT's sounds. See
// the header.
//
// Templates reused (Kam's template rule): link_ocarina (the locked slot keyed on the skin family, its window-thread
// key queue, the hero swap edge, the HUD getter ui/hud reads), drill_hand (the hand emptied the way the game empties
// it, a no-argument call of the player's own function), inventory_item (a hotbar entry written for the game), goku_
// quirks (a watch on mainPlayer_C.attack and its `hit` out parameter, a hero_voice event per swing), hand_item_mirror
// (a slot's mirror by MirrorActorForSlot and its prop name), skin_effects / trash proxy (SetStaticMesh on a live
// component, ClearStaticMesh), the game's own better_holdItem_mainhand / destroyAndPutBackMainHandItem / the prying
// crowbar's begin and end (capture_0102.txt).

#include "coop/player/link_sword.h"

#include "coop/comms/chat_feed.h"
#include "coop/input/input_owner.h"
#include "coop/player/client_model.h"
#include "coop/player/hand_item.h"
#include "coop/player/hero_voice.h"
#include "coop/player/local_body.h"
#include "coop/player/players_registry.h"
#include "coop/player/puppet_punch.h"
#include "coop/player/remote_player.h"
#include "coop/session/player_handshake.h"
#include "coop/player/skin_registry.h"
#include "ue_wrap/actors/inventory_item.h"
#include "ue_wrap/actors/prop.h"
#include "ue_wrap/actors/puppet.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/gc_pin.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_component.h"
#include "ue_wrap/engine/engine_mainplayer.h"
#include "ue_wrap/facts/function_row.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace coop::link_sword {
namespace {

namespace R  = ue_wrap::reflection;
namespace E  = ue_wrap::engine;
namespace SG = ue_wrap::script_gate;
using HV = coop::hero_voice::Event;

// The verbs that would take the sword out of Link's hands, watched on the player's own class.
UE_FACT_FN(kRowInsert, "link_sword", L"mainPlayer_C", L"insertHandItemIntoHotbar_main", Declared);
UE_FACT_FN(kRowDrop, "link_sword", L"mainPlayer_C", L"dropItem_mainhand", Declared);
UE_FACT_FN(kRowThrow, "link_sword", L"mainPlayer_C", L"throwHoldingProp", Declared);
UE_FACT_FN(kRowPlace, "link_sword", L"mainPlayer_C", L"place", Declared);
UE_FACT_FN(kRowPrecDrop, "link_sword", L"mainPlayer_C", L"precisionPlacemet_drop", Declared);
UE_FACT_FN(kRowAddFree, "link_sword", L"mainPlayer_C", L"Add Object to Free Hotbar Slot", Declared);
// The swing (goku_quirks, revive_protection and perfect_cell watch it too, each under its own tag).
UE_FACT_FN(kRowAttack, "link_sword", L"mainPlayer_C", L"attack", Declared);
// The crowbar's pry: begin destroys the held crowbar, end gives a crowbar back (or flings one off the pried thing).
UE_FACT_FN(kRowPryBegin, "link_sword", L"pryingCrowbar_C", L"begin", Declared);
UE_FACT_FN(kRowPryEnd, "link_sword", L"pryingCrowbar_C", L"end", Declared);

constexpr int kTagInsert = 0x4C4B5331, kTagDrop = 0x4C4B5332, kTagThrow = 0x4C4B5333, kTagPlace = 0x4C4B5334,
              kTagPrecDrop = 0x4C4B5335, kTagAddFree = 0x4C4B5336, kTagAttack = 0x4C4B5337,
              kTagPryBegin = 0x4C4B5338, kTagPryEnd = 0x4C4B5339;   // 'LKS1'..'LKS9'

constexpr UINT kSlotKey = 'B';   // OoT's sword button; VotV binds nothing to B
// Round 5 (Kam's FP shot: a giant grey blade): the local hand shows SM_MasterSwordFP, the sword with its grip where a
// hand holds the game's crowbar mesh (81 cm along +Z, pivot at its centre; the grip-at-origin sword reached 83 cm
// past the crowbar's middle). Its slots now carry the MIs (rounds 1-4 cooked them as WorldGridMaterial).
constexpr const wchar_t* kSwordMeshPath = L"/Game/Mods/VOTVCoop/link_sword/SM_MasterSwordFP.SM_MasterSwordFP";
constexpr const wchar_t* kPeerSwordPath = L"/Game/Mods/VOTVCoop/link_sword/SM_MasterSword.SM_MasterSword";
// Round 2 (Kam 12-11: "Untextured and floating", "Doesnt he have a sheathed and unsheathed"): the skin's baked back
// sheath is gone from oot_link_adult_skin.pak; each Link body (the own one and every peer's puppet) carries attached
// static meshes instead, in the bone frames the baked sheath had (the skin's own scale, link_sword\model\
// build_meshes.py): the full sheath while the sword is put away, the empty one while it is drawn, and on a peer's
// puppet the drawn sword in its right hand (the hand lane's mirror of it, placed in the view frame, is hidden).
constexpr const wchar_t* kSheathFullPath = L"/Game/Mods/VOTVCoop/link_sword/SM_LinkSheathFull.SM_LinkSheathFull";
constexpr const wchar_t* kSheathEmptyPath = L"/Game/Mods/VOTVCoop/link_sword/SM_LinkSheathEmpty.SM_LinkSheathEmpty";
// Round 3 (Kam's shot: the hand sword long, sideways, dark): the sheaths are authored in the body component's own frame
// (where the baked one sat) and attached with no socket; a peer's drawn sword is SM_MasterSword placed each tick at
// the puppet's right fist from live bone positions (no bone-axis guess), blade forward.
constexpr const wchar_t* kHandSwordPath = kPeerSwordPath;
// Round 5 (Kam's shot: the attached back sheath big and grey): the original skin pak with its own baked sheath is back
// (play_pair / pack_friend copy heroes\link's pak); the attached full/empty sheaths are off, so the back always shows
// the full sheath (the empty-sheath swap is dropped for now).
constexpr bool kAttachedSheaths = false;
// (c) Kam 12-11 ("just do waht you did with Goku and pull links arm hold from the game"): on a peer's Link puppet the drawn
// sword is OoT's own hold. link_hold_tp (link_sword.pak, link_sword\hold\scripts) plays gPlayerAnim_link_anchor_waitR
// (the Z-target stance, sword in his LEFT hand as in OoT) looped while drawn, and link_fighter_normal_kiru + _kiru_endR
// (the one-handed forward slash) on each swing cue (puppet_punch::PlayTake, goku_punch's method; round 8: the stance is
// link_normal_wait and both takes are additive upper-body deltas, so the game's locomotion keeps the legs). OoT's left hand + sword DL (SM_LinkHandSword) is placed each tick in the frame of the puppet's
// hand_L / finger_3_1_L / finger_1_1_L bone positions (hold\scripts\build_hold.py writes the mesh in that frame). An
// older pak without the montage keeps the round-4 sword in the right fist.
constexpr const wchar_t* kHoldMontagePath = L"/Game/Mods/VOTVCoop/link_hold_tp.link_hold_tp";
constexpr const wchar_t* kOotHandPath = L"/Game/Mods/VOTVCoop/link_sword/SM_LinkHandSword.SM_LinkHandSword";
// LINK-HILT (12-11, "hide the Master Sword hilt baked into the back sheath while drawn"): the Link skin carries the baked
// hilt (OoT's guard + pommel tris) in its material slot 1 (link_sword\model\build_skin_hilt.py). While the sword is drawn
// that slot on both body meshes gets this masked, opacity-0 material (draws nothing, no shadow); on sheathe the slot
// gets the skin's atlas MID back, as client_model::ApplySkinToBody makes it. Peers follow the synced drawn state (the
// hand lane's mirror prop). An older one-slot skin pak has no slot 1: nothing happens.
constexpr const wchar_t* kHiltHiddenPath = L"/Game/Mods/VOTVCoop/link_sword/M_LinkHiltHidden.M_LinkHiltHidden";
constexpr int32_t kHiltSlot = 1;
constexpr int64_t kHiltCheckMs = 500;     // re-asserted this often (a skin re-apply or a hurt flash rewrites the slot)
constexpr int64_t kSlashMs = 600;         // the slash take's length (normal_kiru + _end, 13 OoT frames at 20 fps)
constexpr int64_t kBandCheckMs = 400;     // how often the stance's walk/run take is checked against the puppet's speed
constexpr int64_t kHoldRetryMs = 10000;   // a missing montage: the load is tried again this often
// Round 7: the stance/slash take by the puppet's own ground speed, with hysteresis (cm/s).
constexpr float kWalkOnCms = 60.f, kWalkOffCms = 25.f, kRunOnCms = 420.f, kRunOffCms = 360.f;
constexpr int64_t kRigRetryMs = 2000;      // a body whose attachments did not make: tried again this often
constexpr const wchar_t* kCrowbarClass = L"prop_crowbar_C";
constexpr const wchar_t* kCrowbarPath = L"/Game/objects/prop_crowbar.prop_crowbar_C";
constexpr const wchar_t* kSwordPropName = L"link_master_sword";   // the hand actor's prop name: the peers' marker
constexpr int64_t kPryTimeoutMs = 60000;   // a pry that never ended (the prying crowbar went away): the sword is back
constexpr int64_t kRefusalLineMs = 4000;   // the "can't be dropped" line at most this often

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::atomic<bool> g_isLink{false};   // the window thread reads it to know whether B is ours
std::mutex g_keyMu;
int g_keyPresses = 0;                // B presses not yet taken by Tick

// Game-thread state.
bool g_installed = false;
bool g_watched[9] = {};
bool g_wasLink = false;
void* g_pawn = nullptr;              // the pawn the sword was drawn on
void* g_sword = nullptr;             // the hand actor that is the sword (null: sheathed)
int32_t g_swordIdx = -1;
uint32_t g_keySeq = 0;
// The pry: the prying crowbar a sword pry runs on, while it runs, and the crowbars that stood before its end.
void* g_pryCrowbar = nullptr;
int32_t g_pryIdx = -1;
int64_t g_pryAt = 0;
bool g_inPryEnd = false;
std::vector<void*> g_crowbarsBefore;
bool g_redraw = false;               // the pry is over: the sword comes back to the hand
int64_t g_lastRefusal = 0;
bool g_meshWarned = false;
void* g_mesh = nullptr;

std::mutex g_hudMu;
Hud g_hud;

void* LocalMe() { return coop::players::Registry::Get().Local(); }

bool IsLinkSkin(const std::string& skin) { return !skin.empty() && coop::skins::HeroFamily(skin) == "link"; }

void* MainHand(void* me) {
    E::MainPlayerGrabState g{};
    if (!me || !E::ReadMainPlayerGrabState(me, g)) return nullptr;
    return g.mainHand;
}

bool SwordLive() { return g_sword && R::IsLiveByIndex(g_sword, g_swordIdx); }

// Whether the local hand holds the sword now.
bool SwordInHand(void* me) { return SwordLive() && MainHand(me) == g_sword; }

bool CallPlayer(void* me, const wchar_t* name) {
    void* const fn = R::FindDispatchFunctionCached(R::ClassOf(me), name);
    if (!fn) return false;
    ue_wrap::ParamFrame f(fn);
    return f.valid() && ue_wrap::Call(me, f);
}

// A load that missed is tried again only this often (Kam 12-12 fps pass): LoadObjectByPath walks the object array
// for its helper's default object, and a missing pak made SwordMesh / MeshOf repeat it every frame per body.
constexpr int64_t kMeshRetryMs = 2000;

void* SwordMesh() {
    if (g_mesh && R::IsLive(g_mesh)) return g_mesh;
    static int64_t s_missAt = 0;
    const int64_t now = NowMs();
    if (s_missAt != 0 && now - s_missAt < kMeshRetryMs) return nullptr;
    g_mesh = ue_wrap::asset_load::LoadObjectByPath(kSwordMeshPath);
    s_missAt = g_mesh ? 0 : now;
    if (!g_mesh && !g_meshWarned) {
        g_meshWarned = true;
        UE_LOGW("link_sword: %ls did not load (link_sword.pak missing?) -- the sword keeps the crowbar's look",
                kSwordMeshPath);
    }
    return g_mesh;
}

// The mesh a static-mesh component shows (UStaticMeshComponent::StaticMesh), or null.
void* ShownMesh(void* comp) {
    static R::InstanceOffset sMesh{L"StaticMesh"};
    const int32_t o = comp ? sMesh.Of(comp) : -1;
    return o < 0 ? nullptr : *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(comp) + o);
}

// One attached sword/sheath mesh's real world size, logged after it is placed: the component's world bounds
// (FBoxSphereBounds: origin, extent, radius) and its world scale.
void LogBounds(void* comp, const char* what) {
    if (!comp || !R::IsLive(comp)) return;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(comp), L"Bounds");
    void* scaleFn = R::FindDispatchFunctionCached(R::ClassOf(comp), L"K2_GetComponentScale");
    ue_wrap::FVector sc{-1.f, -1.f, -1.f};
    if (scaleFn) {
        ue_wrap::ParamFrame f(scaleFn);
        if (f.valid() && ue_wrap::Call(comp, f)) sc = f.Get<ue_wrap::FVector>(L"ReturnValue");
    }
    if (off < 0) { UE_LOGI("link_sword: bounds %s: no Bounds property, world scale (%.2f %.2f %.2f)", what, sc.X, sc.Y, sc.Z); return; }
    const float* b = reinterpret_cast<const float*>(static_cast<const uint8_t*>(comp) + off);
    UE_LOGI("link_sword: bounds %s: world centre (%.0f %.0f %.0f) size (%.1f %.1f %.1f) cm, radius %.1f, world scale (%.2f %.2f %.2f)",
            what, b[0], b[1], b[2], 2.f * b[3], 2.f * b[4], 2.f * b[5], b[6], sc.X, sc.Y, sc.Z);
}

// The sword's look on a static-mesh component: its mesh, with every slot back to the mesh's own materials (a prop's
// component can carry the crowbar's material as an override).
void LookOn(void* comp) {
    void* mesh = SwordMesh();
    if (!comp || !mesh || ShownMesh(comp) == mesh) return;
    if (!E::SetStaticMesh(comp, mesh)) return;
    for (int i = 0; i < 4; ++i) E::SetComponentMaterial(comp, i, nullptr);
    LogBounds(comp, "local held sword");
}

// The player's `weapon` component (better_holdItem_mainhand sets it to the held item's list_props mesh).
void* WeaponComp(void* me) {
    static R::InstanceOffset sWeapon{L"weapon"};
    const int32_t o = me ? sWeapon.Of(me) : -1;
    void* c = o < 0 ? nullptr : *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(me) + o);
    return c && R::IsLive(c) ? c : nullptr;
}

// The sword gone from the hand: the `weapon` component keeps no sword (an empty slot sets no mesh there).
void ClearWeaponLook(void* me) {
    void* w = WeaponComp(me);
    if (w && g_mesh && ShownMesh(w) == g_mesh) E::ClearStaticMesh(w);
}

void PublishHud() {
    std::lock_guard<std::mutex> lk(g_hudMu);
    g_hud.slotShown = g_wasLink;
    g_hud.drawn = g_sword != nullptr || g_pryCrowbar != nullptr;
}

void Refused(const char* what) {
    const int64_t now = NowMs();
    if (now - g_lastRefusal < kRefusalLineMs) return;
    g_lastRefusal = now;
    coop::chat_feed::Push(std::string("The Master Sword can't be ") + what + " (B puts it away)",
                          coop::chat_feed::Keep::Transient);
}

// --- the gate's callbacks --------------------------------------------------------------------------------------------

bool IsLocalSwordCall(const SG::Call& c) {
    void* me = LocalMe();
    return me && c.object == me && SwordInHand(me);
}

// The safety net: a put-back, a save's capture or a swap never writes the sword into the inventory.
SG::Verdict OnInsertPre(const SG::Call& c) { return IsLocalSwordCall(c) ? SG::Verdict::Cancel : SG::Verdict::Run; }

SG::Verdict OnDropPre(const SG::Call& c) {
    if (!IsLocalSwordCall(c)) return SG::Verdict::Run;
    Refused("dropped");
    return SG::Verdict::Cancel;
}

SG::Verdict OnThrowPre(const SG::Call& c) {
    if (!IsLocalSwordCall(c)) return SG::Verdict::Run;
    Refused("thrown");
    return SG::Verdict::Cancel;
}

SG::Verdict OnPlacePre(const SG::Call& c) {
    if (!IsLocalSwordCall(c)) return SG::Verdict::Run;
    Refused("put down");
    return SG::Verdict::Cancel;
}

R::ParamOffset g_addObject{L"object"};
SG::Verdict OnAddFreePre(const SG::Call& c) {
    void* me = LocalMe();
    if (!me || c.object != me) return SG::Verdict::Run;
    if (g_inPryEnd) return SG::Verdict::Cancel;   // the crowbar a sword pry gives back: Link keeps his sword instead
    const int32_t o = g_addObject.Of(c.function);
    void* obj = o >= 0 && c.locals ? *reinterpret_cast<void* const*>(c.locals + o) : nullptr;
    if (obj && obj == g_sword) return SG::Verdict::Cancel;
    return SG::Verdict::Run;
}

// Each swing: OoT's swing and one of Link's yells; the hit when it lands (attack's own `hit`).
R::ParamOffset g_atkHit{L"hit"};
bool g_swinging = false;
SG::Verdict OnAttackPre(const SG::Call& c) {
    g_swinging = IsLocalSwordCall(c);
    if (g_swinging) {
        coop::hero_voice::PlayEvent(HV::SwSwing);
        coop::hero_voice::PlayEvent(HV::SwGrunt);
    }
    return SG::Verdict::Run;
}
void OnAttackPost(const SG::Call& c) {
    if (!g_swinging) return;
    g_swinging = false;
    const int32_t o = g_atkHit.Of(c.function);
    const uint8_t* hit = o >= 0 ? SG::OutParamPtr(c, o) : nullptr;
    if (hit && *hit) coop::hero_voice::PlayEvent(HV::SwHit);
}

// The pry: begin on a sword in hand destroys it (the prying crowbar shows its own bar while it works).
R::ParamOffset g_pryPlayer{L"mainplayer"};
R::ParamOffset g_pryFailed{L"failed"};
bool g_pryArmed = false;
SG::Verdict OnPryBeginPre(const SG::Call& c) {
    g_pryArmed = false;
    void* me = LocalMe();
    const int32_t o = g_pryPlayer.Of(c.function);
    void* who = o >= 0 && c.locals ? *reinterpret_cast<void* const*>(c.locals + o) : nullptr;
    if (me && who == me && SwordInHand(me)) g_pryArmed = true;
    return SG::Verdict::Run;
}
void OnPryBeginPost(const SG::Call& c) {
    if (!g_pryArmed) return;
    g_pryArmed = false;
    const int32_t o = g_pryFailed.Of(c.function);
    const uint8_t* failed = o >= 0 ? SG::OutParamPtr(c, o) : nullptr;
    if (failed && *failed) return;   // no pry: the sword is still in the hand
    void* me = LocalMe();
    g_pryCrowbar = c.object;
    g_pryIdx = R::InternalIndexOf(c.object);
    g_pryAt = NowMs();
    // begin destroyed the sword with its destroy binding undone, so the hand field still names it: emptied here.
    if (me && MainHand(me) == g_sword) E::WriteMainPlayerMainHandActor(me, nullptr);
    if (me) ClearWeaponLook(me);
    g_sword = nullptr;
    g_swordIdx = -1;
    UE_LOGI("link_sword: the sword pries (the prying crowbar has it until its end)");
}
SG::Verdict OnPryEndPre(const SG::Call& c) {
    if (!g_pryCrowbar || c.object != g_pryCrowbar) return SG::Verdict::Run;
    g_inPryEnd = true;
    g_crowbarsBefore = R::FindObjectsByClass(kCrowbarClass);
    return SG::Verdict::Run;
}
void OnPryEndPost(const SG::Call& c) {
    if (!g_inPryEnd || c.object != g_pryCrowbar) return;
    g_inPryEnd = false;
    // The crowbar the end spawned (given back, dropped or flung off the pried thing) was the sword: it goes.
    int gone = 0;
    for (void* a : R::FindObjectsByClass(kCrowbarClass)) {
        if (std::find(g_crowbarsBefore.begin(), g_crowbarsBefore.end(), a) != g_crowbarsBefore.end()) continue;
        if (R::IsLive(a) && E::DestroyActor(a)) ++gone;
    }
    g_crowbarsBefore.clear();
    g_pryCrowbar = nullptr;
    g_pryIdx = -1;
    g_redraw = true;
    UE_LOGI("link_sword: the pry ended -- %d crowbar(s) it left removed, the sword comes back", gone);
}

void InstallWatches() {
    if (g_installed) return;
    if (!g_watched[0]) g_watched[0] = SG::WatchName(kRowInsert, kTagInsert, &OnInsertPre, nullptr);
    if (!g_watched[1]) g_watched[1] = SG::WatchName(kRowDrop, kTagDrop, &OnDropPre, nullptr);
    if (!g_watched[2]) g_watched[2] = SG::WatchName(kRowThrow, kTagThrow, &OnThrowPre, nullptr);
    if (!g_watched[3]) g_watched[3] = SG::WatchName(kRowPlace, kTagPlace, &OnPlacePre, nullptr);
    if (!g_watched[4]) g_watched[4] = SG::WatchName(kRowPrecDrop, kTagPrecDrop, &OnPlacePre, nullptr);
    if (!g_watched[5]) g_watched[5] = SG::WatchName(kRowAddFree, kTagAddFree, &OnAddFreePre, nullptr);
    if (!g_watched[6]) g_watched[6] = SG::WatchName(kRowAttack, kTagAttack, &OnAttackPre, &OnAttackPost);
    if (!g_watched[7]) g_watched[7] = SG::WatchName(kRowPryBegin, kTagPryBegin, &OnPryBeginPre, &OnPryBeginPost);
    if (!g_watched[8]) g_watched[8] = SG::WatchName(kRowPryEnd, kTagPryEnd, &OnPryEndPre, &OnPryEndPost);
    g_installed = std::all_of(std::begin(g_watched), std::end(g_watched), [](bool b) { return b; });
    if (g_installed) UE_LOGI("link_sword: watches installed");
}

// --- draw / put away -------------------------------------------------------------------------------------------------

// The game's own hold of a crowbar entry that lives in no hotbar slot: the current hand item goes back to its slot as
// on any hotbar switch, and the crowbar's hand actor, weapon row and montage come up.
bool HandIsSelectedSlotItem(void* me, void* hand);   // below

bool Draw(void* me, bool sound) {
    if (SwordInHand(me)) return true;
    // Never swap out something the game cannot put back: a carried prop, or a hand item that is not the selected
    // slot's own (Kam 12-11: R-held suitcase, B, a hotbar click, and the suitcase was gone).
    E::MainPlayerGrabState gs{};
    if (E::ReadMainPlayerGrabState(me, gs) && (gs.grabbingActor || (gs.mainHand && !HandIsSelectedSlotItem(me, gs.mainHand)))) {
        coop::hero_voice::PlayEventPick(HV::OcError, 0);
        coop::chat_feed::Push(std::string(gs.grabbingActor ? "Let go of what you're carrying before drawing the Master Sword"
                                                           : "Put away what's in your hand before drawing the Master Sword"),
                              coop::chat_feed::Keep::Transient);
        UE_LOGI("link_sword: no draw -- the hand is busy (carry %p, hand %p)", gs.grabbingActor, gs.mainHand);
        return false;
    }
    namespace II = ue_wrap::inventory_item;
    if (!II::Resolve()) { UE_LOGW("link_sword: no draw -- the inventory entry layout is not resolved yet"); return false; }
    void* fn = R::FindDispatchFunctionCached(R::ClassOf(me), L"better_holdItem_mainhand");
    if (!fn) { UE_LOGW("link_sword: no draw -- better_holdItem_mainhand not found"); return false; }
    ue_wrap::ParamFrame f(fn);
    const int32_t off = f.valid() ? f.ParamOffset(L"data") : -1;
    if (off < 0 || off + II::Stride() > f.FrameSize()) { UE_LOGW("link_sword: no draw -- the hold's frame is not as expected"); return false; }
    II::Item it;
    it.classPath = kCrowbarPath;
    it.xform = {0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 1.f, 1.f};
    it.name = L"crowbar";   // list_weapons["crowbar"] and list_props["crowbar"]: the crowbar's swing, all of it
    it.key = L"linksword_" + std::to_wstring(++g_keySeq);
    it.amount = 1;
    if (!II::Write(static_cast<uint8_t*>(f.data()) + off, it)) { UE_LOGW("link_sword: no draw -- the entry did not write"); return false; }
    if (!ue_wrap::Call(me, f)) { UE_LOGW("link_sword: no draw -- better_holdItem_mainhand did not dispatch"); return false; }
    void* hand = MainHand(me);
    if (!hand || R::ClassNameOf(hand) != kCrowbarClass) {
        UE_LOGW("link_sword: no draw -- the hand holds %ls, not the crowbar", hand ? R::ClassNameOf(hand).c_str() : L"nothing");
        return false;
    }
    // Its end must never take an item out of the selected slot (holdActorDestroy_main): it is in none.
    CallPlayer(me, L"unbindHoldingActorDestroy_main");
    ue_wrap::prop::WritePropName(hand, ue_wrap::fname_utils::StringToFName(kSwordPropName));
    g_sword = hand;
    g_swordIdx = R::InternalIndexOf(hand);
    g_pawn = me;
    LookOn(ue_wrap::prop::GetStaticMesh(hand));
    LookOn(WeaponComp(me));
    if (sound) coop::hero_voice::PlayEvent(HV::SwDraw);
    UE_LOGI("link_sword: the Master Sword is drawn (crowbar %p)", hand);
    return true;
}

// Back on his back: the game's own put-back with its insert refused (the gate), then the selected slot comes back to
// the hand as a hotbar key brings it.
void PutAway(void* me, bool sound, bool reselect, const char* why) {
    if (!g_sword) return;
    if (me && SwordInHand(me)) {
        CallPlayer(me, L"destroyAndPutBackMainHandItem");
        if (MainHand(me) == g_sword && SwordLive()) E::DestroyActor(g_sword);   // the put-back did not run: by hand
    } else if (SwordLive()) {
        E::DestroyActor(g_sword);   // not in this hand any more (a new pawn): it goes all the same
    }
    if (me) ClearWeaponLook(me);
    g_sword = nullptr;
    g_swordIdx = -1;
    if (sound) coop::hero_voice::PlayEvent(HV::SwSheathe);
    if (reselect && me) {
        // ui_fli_inventory.setHotbarSelectedIndex(the selected slot): what a hotbar key does.
        static R::InstanceOffset sGm{L"gamemode"}, sUi{L"ui_fli_inventory"}, sSel{L"hotbarSelectedSlot"};
        const int32_t og = sGm.Of(me);
        void* gm = og < 0 ? nullptr : *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(me) + og);
        const int32_t ou = gm && R::IsLive(gm) ? sUi.Of(gm) : -1;
        void* ui = ou < 0 ? nullptr : *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(gm) + ou);
        const int32_t os = ui && R::IsLive(ui) ? sSel.Of(ui) : -1;
        void* sel = os < 0 ? nullptr : R::FindDispatchFunctionCached(R::ClassOf(ui), L"setHotbarSelectedIndex");
        if (sel) {
            ue_wrap::ParamFrame f(sel);
            const int32_t idx = *reinterpret_cast<const int32_t*>(static_cast<const uint8_t*>(ui) + os);
            if (f.valid() && f.Set<int32_t>(L"select", idx)) ue_wrap::Call(ui, f);
        }
    }
    UE_LOGI("link_sword: the Master Sword is put away (%s)", why);
}

// --- the back sheath and a peer's drawn sword: static meshes attached to each Link body -------------------------

struct CachedMesh { const wchar_t* path; void* obj = nullptr; int32_t idx = -1; bool warned = false; int64_t missAt = 0; };
CachedMesh g_full{kSheathFullPath}, g_empty{kSheathEmptyPath}, g_handSword{kHandSwordPath}, g_ootHand{kOotHandPath};
CachedMesh g_hiltHidden{kHiltHiddenPath};   // a material, loaded the same way

void* MeshOf(CachedMesh& m) {
    if (m.obj && R::IsLiveByIndex(m.obj, m.idx)) return m.obj;
    const int64_t now = NowMs();
    if (m.missAt != 0 && now - m.missAt < kMeshRetryMs) return nullptr;   // a miss: tried again later (SwordMesh)
    m.obj = ue_wrap::asset_load::LoadObjectByPath(m.path);
    m.missAt = m.obj ? 0 : now;
    m.idx = m.obj ? R::InternalIndexOf(m.obj) : -1;
    if (!m.obj && !m.warned) { m.warned = true; UE_LOGW("link_sword: %ls did not load (link_sword.pak missing?)", m.path); }
    return m.obj;
}

struct Part { void* comp = nullptr; int32_t idx = -1; int shown = -1; };
struct Rig {
    void* owner = nullptr; int32_t ownerIdx = -1;   // the body's actor (the own pawn or a puppet)
    void* body = nullptr; int32_t bodyIdx = -1;     // its mesh_playerVisible
    Part full, empty, hand;
    Part ootHand;              // (c) OoT's left hand + sword
    int64_t failAt = 0;
    bool handLogged = false;   // the hand sword's placement is logged once per draw
    bool holding = false;      // (c) the stance montage is wanted on this puppet
    int band = -1;             // the stance take playing: 0 standing, 1 walk, 2 run; -1 none (play it again)
    int64_t bandAt = 0, slashUntil = 0;
    int wantBand = 0;          // the band the movement asks for (the slash takes it too)
    ue_wrap::FVector lastPos{}; // the puppet's position last tick, for its real speed
    int64_t posAt = 0;
    float speed = 0.f;         // smoothed ground speed, cm/s
    int64_t logAt = 0;         // the once-a-second montage position line
    int hiltDrawn = -1;        // LINK-HILT: the drawn state the hilt slot was last set for (-1: not yet)
    int64_t hiltAt = 0;
};
Rig g_rigs[coop::players::kMaxPeers + 1];   // by peer slot; [kMaxPeers] is the own body
void* g_hiddenMirror[coop::players::kMaxPeers] = {};

bool PartLive(const Part& p) { return p.comp && R::IsLiveByIndex(p.comp, p.idx); }

void* BodyOf(void* owner) {
    static R::InstanceOffset sBody{L"mesh_playerVisible"};
    const int32_t o = owner ? sBody.Of(owner) : -1;
    void* c = o < 0 ? nullptr : *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(owner) + o);
    return c && R::IsLive(c) ? c : nullptr;
}

// A StaticMeshComponent on `owner`, attached to `body`'s `bone` with its location and rotation snapped to the bone
// and its world scale kept (the skeleton's root carries x100; the meshes are authored in cm in the bone's frame), as
// goku_quirks makes the Goku arms. Null (logged) when any step fails.
void* MakePart(void* owner, void* body, const wchar_t* bone, void* mesh, uint8_t rule) {
    static void *s_add = nullptr, *s_fin = nullptr, *s_att = nullptr, *s_smCls = nullptr;
    if (!s_add || !s_fin)
        if (void* ac = R::FindClass(L"Actor")) {
            s_add = R::FindFunction(ac, L"AddComponentByClass");
            s_fin = R::FindFunction(ac, L"FinishAddComponent");
        }
    if (!s_att) if (void* sc = R::FindClass(L"SceneComponent")) s_att = R::FindFunction(sc, L"K2_AttachToComponent");
    if (!s_smCls) s_smCls = R::FindClass(L"StaticMeshComponent");
    if (!s_add || !s_fin || !s_att || !s_smCls || !mesh) return nullptr;
    ue_wrap::FTransform rel{};
    ue_wrap::ParamFrame add(s_add);
    if (!add.valid() || !add.Set<void*>(L"Class", s_smCls)) return nullptr;
    add.Set<bool>(L"bManualAttachment", true);
    add.SetRaw(L"RelativeTransform", &rel, sizeof(rel));
    add.Set<bool>(L"bDeferredFinish", true);
    if (!ue_wrap::Call(owner, add)) return nullptr;
    void* comp = add.Get<void*>(L"ReturnValue");
    if (!comp || !R::IsLive(comp)) return nullptr;
    ue_wrap::ParamFrame fin(s_fin);
    fin.Set<void*>(L"Component", comp);
    fin.Set<bool>(L"bManualAttachment", true);
    fin.SetRaw(L"RelativeTransform", &rel, sizeof(rel));
    ue_wrap::Call(owner, fin);
    E::SetStaticMesh(comp, mesh);
    const R::FName sock = bone ? ue_wrap::fname_utils::StringToFName(bone) : R::FName{};
    ue_wrap::ParamFrame att(s_att);
    att.Set<void*>(L"Parent", body);
    att.SetRaw(L"SocketName", &sock, sizeof(sock));
    att.Set<uint8_t>(L"LocationRule", rule);   // 2 SnapToTarget: in the body's own frame; 1 KeepWorld: placed per tick
    att.Set<uint8_t>(L"RotationRule", rule);
    att.Set<uint8_t>(L"ScaleRule", rule);
    att.Set<bool>(L"bWeldSimulatedBodies", false);
    const bool attached = ue_wrap::Call(comp, att) && att.Get<bool>(L"ReturnValue");
    if (!attached) {
        UE_LOGW("link_sword: an attachment did not attach to %ls -- removed", bone ? bone : L"the body");
        E::DestroyComponent(comp, owner);
        return nullptr;
    }
    return comp;
}

void DropPart(Part& p, void* owner, bool ownerLive) {
    if (PartLive(p) && ownerLive) E::DestroyComponent(p.comp, owner);
    p = Part{};
}

void StopHold(Rig& r);   // (c) below: the stance montage off the body

void DropRig(Rig& r) {
    StopHold(r);
    const bool live = r.owner && R::IsLiveByIndex(r.owner, r.ownerIdx);
    DropPart(r.full, r.owner, live);
    DropPart(r.empty, r.owner, live);
    DropPart(r.hand, r.owner, live);
    DropPart(r.ootHand, r.owner, live);
    r.owner = r.body = nullptr;
    r.ownerIdx = r.bodyIdx = -1;
}

void ShowPart(Part& p, bool on) {
    if (!PartLive(p) || p.shown == (on ? 1 : 0)) return;
    if (E::SetComponentVisible(p.comp, on, false)) p.shown = on ? 1 : 0;
}

bool EnsurePart(Part& p, const Rig& r, uint8_t rule, CachedMesh& m) {
    if (PartLive(p)) return true;
    p = Part{};
    void* c = MakePart(r.owner, r.body, nullptr, MeshOf(m), rule);
    if (!c) return false;
    p.comp = c;
    p.idx = R::InternalIndexOf(c);
    return true;
}

using V3 = ue_wrap::FVector;
V3 Sub(V3 a, V3 b) { return {a.X - b.X, a.Y - b.Y, a.Z - b.Z}; }
V3 Add(V3 a, V3 b) { return {a.X + b.X, a.Y + b.Y, a.Z + b.Z}; }
V3 Mul(V3 a, float k) { return {a.X * k, a.Y * k, a.Z * k}; }
float Dot(V3 a, V3 b) { return a.X * b.X + a.Y * b.Y + a.Z * b.Z; }
V3 Cross(V3 a, V3 b) { return {a.Y * b.Z - a.Z * b.Y, a.Z * b.X - a.X * b.Z, a.X * b.Y - a.Y * b.X}; }
bool Norm(V3& a) { const float l = std::sqrt(Dot(a, a)); if (l < 1e-4f) return false; a = Mul(a, 1.f / l); return true; }

// The fist's two points on one skeletal mesh: false unless both bones read and lie a hand's width apart (Kam's 12-11
// test: mesh_playerVisible gave hand_R and finger_3_1_R 0.1 cm apart, so its bones are not the posed ones).
bool FistOn(void* mesh, V3& hand, V3& mid) {
    if (!mesh || !R::IsLive(mesh)) return false;
    if (!E::GetBoneWorldLocationByName(mesh, L"hand_R", hand) || !E::GetBoneWorldLocationByName(mesh, L"finger_3_1_R", mid))
        return false;
    const V3 d = Sub(mid, hand);
    const float len = std::sqrt(Dot(d, d));
    return len > 2.f && len < 40.f;
}

// The peer's drawn sword in the puppet's right fist: grip in the palm, blade forward (the actor's forward with the
// hand's own direction taken out), the guard across the fist, world scale 1. With no posed fist to read, the sword
// stands blade-forward level at hand_R. World-placed each tick.
bool PlaceHandSword(Rig& r, bool logIt) {
    static void *s_fwd = nullptr, *s_rot = nullptr, *s_set = nullptr, *s_scale = nullptr, *s_kml = nullptr;
    if (!s_fwd) if (void* c = R::FindClass(L"Actor")) s_fwd = R::FindFunction(c, L"GetActorForwardVector");
    if (!s_set || !s_scale) if (void* c = R::FindClass(L"SceneComponent")) {
        s_set = R::FindFunction(c, L"K2_SetWorldLocationAndRotation");
        s_scale = R::FindFunction(c, L"SetWorldScale3D");
    }
    if (!s_rot) if (void* c = R::FindClass(L"KismetMathLibrary")) s_rot = R::FindFunction(c, L"MakeRotFromXZ");
    if (!s_kml) s_kml = R::FindClassDefaultObject(L"KismetMathLibrary");
    if (!s_fwd || !s_set || !s_rot || !s_kml || !PartLive(r.hand)) return false;
    ue_wrap::ParamFrame ff(s_fwd);
    if (!ue_wrap::Call(r.owner, ff)) return false;
    V3 fwd = ff.Get<V3>(L"ReturnValue");
    if (!Norm(fwd)) return false;
    void* skel = ue_wrap::puppet::GetSkeletalMeshComponent(r.owner);
    V3 hand{}, mid{};
    const char* src = "puppet mesh";
    bool fist = FistOn(skel, hand, mid);
    if (!fist) { src = "mesh_playerVisible"; fist = FistOn(r.body, hand, mid); }
    V3 a{}, blade = fwd, grip{};
    if (fist) {
        a = Sub(mid, hand);
        Norm(a);
        blade = Sub(fwd, Mul(a, Dot(fwd, a)));
        if (!Norm(blade)) blade = fwd;
        grip = Add(hand, Mul(Sub(mid, hand), 0.6f));
    } else {
        src = "no posed fist (blade level forward at hand_R)";
        blade.Z = 0.f;
        if (!Norm(blade)) return false;
        if (!E::GetBoneWorldLocationByName(skel ? skel : r.body, L"hand_R", grip)) return false;
        a = V3{0.f, 0.f, -1.f};
    }
    V3 width = Cross(a, blade);
    if (!Norm(width)) { width = Cross(V3{0.f, 0.f, 1.f}, blade); if (!Norm(width)) return false; }
    ue_wrap::ParamFrame rf(s_rot);
    rf.Set<V3>(L"X", width);
    rf.Set<V3>(L"Z", blade);
    if (!ue_wrap::Call(s_kml, rf)) return false;
    const ue_wrap::FRotator rot = rf.Get<ue_wrap::FRotator>(L"ReturnValue");
    if (s_scale) {
        ue_wrap::ParamFrame sf(s_scale);
        sf.Set<V3>(L"NewScale", V3{1.f, 1.f, 1.f});
        ue_wrap::Call(r.hand.comp, sf);
    }
    ue_wrap::ParamFrame sf(s_set);
    sf.Set<V3>(L"NewLocation", grip);
    sf.Set<ue_wrap::FRotator>(L"NewRotation", rot);
    sf.Set<bool>(L"bSweep", false);
    sf.Set<bool>(L"bTeleport", true);
    if (!ue_wrap::Call(r.hand.comp, sf)) return false;
    if (logIt) {
        const V3 tip = Add(grip, Mul(blade, 82.6f)), butt = Sub(grip, Mul(blade, 19.2f));
        const V3 d = Sub(mid, hand);
        UE_LOGI("link_sword: peer hand sword placed from %s: grip (%.0f %.0f %.0f) tip (%.0f %.0f %.0f) pommel (%.0f %.0f %.0f) "
                "length 102 cm at scale 1, blade dir (%.2f %.2f %.2f), actor fwd (%.2f %.2f %.2f), hand->finger %.1f cm",
                src, grip.X, grip.Y, grip.Z, tip.X, tip.Y, tip.Z, butt.X, butt.Y, butt.Z, blade.X, blade.Y, blade.Z,
                fwd.X, fwd.Y, fwd.Z, std::sqrt(Dot(d, d)));
        LogBounds(r.hand.comp, "peer hand sword");
    }
    return true;
}

// --- (c) OoT's hold on a peer's puppet ---------------------------------------------------------------------------

void* g_holdMontage = nullptr;
int32_t g_holdIdx = -1;
ue_wrap::GcPin g_holdPin;     // loaded by path: nothing in the game references it
int64_t g_holdTriedAt = 0;
bool g_holdTried = false, g_holdLogged = false, g_holdMissLogged = false;

void* HoldMontage(int64_t now) {
    if (g_holdMontage && R::IsLiveByIndex(g_holdMontage, g_holdIdx)) return g_holdMontage;
    g_holdMontage = nullptr;
    if (g_holdTried && now - g_holdTriedAt < kHoldRetryMs) return nullptr;
    g_holdTried = true;
    g_holdTriedAt = now;
    void* m = ue_wrap::asset_load::LoadObjectByPath(kHoldMontagePath);
    if (m && R::ClassNameOf(m) == L"AnimMontage") {
        g_holdPin.Pin(m);
        g_holdMontage = m;
        g_holdIdx = R::InternalIndexOf(m);
        if (!g_holdLogged) { g_holdLogged = true; UE_LOGI("link_sword: link_hold_tp loaded (%p) -- peers' drawn swords use OoT's hold", m); }
        return m;
    }
    if (!g_holdMissLogged) {
        g_holdMissLogged = true;
        UE_LOGW("link_sword: link_hold_tp not loaded (older link_sword.pak?) -- peers' drawn swords stay in the right fist");
    }
    return nullptr;
}

// The puppet's posed body: of its two skeletal meshes (mesh_playerVisible and the native ACharacter::Mesh slot, both run
// the montage) the one whose hand_L reads a forearm's length from forearm_L and away from the component's own origin
// (GetSocketLocation falls back to the component for a bone it cannot read). Kam's 12-11 test: the finger-span check
// on mesh_playerVisible never passed (round 4 read hand->finger 0.1 cm), so the hand never showed. `why` says what
// each candidate read, for the log.
void* PosedBody(void* owner, std::string& why) {
    void* cands[2] = {ue_wrap::puppet::GetSkeletalMeshComponent(owner), ue_wrap::puppet::GetNativeBodyMeshComponent(owner)};
    const char* names[2] = {"mesh_playerVisible", "native Mesh"};
    void* pick = nullptr;
    char buf[256];
    for (int i = 0; i < 2; ++i) {
        void* c = cands[i];
        if (!c || !R::IsLive(c) || (i == 1 && c == cands[0])) continue;
        V3 h{}, f{}, o = E::GetComponentLocation(c);
        const bool ok = E::GetBoneWorldLocationByName(c, L"hand_L", h) && E::GetBoneWorldLocationByName(c, L"forearm_L", f);
        const V3 d1 = Sub(h, f), d2 = Sub(h, o);
        const float arm = std::sqrt(Dot(d1, d1)), off = std::sqrt(Dot(d2, d2));
        std::snprintf(buf, sizeof(buf), "%s %p: hand_L (%.0f %.0f %.0f) forearm->hand %.1f cm, hand->comp %.1f cm; ", names[i], c,
                      h.X, h.Y, h.Z, arm, off);
        why += buf;
        if (!pick && ok && arm > 10.f && arm < 80.f && off > 5.f) pick = c;
    }
    return pick;
}

// SceneComponent::GetSocketRotation for a bone (one dispatch).
bool BoneRot(void* comp, const wchar_t* bone, ue_wrap::FRotator& out) {
    static void* s_fn = nullptr;
    static R::FName s_name{};
    static bool s_named = false;
    if (!s_fn) if (void* c = R::FindClass(L"SceneComponent")) s_fn = R::FindFunction(c, L"GetSocketRotation");
    if (!s_named) { s_name = ue_wrap::fname_utils::StringToFName(bone); s_named = s_name.ComparisonIndex != 0; }
    if (!s_fn || !s_named || !comp) return false;
    ue_wrap::ParamFrame f(s_fn);
    if (!f.valid()) return false;
    f.SetRaw(L"InSocketName", &s_name, sizeof(s_name));
    if (!ue_wrap::Call(comp, f)) return false;
    out = f.Get<ue_wrap::FRotator>(L"ReturnValue");
    return true;
}

// OoT's hand + sword in the puppet's left hand: SM_LinkHandSword is authored in hand_L's own bone frame (build_hold.py,
// round 7), so it takes the bone's world location and rotation as they are, world scale 1. Only hand_L is called
// (the bone passed to BoneRot is cached by name).
bool PlaceOotHand(Rig& r, bool logIt, int64_t now) {
    static void *s_set = nullptr, *s_scale = nullptr;
    static int64_t s_failLogAt = 0;
    if (!s_set || !s_scale) if (void* c = R::FindClass(L"SceneComponent")) {
        s_set = R::FindFunction(c, L"K2_SetWorldLocationAndRotation");
        s_scale = R::FindFunction(c, L"SetWorldScale3D");
    }
    if (!s_set || !PartLive(r.ootHand)) return false;
    std::string why;
    void* body = PosedBody(r.owner, why);
    V3 o{};
    ue_wrap::FRotator rot{};
    if (!body || !E::GetBoneWorldLocationByName(body, L"hand_L", o) || !BoneRot(body, L"hand_L", rot)) {
        if (now - s_failLogAt > 5000) {
            s_failLogAt = now;
            UE_LOGW("link_sword: peer OoT hand sword NOT placed (no posed hand_L): %s", why.c_str());
        }
        ShowPart(r.ootHand, false);
        return false;
    }
    ShowPart(r.ootHand, true);
    if (s_scale) {
        ue_wrap::ParamFrame sf(s_scale);
        sf.Set<V3>(L"NewScale", V3{1.f, 1.f, 1.f});
        ue_wrap::Call(r.ootHand.comp, sf);
    }
    ue_wrap::ParamFrame sf(s_set);
    sf.Set<V3>(L"NewLocation", o);
    sf.Set<ue_wrap::FRotator>(L"NewRotation", rot);
    sf.Set<bool>(L"bSweep", false);
    sf.Set<bool>(L"bTeleport", true);
    if (!ue_wrap::Call(r.ootHand.comp, sf)) return false;
    if (logIt) {
        UE_LOGI("link_sword: peer OoT hand sword placed at hand_L (%.0f %.0f %.0f) rot (P %.0f Y %.0f R %.0f); %s", o.X, o.Y, o.Z,
                rot.Pitch, rot.Yaw, rot.Roll, why.c_str());
        LogBounds(r.ootHand.comp, "peer OoT hand sword");
    }
    return true;
}

void StopHold(Rig& r) {
    if (r.holding && g_holdMontage && r.owner && R::IsLiveByIndex(r.owner, r.ownerIdx))
        coop::puppet_punch::StopTake(r.owner, g_holdMontage, 0.25f);
    r.holding = false;
    r.band = -1;
    r.slashUntil = 0;
    r.posAt = 0;
    r.speed = 0.f;
}

// The puppet's real ground speed from its own position (Kam 12-11: "walks in place" -- the streamed CMC velocity kept a
// walk take on a puppet standing still), smoothed; the band has hysteresis so a stop or a start switches once.
int MovedBand(Rig& r, int64_t now) {
    V3 p{};
    if (!E::TryGetActorLocation(r.owner, p)) return r.band < 0 ? 0 : r.band;
    if (r.posAt > 0 && now > r.posAt) {
        const V3 d = Sub(p, r.lastPos);
        const float dt = static_cast<float>(now - r.posAt) / 1000.f;
        const float v = std::sqrt(d.X * d.X + d.Y * d.Y) / dt;
        const float a = (std::min)(1.f, dt / 0.15f);   // ~150 ms smoothing
        r.speed += (v - r.speed) * a;
    }
    r.lastPos = p;
    r.posAt = now;
    int band = r.band < 0 ? 0 : r.band;
    if (band == 0 && r.speed > kWalkOnCms) band = 1;
    else if (band >= 1 && r.speed < kWalkOffCms) band = 0;
    if (band >= 1) band = r.speed > (band == 2 ? kRunOffCms : kRunOnCms) ? 2 : 1;
    return band;
}

// Round 8 (Kam: "walks in place", "glides when walking (Animation frozen)"): ready and slash are local-space ADDITIVE
// takes (OoT's upper body as a delta on Kel's idle frame, zero on the legs), so the game's own AnimBP locomotion drives
// the legs under them -- no walk/run takes, no speed bands. The stance loops ("ready" -> "ready"); after a slash (no
// next section) it is played again. Once a second while drawn the log says where the montage is (it must advance).
void TickHold(Rig& r, void* montage, bool drawn, int64_t now) {
    if (!drawn || !montage) { StopHold(r); return; }
    r.holding = true;
    MovedBand(r, now);   // the puppet's real speed, for the log
    static const wchar_t* const kTakes[2] = {L"ready", L"slash"};
    float pos = -1.f;
    const int at = coop::puppet_punch::TakeAt(r.owner, montage, kTakes, 2, pos);
    if (now - r.logAt >= 1000) {
        r.logAt = now;
        UE_LOGI("link_sword: OoT hold on puppet %p: %ls at %.2f s, moving %.0f cm/s", r.owner,
                at == 0 ? L"ready" : at == 1 ? L"slash" : L"(not playing)", pos, r.speed);
    }
    if (now < r.slashUntil && at == 1) return;
    if (at == 0) return;
    if (r.band >= 0 && now - r.bandAt < kBandCheckMs) return;   // a play that did not take: not every tick
    r.bandAt = now;
    const bool ok = coop::puppet_punch::PlayTake(r.owner, montage, L"ready", 0);
    static int s_logs = 0;
    if (s_logs < 8) { ++s_logs; UE_LOGI("link_sword: OoT stance on puppet %p -> %s", r.owner, ok ? "playing" : "refused"); }
    r.band = 0;
}

// LINK-HILT: the baked hilt (skin slot 1) hidden on both body meshes while drawn, the skin's atlas back on sheathe.
// Checked on a drawn edge and every kHiltCheckMs; a write only when the slot is not what the state wants.
void TickHilt(Rig& r, void* owner, bool drawn, const std::string& skin, int64_t now) {
    if (r.hiltDrawn == (drawn ? 1 : 0) && now - r.hiltAt < kHiltCheckMs) return;
    const bool edge = r.hiltDrawn != (drawn ? 1 : 0);
    r.hiltDrawn = drawn ? 1 : 0;
    r.hiltAt = now;
    void* hidden = MeshOf(g_hiltHidden);
    if (!hidden) return;   // link_sword.pak without it: warned once by MeshOf
    namespace Pup = ue_wrap::puppet;
    void* comps[2] = { Pup::GetMeshPlayerVisibleComponent(owner), Pup::GetNativeBodyMeshComponent(owner) };
    int slots = 0, wrote = 0;
    for (void* comp : comps) {
        void* cur = comp ? E::GetComponentMaterial(comp, kHiltSlot) : nullptr;
        if (!cur) continue;   // no slot 1: an older one-slot Link skin pak
        ++slots;
        if (drawn) {
            if (cur != hidden && E::SetComponentMaterial(comp, kHiltSlot, hidden)) ++wrote;
        } else if (cur == hidden) {
            // As ApplySkinToBody makes it: the mesh's own inst_kel4_body, then a MID of it with the skin's atlas.
            E::SetComponentMaterial(comp, kHiltSlot, nullptr);
            void* mid = E::CreateDynamicMaterialInstance(comp, kHiltSlot);
            void* tex = coop::client_model::GetSkinTexture(skin);
            if (mid && tex && E::SetTextureParameterValue(mid, L"tex", tex)) ++wrote;
            else UE_LOGW("link_sword: hilt slot on %p restored without the skin atlas (mid %p, tex %p)", comp, mid, tex);
        }
    }
    if (edge || wrote)
        UE_LOGI("link_sword: back-sheath hilt %s on %p (%d/%d body meshes have the hilt slot, %d written)",
                drawn ? "hidden" : "shown", owner, slots, 2, wrote);
}

// One body: nothing unless it is a Link; else the sheath that matches the sword, and (a peer's) the sword in hand.
void TickRig(Rig& r, void* owner, bool link, bool drawn, bool handSword, const std::string& skin, int64_t now) {
    void* body = link && owner && R::IsLive(owner) ? BodyOf(owner) : nullptr;
    if (!body) { if (r.owner) DropRig(r); return; }
    if (owner != r.owner || body != r.body || !R::IsLiveByIndex(r.body, r.bodyIdx)) {
        DropRig(r);
        r.owner = owner; r.ownerIdx = R::InternalIndexOf(owner);
        r.body = body; r.bodyIdx = R::InternalIndexOf(body);
        r.failAt = 0;
        r.hiltDrawn = -1;   // a new body: its hilt slot is checked at once
    }
    TickHilt(r, owner, drawn, skin, now);
    const bool needSheaths = kAttachedSheaths && (!PartLive(r.full) || !PartLive(r.empty));
    void* hold = handSword ? HoldMontage(now) : nullptr;
    const bool oot = hold && MeshOf(g_ootHand);
    Part& handPart = oot ? r.ootHand : r.hand;
    if (needSheaths || (handSword && !PartLive(handPart))) {
        if (r.failAt && now - r.failAt < kRigRetryMs) return;
        bool ok = true;
        if (kAttachedSheaths) {
            ok = EnsurePart(r.full, r, 2, g_full) && EnsurePart(r.empty, r, 2, g_empty);
            if (ok) { LogBounds(r.full.comp, "back sheath full"); LogBounds(r.empty.comp, "back sheath empty"); }
        }
        if (handSword) ok = EnsurePart(handPart, r, 1, oot ? g_ootHand : g_handSword) && ok;
        r.failAt = ok ? 0 : now;
    }
    ShowPart(r.full, !drawn);
    ShowPart(r.empty, drawn);
    ShowPart(r.hand, handSword && !oot);
    if (!(handSword && oot)) ShowPart(r.ootHand, false);   // PlaceOotHand shows it once it has a posed hand
    if (handSword) {
        const bool first = !r.handLogged;
        if (oot ? PlaceOotHand(r, first, now) : PlaceHandSword(r, first)) r.handLogged = true;
    } else {
        r.handLogged = false;
    }
    TickHold(r, oot ? hold : nullptr, handSword, now);
}

void TickRigs(void* me, bool localLink, int64_t now) {
    const uint8_t local = coop::players::Registry::Get().LocalPeerId();
    for (int s = 0; s < coop::players::kMaxPeers; ++s) {
        void* actor = nullptr;
        bool link = false, drawn = false;
        if (s != local) {
            coop::RemotePlayer* p = coop::players::Registry::Get().Puppet(static_cast<uint8_t>(s));
            actor = p ? p->GetActor() : nullptr;
            link = actor && IsLinkSkin(coop::player_handshake::SkinForSlot(s));
            void* m = coop::hand_item::MirrorActorForSlot(static_cast<uint8_t>(s));
            drawn = m && R::IsLive(m) && ue_wrap::prop::GetPropNameString(m) == kSwordPropName;
            // The lane's mirror sits where the peer's first-person hand is, not in the puppet's hand: hidden, and
            // the puppet's own hand carries the sword.
            if (drawn && g_hiddenMirror[s] != m && E::SetActorHiddenInGame(m, true)) g_hiddenMirror[s] = m;
            if (!drawn && g_hiddenMirror[s]) {   // the same mirror now shows another item: shown again
                if (m == g_hiddenMirror[s] && R::IsLive(m)) E::SetActorHiddenInGame(m, false);
                g_hiddenMirror[s] = nullptr;
            }
        }
        TickRig(g_rigs[s], actor, link, drawn, drawn, link ? coop::player_handshake::SkinForSlot(s) : std::string(), now);
    }
    TickRig(g_rigs[coop::players::kMaxPeers], me, localLink, g_sword != nullptr || g_pryCrowbar != nullptr, false,
            localLink ? coop::local_body::LocalSkinName() : std::string(), now);
}

// --- what the hand holds before a draw (Kam 12-11: a carried suitcase was lost) ----------------------------------

void* ReadPtr(void* obj, R::InstanceOffset& off) {
    const int32_t o = obj ? off.Of(obj) : -1;
    void* p = o < 0 ? nullptr : *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(obj) + o);
    return p && R::IsLive(p) ? p : nullptr;
}

void* InventoryUi(void* me) {
    static R::InstanceOffset sGm{L"gamemode"}, sUi{L"ui_fli_inventory"};
    return ReadPtr(ReadPtr(me, sGm), sUi);
}

// Whether `hand` is the hand actor of the selected hotbar slot's own entry (same save key): the game's put-back then
// writes it back to that slot, as any hotbar switch does. Anything else (a prop taken into the hand from the world,
// or an unreadable layout) is not safe to swap out.
bool HandIsSelectedSlotItem(void* me, void* hand) {
    namespace II = ue_wrap::inventory_item;
    void* ui = InventoryUi(me);
    static R::InstanceOffset sSel{L"hotbarSelectedSlot"}, sInv{L"playerInventoryComponent"}, sArr{L"slotArray_A"};
    void* inv = ReadPtr(ui, sInv);
    const int32_t os = ui ? sSel.Of(ui) : -1;
    const int32_t oa = inv ? sArr.Of(inv) : -1;
    if (os < 0 || oa < 0 || !II::Resolve() || II::Stride() <= 0) return false;
    const int32_t sel = *reinterpret_cast<const int32_t*>(static_cast<const uint8_t*>(ui) + os);
    const uint8_t* arr = static_cast<const uint8_t*>(inv) + oa;
    const uint8_t* data = *reinterpret_cast<uint8_t* const*>(arr);
    const int32_t num = *reinterpret_cast<const int32_t*>(arr + sizeof(void*));
    if (!data || sel < 0 || sel >= num) return false;
    II::Item it;
    if (!II::Read(data + static_cast<size_t>(sel) * II::Stride(), it) || II::IsEmpty(it) || it.key.empty()) return false;
    return it.key == ue_wrap::prop::GetKeyString(hand);
}

}  // namespace

void Tick() {
    InstallWatches();
    const int64_t now = NowMs();
    const bool link = IsLinkSkin(coop::local_body::LocalSkinName());
    g_isLink.store(link, std::memory_order_release);
    void* me = LocalMe();
    if (link != g_wasLink) {   // the hero swap edge (polled, as link_ocarina does)
        g_wasLink = link;
        if (!link) {
            PutAway(me, false, true, "hero swapped");
            g_pryCrowbar = nullptr;
            g_redraw = false;
        }
        UE_LOGI("link_sword: the locked sword slot %s", link ? "is shown (Link)" : "is gone");
    }
    int presses = 0;
    {
        std::lock_guard<std::mutex> lk(g_keyMu);
        presses = g_keyPresses;
        g_keyPresses = 0;
    }
    if (g_sword && (!me || me != g_pawn)) {   // a new pawn (death, a respawn): the old one's sword is gone
        PutAway(me, false, false, "new pawn");
    }
    if (g_sword && me && !SwordInHand(me)) {
        // The game emptied the hand (a hotbar key, the wheel, a ragdoll, the ATV, sleep): it is back on his back.
        if (SwordLive() && MainHand(me) != g_sword) E::DestroyActor(g_sword);
        else if (MainHand(me) == g_sword) E::WriteMainPlayerMainHandActor(me, nullptr);   // destroyed under the field
        ClearWeaponLook(me);
        g_sword = nullptr;
        g_swordIdx = -1;
        coop::hero_voice::PlayEvent(HV::SwSheathe);
        UE_LOGI("link_sword: the Master Sword is put away (the game emptied the hand)");
    }
    if (g_pryCrowbar && (!R::IsLiveByIndex(g_pryCrowbar, g_pryIdx) || now - g_pryAt > kPryTimeoutMs)) {
        g_pryCrowbar = nullptr;   // the prying crowbar went without its end: the sword comes back all the same
        g_inPryEnd = false;
        g_redraw = true;
    }
    if (link && me) {
        for (int i = 0; i < presses; ++i) {
            if (g_pryCrowbar) break;   // mid-pry: the prying crowbar has it
            if (g_sword) PutAway(me, true, true, "B");
            else Draw(me, true);
        }
        if (g_redraw && !g_pryCrowbar) {
            g_redraw = false;
            Draw(me, true);
        }
        if (SwordInHand(me)) {   // the crowbar's init re-picks its mesh by its lives: kept on the sword
            LookOn(ue_wrap::prop::GetStaticMesh(g_sword));
            LookOn(WeaponComp(me));
        }
    } else {
        g_redraw = false;
    }
    TickRigs(me, link, now);
    PublishHud();
}

bool OnKey(unsigned msg, uintptr_t wParam, intptr_t lParam) {
    if (msg != WM_KEYDOWN || wParam != kSlotKey || !g_isLink.load(std::memory_order_acquire)) return false;
    if (!coop::input::input_owner::MayTakeKey(static_cast<unsigned>(wParam))) return false;   // the console or chat
    if ((lParam & (1 << 30)) == 0) {   // a held key's repeats are swallowed, not counted
        std::lock_guard<std::mutex> lk(g_keyMu);
        if (g_keyPresses < 4) ++g_keyPresses;
    }
    return true;
}

void OnPeerSwing(uint8_t slot) {
    if (slot >= coop::players::kMaxPeers) return;
    Rig& r = g_rigs[slot];
    if (!r.holding || !r.owner || !R::IsLiveByIndex(r.owner, r.ownerIdx) || !g_holdMontage) return;
    if (!coop::puppet_punch::PlayTake(r.owner, g_holdMontage, L"slash", 0)) return;
    r.slashUntil = NowMs() + kSlashMs;
    r.band = -1;   // the stance comes back when the slash is over
    static int s_logs = 0;
    if (s_logs < 4) { ++s_logs; UE_LOGI("link_sword: OoT slash on slot %u's puppet %p", static_cast<unsigned>(slot), r.owner); }
}

Hud GetHud() {
    std::lock_guard<std::mutex> lk(g_hudMu);
    return g_hud;
}

}  // namespace coop::link_sword
