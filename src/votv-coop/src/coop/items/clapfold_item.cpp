// coop/items/clapfold_item.cpp -- see coop/items/clapfold_item.h. A lifted copy of coop/items/radio_item.cpp's props
// row and icon (the walkie, Kam 12-10), with the cube's row as the source and a volume of its own.

#include "coop/items/clapfold_item.h"

#include "ue_wrap/actors/prop.h"
#include "ue_wrap/actors/prop_gather.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/ftext_utils.h"
#include "ue_wrap/core/gc_pin.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/engine/data_table.h"
#include "ue_wrap/world/world_singleton.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace coop::clapfold_item {
namespace {

namespace R  = ue_wrap::reflection;
namespace DT = ue_wrap::data_table;
namespace TX = ue_wrap::ftext_utils;

constexpr const wchar_t* kKey = L"clapfold";
constexpr const wchar_t* kSource = L"cube";   // the row copied: the game's plain prop_C, grabbed, held and pocketed
// jack.pak (jack_shop build_clapfold_sm.py / ue_import_clapfold_sm.py): SK_Claptrap posed at A_Claptrap_Folded frame 0,
// origin at the feet, SK_Claptrap's own materials, one box collision; and its 128x128 icon (alpha 0 on the item).
constexpr const wchar_t* kMeshPath = L"/Game/Mods/VOTVCoop/jack/SM_ClapFold.SM_ClapFold";
constexpr const wchar_t* kIconPath = L"/Game/Mods/VOTVCoop/jack/icon_clapfold.icon_clapfold";
constexpr const wchar_t* kDisplayName = L"CL4P unit";
constexpr const wchar_t* kDescription =
    L"A CL4P steward bot, folded up and powered down. Carry him, pack him, set him down: hold E on him and pick Turn On "
    L"to wake him.";
// His volume in a pack: a toolbox's (Kam: "backpack-sized"), read from the game; this when it does not read. The
// player's pack holds 50000; a crowbar is 2986, the cube 10068, a kerfur 105905.
constexpr const wchar_t* kVolumeLike = L"toolbox";
constexpr float kVolumeFallback = 8000.f, kVolumeMin = 3000.f, kVolumeMax = 15000.f;

bool g_done = false, g_propsIn = false, g_meshIn = false, g_noMesh = false;
int g_tries = 0;
void* g_rowMesh = nullptr;   // the mesh the row carries (SM_ClapFold, else the cube's)

const uint8_t* FindRow(void* table, const wchar_t* key) {
    std::vector<DT::RowRef> rows;
    if (!DT::Rows(table, rows, "clapfold_item")) return nullptr;
    for (const auto& r : rows)
        if (R::NameEquals(r.key, key)) return r.row;
    return nullptr;
}

int32_t Field(void* rowStruct, const wchar_t* prefix) { return R::FindPropertyOffsetByPrefix(rowStruct, prefix); }

// The props row: a copy of the cube's (its class, its handling) with the folded mesh, the CL4P's name and text. The
// craft tags are a heap array in the original, so the copy starts with an empty one rather than share it.
bool AddPropsRow(const R::FName& key) {
    void* table = R::FindObject(L"list_props", L"DataTable");
    if (!table) return false;
    void* rs = DT::RowStruct(table);
    const uint8_t* cube = FindRow(table, kSource);
    const int32_t size = R::StructSize(rs);
    const int32_t oMesh = Field(rs, L"mesh_"), oName = Field(rs, L"displayName_"), oDesc = Field(rs, L"description_"),
                  oCraft = Field(rs, L"craftTag_");
    if (!cube || size <= 0 || size > 512 || oMesh < 0 || oName < 0 || oDesc < 0) {
        UE_LOGW("clapfold_item: list_props row shape not as expected -- no CL4P item (the CL4P keeps the cube)");
        return false;
    }
    // The row's members once (the hand has no scale of its own unless the row carries one), and the cube's handling.
    static bool s_listed = false;
    for (const auto& f : s_listed ? std::vector<R::StructFieldInfo>{} : R::EnumerateStructFields(rs)) {
        std::string v;
        if (f.size == 1) v = std::to_string(static_cast<int>(cube[f.offset]));
        else if (f.size == 4) { float x; std::memcpy(&x, cube + f.offset, 4); v = std::to_string(x); }
        UE_LOGI("clapfold_item: list_props member %ls @0x%x size %d%s%s", f.name.c_str(), f.offset, f.size,
                v.empty() ? "" : " cube=", v.c_str());
    }
    s_listed = true;
    std::vector<uint8_t> row(cube, cube + size);
    std::memcpy(&g_rowMesh, &row[oMesh], sizeof(void*));
    if (void* mesh = ue_wrap::asset_load::LoadObjectByPath(kMeshPath)) {
        std::memcpy(&row[oMesh], &mesh, sizeof(void*));
        g_rowMesh = mesh;
        g_meshIn = true;
        UE_LOGI("clapfold_item: the folded CL4P mesh is in jack.pak -- using it");
    } else {
        // No row at all: a clapfold wearing the cube's mesh would be a small hidden cube at his feet. BoxRow() then
        // gives the whole 17d4d1f cube path (the block-scaled hidden cube). jack.pak ships in lockstep with the DLL.
        g_noMesh = true;
        UE_LOGW("clapfold_item: no SM_ClapFold in this peer's jack.pak -- no CL4P item (the CL4P keeps the cube)");
        return false;
    }
    if (oCraft >= 0) std::memset(&row[oCraft], 0, 16);
    // Off the game's spawn menu (lib_c hiddenSpawnMenu reads it): only his fold makes one.
    if (const int32_t oHidden = Field(rs, L"hidden_"); oHidden >= 0) row[oHidden] = 1;
    // The row's own name goes onto the spawned prop, which is how the CL4P is told from a cube on every peer and in
    // the save.
    if (const int32_t oParse = Field(rs, L"parseNameToObject_"); oParse >= 0) row[oParse] = 1;
    if (!TX::MintFText(kDisplayName, &row[oName])) return false;
    if (!TX::MintFText(kDescription, &row[oDesc])) return false;
    if (ue_wrap::asset_load::LoadObjectByPath(kIconPath)) UE_LOGI("clapfold_item: the CL4P icon is in jack.pak");
    else UE_LOGW("clapfold_item: no CL4P icon in jack.pak -- the cube's icon will stand in");
    return DT::AddRow(table, key, row.data(), size, "clapfold_item");
}

// ---- the renderer's parallel lists (radio_item's walk: the hotbar, the inventory and the shop read the icon, the
// shown name and the description there, by the name's index) ----
struct Arr { uint8_t* data; int32_t num, max; };

Arr* ArrAt(void* obj, int32_t off) {
    if (!obj || off < 0) return nullptr;
    auto* a = reinterpret_cast<Arr*>(static_cast<uint8_t*>(obj) + off);
    if (a->num < 0 || a->num > a->max || a->max > 100000 || (a->num > 0 && !a->data)) return nullptr;
    return a;
}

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

int32_t IndexOfPtr(const Arr* a, const void* p) {
    for (int32_t i = 0; a && p && i < a->num; ++i)
        if (*reinterpret_cast<void* const*>(a->data + static_cast<size_t>(i) * sizeof(void*)) == p) return i;
    return -1;
}

void* g_iconDoneFor = nullptr;   // the renderer the icon was last put into (one per world)

// The cube's FAnchors in itemiconbounds, else the whole slot.
void SourceAnchors(const Arr* propsNames, const Arr* bounds, float out[4]) {
    out[0] = out[1] = 0.f;
    out[2] = out[3] = 1.f;
    const int32_t r = IndexOfName(propsNames, kSource);
    if (bounds && r >= 0 && r < bounds->num) std::memcpy(out, bounds->data + static_cast<size_t>(r) * 16, 16);
    if (out[2] <= out[0] || out[3] <= out[1]) {
        out[0] = out[1] = 0.f;
        out[2] = out[3] = 1.f;
    }
}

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
    // A later world in the same run: the row is in the table from the start, and the textures copied from texs_GAMEINST
    // are one short only if that list could not take the icon last time (the walkie may sit after it, so by index).
    const bool shortByMe = have >= 0 && have == totex->num && totex->num < n;
    if (n <= 0 || names->num != n || (totex->num != n && !shortByMe)) return;   // the renderer is not done yet
    void* icon = ue_wrap::asset_load::LoadObjectByPath(kIconPath);
    // Rooted once: the renderer's and the game instance's lists are the icon's only holders, and a pack texture loaded
    // by path is otherwise collected at the next level change.
    static ue_wrap::GcPin s_iconPin;
    static void* s_pinned = nullptr;
    if (icon && icon != s_pinned && s_iconPin.Pin(icon)) s_pinned = icon;
    if (!icon) {
        const int32_t r = IndexOfName(propsNames, kSource);
        if (r >= 0 && r < totex->num) icon = *reinterpret_cast<void**>(totex->data + static_cast<size_t>(r) * sizeof(void*));
    }
    if (!icon) {
        static int s_misses = 0;
        if (s_misses == 0) UE_LOGW("clapfold_item: no CL4P icon and no cube icon -- the CL4P keeps the placeholder");
        if (++s_misses >= 10) g_iconDoneFor = ren;
        return;
    }
    g_iconDoneFor = ren;
    Arr* bounds = ArrAt(ren, R::FindPropertyOffset(rc, L"itemiconbounds"));
    float anchors[4];
    SourceAnchors(propsNames, bounds, anchors);
    if (shortByMe) {
        const bool ok = Append(totex, &icon, sizeof icon);
        UE_LOGI("clapfold_item: CL4P icon appended to a texture list one short (index %d, ok=%d)", have, ok ? 1 : 0);
        return;
    }
    if (have >= 0) {   // the row was in before the renderer read the table: it drew (or was handed) one of its own
        void** slot = reinterpret_cast<void**>(totex->data + static_cast<size_t>(have) * sizeof(void*));
        void* const was = *slot;
        // The renderer's own capture of the mesh is replaced by the drawn icon (the game's capture of a folded robot
        // in its prop booth is what the walkie's showed: fine, but the drawn one is the agreed look).
        if (IndexOfName(names, kKey) == have) *slot = icon;
        const char* boundsSaid = "absent";
        if (bounds) {
            if (bounds->num == have) {
                boundsSaid = Append(bounds, anchors, 16) ? "one short -> appended" : "one short, append failed";
            } else if (have < bounds->num) {
                float* a = reinterpret_cast<float*>(bounds->data + static_cast<size_t>(have) * 16);
                if (a[2] <= a[0] || a[3] <= a[1]) {
                    std::memcpy(a, anchors, 16);
                    boundsSaid = "empty -> the cube's";
                } else {
                    boundsSaid = "kept";
                }
            } else {
                boundsSaid = "short by more than one -- left";
            }
        }
        UE_LOGI("clapfold_item: the renderer already lists the CL4P (index %d; texture was %ls -> the CL4P icon; bounds %s)",
                have, was && R::IsLive(was) ? R::ToString(R::NameOf(was)).c_str() : L"none", boundsSaid);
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
    const bool disp = texts && dispNames && dispNamesD && dispDesc && dispNames->num == n && dispNamesD->num == n &&
                      dispDesc->num == n;
    bool ok = Append(propsNames, &key, sizeof key) & Append(names, &key, sizeof key) &
              Append(totex, &icon, sizeof icon);
    if (bounds && bounds->num == n) ok &= Append(bounds, anchors, 16);
    if (disp) ok &= Append(dispNames, &key, sizeof key) & Append(dispNamesD, nameText, 24) & Append(dispDesc, descText, 24);
    const bool gameInst = texsGi && texsGi->num == n && Append(texsGi, &icon, sizeof icon);
    UE_LOGI("clapfold_item: CL4P icon '%ls' put into the renderer at index %d (ok=%d display=%d gameinst=%d)",
            R::ToString(R::NameOf(icon)).c_str(), n, ok ? 1 : 0, disp ? 1 : 0, gameInst ? 1 : 0);
}

// ---- the volume (lib_C::Get Volume answers from the game instance's prop_names / prop_volumes / prop_meshes, filled
// about 2.5 minutes into a world): the CL4P's name, and his mesh, read a toolbox's volume, not a kerfur-sized one ----
float g_volume = 0.f;
bool g_volBroken = false;

float TargetVolume() {
    if (g_volume > 0.f) return g_volume;
    float v = 0.f;
    bool known = false;
    if (ue_wrap::prop_gather::VolumeOfName(kVolumeLike, v, known) && known && std::isfinite(v) && v > 0.f) {
        g_volume = std::clamp(v, kVolumeMin, kVolumeMax);
        UE_LOGI("clapfold_item: a %ls reads volume %.1f -> the CL4P's is %.1f", kVolumeLike, v, g_volume);
    } else {
        g_volume = kVolumeFallback;
        UE_LOGW("clapfold_item: a %ls's volume did not read (read known=%d v=%.1f) -- the CL4P's is %.1f", kVolumeLike,
                known ? 1 : 0, v, g_volume);
    }
    return g_volume;
}

void PatchVolume() {
    static int s_wait = 0;
    if (g_volBroken || ++s_wait < 240) return;   // ~2 s between looks: a later world may build the tables again
    s_wait = 0;
    void* gi = ue_wrap::world_singleton::GameInstance();
    if (!gi || !ue_wrap::world_singleton::Gamemode()) return;
    void* gc = R::ClassOf(gi);
    Arr* names = ArrAt(gi, R::FindPropertyOffset(gc, L"prop_names"));
    Arr* vols = ArrAt(gi, R::FindPropertyOffset(gc, L"prop_volumes"));
    Arr* meshes = ArrAt(gi, R::FindPropertyOffset(gc, L"prop_meshes"));
    if (!names || !vols || names->num <= 0 || vols->num != names->num) return;   // not filled yet
    const int32_t n = names->num;
    const bool parallel = meshes && meshes->num == n;
    auto volAt = [&](int32_t i) -> float& { return *reinterpret_cast<float*>(vols->data + static_cast<size_t>(i) * 4); };
    // The layout check, once: the cube's entry is a plausible volume (10068 measured), so the lists are what they seem.
    static bool s_checked = false;
    if (!s_checked) {
        const int32_t c = IndexOfName(names, kSource);
        const float cv = c >= 0 ? volAt(c) : -1.f;
        if (c < 0 || !std::isfinite(cv) || cv <= 0.f || cv > 1e7f) {
            if (c >= 0 && cv == 0.f) return;   // the volumes are not measured yet
            g_volBroken = true;
            UE_LOGW("clapfold_item: the game instance's volume lists do not read as expected (cube at %d = %.1f, %d names, "
                    "meshes %d) -- the CL4P keeps the game's own volume", c, cv, n, meshes ? meshes->num : -1);
            return;
        }
        s_checked = true;
        float gv = 0.f;
        bool known = false;
        ue_wrap::prop_gather::VolumeOfName(kSource, gv, known);
        UE_LOGI("clapfold_item: volume lists: %d names, meshes %s; cube = %.1f in the list, Get Volume says %.1f", n,
                parallel ? "parallel" : "NOT parallel", cv, gv);
    }
    const float want = TargetVolume();
    int32_t at = IndexOfName(names, kKey);
    const char* said = nullptr;
    if (at < 0) {   // the game measured before the row was in: the CL4P onto every list, or none
        const R::FName key = ue_wrap::fname_utils::StringToFName(kKey);
        const int32_t nm0 = names->num, nv0 = vols->num, nmesh0 = meshes ? meshes->num : 0;
        bool ok = Append(names, &key, sizeof key) && Append(vols, &want, sizeof want);
        if (ok && parallel) ok = Append(meshes, &g_rowMesh, sizeof g_rowMesh);
        if (!ok) {   // back to equal lengths
            names->num = nm0;
            vols->num = nv0;
            if (meshes) meshes->num = nmesh0;
            g_volBroken = true;
            UE_LOGW("clapfold_item: the CL4P could not be added to the volume lists -- it keeps no volume");
            return;
        }
        at = n;
        said = "added";
    } else if (volAt(at) != want) {
        said = volAt(at) > 0.f ? "overridden" : "set";
        UE_LOGI("clapfold_item: the game measured the CL4P at %.1f", volAt(at));
        volAt(at) = want;
    }
    // A by-mesh ask finds the folded mesh's own entry first: it reads the same.
    if (parallel && g_meshIn) {
        const int32_t m = IndexOfPtr(meshes, g_rowMesh);
        if (m >= 0 && m != at && volAt(m) != want) {
            volAt(m) = want;
            if (!said) said = "mesh entry overridden";
        }
    }
    if (said) UE_LOGI("clapfold_item: the CL4P's volume is %.1f (%s, index %d of %d)", want, said, at, vols->num);
}

}  // namespace

