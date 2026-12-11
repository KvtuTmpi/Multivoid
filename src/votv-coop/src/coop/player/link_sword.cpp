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
#include "coop/player/hand_item.h"
#include "coop/player/hero_voice.h"
#include "coop/player/local_body.h"
#include "coop/player/players_registry.h"
#include "coop/player/skin_registry.h"
#include "ue_wrap/actors/inventory_item.h"
#include "ue_wrap/actors/prop.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/fname_utils.h"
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
constexpr const wchar_t* kSwordMeshPath = L"/Game/Mods/VOTVCoop/link_sword/SM_MasterSword.SM_MasterSword";
constexpr const wchar_t* kSwordMeshName = L"SM_MasterSword";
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

void* SwordMesh() {
    if (g_mesh && R::IsLive(g_mesh)) return g_mesh;
    g_mesh = ue_wrap::asset_load::LoadObjectByPath(kSwordMeshPath);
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

// The sword's look on a static-mesh component: its mesh, with every slot back to the mesh's own materials (a prop's
// component can carry the crowbar's material as an override).
void LookOn(void* comp) {
    void* mesh = SwordMesh();
    if (!comp || !mesh || ShownMesh(comp) == mesh) return;
    if (!E::SetStaticMesh(comp, mesh)) return;
    for (int i = 0; i < 4; ++i) E::SetComponentMaterial(comp, i, nullptr);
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
bool Draw(void* me, bool sound) {
    if (SwordInHand(me)) return true;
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

// The remote Links' swords: each peer's mirror of a hand actor named link_master_sword shows the sword.
void TickMirrors() {
    const uint8_t local = coop::players::Registry::Get().LocalPeerId();
    for (int s = 0; s < coop::players::kMaxPeers; ++s) {
        if (s == local) continue;
        void* m = coop::hand_item::MirrorActorForSlot(static_cast<uint8_t>(s));
        if (!m || !R::IsLive(m)) continue;
        if (ue_wrap::prop::GetPropNameString(m) != kSwordPropName) continue;
        LookOn(ue_wrap::prop::GetStaticMesh(m));
    }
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
    TickMirrors();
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

Hud GetHud() {
    std::lock_guard<std::mutex> lk(g_hudMu);
    return g_hud;
}

}  // namespace coop::link_sword
