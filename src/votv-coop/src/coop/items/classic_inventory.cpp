// coop/items/classic_inventory.cpp -- see coop/items/classic_inventory.h.
#include "coop/items/classic_inventory.h"

#include "coop/config/config.h"
#include "coop/props/container_act_request.h"
#include "coop/props/container_slice_wire.h"
#include "coop/text/utf8_codec.h"
#include "ue_wrap/actors/container_inventory.h"
#include "ue_wrap/actors/container_view.h"
#include "ue_wrap/actors/inventory_item.h"
#include "ue_wrap/actors/prop_gather.h"
#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/log.h"

#include <windows.h>

#include <atomic>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace coop::classic_inventory {
namespace {

namespace car = coop::props::container_act_request;
namespace cv  = ue_wrap::container_view;
namespace ci  = ue_wrap::container_inventory;
namespace II  = ue_wrap::inventory_item;
namespace csw = coop::props::container_slice_wire;

constexpr uint64_t kPollMs = 100;         // the open flag's poll
constexpr uint64_t kRepostMs = 2000;      // a poll that never ran is asked again after this
constexpr uint64_t kStaleMs = 1000;       // an open flag older than this does not bring the list up
constexpr uint64_t kStaleShownMs = 3000;  // ... and one older than this takes a shown list down (a game-thread hitch)
constexpr uint64_t kBuildMs = 200;        // the rows' refresh while open
constexpr uint64_t kVerbGapMs = 150;      // between two moves
constexpr uint64_t kSameRowMs = 2000;     // before the same row is moved again
constexpr uint64_t kClickLifeMs = 1000;   // a click that could not run within this is dropped
constexpr uint64_t kStatusMs = 4000;
constexpr size_t   kBagCap = 1024;
constexpr size_t   kVolumeCacheCap = 2048;
constexpr float    kCell = 110.f;         // the spacing of the places a put is given
constexpr float    kMargin = 120.f;

std::atomic<bool>     g_enabled{false};
std::once_flag        g_loadOnce;
std::atomic<bool>     g_open{false};
std::atomic<bool>     g_shown{false};
std::atomic<uint64_t> g_openSeenMs{0};
std::atomic<uint64_t> g_pollAskedMs{0};   // 0: no poll waits
std::atomic<uint64_t> g_pollDoneMs{0};

std::mutex g_mu;
Snapshot   g_snap;       // under g_mu
uint32_t   g_serial = 0; // under g_mu

// Game thread only.
bool     g_wasOpen = false;
uint64_t g_builtMs = 0;
uint64_t g_verbMs = 0;
Status   g_status = Status::None;
uint64_t g_statusMs = 0;
struct LastMove { Side from = Side::Bag; int32_t index = -1; uint64_t hash = 0; uint64_t ms = 0; };
LastMove g_last;
std::unordered_map<std::wstring, float> g_volumes;

void EnsureLoaded() {
    std::call_once(g_loadOnce, [] {
        g_enabled.store(coop::config::ResolveFlag(coop::config_registry::rows::ui_classic_inventory),
                        std::memory_order_relaxed);
    });
}

void OnRowChanged() {
    EnsureLoaded();
    g_enabled.store(coop::config::ResolveFlag(::coop::config_registry::rows::ui_classic_inventory),
                    std::memory_order_relaxed);
}

// The same item, wherever it lies on its canvas.
bool SameItem(const II::Item& a, const II::Item& b) {
    return a.classPath == b.classPath && a.name == b.name && a.tag == b.tag && a.key == b.key &&
           a.attachKey == b.attachKey && a.actorData == b.actorData && a.amount == b.amount;
}

bool VolumeOf(const std::wstring& name, float& out) {
    if (name.empty()) return false;
    if (const auto it = g_volumes.find(name); it != g_volumes.end()) {
        out = it->second;
        return true;
    }
    bool valid = false;
    float v = 0.f;
    if (!ue_wrap::prop_gather::VolumeOfName(name, v, valid) || !valid) return false;
    if (g_volumes.size() >= kVolumeCacheCap) g_volumes.clear();
    g_volumes.emplace(name, v);
    out = v;
    return true;
}

bool ReadRows(void* inventory, size_t cap, std::vector<Row>& out) {
    std::vector<II::Item> recs;
    if (!inventory || !ci::ReadContents(inventory, recs, cap)) return false;
    for (size_t i = 0; i < recs.size(); ++i) {
        const II::Item& rec = recs[i];
        if (II::IsEmpty(rec)) continue;
        Row r;
        r.index = static_cast<int32_t>(i);
        r.hash = csw::RecordHash(rec);
        std::wstring name;
        if (!II::ItemName(rec, name)) name = II::ClassLeaf(rec);
        r.name = coop::text::ToUtf8(name);
        r.amount = rec.amount == 0 ? static_cast<uint8_t>(1) : rec.amount;
        float unit = 0.f;
        r.volumeKnown = VolumeOf(rec.name, unit);
        r.volume = unit * static_cast<float>(r.amount);
        out.push_back(std::move(r));
    }
    return true;
}

Totals ReadTotals(void* inventory) {
    Totals t;
    t.known = inventory && ci::CurrentVolume(inventory, t.used) && ci::MaxVolume(inventory, t.max);
    return t;
}

void Build(uint64_t now) {
    Snapshot s;
    void* const bag = cv::PlayerComponent();
    void* const box = cv::ViewedInventory();
    s.bagReadable = ReadRows(bag, kBagCap, s.bag);
    s.bagVolume = ReadTotals(bag);
    s.hasBox = box && box != bag;
    if (s.hasBox) {
        s.boxReadable = ReadRows(box, csw::kMaxRecords, s.box);
        s.boxVolume = ReadTotals(box);
    }
    if (g_status != Status::None && now - g_statusMs > kStatusMs) g_status = Status::None;
    s.status = g_status;
    g_builtMs = now;
    std::lock_guard<std::mutex> lk(g_mu);
    g_snap = std::move(s);
    ++g_serial;
}

void Poll() {
    const uint64_t now = ::GetTickCount64();
    const bool open = g_enabled.load(std::memory_order_relaxed) && cv::IsOpen();
    if (open && (!g_wasOpen || now - g_builtMs >= kBuildMs)) Build(now);
    if (!open) {
        // A closed screen ends the list's pacing: the next opening, or the next session, starts clean.
        g_status = Status::None;
        g_last = LastMove{};
        g_verbMs = 0;
    }
    g_wasOpen = open;
    g_open.store(open, std::memory_order_relaxed);
    g_openSeenMs.store(now, std::memory_order_relaxed);
    g_pollDoneMs.store(now, std::memory_order_relaxed);
    g_pollAskedMs.store(0, std::memory_order_relaxed);
}

void AskPoll(uint64_t now) {
    uint64_t asked = g_pollAskedMs.load(std::memory_order_relaxed);
    if (asked != 0) {
        if (now - asked < kRepostMs) return;
    } else if (now - g_pollDoneMs.load(std::memory_order_relaxed) < kPollMs) {
        return;
    }
    if (!g_pollAskedMs.compare_exchange_strong(asked, now, std::memory_order_relaxed)) return;
    ue_wrap::game_thread::Post([] { Poll(); });
}

Status Unavailable(const char* why) {
    static bool sSaid = false;   // game thread only
    if (!sSaid) {
        sSaid = true;
        UE_LOGW("classic_inventory: %s -- the list's moves do nothing; the game's own screen still works", why);
    }
    return Status::Unavailable;
}

int Cells(float extent) {
    if (!(extent > kMargin) || !(extent < 100000.f)) return 1;
    const int n = static_cast<int>((extent - kMargin) / kCell);
    return n < 1 ? 1 : (n > 8 ? 8 : n);
}

// A place on the open container's canvas for its `slot`-th entry: a centred grid, the centre when the canvas's size
// does not read.
void PlaceFor(size_t slot, float& x, float& y) {
    x = 0.f;
    y = 0.f;
    float w = 0.f, h = 0.f;
    if (!cv::ViewedCanvasSize(w, h)) return;
    const int cols = Cells(w);
    const int rows = Cells(h);
    const int n = static_cast<int>(slot % static_cast<size_t>(cols * rows));
    x = (static_cast<float>(n % cols) - static_cast<float>(cols - 1) * 0.5f) * kCell;
    y = (static_cast<float>(n / cols) - static_cast<float>(rows - 1) * 0.5f) * kCell;
}

Status TryMove(Side from, int32_t index, uint64_t hash, uint64_t now) {
    if (now - g_verbMs < kVerbGapMs) return Status::Wait;
    if (cv::IsDragging()) return Status::Busy;
    void* const bag = cv::PlayerComponent();
    void* const box = cv::ViewedInventory();
    if (!bag || !box || box == bag) return Status::NoContainer;
    void* const src = from == Side::Bag ? bag : box;
    std::vector<II::Item> recs;
    if (!ci::ReadContents(src, recs, from == Side::Bag ? kBagCap : csw::kMaxRecords)) return Status::TooMany;
    if (index < 0 || static_cast<size_t>(index) >= recs.size()) return Status::Changed;
    const size_t at = static_cast<size_t>(index);
    const II::Item& rec = recs[at];
    if (II::IsEmpty(rec) || csw::RecordHash(rec) != hash) return Status::Changed;
    if (g_last.from == from && g_last.index == index && g_last.hash == hash && now - g_last.ms < kSameRowMs)
        return Status::Wait;
    void* const widget = cv::WidgetAt(src, index);
    cv::WidgetEntry held;
    if (!widget || !cv::ReadWidget(widget, held) || held.owner != src || held.index != index ||
        !SameItem(held.item, rec))
        return Unavailable("the screen holds no item widget for a listed entry");

    if (from == Side::Box) {
        g_verbMs = now;
        g_last = LastMove{from, index, hash, now};
        const bool began = cv::TakeFromViewed(widget);
        // The container's own entry says whether the take happened: gone or another record now.
        std::vector<II::Item> after;
        const bool left = ci::ReadContents(box, after, csw::kMaxRecords) && at < after.size() &&
                          (II::IsEmpty(after[at]) || csw::RecordHash(after[at]) != hash);
        return began || left ? Status::None : Status::TakeFailed;
    }

    // A bag entry the host has not settled: the source of a put still asked, or the copy of a take still judged.
    if (car::Unsettled(widget)) return Status::Wait;
    std::vector<II::Item> boxRecs;
    if (!ci::ReadContents(box, boxRecs, csw::kMaxRecords)) return Status::TooMany;
    size_t used = 0;
    for (const II::Item& r : boxRecs)
        if (!II::IsEmpty(r)) ++used;
    float x = 0.f, y = 0.f;
    PlaceFor(used, x, y);
    g_verbMs = now;
    g_last = LastMove{from, index, hash, now};
    if (!cv::PutOnViewed(widget, x, y)) return Unavailable("the screen's drop did not run");
    // Still in the bag: a client's put waits on the host, or the container had no room (the game says so itself).
    std::vector<II::Item> after;
    if (ci::ReadContents(bag, after, kBagCap) && at < after.size() && !II::IsEmpty(after[at]) &&
        SameItem(after[at], rec))
        return Status::NotMovedYet;
    return Status::None;
}

void Move(Side from, int32_t index, uint64_t hash) {
    if (!g_enabled.load(std::memory_order_relaxed) || !cv::IsOpen()) return;
    const uint64_t now = ::GetTickCount64();
    g_status = TryMove(from, index, hash, now);
    g_statusMs = now;
    Build(now);
}

}  // namespace

