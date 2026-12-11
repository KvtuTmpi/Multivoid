// coop/items/radio_item.cpp -- see coop/items/radio_item.h.

#include "coop/items/radio_item.h"

#include "coop/items/radio_walkie.h"
#include "coop/player/players_registry.h"

#include "ue_wrap/actors/prop.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/gc_pin.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_component.h"
#include "ue_wrap/world/world_singleton.h"
#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/ftext_utils.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/engine/data_table.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace coop::radio_item {
namespace {

namespace R  = ue_wrap::reflection;
namespace DT = ue_wrap::data_table;
namespace TX = ue_wrap::ftext_utils;

constexpr const wchar_t* kKey = L"walkie";
constexpr int32_t kPrice = 90;   // Kam: about a flashlight; the Electronics tab runs $20 to $1200
// The cooked walkie mesh, once the pack carries it; until then the music radio's own mesh stands in.
constexpr const wchar_t* kMeshPath = L"/Game/Mods/VOTVCoop/walkie/walkie.walkie";
// Its icon (256x256, the game's own icon look: alpha 0 on the item, as the renderer's captures are), in the same pack.
constexpr const wchar_t* kIconPath = L"/Game/Mods/VOTVCoop/walkie/icon_walkie.icon_walkie";
constexpr const wchar_t* kDisplayName = L"Walkie Talkie";
constexpr const wchar_t* kDescription =
    L"A hand-held radio. Hold left click to talk, double tap to lock the mic open, right click for power. Set it "
    L"down and hold E to change channel. Runs on batteries.";

bool g_done = false;
bool g_storeIn = false, g_propsIn = false;
int g_tries = 0;

const uint8_t* FindRow(void* table, const wchar_t* key) {
    std::vector<DT::RowRef> rows;
    if (!DT::Rows(table, rows, "radio_item")) return nullptr;
    for (const auto& r : rows)
        if (R::NameEquals(r.key, key)) return r.row;
    return nullptr;
}

int32_t Field(void* rowStruct, const wchar_t* prefix) { return R::FindPropertyOffsetByPrefix(rowStruct, prefix); }

// The shop row: a copy of the batteries' (the Electronics tab) that delivers the internet radio's class under the
// prop name "walkie", at its own price, with its own minted tab text so no FText is shared with the original.
bool AddStoreRow(const R::FName& key) {
    void* table = R::FindObject(L"list_store", L"DataTable");
    if (!table) return false;
    void* rs = DT::RowStruct(table);
    const uint8_t* batts = FindRow(table, L"batts");
    const uint8_t* radio = FindRow(table, L"radio_o");
    const int32_t size = R::StructSize(rs);
    const int32_t oPrice = Field(rs, L"price_"), oObject = Field(rs, L"object_"), oAsProp = Field(rs, L"asProp_"),
                  oSub = Field(rs, L"subcategory_"), oSize = Field(rs, L"size_");
    if (!batts || !radio || size <= 0 || size > 512 || oPrice < 0 || oObject < 0 || oAsProp < 0 || oSub < 0 ||
        oSize < 0) {
        UE_LOGW("radio_item: list_store row shape not as expected -- no walkie in the shop");
        return false;
    }
    std::vector<uint8_t> row(batts, batts + size);
    *reinterpret_cast<int32_t*>(&row[oPrice]) = kPrice;
    std::memcpy(&row[oObject], radio + oObject, sizeof(void*));
    *reinterpret_cast<R::FName*>(&row[oAsProp]) = key;
    *reinterpret_cast<int32_t*>(&row[oSize]) = 1;
    if (!TX::MintFText(L"Electronics", &row[oSub])) return false;
    return DT::AddRow(table, key, row.data(), size, "radio_item");
}

// The props row: a copy of the internet radio's (its class, its handling) with the walkie's mesh, name and text. The
// craft tags are a heap array in the original, so the copy starts with an empty one rather than share it.
bool AddPropsRow(const R::FName& key) {
    void* table = R::FindObject(L"list_props", L"DataTable");
    if (!table) return false;
    void* rs = DT::RowStruct(table);
    const uint8_t* radio = FindRow(table, L"radio_o");
    const int32_t size = R::StructSize(rs);
    const int32_t oMesh = Field(rs, L"mesh_"), oName = Field(rs, L"displayName_"), oDesc = Field(rs, L"description_"),
                  oCraft = Field(rs, L"craftTag_");
    if (!radio || size <= 0 || size > 512 || oMesh < 0 || oName < 0 || oDesc < 0) {
        UE_LOGW("radio_item: list_props row shape not as expected -- no walkie item");
        return false;
    }
    std::vector<uint8_t> row(radio, radio + size);
    if (void* mesh = ue_wrap::asset_load::LoadObjectByPath(kMeshPath)) {
        std::memcpy(&row[oMesh], &mesh, sizeof(void*));
        UE_LOGI("radio_item: the walkie mesh is in the pack -- using it");
    } else {
        UE_LOGI("radio_item: no walkie mesh in the pack yet -- the music radio's mesh stands in");
    }
    if (oCraft >= 0) std::memset(&row[oCraft], 0, 16);
    // The row's own name goes onto the spawned prop (the music radio's row leaves the class default, "radio_n"),
    // which is how a walkie is told from a music radio on every peer and in the save.
    const int32_t oParse = Field(rs, L"parseNameToObject_");
    if (oParse >= 0) row[oParse] = 1;
    if (!TX::MintFText(kDisplayName, &row[oName])) return false;
    if (!TX::MintFText(kDescription, &row[oDesc])) return false;
    if (ue_wrap::asset_load::LoadObjectByPath(kIconPath)) UE_LOGI("radio_item: the walkie icon is in the pack");
    else UE_LOGW("radio_item: no walkie icon in the pack -- the music radio's icon will stand in");
    return DT::AddRow(table, key, row.data(), size, "radio_item");
}

// The icon. Neither table row carries one: the shop slot (uicomp_shopslot_C construct) finds its name in the gamemode's
// propRenderer (propProcessor_C) `names` and draws `totex` at that index, and the hotbar and inventory ask the same
// renderer's "get item icon name", which reads `propsnames` -> `totex` and `objectDispNames_d`. The renderer builds those
// lists from list_props once, as the world starts, before this row is in -- so "walkie" is in none of them, Array_Find
// gives -1, the texture is null, and the slot shows the material's placeholder doll. Once the renderer has finished, the
// walkie is appended to each of its parallel lists (and the game instance's texs_GAMEINST, which the next world's
// renderer copies `totex` from), so every list keeps one index per prop.
struct Arr { uint8_t* data; int32_t num, max; };

Arr* ArrAt(void* obj, int32_t off) {
    if (!obj || off < 0) return nullptr;
    auto* a = reinterpret_cast<Arr*>(static_cast<uint8_t*>(obj) + off);
    if (a->num < 0 || a->num > a->max || a->max > 100000 || (a->num > 0 && !a->data)) return nullptr;
    return a;
}

// One element onto an engine TArray, growing it from the engine's heap as the walkie's option list does.
bool Append(Arr* a, const void* elem, size_t size) {
    if (!a) return false;
    if (a->num >= a->max) {
        const int32_t grown = a->num + 16;
        auto* nd = static_cast<uint8_t*>(R::EngineAlloc(static_cast<size_t>(grown) * size, 0));
        if (!nd) return false;
        if (a->data && a->num > 0) std::memcpy(nd, a->data, static_cast<size_t>(a->num) * size);
        if (a->data) R::EngineFree(a->data);
        a->data = nd;
        a->max = grown;
    }
    std::memcpy(a->data + static_cast<size_t>(a->num) * size, elem, size);
    ++a->num;
    return true;
}

int32_t IndexOfName(const Arr* a, const wchar_t* name) {
    for (int32_t i = 0; a && i < a->num; ++i)
        if (R::NameEquals(*reinterpret_cast<const R::FName*>(a->data + static_cast<size_t>(i) * sizeof(R::FName)), name))
            return i;
    return -1;
}

void* g_iconDoneFor = nullptr;   // the renderer the walkie's icon was last put into (one per world)

void PatchIcon() {
    static int s_wait = 0;
    if (++s_wait < 120) return;   // ~1 s between looks
    s_wait = 0;
    void* gm = ue_wrap::world_singleton::Gamemode();
    const int32_t oRen = gm ? R::FindPropertyOffset(R::ClassOf(gm), L"propRenderer") : -1;
    void* ren = oRen >= 0 ? *reinterpret_cast<void**>(static_cast<uint8_t*>(gm) + oRen) : nullptr;
    if (!ren || ren == g_iconDoneFor || !R::IsLive(ren)) return;
    void* rc = R::ClassOf(ren);
    Arr* propsNames = ArrAt(ren, R::FindPropertyOffset(rc, L"propsnames"));
    Arr* names = ArrAt(ren, R::FindPropertyOffset(rc, L"names"));
    Arr* totex = ArrAt(ren, R::FindPropertyOffset(rc, L"totex"));
    if (!propsNames || !names || !totex) return;
    const int32_t n = propsNames->num;
    const int32_t have = IndexOfName(propsNames, kKey);
    // A later world in the same run: the row is in the table from the start, so the walkie is the last name, and the
    // textures copied from texs_GAMEINST are one short only if that list could not take the icon last time.
    const bool shortByWalkie = have == n - 1 && totex->num == n - 1;
    if (n <= 0 || names->num != n || (totex->num != n && !shortByWalkie)) return;   // the renderer is not done yet
    // The stand-in, should the pack not carry the icon: the music radio's own (never null).
    void* icon = ue_wrap::asset_load::LoadObjectByPath(kIconPath);
    // Rooted once: the renderer's and the game instance's lists are the icon's only holders, and a pack texture loaded
    // by path is otherwise collected at the next level change (the client's skin textures were, 12-11).
    static ue_wrap::GcPin s_iconPin;
    static void* s_pinned = nullptr;
    if (icon && icon != s_pinned && s_iconPin.Pin(icon)) s_pinned = icon;
    if (!icon) {
        const int32_t r = IndexOfName(propsNames, L"radio_o");
        if (r >= 0) icon = *reinterpret_cast<void**>(totex->data + static_cast<size_t>(r) * sizeof(void*));
    }
    if (!icon) {
        static int s_misses = 0;
        if (s_misses == 0) UE_LOGW("radio_item: no walkie icon and no radio icon -- the walkie keeps the placeholder");
        if (++s_misses >= 10) g_iconDoneFor = ren;   // stop asking this world after ~10 s
        return;
    }
    g_iconDoneFor = ren;
    if (shortByWalkie) {
        const bool ok = Append(totex, &icon, sizeof icon);
        UE_LOGI("radio_item: walkie icon appended to a texture list one short (index %d, ok=%d)", have, ok ? 1 : 0);
        return;
    }
    if (have >= 0) {   // the row was in before the renderer read the table: it drew (or was handed) the walkie's own
        void** slot = reinterpret_cast<void**>(totex->data + static_cast<size_t>(have) * sizeof(void*));
        void* const was = *slot;
        if (IndexOfName(names, kKey) == have && (!was || !R::IsLive(was))) *slot = icon;
        // The inventory grid draws the icon inside itemIconBounds[index] (uicomp_fli_item_c.upd). A renderer that took its
        // textures from texs_GAMEINST did not draw the walkie, so its bounds can be one short or empty, and the grid then
        // shows an empty box (Kam 12-11: blank walkie boxes in the airdrop's inventory). Give it the music radio's.
        const char* boundsSaid = "absent";
        if (Arr* bounds = ArrAt(ren, R::FindPropertyOffset(rc, L"itemiconbounds"))) {
            float radioAnchors[4] = {0.f, 0.f, 1.f, 1.f};
            const int32_t r = IndexOfName(propsNames, L"radio_o");
            if (r >= 0 && r < bounds->num) std::memcpy(radioAnchors, bounds->data + static_cast<size_t>(r) * 16, 16);
            if (radioAnchors[2] <= radioAnchors[0] || radioAnchors[3] <= radioAnchors[1]) {
                radioAnchors[0] = radioAnchors[1] = 0.f;
                radioAnchors[2] = radioAnchors[3] = 1.f;
            }
            if (bounds->num == have) {
                boundsSaid = Append(bounds, radioAnchors, 16) ? "one short -> appended" : "one short, append failed";
            } else if (have < bounds->num) {
                float* a = reinterpret_cast<float*>(bounds->data + static_cast<size_t>(have) * 16);
                if (a[2] <= a[0] || a[3] <= a[1]) {
                    std::memcpy(a, radioAnchors, 16);
                    boundsSaid = "empty -> the radio's";
                } else {
                    boundsSaid = "kept";
                }
            } else {
                boundsSaid = "short by more than one -- left";
            }
        }
        UE_LOGI("radio_item: the renderer already lists the walkie (index %d; texture %ls%s; bounds %s)", have,
                was && R::IsLive(was) ? R::ToString(R::NameOf(was)).c_str() : L"none",
                was && R::IsLive(was) ? "" : " -> the walkie icon", boundsSaid);
        return;
    }
    const R::FName key = ue_wrap::fname_utils::StringToFName(kKey);
    Arr* dispNames = ArrAt(ren, R::FindPropertyOffset(rc, L"objectDispNames"));
    Arr* dispNamesD = ArrAt(ren, R::FindPropertyOffset(rc, L"objectDispNames_d"));
    Arr* dispDesc = ArrAt(ren, R::FindPropertyOffset(rc, L"objectDispDesc"));
    void* gi = ue_wrap::world_singleton::GameInstance();
    Arr* texsGi = gi ? ArrAt(gi, R::FindPropertyOffset(R::ClassOf(gi), L"texs_GAMEINST")) : nullptr;
    uint8_t nameText[24] = {}, descText[24] = {};
    const bool texts = TX::MintFText(kDisplayName, nameText) && TX::MintFText(kDescription, descText);
    // The display lists only when they run with the names (they are built from the same table a step earlier), and
    // only with both texts made, so a lookup by the walkie's index never reads past the end of one list.
    const bool disp = texts && dispNames && dispNamesD && dispDesc && dispNames->num == n && dispNamesD->num == n &&
                      dispDesc->num == n;
    bool ok = Append(propsNames, &key, sizeof key) & Append(names, &key, sizeof key) &
              Append(totex, &icon, sizeof icon);
    // The inventory grid (uicomp_fli_item_c.upd) places the icon by itemIconBounds[index]: one FAnchors (16 bytes) per
    // name. The walkie takes the music radio's, else the whole slot.
    if (Arr* bounds = ArrAt(ren, R::FindPropertyOffset(rc, L"itemiconbounds")); bounds && bounds->num == n) {
        float anchors[4] = {0.f, 0.f, 1.f, 1.f};
        const int32_t r = IndexOfName(propsNames, L"radio_o");
        if (r >= 0 && r < bounds->num) std::memcpy(anchors, bounds->data + static_cast<size_t>(r) * 16, 16);
        ok &= Append(bounds, anchors, 16);
    }
    if (disp) ok &= Append(dispNames, &key, sizeof key) & Append(dispNamesD, nameText, 24) & Append(dispDesc, descText, 24);
    const bool gameInst = texsGi && texsGi->num == n && Append(texsGi, &icon, sizeof icon);
    UE_LOGI("radio_item: walkie icon '%ls' put into the renderer at index %d (ok=%d display=%d gameinst=%d)",
            R::ToString(R::NameOf(icon)).c_str(), n, ok ? 1 : 0, disp ? 1 : 0, gameInst ? 1 : 0);
}

}  // namespace

