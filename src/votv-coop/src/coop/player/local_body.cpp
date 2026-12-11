// coop/player/local_body.cpp -- see coop/player/local_body.h.

#include "coop/player/local_body.h"

#include "coop/comms/chat_feed.h"
#include "coop/player/client_model.h"
#include "coop/player/hero_voice.h"
#include "coop/player/players_registry.h"
#include "coop/player/skin_registry.h"
#include "coop/session/player_handshake.h"
#include "coop/config/config.h"
#include "l10n/l10n.h"
#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/hot_path_guard.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/actors/puppet.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/engine/engine_bones.h"
#include "ue_wrap/engine/engine_playerragdoll.h"

#include <atomic>
#include <chrono>
#include <mutex>

namespace coop::local_body {

namespace {

namespace Pup = ue_wrap::puppet;
namespace R = ue_wrap::reflection;
namespace E = ue_wrap::engine;
using clock = std::chrono::steady_clock;

std::atomic<coop::net::Session*> g_session{nullptr};

// Game-thread-owned state (boot-thread SetInitialSkin runs before the pump
// ticks -- the SetLocalNickname discipline). The UI reads via the mutex copy.
std::string g_skin;             // the DESIRED local skin
std::string g_appliedSkin;      // what's applied to the current pawn generation
bool        g_applied = false;
void*       g_pawn = nullptr;   // current pawn generation
int32_t     g_pawnIdx = -1;
void*       g_native = nullptr; // pristine kel mesh of this generation (pre-swap)
int32_t     g_nativeIdx = -1;
clock::time_point g_lastConverge{};
// The choice we have already warned about, so the warning is one per CHOICE and not
// one per tick for as long as a pak stays missing.
std::string g_lastUnwearable;
// The choice the verdict below belongs to, so a NEW choice is judged afresh.
std::string g_wearVerdictFor;
coop::client_model::Wearable g_wearVerdict = coop::client_model::Wearable::Unknown;

// The hero family the last deliberate pick added to hero_intros_said (empty: that pick added none), so a host
// refusal of that pick (a lost race) can take the mark back and the speech is heard on the next real pick.
std::string g_introAddedFamily;

std::mutex  g_uiMutex;          // guards g_skinUi only
std::string g_skinUi;

void SetSkinInternal(const std::string& name) {
    g_skin = name;
    std::lock_guard<std::mutex> lk(g_uiMutex);
    g_skinUi = name;
}

// THE LOCAL PLAYER'S OWN HEAD, hidden on this screen only. A pak skin's hair and face sit in front of
// the first-person camera; hiding the `head` bone on the LOCAL pawn's body slots clears the view, and
// other players' puppets of this player are other actors and keep the head. Judged per slot on the
// mesh that is actually there: the stock body, the builtin kerfur skins and a game re-dress keep
// their heads. Which slots: ini [player] own_head_hide (bit 1 = ACharacter::Mesh, bit 2 =
// mesh_playerVisible).
constexpr const wchar_t* kOwnHeadBone = L"head";
constexpr int kHeadMaxFails = 5;   // failed passes in a row on one mesh before giving up on it
int   g_headFails = 0;
void* g_headFailMesh = nullptr;    // the mesh the failures were counted on (compared, never read)
void* g_headHiddenMesh = nullptr;  // the pak mesh the head was last hidden on (compared, never read)

long OwnHeadSlots() {
    static const long slots = coop::config::ResolveInt(coop::config_registry::rows::own_head_hide);
    return slots;
}

void ResetOwnHeadState() {  // a new pawn generation
    g_headFails = 0;
    g_headFailMesh = nullptr;
    g_headHiddenMesh = nullptr;
}

// Before a mesh swap: show the head by name while the OLD mesh is still on the component, so no
// hidden bone index is carried onto a mesh whose `head` sits elsewhere. ReconcileOwnHead hides it
// again in the same tick when the body ends up in a pak mesh.
void ShowOwnHeadBeforeSwap(void* local) {
    if (OwnHeadSlots() == 0) return;
    void* comps[2] = { Pup::GetNativeBodyMeshComponent(local),
                       Pup::GetMeshPlayerVisibleComponent(local) };
    for (void* comp : comps) {
        if (comp && E::IsBoneHiddenByName(comp, kOwnHeadBone))
            E::SetBoneHiddenByName(comp, kOwnHeadBone, false);
    }
}

void ReconcileOwnHead(void* local) {
    const long slots = OwnHeadSlots();
    if (slots == 0) return;
    const bool pak = !coop::client_model::IsNativeSkin(g_appliedSkin) &&
                     !coop::skins::BuiltinSkinPath(g_appliedSkin);
    void* expected = pak ? coop::client_model::GetSkinMesh(g_appliedSkin) : nullptr;
    void* comps[2] = { Pup::GetNativeBodyMeshComponent(local),
                       Pup::GetMeshPlayerVisibleComponent(local) };
    const long bits[2] = { 1, 2 };
    const bool capped = g_headFailMesh && g_headFails >= kHeadMaxFails;
    int changed = 0;
    bool anyWant = false, failed = false, skipped = false;
    void* wornPak = nullptr;
    void* failMesh = nullptr;
    for (int i = 0; i < 2; ++i) {
        void* comp = comps[i];
        if (!comp) continue;
        void* cur = Pup::GetComponentSkeletalMeshAsset(comp);
        // The expected pak mesh, or (a deferred apply) the pak mesh the head was last hidden on.
        const bool want = pak && (slots & bits[i]) != 0 && cur &&
                          ((expected && cur == expected) ||
                           (g_headHiddenMesh && cur == g_headHiddenMesh));
        if (want) { anyWant = true; wornPak = cur; }
        if (want && capped && cur == g_headFailMesh) { skipped = true; continue; }
        if (E::IsBoneHiddenByName(comp, kOwnHeadBone) == want) continue;
        E::SetBoneHiddenByName(comp, kOwnHeadBone, want);
        if (E::IsBoneHiddenByName(comp, kOwnHeadBone) == want) ++changed;
        else if (want) { failed = true; failMesh = cur; }
    }
    if (failed) {
        if (g_headFailMesh != failMesh) { g_headFailMesh = failMesh; g_headFails = 0; }
        if (++g_headFails == kHeadMaxFails)
            UE_LOGW("local_body: own head would not hide on skin '%s' after %d tries (no '%ls' bone, "
                    "or the engine call failed) -- left visible on this body",
                    g_appliedSkin.c_str(), kHeadMaxFails, kOwnHeadBone);
    } else if (anyWant && !skipped) {
        g_headFails = 0;
        g_headFailMesh = nullptr;
    }
    if (!anyWant) g_headHiddenMesh = nullptr;
    else if (!failed && !skipped) g_headHiddenMesh = wornPak;
    if (changed > 0)
        UE_LOGI("local_body: own head visibility changed on %d body slot(s) (skin '%s', mode %ld)",
                changed, g_appliedSkin.c_str(), slots);
}

// THE LOCAL RAGDOLL WEARS THE SKIN. C or a faint spawns the game's own playerRagdoll_C, whose mesh is the plushie
// (a white blob under a hero skin). Once per ragdoll actor, dress it in the local visible body; the stock body is
// left to the game. One try each: a refusal keeps the plushie and is logged by the engine layer.
void*   g_ragDressed = nullptr;   // the ragdoll actor already handled (compared, never read)
int32_t g_ragDressedIdx = -1;

void DressLocalRagdoll(void* local) {
    void* rag = E::GetLocalRagdollActor(local);
    if (!rag) { g_ragDressed = nullptr; g_ragDressedIdx = -1; return; }
    if (rag == g_ragDressed && R::IsLiveByIndex(rag, g_ragDressedIdx)) return;
    g_ragDressed = rag;
    g_ragDressedIdx = R::InternalIndexOf(rag);
    if (coop::client_model::IsNativeSkin(g_appliedSkin)) return;
    if (E::DressRagdollBody(rag, Pup::GetMeshPlayerVisibleComponent(local)))
        UE_LOGI("local_body: local ragdoll dressed in skin '%s'", g_appliedSkin.c_str());
}

}  // namespace

void SetInitialSkin(const std::string& name) {
    // A MALFORMED ini value falls back to the STOCK BODY. The retired `kDefaultSkinName`
    // named a PAK skin, so on an install not carrying it the "default" was one more name
    // that cannot load. `dr_kel` ships with the game and always resolves.
    SetSkinInternal(coop::skins::IsValidSkinName(name) ? name
                                                       : std::string(coop::skins::kNativeSkinName));
}

const std::string& LocalSkinName() { return g_skin; }

std::string LocalSkinNameCopy() {
    std::lock_guard<std::mutex> lk(g_uiMutex);
    return g_skinUi;
}

void* NativeBodyMesh() {
    if (g_native && R::IsLiveByIndex(g_native, g_nativeIdx)) return g_native;
    return nullptr;
}

void RequestSkin(const std::string& name, bool persist) {
    if (!coop::skins::IsValidSkinName(name)) {
        UE_LOGW("local_body: RequestSkin('%s') rejected (invalid name)", name.c_str());
        return;
    }
    ue_wrap::game_thread::Post([name, persist] {
        // RESOLVE BEFORE COMMITTING, and the order is the point. A name we cannot load here
        // is usually one no peer can load either: the skin list offers the stem of every
        // .pak under LogicMods, so another mod's pak is offered as a skin and is a skin
        // nowhere. Persisting and announcing first would send that name out, every peer
        // would fail the same load and fall back to the native body, while this machine
        // kept the skin it was already wearing -- because the apply failed, nothing
        // overwrote it -- so the player would see themselves in one skin and everyone else
        // would see them in another, permanently. A value we have just proven we cannot
        // honour must not be persisted, must not be announced, and must not replace the one
        // that works.
        // THE SAME PREDICATE THE APPLY ENFORCES: asking for the mesh alone is weaker, since a
        // pak with a mesh but no atlas passes here and then fails to apply on the next tick.
        // Refused only on a DEFINITE No: `Unknown` means the resolver declined to ask inside
        // its retry window, and refusing a legitimate pick on a throttle would be a worse
        // failure than letting the apply heal it.
        if (coop::client_model::CanWearSkin(name) == coop::client_model::Wearable::No) {
            UE_LOGW("local_body: skin '%s' cannot be worn on this machine -- keeping '%s'; "
                    "not persisted and not announced", name.c_str(), g_skin.c_str());
            char line[256];
            if (l10n::Fmt(line, sizeof(line),
                          l10n::T("Skin '%s' is not installed here -- keeping your current one"),
                          name.c_str()) >= 0)
                coop::chat_feed::Push(std::string(line), coop::chat_feed::Keep::Transient);
            return;
        }
        // ONE OF EACH HERO PER SERVER (Kam 12-10). Refused before anything is persisted or announced, the
        // same reason as above: the host would refuse it anyway, and our own body would wear a hero nobody
        // else sees on us. The player who IS that hero passes (its own slot is excluded), so Goku's Super
        // Saiyan change still lands. The host's refusal (player_handshake_prefs) is the backstop for a race.
        const uint8_t selfSlot = coop::players::Registry::Get().LocalPeerId();
        if (const int holder = coop::player_handshake::HeroHolderSlot(name, selfSlot); holder >= 0) {
            const std::string nick = coop::chat_feed::ToUtf8(
                coop::player_handshake::NicknameForSlot(static_cast<uint8_t>(holder)));
            UE_LOGI("local_body: skin '%s' is a hero slot %d already wears -- keeping '%s'", name.c_str(),
                    holder, g_skin.c_str());
            char line[256];
            if (l10n::Fmt(line, sizeof(line), l10n::T("%1$s already plays that hero -- one of each per server"),
                          nick.c_str()) >= 0)
                coop::chat_feed::Push(std::string(line), coop::chat_feed::Keep::Transient);
            return;
        }
        const std::string prevFamily = coop::skins::HeroFamily(g_skin);
        // Persist only what resolved. (File IO from the game thread is what the ordering
        // costs; it is one ini write per deliberate skin change, not a hot path.) A passing
        // form (persist=false) is worn and announced but never written, so a crash or quit
        // mid-form does not start the next session in it.
        if (persist) coop::config::WriteIniValue(coop::config_registry::rows::player_skin, name.c_str());
        SetSkinInternal(name);
        g_applied = false;  // Tick re-applies to the local pawn (also un-latches a pak-missing skip)
        g_headFails = 0;    // a new pick is judged afresh (g_headHiddenMesh is kept for a deferred apply)
        g_headFailMesh = nullptr;
        UE_LOGI("local_body: skin -> '%s' (%s; applying to local body + announcing)", name.c_str(),
                persist ? "persisted" : "not persisted");
        if (coop::net::Session* s = g_session.load(std::memory_order_acquire))
            coop::player_handshake::AnnounceLocalSkin(*s, name);
        // Transient: this player's own UI confirmation. The line other peers see about
        // this change ("<nick> changed skin to X", player_handshake_prefs) IS History.
        char line[256];
        if (l10n::Fmt(line, sizeof(line), l10n::T("Skin: %s"), name.c_str()) >= 0)
            coop::chat_feed::Push(std::string(line), coop::chat_feed::Keep::Transient);
        // A hero picked for the first time on this install says hello to everyone (Kam 12-10: Goku's speech).
        // Only a deliberate pick that CHANGES hero: Goku's Super Saiyan form and its undo stay the same hero.
        // The flag is written only once the clip is actually on disk, so a speech still being recorded is
        // heard the first time after it lands.
        // Only in a running, connected session: alone (or between servers) nobody hears it, so it is not spent.
        const std::string family = coop::skins::HeroFamily(name);
        if (persist) g_introAddedFamily.clear();
        coop::net::Session* live = g_session.load(std::memory_order_acquire);
        const bool connected = live && live->running() && live->connected();
        if (persist && connected && !family.empty() && family != prevFamily) {
            std::string said = coop::config::ResolveString(coop::config_registry::rows::hero_intros_said);
            const std::string token = "," + family + ",";
            if (("," + said + ",").find(token) == std::string::npos && coop::hero_voice::PlayIntro()) {
                said = said.empty() ? family : said + "," + family;
                coop::config::SetValue(coop::config_registry::rows::hero_intros_said, said.c_str());
                g_introAddedFamily = family;
                UE_LOGI("local_body: first pick of hero '%s' -- intro played and remembered", family.c_str());
            }
        }
    });
}

void ApplyHostCorrection(const std::string& name, const std::string& refused) {
    UE_ASSERT_GAME_THREAD("local_body::ApplyHostCorrection");
    if (!coop::skins::IsValidSkinName(name)) return;
    if (g_skin != refused) {
        UE_LOGI("local_body: host refused hero skin '%s', but the choice is already '%s' -- ignored",
                refused.c_str(), g_skin.c_str());
        return;
    }
    // The refused hero's intro is not this player's to give here: it stops, and if this pick is what marked it
    // said, the mark is taken back so the next real pick of that hero says it.
    coop::hero_voice::StopIntro();
    const std::string refusedFamily = coop::skins::HeroFamily(refused);
    if (!refusedFamily.empty() && refusedFamily == g_introAddedFamily) {
        const std::string said = coop::config::ResolveString(coop::config_registry::rows::hero_intros_said);
        std::string kept;
        size_t from = 0;
        while (from <= said.size()) {
            const size_t comma = said.find(',', from);
            const std::string item = said.substr(from, comma == std::string::npos ? std::string::npos : comma - from);
            if (!item.empty() && item != refusedFamily) kept = kept.empty() ? item : kept + "," + item;
            if (comma == std::string::npos) break;
            from = comma + 1;
        }
        coop::config::SetValue(coop::config_registry::rows::hero_intros_said, kept.c_str());
        UE_LOGI("local_body: hero '%s' intro un-marked (the host refused that pick)", refusedFamily.c_str());
    }
    g_introAddedFamily.clear();
    // Not persisted: the saved choice stays the player's for the next server, where the hero may be free.
    SetSkinInternal(name);
    g_applied = false;
    g_headFails = 0;
    g_headFailMesh = nullptr;
    UE_LOGI("local_body: host refused hero skin '%s' (another player has it) -- wearing '%s'", refused.c_str(),
            name.c_str());
    char line[256];
    if (l10n::Fmt(line, sizeof(line),
                  l10n::T("%1$s is a hero another player already has -- you are wearing %2$s"),
                  refused.c_str(), name.c_str()) >= 0)
        coop::chat_feed::Push(std::string(line), coop::chat_feed::Keep::Transient);
}

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
}

