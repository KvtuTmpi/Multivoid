// coop/dev/radio_probe.cpp -- see coop/dev/radio_probe.h.

#include "coop/dev/radio_probe.h"

#include "ue_wrap/core/call.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/engine/data_table.h"

#include <cstdio>
#include <cstdlib>
#include <cwctype>
#include <string>
#include <vector>

namespace coop::dev::radio_probe {
namespace {

namespace R  = ue_wrap::reflection;
namespace DT = ue_wrap::data_table;

int g_state = 0;   // 0 = unread env, 1 = off, 2 = waiting, 3 = done
int g_wait = 0;

std::string Narrow(const std::wstring& w) {
    std::string s;
    s.reserve(w.size());
    for (wchar_t c : w) s.push_back(c < 128 ? static_cast<char>(c) : '?');
    return s;
}

bool HasRadio(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s.find(L"radio") != std::wstring::npos || s.find(L"walkie") != std::wstring::npos;
}

// Every column of `names` the engine reads; the rows mentioning a radio in any of them are logged whole.
bool DumpTable(const wchar_t* tableName, const std::vector<std::wstring>& names) {
    void* table = R::FindObject(tableName, L"DataTable");
    if (!table) return false;
    std::vector<DT::RowRef> rows;
    if (!DT::Rows(table, rows, "radio_probe") || rows.empty()) return false;
    std::vector<std::wstring> colNames;
    std::vector<std::vector<std::wstring>> cols;
    for (const auto& n : names) {
        std::vector<std::wstring> v;
        if (DT::ColumnAsStrings(table, n, v) && v.size() == rows.size()) {
            colNames.push_back(n);
            cols.push_back(std::move(v));
        }
    }
    std::string have;
    for (const auto& n : colNames) have += Narrow(n) + " ";
    UE_LOGI("radio_probe: %ls has %zu rows; readable columns: %s", tableName, rows.size(), have.c_str());
    int hits = 0;
    for (size_t i = 0; i < rows.size(); ++i) {
        const std::wstring key = R::ToString(rows[i].key);
        bool hit = HasRadio(key) || key == L"batts" || key == L"fuse";
        static int sOdd = 0;
        for (size_t k = 0; k < cols.size(); ++k)
            if ((colNames[k] == L"asProp" && cols[k][i] != L"None" && sOdd < 12) ||
                (colNames[k] == L"parseRowNameToObject" && cols[k][i] == L"True" && sOdd < 12)) { hit = true; ++sOdd; break; }
        for (const auto& c : cols) hit = hit || HasRadio(c[i]);
        if (!hit) continue;
        ++hits;
        std::string line = "radio_probe: " + Narrow(tableName) + " row '" + Narrow(key) + "'";
        for (size_t k = 0; k < cols.size(); ++k) {
            std::wstring v = cols[k][i];
            if (v.size() > 160) v = v.substr(0, 160) + L"...";
            line += " | " + Narrow(colNames[k]) + "=" + Narrow(v);
        }
        UE_LOGI("%s", line.c_str());
    }
    UE_LOGI("radio_probe: %ls -- %d radio row(s)", tableName, hits);
    // The shop's tabs: each category/subcategory pair with its row count and three example rows.
    if (colNames.size() >= 7 && std::wstring(tableName) == L"list_store") {
        std::vector<std::wstring> seen;
        for (size_t i = 0; i < rows.size(); ++i) {
            const std::wstring cat = cols[5][i] + L" / " + cols[6][i];
            bool dup = false;
            for (const auto& x : seen) dup = dup || x == cat;
            if (dup) continue;
            seen.push_back(cat);
            int n = 0;
            std::string ex;
            for (size_t j = 0; j < rows.size(); ++j) {
                if (cols[5][j] + L" / " + cols[6][j] != cat) continue;
                if (++n <= 3) ex += Narrow(R::ToString(rows[j].key)) + "($" + Narrow(cols[1][j]) + ") ";
            }
            UE_LOGI("radio_probe: shop tab %s -- %d rows, e.g. %s", Narrow(cat).c_str(), n, ex.c_str());
        }
    }
    return true;
}

// The row struct's fields, and the RowMap's TSet header around the element array, with the hash check that a TSet
// add would rely on: does element 0's stored HashIndex equal (ComparisonIndex + Number) & (HashSize - 1)?
void DumpShape(const wchar_t* tableName) {
    void* table = R::FindObject(tableName, L"DataTable");
    if (!table) return;
    void* rs = DT::RowStruct(table);
    std::string f;
    for (const auto& fi : R::EnumerateStructFields(rs))
        f += Narrow(fi.name) + "@" + std::to_string(fi.offset) + "/" + std::to_string(fi.size) + " ";
    UE_LOGI("radio_probe: %ls row struct size %d fields: %s", tableName, R::StructSize(rs), f.c_str());
    const int32_t off = R::FindPropertyOffset(R::ClassOf(table), L"RowStruct");
    const auto* m = reinterpret_cast<const uint8_t*>(table) + off + sizeof(void*);
    std::string hex;
    char b[16];
    for (int i = 0; i < 96; i += 4) {
        std::snprintf(b, sizeof(b), "%08x ", *reinterpret_cast<const uint32_t*>(m + i));
        hex += b;
    }
    UE_LOGI("radio_probe: %ls RowMap header words: %s", tableName, hex.c_str());
    // Guessed TSet layout: Data(16) BitArray{inline 16, secondary 8, NumBits 4, MaxBits 4} First/NumFree(8)
    // Hash{inline 4+pad 4, secondary 8} HashSize(4).
    const int32_t num = *reinterpret_cast<const int32_t*>(m + 8);
    const int32_t numBits = *reinterpret_cast<const int32_t*>(m + 40);
    const int32_t maxBits = *reinterpret_cast<const int32_t*>(m + 44);
    const int32_t firstFree = *reinterpret_cast<const int32_t*>(m + 48);
    const int32_t numFree = *reinterpret_cast<const int32_t*>(m + 52);
    const int32_t hashSize = *reinterpret_cast<const int32_t*>(m + 72);
    const auto* data = *reinterpret_cast<const uint8_t* const*>(m);
    int ok = 0, bad = 0;
    for (int32_t i = 0; i < num && hashSize > 0; ++i) {
        const auto* e = data + static_cast<size_t>(i) * 24;
        const auto& k = *reinterpret_cast<const R::FName*>(e);
        const int32_t hi = *reinterpret_cast<const int32_t*>(e + 20);
        const uint32_t h = static_cast<uint32_t>(k.ComparisonIndex) + static_cast<uint32_t>(k.Number);
        if (static_cast<int32_t>(h & static_cast<uint32_t>(hashSize - 1)) == hi) ++ok; else ++bad;
    }
    // The buckets as stored: for the first 8 elements, which bucket's chain reaches each, next to its key.
    const auto* hash = *reinterpret_cast<const int32_t* const*>(m + 64);
    for (int32_t i = 0; i < num && i < 8 && hash; ++i) {
        int32_t bucket = -1;
        for (int32_t bk = 0; bk < hashSize && bucket < 0; ++bk) {
            int32_t id = hash[bk];
            for (int guard = 0; id >= 0 && id < num && guard < num; ++guard) {
                if (id == i) { bucket = bk; break; }
                id = *reinterpret_cast<const int32_t*>(data + static_cast<size_t>(id) * 24 + 16);
            }
        }
        const auto* e = data + static_cast<size_t>(i) * 24;
        const auto& k = *reinterpret_cast<const R::FName*>(e);
        UE_LOGI("radio_probe: %ls elem %d key '%ls' ci=0x%08x num=%d next=%d hidx=%d bucket=%d", tableName, i,
                R::ToString(k).c_str(), k.ComparisonIndex, k.Number, *reinterpret_cast<const int32_t*>(e + 16),
                *reinterpret_cast<const int32_t*>(e + 20), bucket);
    }
    // Every key's id and stored bucket index, to a file beside the log, for working out the name hash offline.
    {
        const std::wstring path = std::wstring(L"radio_probe_") + tableName + L".txt";
        if (FILE* fp = _wfopen(path.c_str(), L"w")) {
            for (int32_t i = 0; i < num; ++i) {
                const auto* e = data + static_cast<size_t>(i) * 24;
                const auto& k = *reinterpret_cast<const R::FName*>(e);
                std::fprintf(fp, "%d %d %d %s\n", k.ComparisonIndex, k.Number, *reinterpret_cast<const int32_t*>(e + 20),
                             Narrow(R::ToString(k)).c_str());
            }
            std::fclose(fp);
        }
    }
    UE_LOGI("radio_probe: %ls TSet num=%d numBits=%d maxBits=%d firstFree=%d numFree=%d hashSize=%d hash ok=%d bad=%d",
            tableName, num, numBits, maxBits, firstFree, numFree, hashSize, ok, bad);
}

void DumpClass(const wchar_t* cls) {
    void* c = R::FindClass(cls);
    if (!c) { UE_LOGI("radio_probe: class %ls not loaded", cls); return; }
    void* super = R::SuperStructOf(c);
    std::string fns;
    for (const auto& o : R::ChildObjectsOf(c)) {
        if (o.className == L"Function") fns += Narrow(o.name) + " ";
    }
    UE_LOGI("radio_probe: class %ls (super %ls) functions: %s", cls,
            super ? R::ToString(R::NameOf(super)).c_str() : L"?", fns.c_str());
    void* cdo = R::FindClassDefaultObject(cls);
    if (cdo) {
        std::string comps;
        for (const auto& o : R::ChildObjectsOf(cdo)) comps += Narrow(o.name) + ":" + Narrow(o.className) + " ";
        UE_LOGI("radio_probe: class %ls default subobjects: %s", cls, comps.c_str());
    }
}


// Every function of `cls` (own, not inherited) whose name holds one of `keys` (all when empty), with its parameters.
void DumpFunctions(const wchar_t* cls, const std::vector<std::wstring>& keys) {
    void* c = R::FindClass(cls);
    if (!c) { UE_LOGI("radio_probe: fn class %ls not loaded", cls); return; }
    for (void* k = c; k; k = R::SuperStructOf(k)) {
        const std::wstring kn = R::ToString(R::NameOf(k));
        if (kn == L"Actor" || kn == L"Object" || kn == L"Pawn" || kn == L"Character") break;
        for (const auto& o : R::ChildObjectsOf(k)) {
            if (o.className != L"Function") continue;
            std::wstring low = o.name;
            for (auto& ch : low) ch = static_cast<wchar_t>(towlower(ch));
            bool hit = keys.empty();
            for (const auto& key : keys) if (low.find(key) != std::wstring::npos) { hit = true; break; }
            if (!hit) continue;
            void* fn = R::FindFunction(k, o.name.c_str());
            std::string ps;
            if (fn) for (const auto& fi : R::EnumerateStructFields(fn)) ps += Narrow(fi.name) + ":" + std::to_string(fi.size) + " ";
            UE_LOGI("radio_probe: fn %ls::%ls(%s)", kn.c_str(), o.name.c_str(), ps.c_str());
        }
    }
}


void DumpFields(const wchar_t* cls, const std::vector<std::wstring>& keys) {
    void* c = R::FindClass(cls);
    if (!c) return;
    std::string out;
    for (const auto& fi : R::EnumerateStructFields(c)) {
        std::wstring low = fi.name;
        for (auto& ch : low) ch = static_cast<wchar_t>(towlower(ch));
        bool hit = keys.empty();
        for (const auto& key : keys) if (low.find(key) != std::wstring::npos) { hit = true; break; }
        if (hit) out += Narrow(fi.name) + "@" + std::to_string(fi.offset) + ":" + std::to_string(fi.size) + " ";
    }
    UE_LOGI("radio_probe: fields %ls: %s", cls, out.c_str());
}


void DumpInner(const wchar_t* cls, const wchar_t* prop) {
    void* c = R::FindClass(cls);
    void* st = c ? R::PropertyInnerStruct(c, prop) : nullptr;
    if (!st) { UE_LOGI("radio_probe: inner %ls.%ls not a struct", cls, prop); return; }
    std::string out;
    for (const auto& fi : R::EnumerateStructFields(st))
        out += Narrow(fi.name) + "@" + std::to_string(fi.offset) + ":" + std::to_string(fi.size) + " ";
    UE_LOGI("radio_probe: inner %ls.%ls: %s", cls, prop, out.c_str());
}

void DumpActionEnum() {
    void* e = R::FindObject(L"enum_interactionActions");
    if (!e) { UE_LOGI("radio_probe: enum_interactionActions not found"); return; }
    void* cdo = R::FindClassDefaultObject(L"KismetNodeHelperLibrary");
    void* fn = cdo ? R::FindFunction(R::ClassOf(cdo), L"GetEnumeratorUserFriendlyName") : nullptr;
    if (!fn) return;
    std::string all;
    for (int v = 0; v < 64; ++v) {
        ue_wrap::ParamFrame f(fn);
        if (!f.valid() || !f.Set<void*>(L"Enum", e) || !f.Set<uint8_t>(L"EnumeratorValue", static_cast<uint8_t>(v)) ||
            !ue_wrap::Call(cdo, f)) break;
        R::FString ret{};
        if (!f.GetRaw(L"ReturnValue", &ret, sizeof(ret)) || !ret.Data) break;
        std::string n;
        for (int32_t i = 0; i + 1 < ret.Num; ++i) n.push_back(static_cast<char>(ret.Data[i]));
        R::EngineFree(ret.Data);
        all += std::to_string(v) + "=" + n + " ";
    }
    UE_LOGI("radio_probe: enum_interactionActions %s", all.c_str());
}
}  // namespace

void Tick() {
    if (g_state == 0) {
        const char* e = std::getenv("VOTVCOOP_RADIO_PROBE");
        g_state = (e && e[0] == '1') ? 2 : 1;
    }
    if (g_state != 2) return;
    if (++g_wait % 600 != 0) return;   // ~5 s between tries
    static const std::vector<std::wstring> kStore = {L"name", L"price", L"object", L"asProp", L"size", L"category",
                                                     L"subcategory", L"parseRowNameToObject", L"achievementUnlock"};
    static const std::vector<std::wstring> kProps = {L"name", L"mesh", L"class", L"object", L"canCollect", L"canHold",
                                                     L"heavy", L"description", L"price", L"spawnAsObject", L"parseNameToObject", L"displayName", L"category", L"hidden"};
    const bool a = DumpTable(L"list_store", kStore);
    const bool b = DumpTable(L"list_props", kProps);
    if (!a || !b) {
        if (g_wait > 600 * 60) { UE_LOGW("radio_probe: tables never read (store=%d props=%d)", a, b); g_state = 3; }
        return;
    }
    DumpShape(L"list_store");
    DumpShape(L"list_props");
    for (const wchar_t* cls : {L"ui_laptop_C", L"prop_radio_C", L"prop_radioNew_C", L"prop_radio_local_C", L"prop_radio_internet_C",
                               L"prop_radioHL_C", L"prop_radio_atv_C", L"prop_equipment_flashlight_C"})
        DumpClass(cls);
    DumpActionEnum();
    DumpInner(L"prop_C", L"propData");
    DumpInner(L"mainPlayer_C", L"copy_holdingObject_main");
    DumpInner(L"prop_radio_internet_C", L"Data");
    if (void* pc = R::FindClass(L"mainPlayer_C")) {
        if (void* item = R::PropertyInnerStruct(pc, L"copy_holdingObject_main")) {
            void* bd = R::PropertyInnerStruct(item, L"data_11_399332064DD8CF3A1059838580A43326");
            std::string out;
            if (bd) for (const auto& fi : R::EnumerateStructFields(bd))
                out += Narrow(fi.name) + "@" + std::to_string(fi.offset) + ":" + std::to_string(fi.size) + " ";
            UE_LOGI("radio_probe: inner betterData: %s", bd ? out.c_str() : "(not found)");
        }
    }
    DumpFields(L"uicomp_FLI_itemSlot_C", {});
    DumpFields(L"ui_FreeLayoutInventory_C", {L"hotbar", L"slot", L"select"});
    DumpFields(L"prop_C", {});
    DumpFields(L"prop_radio_internet_C", {});
    DumpFields(L"mainPlayer_C", {L"hotbar", L"holding", L"inventory", L"slot", L"dimension", L"world", L"realm", L"dream", L"void"});
    DumpFunctions(L"prop_radio_internet_C", {});
    DumpFunctions(L"prop_equipment_flashlight_C", {});
    DumpFunctions(L"mainPlayer_C", {L"use", L"click", L"mouse", L"lmb", L"rmb", L"hold", L"hand", L"equip", L"action",
                                    L"drop", L"throw", L"inv", L"slot", L"hotbar", L"fire", L"primary", L"second"});
    {
        const std::vector<std::wstring> k = {L"fuel", L"health", L"repair", L"weld", L"used", L"gas", L"fix", L"tape", L"heal", L"fill", L"pour"};
        DumpFunctions(L"ATV_C", k);
        DumpFields(L"ATV_C", {L"fuel", L"health", L"repair", L"weld"});
        for (const wchar_t* c : {L"prop_gascan_C", L"prop_welder_C", L"prop_ducttape_C", L"prop_gasCan_C", L"prop_tool_welder_C"}) {
            DumpFunctions(c, {});
            DumpFields(c, {});
        }
    }
    UE_LOGI("radio_probe: DONE");
    g_state = 3;
}

}  // namespace coop::dev::radio_probe
