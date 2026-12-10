// ue_wrap/engine/data_table.cpp -- see ue_wrap/engine/data_table.h.

#include "ue_wrap/engine/data_table.h"

#include "ue_wrap/core/call.h"
#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/log.h"

#include <cstring>

namespace ue_wrap::data_table {
namespace {

namespace R = ue_wrap::reflection;

// UE4 TArray head -- also the head of TSparseArray::Data, which is what RowMap's element storage is.
struct TArrayRaw {
    void*   Data;
    int32_t Num;
    int32_t Max;
};

// UE4 FString == TArray<TCHAR>.
struct FStringRaw {
    wchar_t* Data;
    int32_t  Num;
    int32_t  Max;
};

// TSetElement<TTuple<FName, uint8*>> = {FName key; uint8* row; int32 HashNextId; int32 HashIndex}.
// MEASURED correct on this build by store_table_probe (all four digests matched). The walk reads every
// element up to Num, so it holds for a table no row was removed from, which a cooked table the game
// only reads is; a removed row leaves a free slot the walk would read as a row.
constexpr int32_t kElemStride = 24;
constexpr int32_t kElemRowPtr = 8;

// A row count outside this is not a table the game ships; refuse rather than walk it.
constexpr int32_t kSaneRowCap = 100000;

int32_t RowStructOffset(void* table) {
    void* cls = table ? R::ClassOf(table) : nullptr;
    return cls ? R::FindPropertyOffset(cls, L"RowStruct") : -1;
}

}  // namespace

void* RowStruct(void* table) {
    const int32_t off = RowStructOffset(table);
    if (off < 0) return nullptr;
    return *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(table) + off);
}

bool Rows(void* table, std::vector<RowRef>& out, const char* who) {
    out.clear();
    const int32_t off = RowStructOffset(table);
    if (off < 0) {
        UE_LOGE("%s: UDataTable::RowStruct did not resolve, so the RowMap cannot be found", who);
        return false;
    }
    // RowMap sits immediately after the reflected RowStruct.
    const TArrayRaw elems =
        *reinterpret_cast<const TArrayRaw*>(reinterpret_cast<uint8_t*>(table) + off + sizeof(void*));
    if (!elems.Data || elems.Num <= 0 || elems.Num > kSaneRowCap) {
        UE_LOGE("%s: RowMap element array head is not plausible (data=%p num=%d)", who, elems.Data, elems.Num);
        return false;
    }
    out.reserve(static_cast<size_t>(elems.Num));
    for (int32_t i = 0; i < elems.Num; ++i) {
        const auto* e = reinterpret_cast<const uint8_t*>(elems.Data) + static_cast<size_t>(i) * kElemStride;
        const auto* row = *reinterpret_cast<const uint8_t* const*>(e + kElemRowPtr);
        if (!row) {
            UE_LOGE("%s: RowMap element %d has a null row", who, i);
            out.clear();
            return false;
        }
        out.push_back({*reinterpret_cast<const R::FName*>(e), row});
    }
    return true;
}

// The RowMap's TSet<TPair<FName, uint8*>> around the element array, MEASURED on this build (coop/dev/radio_probe,
// list_store and list_props): Data {ptr, Num, Max} @0; the allocation bit array's inline words @16, its heap words
// @32, NumBits @40, MaxBits @44; FirstFreeIndex @48, NumFreeIndices @52; the hash's inline bucket @56, its heap
// buckets @64, HashSize @72. The element's HashNextId sits @16 and its HashIndex @20.
constexpr int32_t kSetBitsHeap = 32, kSetNumBits = 40, kSetMaxBits = 44, kSetFirstFree = 48, kSetNumFree = 52;
constexpr int32_t kSetHashHeap = 64, kSetHashSize = 72;
constexpr int32_t kElemNext = 16, kElemHashIdx = 20;

// UE 4.27's GetTypeHash(FName) as this build computes it, MEASURED against every row of both tables (3144 of 3144):
// the entry id plus its own shifts, plus the number.
static uint32_t NameHash(const R::FName& n) {
    const uint32_t ci = static_cast<uint32_t>(n.ComparisonIndex);
    return ci + (ci >> 4) + (ci >> 16) + static_cast<uint32_t>(n.Number);
}