void SubscribeRow() {
    coop::config::Subscribe(::coop::config_registry::rows::ui_classic_inventory, &OnRowChanged);
}

bool Enabled() {
    EnsureLoaded();
    return g_enabled.load(std::memory_order_relaxed);
}

bool Shown() {
    if (!Enabled()) {
        g_shown.store(false, std::memory_order_relaxed);
        return false;
    }
    const uint64_t now = ::GetTickCount64();
    AskPoll(now);
    const uint64_t seen = g_openSeenMs.load(std::memory_order_relaxed);
    const uint64_t age = seen > now ? 0 : now - seen;
    const uint64_t limit = g_shown.load(std::memory_order_relaxed) ? kStaleShownMs : kStaleMs;
    const bool shown = g_open.load(std::memory_order_relaxed) && age < limit;
    g_shown.store(shown, std::memory_order_relaxed);
    return shown;
}

bool CopySnapshotIfNewer(uint32_t& serial, Snapshot& out) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (serial == g_serial) return false;
    out = g_snap;
    serial = g_serial;
    return true;
}

void RequestMove(Side from, int32_t index, uint64_t hash) {
    const uint64_t at = ::GetTickCount64();
    ue_wrap::game_thread::Post([from, index, hash, at] {
        // A click the game thread could not serve in time (a world load, a stall) is not the player's wish any more.
        if (::GetTickCount64() - at > kClickLifeMs) return;
        Move(from, index, hash);
    });
}

}  // namespace coop::classic_inventory