// Test only (env VOTVCOOP_RADIO_SPAWN=1, host): once the rows are in, spawn one walkie by its props-table name the
// way the spawn menu does, and say what the game made of it.
void* g_testWalkie = nullptr;

// Call one of the walkie's own verbs the way the player's Blueprint does.
bool TestVerb(void* target, const wchar_t* fnName, void* player, int action) {
    void* fn = target ? R::FindDispatchFunctionCached(R::ClassOf(target), fnName) : nullptr;
    if (!fn) { UE_LOGW("radio_item: TEST no %ls", fnName); return false; }
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return false;
    f.Set<void*>(L"Player", player);
    if (action >= 0) f.Set<uint8_t>(L"Action", static_cast<uint8_t>(action));
    const bool ok = ue_wrap::Call(target, f);
    UE_LOGI("radio_item: TEST called %ls%s -> %d", fnName, action >= 0 ? " (action)" : "", ok ? 1 : 0);
    return ok;
}

bool TestPress(void* player, const wchar_t* fnName, bool down) {
    void* fn = R::FindDispatchFunctionCached(R::ClassOf(player), fnName);
    if (!fn) { UE_LOGW("radio_item: TEST no %ls", fnName); return false; }
    ue_wrap::ParamFrame f(fn);
    const bool ok = f.valid() && f.Set<uint8_t>(L"Pressed", down ? 1 : 0) && ue_wrap::Call(player, f);
    UE_LOGI("radio_item: TEST %ls(%d) -> %d", fnName, down ? 1 : 0, ok ? 1 : 0);
    return ok;
}