void Tick() {
    UE_ASSERT_GAME_THREAD("local_body::Tick");
    // A FEW PER TICK, because this is the only game-thread pass the skin picker has and
    // the picker draws off-thread. Self-limiting: each entry is asked once per scan.
    coop::skins::ResolvePending(2);
    void* local = coop::players::Registry::Get().Local();
    if (!local) {
        g_pawn = nullptr;  // level transition/menu: next pawn is a fresh generation
        return;
    }
    if (local != g_pawn || !R::IsLiveByIndex(g_pawn, g_pawnIdx)) {
        // New pawn generation (first world, level change, respawn): re-capture the
        // pristine kel mesh BEFORE any swap and re-apply the desired skin.
        g_pawn = local;
        g_pawnIdx = R::InternalIndexOf(local);
        g_native = nullptr;
        g_nativeIdx = -1;
        g_applied = false;
        ResetOwnHeadState();
    }
    if (!g_native) {
        void* mesh = Pup::GetMeshPlayerVisibleAsset(local);
        if (!mesh) return;  // save-load hasn't dressed the player yet -- wait
        g_native = mesh;
        g_nativeIdx = R::InternalIndexOf(mesh);
        UE_LOGI("local_body: native kel mesh captured (%p) for pawn %p", g_native, g_pawn);
    }
    if (g_applied) DressLocalRagdoll(local);

    // THE CHOICE AND THE WORN BODY ARE TWO VALUES. `g_skin` is what the player CHOSE: it is
    // persisted, announced and restored from the ini, and nothing local may overwrite it.
    // What this body can actually put on is DERIVED every tick from whether the choice
    // resolves here. Writing a fallback back into `g_skin` would turn a local, momentary
    // observation into a global, permanent verdict: a texture that had not finished loading
    // in the join window, a deferral the resolver expects a retry to heal, would destroy the
    // player's saved skin and take it off every peer that COULD render it.
    //
    // Only a DEFINITE `No` degrades the body. `Unknown` means the resolver declined to ask
    // inside its retry window, so we keep trying the real choice and let the apply heal.
    // THE VERDICT IS STICKY PER CHOICE, and `Unknown` never overturns one. The resolver
    // refuses to re-probe inside a 5 s window, so a plain per-tick read alternates
    // No -> Unknown -> No forever, and the worn body flip-flops between the stock body and a
    // doomed re-apply every five seconds, warning the player each time. A decision this
    // expensive to reach is kept until the CHOICE changes or the asset turns up.
    if (g_wearVerdictFor != g_skin) {
        g_wearVerdictFor = g_skin;
        g_wearVerdict = coop::client_model::Wearable::Unknown;
    }
    if (const auto w = coop::client_model::CanWearSkin(g_skin);
        w != coop::client_model::Wearable::Unknown) {
        g_wearVerdict = w;
    }
    const bool cannotWear = g_wearVerdict == coop::client_model::Wearable::No;
    const std::string worn = cannotWear ? std::string(coop::skins::kNativeSkinName) : g_skin;
    if (cannotWear && g_lastUnwearable != g_skin) {
        // ONCE PER CHOICE, not per tick: this is reached every tick while a chosen pak is
        // missing, and the peers are told nothing because the CHOICE still stands -- one that
        // owns the pak renders it correctly, which is the graceful degrade this lane promises
        // on screen ("Peers WITHOUT that pak see the default kel body instead").
        g_lastUnwearable = g_skin;
        UE_LOGW("local_body: skin '%s' cannot be worn here -- wearing the stock body; the "
                "CHOICE is kept (install the pak that carries it under "
                "Content/Paks/LogicMods -- any subfolder; the four scientists live in "
                "scientists.pak)", g_skin.c_str());
        // NO CHAT LINE HERE, and the distinction is who ACTED. `RequestSkin` says something
        // because the player just clicked a skin and deserves to know their click was
        // refused. This path is reached with the player doing NOTHING -- an ini value whose
        // pak is not installed -- and there is nothing for them to do about it at that
        // moment. Narrating it puts a sentence about another mod's pak in front of someone
        // who never chose it as a skin.
        // The log line above is for us; the picker refusing the pick is for them.
    }
    if (!cannotWear) g_lastUnwearable.clear();

    if (!g_applied || g_appliedSkin != worn) {
        // LATCHED EITHER WAY. A failure here is transient by construction (the mesh resolved
        // and its atlas has not, or a component was momentarily unwritable), and the 1 Hz
        // converge below is what retries it. Leaving it unlatched re-entered this block at
        // pump rate -- ~500 ProcessEvent dispatches a second, plus a flushed error line per
        // component per tick when the cause was an unresolved mesh setter.
        ShowOwnHeadBeforeSwap(local);
        coop::client_model::ApplySkinToBody(local, worn, g_native);
        g_applied = true;
        g_appliedSkin = worn;
        g_lastConverge = clock::now();
        ReconcileOwnHead(local);
        return;
    }

    // 1 Hz convergence: detect a game-side re-dress (save-load, sleep, ragdoll
    // recovery...) that silently reverted the visible mesh. Re-apply + LOG the
    // event so the exact seam can be hooked once we know it exists.
    const auto now = clock::now();
    if (now - g_lastConverge < std::chrono::seconds(1)) return;
    g_lastConverge = now;
    ReconcileOwnHead(local);
    void* expected = coop::client_model::IsNativeSkin(g_appliedSkin)
                         ? g_native
                         : coop::client_model::GetSkinMesh(g_appliedSkin);
    if (!expected) return;
    void* comp = Pup::GetMeshPlayerVisibleComponent(local);
    void* cur = comp ? Pup::GetComponentSkeletalMeshAsset(comp) : nullptr;
    if (cur && cur != expected) {
        UE_LOGW("local_body: game re-dressed the local body (mesh %p != expected %p) -- "
                "re-applying skin '%s' (tell the devs WHAT you did just before this line)",
                cur, expected, g_appliedSkin.c_str());
        g_applied = false;
    }
}

}  // namespace coop::local_body