void Tick() {
    if (g_done) {
        if (g_propsIn) {
            PatchIcon();
            PatchVolume();
        }
        return;
    }
    if (++g_tries % 120 != 0) return;   // ~1 s between tries
    if (!ue_wrap::fname_utils::Resolved() || !TX::Resolved()) return;
    const R::FName key = ue_wrap::fname_utils::StringToFName(kKey);
    if (key.ComparisonIndex == 0) return;
    g_propsIn = AddPropsRow(key);
    if (g_propsIn) {
        const bool p = DT::RowExists(R::FindObject(L"list_props", L"DataTable"), key);
        UE_LOGI("clapfold_item: the CL4P unit is in the props table (engine lookup finds it: %d; mesh %s)", p ? 1 : 0,
                g_meshIn ? "SM_ClapFold" : "the cube's");
        g_done = true;
    } else if (g_noMesh || g_tries > 120 * 120) {
        UE_LOGW("clapfold_item: gave up adding the CL4P row -- he folds onto the hidden cube as before");
        g_done = true;
    }
}

bool RowsAdded() { return g_propsIn; }
bool MeshIn() { return g_propsIn && g_meshIn; }

bool IsClapFold(void* actor) {
    if (!actor || !R::IsLive(actor) || !ue_wrap::prop::IsDescendantOfProp(actor)) return false;
    return ue_wrap::prop::GetPropNameString(actor) == kKey;
}

}  // namespace coop::clapfold_item