// After the spawn: put it in the hand, then walk its controls, a step a second.
void TestSteps() {
    static int s_step = 0, s_wait = 0;
    if (!g_testWalkie || s_step > 12 || ++s_wait < 120) return;
    s_wait = 0;
    void* me = coop::players::Registry::Get().Local();
    void* w = g_testWalkie;
    if (s_step > 0 && me) {   // held, the walkie is a new hand actor
        const int32_t off = R::FindPropertyOffset(R::ClassOf(me), L"holdingActor_main");
        if (off >= 0) w = *reinterpret_cast<void**>(static_cast<uint8_t*>(me) + off);
        if (w && s_step == 1) UE_LOGI("radio_item: TEST hand actor %p walkie=%d", w, IsWalkie(w) ? 1 : 0);
    }
    if (!me || !R::IsLive(w)) { UE_LOGW("radio_item: TEST walkie or player gone at step %d", s_step); s_step = 99; return; }
    switch (s_step++) {
        case 0: {
            void* qh = R::FindFunction(R::ClassOf(me), L"Quick Hold Object");
            ue_wrap::ParamFrame f(qh);
            const bool ok = qh && f.valid() && f.Set<void*>(L"Object", w) && ue_wrap::Call(me, f);
            UE_LOGI("radio_item: TEST quick hold -> %d success=%d", ok ? 1 : 0, ok ? f.Get<uint8_t>(L"success") : 0);
            break;
        }
        case 1: TestVerb(w, L"actionOptionIndex", me, 4); break;   // Use: channel n -> n+1
        case 2: for (int i = 0; i < 4; ++i) TestVerb(w, L"actionOptionIndex", me, 4); break;   // round to n again
        // The player's own mouse path (simulateLMB/RMB is what its input events call), so the hand verbs are reached
        // exactly as a real click reaches them.
        case 3: TestPress(me, L"simulateLMB", true); break;
        case 4: { const auto h = coop::radio_walkie::GetHud(); UE_LOGI("radio_item: TEST while held down tx=%d", h.tx);
                  TestPress(me, L"simulateLMB", false); break; }
        case 5: TestPress(me, L"simulateLMB", true); TestPress(me, L"simulateLMB", false);
                TestPress(me, L"simulateLMB", true); TestPress(me, L"simulateLMB", false); break;   // double tap
        case 6: TestPress(me, L"simulateRMB", true); TestPress(me, L"simulateRMB", false); break;   // off
        case 7: TestPress(me, L"simulateRMB", true); TestPress(me, L"simulateRMB", false); break;   // on
        case 8: TestVerb(w, L"actionOptionIndex", me, 5); break;   // Toggle: off
        case 9: TestVerb(w, L"actionOptionIndex", me, 5); break;   // on
        case 10: TestPress(me, L"simulateLMB", true); TestPress(me, L"simulateLMB", false);
                 TestPress(me, L"simulateLMB", true); TestPress(me, L"simulateLMB", false); break;   // lock open for the pair
        default: {
            const auto h = coop::radio_walkie::GetHud();
            UE_LOGI("radio_item: TEST hud show=%d on=%d ch=%d pct=%d lock=%d tx=%d ground=%d", h.show, h.on, h.channel,
                    h.percent, h.lock, h.tx, h.ground);
            if (s_step == 13) UE_LOGI("radio_item: TEST DONE");
            break;
        }
    }
}