bool AddRow(void* table, const R::FName& key, const uint8_t* rowBytes, int32_t rowSize, const char* who) {
    const int32_t off = RowStructOffset(table);
    if (off < 0 || !rowBytes || rowSize <= 0) return false;
    uint8_t* m = reinterpret_cast<uint8_t*>(table) + off + sizeof(void*);
    auto i32 = [&](int32_t at) -> int32_t& { return *reinterpret_cast<int32_t*>(m + at); };
    TArrayRaw& elems = *reinterpret_cast<TArrayRaw*>(m);
    const int32_t num = elems.Num, numBits = i32(kSetNumBits), maxBits = i32(kSetMaxBits);
    const int32_t hashSize = i32(kSetHashSize);
    // Four inline words hold up to 128 bits; past that the words live on the heap.
    auto* bits = maxBits > 128 ? *reinterpret_cast<uint32_t**>(m + kSetBitsHeap) : reinterpret_cast<uint32_t*>(m + 16);
    auto* hash = hashSize > 1 ? *reinterpret_cast<int32_t**>(m + kSetHashHeap) : reinterpret_cast<int32_t*>(m + 56);
    // The shape this writer assumes: a full, never-edited set with room for one more, a power-of-two hash.
    if (!elems.Data || num <= 0 || num > kSaneRowCap || numBits != num || i32(kSetFirstFree) != -1 ||
        i32(kSetNumFree) != 0 || num >= elems.Max || numBits >= maxBits || hashSize <= 0 ||
        (hashSize & (hashSize - 1)) != 0 || !bits || !hash) {
        UE_LOGW("%s: AddRow refused -- the RowMap is not the shape it was measured as (num=%d max=%d bits=%d/%d "
                "free=%d/%d hash=%d)", who, num, elems.Max, numBits, maxBits, i32(kSetFirstFree), i32(kSetNumFree),
                hashSize);
        return false;
    }
    auto* data = reinterpret_cast<uint8_t*>(elems.Data);
    // Every row's stored bucket must be what the hash says, and the key must be new.
    for (int32_t i = 0; i < num; ++i) {
        uint8_t* e = data + static_cast<size_t>(i) * kElemStride;
        const R::FName& k = *reinterpret_cast<const R::FName*>(e);
        if (static_cast<int32_t>(NameHash(k) & static_cast<uint32_t>(hashSize - 1)) !=
            *reinterpret_cast<int32_t*>(e + kElemHashIdx)) {
            UE_LOGW("%s: AddRow refused -- row %d's bucket disagrees with the measured name hash", who, i);
            return false;
        }
        if (k.ComparisonIndex == key.ComparisonIndex && k.Number == key.Number) return true;   // already added
    }
    auto* row = static_cast<uint8_t*>(R::EngineAlloc(static_cast<size_t>(rowSize), 16));
    if (!row) return false;
    std::memcpy(row, rowBytes, static_cast<size_t>(rowSize));
    const int32_t idx = num;
    const int32_t bucket = static_cast<int32_t>(NameHash(key) & static_cast<uint32_t>(hashSize - 1));
    uint8_t* e = data + static_cast<size_t>(idx) * kElemStride;
    *reinterpret_cast<R::FName*>(e) = key;
    *reinterpret_cast<uint8_t**>(e + kElemRowPtr) = row;
    *reinterpret_cast<int32_t*>(e + kElemNext) = hash[bucket];
    *reinterpret_cast<int32_t*>(e + kElemHashIdx) = bucket;
    bits[idx / 32] |= (1u << (idx % 32));
    i32(kSetNumBits) = numBits + 1;
    elems.Num = num + 1;
    hash[bucket] = idx;   // last: the row is reachable by name only once it is whole
    UE_LOGI("%s: added row '%ls' at %d (bucket %d)", who, R::ToString(key).c_str(), idx, bucket);
    return true;
}

bool ColumnAsStrings(void* table, const std::wstring& member, std::vector<std::wstring>& out) {
    out.clear();
    void* cdo = R::FindClassDefaultObject(L"DataTableFunctionLibrary");
    void* fn  = cdo ? R::FindFunction(R::ClassOf(cdo), L"GetDataTableColumnAsString") : nullptr;
    if (!cdo || !fn) return false;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return false;
    if (!f.Set<void*>(L"DataTable", table)) return false;
    if (!f.Set<R::FName>(L"PropertyName", ue_wrap::fname_utils::StringToFName(member))) return false;
    if (!ue_wrap::Call(cdo, f)) return false;
    TArrayRaw arr{nullptr, 0, 0};
    if (!f.GetRaw(L"ReturnValue", &arr, sizeof(arr))) return false;
    if (!arr.Data || arr.Num <= 0 || arr.Num > kSaneRowCap) {
        if (arr.Data) R::EngineFree(arr.Data);
        return false;
    }
    out.reserve(static_cast<size_t>(arr.Num));
    for (int32_t i = 0; i < arr.Num; ++i) {
        auto* s = reinterpret_cast<FStringRaw*>(reinterpret_cast<uint8_t*>(arr.Data) +
                                                static_cast<size_t>(i) * sizeof(FStringRaw));
        out.emplace_back((s->Data && s->Num > 0) ? std::wstring(s->Data) : std::wstring());
        if (s->Data) R::EngineFree(s->Data);
    }
    R::EngineFree(arr.Data);
    return true;
}

bool RowExists(void* table, const R::FName& key) {
    void* cdo = R::FindClassDefaultObject(L"DataTableFunctionLibrary");
    void* fn = cdo ? R::FindFunction(R::ClassOf(cdo), L"DoesDataTableRowExist") : nullptr;
    if (!cdo || !fn) return false;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return false;
    if (!f.Set<void*>(L"Table", table)) return false;
    if (!f.Set<R::FName>(L"RowName", key)) return false;
    if (!ue_wrap::Call(cdo, f)) return false;
    bool found = false;
    if (!f.GetRaw(L"ReturnValue", &found, sizeof(found))) return false;
    return found;
}

std::wstring MemberName(void* rowStruct, const wchar_t* prefix) {
    if (!rowStruct || !prefix) return {};
    const std::wstring p(prefix);
    for (const auto& fld : R::EnumerateStructFields(rowStruct))
        if (fld.name.rfind(p, 0) == 0) return fld.name;
    return {};
}

}  // namespace ue_wrap::data_table