void TestSpawn() {
    static int s_state = 0, s_wait = 0;
    if (s_state == 0) { const char* e = std::getenv("VOTVCOOP_RADIO_SPAWN"); s_state = (e && e[0] == '1') ? 1 : 2; }
    TestSteps();
    if (s_state != 1 || ++s_wait < 120 * 20) return;   // ~20 s, so the body has a place
    s_state = 2;
    void* gm = ue_wrap::world_singleton::Gamemode();
    void* fn = gm ? R::FindFunction(R::ClassOf(gm), L"spawnPropThroughGamemode") : nullptr;
    void* me = coop::players::Registry::Get().Local();
    ue_wrap::FVector at{};
    void* made = nullptr;
    if (fn && me && ue_wrap::engine::TryGetActorLocation(me, at)) {
        ue_wrap::ParamFrame f(fn);
        const R::FName row = ue_wrap::fname_utils::StringToFName(kKey);
        const ue_wrap::FTransform xform = ue_wrap::MakeTransform(ue_wrap::FVector{at.X + 150.f, at.Y, at.Z + 40.f});
        if (f.valid() && f.SetRaw(L"prop", &row, sizeof(row)) && f.SetRaw(L"InputPin", &xform, sizeof(xform)) &&
            f.Set<int32_t>(L"Amount", 1) && ue_wrap::Call(gm, f))
            made = f.Get<void*>(L"actor ");
    }
    g_testWalkie = made;
    UE_LOGI("radio_item: TEST spawn of 'walkie' through the gamemode -> %p (%ls)", made,
            made ? R::ClassNameOf(made).c_str() : L"none");
    for (void* a : R::FindObjectsByClass(L"prop_radio_internet_C")) {
        if (!R::IsLive(a)) continue;
        std::wstring meshName = L"?";
        if (void* smc = ue_wrap::engine::GetStaticMeshComponent(a)) {
            const int32_t o = R::FindPropertyOffset(R::ClassOf(smc), L"StaticMesh");
            void* sm = o >= 0 ? *reinterpret_cast<void**>(static_cast<uint8_t*>(smc) + o) : nullptr;
            if (sm) meshName = R::ToString(*reinterpret_cast<const R::FName*>(static_cast<uint8_t*>(sm) + 0x18));
        }
        UE_LOGI("radio_item: TEST internet radio %p prop name '%ls' walkie=%d mesh '%ls'", a,
                ue_wrap::prop::GetPropNameString(a).c_str(), IsWalkie(a) ? 1 : 0, meshName.c_str());
        // What its hold-E menu offers: the three arrays raw, the options as text if they are FText.
        void* go = R::FindFunction(R::ClassOf(a), L"getActionOptions");
        if (go && me) {
            ue_wrap::ParamFrame f(go);
            if (f.valid() && f.Set<void*>(L"Player", me) && f.Set<void*>(L"Actor", a) &&
                f.Set<void*>(L"Component", ue_wrap::engine::GetStaticMeshComponent(a)) && ue_wrap::Call(a, f)) {
                for (const wchar_t* arr : {L"Options", L"options_enum", L"optionsNamesOverlay"}) {
                    struct { uint8_t* data; int32_t num, max; } v{};
                    if (!f.GetRaw(arr, &v, sizeof(v))) continue;
                    std::string hex;
                    for (int i = 0; v.data && i < 48 && i < v.num * 24; ++i) {
                        char b[4]; std::snprintf(b, sizeof b, "%02x", v.data[i]); hex += b;
                    }
                    std::wstring txt;
                    for (int i = 0; v.data && i < v.num && i < 12; ++i) txt += TX::FTextToString(v.data + i * 24) + L"|";
                    UE_LOGI("radio_item: TEST options %ls num=%d hex=%s astext=%ls", arr, v.num, hex.c_str(), txt.c_str());
                }
                UE_LOGI("radio_item: TEST options Number=%d", static_cast<int>(f.Get<uint8_t>(L"Number")));
            }
        }
    }
}

void Tick() {
    if (g_done) {
        TestSpawn();
        if (RowsAdded()) PatchIcon();
        if (RowsAdded()) coop::radio_walkie::Tick();
        return;
    }
    // Say once what the first tries wait on, so a late insert is explained.
    static bool s_saidWait = false;
    if (!s_saidWait && g_tries == 120 * 3) {
        s_saidWait = true;
        UE_LOGI("radio_item: waiting -- names=%d text=%d store=%p props=%p", ue_wrap::fname_utils::Resolved() ? 1 : 0,
                TX::Resolved() ? 1 : 0, R::FindObject(L"list_store", L"DataTable"),
                R::FindObject(L"list_props", L"DataTable"));
    }
    if (++g_tries % 120 != 0) return;   // ~1 s between tries
    if (!ue_wrap::fname_utils::Resolved() || !TX::Resolved()) return;
    const R::FName key = ue_wrap::fname_utils::StringToFName(kKey);
    if (key.ComparisonIndex == 0) return;
    if (!g_propsIn) g_propsIn = AddPropsRow(key);   // the item first: a shop row must never name a missing item
    if (g_propsIn && !g_storeIn) g_storeIn = AddStoreRow(key);
    if (g_propsIn && g_storeIn) {
        // The engine's own lookup must reach both rows through the hash, or the game would never find them.
        const bool s = DT::RowExists(R::FindObject(L"list_store", L"DataTable"), key);
        const bool p = DT::RowExists(R::FindObject(L"list_props", L"DataTable"), key);
        UE_LOGI("radio_item: engine lookup finds the walkie: store=%d props=%d", s ? 1 : 0, p ? 1 : 0);
        UE_LOGI("radio_item: the walkie is in the shop (Electronics, $%d) and the props table", kPrice);
        g_done = true;
    } else if (g_tries > 120 * 120) {
        UE_LOGW("radio_item: gave up adding the walkie rows (props=%d store=%d)", g_propsIn, g_storeIn);
        g_done = true;
    }
}

bool RowsAdded() { return g_propsIn && g_storeIn; }

bool IsWalkie(void* actor) {
    if (!actor || !R::IsLive(actor) || !ue_wrap::prop::IsDescendantOfProp(actor)) return false;
    return ue_wrap::prop::GetPropNameString(actor) == kKey;
}

}  // namespace coop::radio_item
