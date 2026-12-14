// coop/interactables/radio_songs.cpp -- see coop/interactables/radio_songs.h.

#include "coop/interactables/radio_songs.h"

#include "coop/config/config.h"
#include "coop/items/radio_item.h"  // IsWalkie: a walkie never takes the music's sound
#include "coop/net/net_clock.h"
#include "coop/net/protocol.h"
#include "coop/player/skin_registry.h"  // PakDirs: the pack's songs sit beside its skins

#include "ue_wrap/core/log.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/devices/music_radio.h"
#include "ue_wrap/devices/tv.h"
#include "ue_wrap/facts/function_row.h"
#include "ue_wrap/world/world_singleton.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <cwctype>
#include <string>
#include <thread>
#include <vector>

namespace coop::radio_songs {
namespace {

namespace MR = ue_wrap::music_radio;

constexpr const wchar_t* kMarker = L"multivoid_radio_songs.txt";  // the names this mod put in the radio folder
constexpr uint64_t kSettleMs = 5000;  // a world's own import_radio has run by then
constexpr uint64_t kNoFile = ~0ull;
constexpr int kImportTries = 3;       // rebuilds of one world's list tried before it is left as the world built it

// The copy: 0 not started, 1 running on its worker, 2 finished (not yet read by the game thread), 3 idle.
std::atomic<int> g_job{0};
std::atomic<int> g_jobWritten{0};
std::wstring g_jobDir;                  // written before the worker starts, read after it finished
std::vector<std::wstring> g_sources;    // likewise
std::vector<std::wstring> g_copiedDirs; // the asset folders a copy finished for (game thread)
bool g_wroteSinceImport = false;        // a copy put a file in place since this world's list was built
int g_importTries = 0;                  // rebuilds tried for this world
void* g_gmSeen = nullptr;
uint64_t g_gmSeenAt = 0;
void* g_doneFor = nullptr;              // the gamemode whose list this module has settled
bool g_noSources = false;               // the pack carries no songs: nothing to do for any world

bool On() {
    static const bool on = coop::config::ResolveFlag(::coop::config_registry::rows::radio_links);
    return on;
}

bool SameDir(const std::wstring& a, const std::wstring& b) { return ::_wcsicmp(a.c_str(), b.c_str()) == 0; }

std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(::towlower(c));
    return s;
}

uint64_t SizeOf(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a)) return kNoFile;
    if (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return kNoFile;
    return (static_cast<uint64_t>(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
}

bool IsDir(const std::wstring& path) {
    const DWORD a = ::GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

// The .mp3 names directly in `dir`.
std::vector<std::wstring> Mp3sIn(const std::wstring& dir) {
    std::vector<std::wstring> out;
    WIN32_FIND_DATAW fd{};
    HANDLE h = ::FindFirstFileW((dir + L"\\*.mp3").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) out.emplace_back(fd.cFileName);
    } while (::FindNextFileW(h, &fd));
    ::FindClose(h);
    std::sort(out.begin(), out.end(), [](const std::wstring& a, const std::wstring& b) { return ::_wcsicmp(a.c_str(), b.c_str()) < 0; });
    return out;
}

std::string Utf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Wide(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// The names this mod put in `radioDir` before, lower case.
std::vector<std::wstring> ReadMarker(const std::wstring& radioDir) {
    std::vector<std::wstring> out;
    FILE* f = nullptr;
    if (::_wfopen_s(&f, (radioDir + L"\\" + kMarker).c_str(), L"rb") != 0 || !f) return out;
    char line[1024];
    while (std::fgets(line, sizeof(line), f)) {
        std::string s(line);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        if (s.empty() || s[0] == '#') continue;
        out.push_back(Lower(Wide(s)));
    }
    std::fclose(f);
    return out;
}

bool WriteMarker(const std::wstring& radioDir, const std::vector<std::wstring>& names) {
    const std::wstring path = radioDir + L"\\" + kMarker;
    const std::wstring tmp = path + L".tmp";
    FILE* f = nullptr;
    if (::_wfopen_s(&f, tmp.c_str(), L"wb") != 0 || !f) return false;
    std::fputs("# Songs the Multivoid friend pack put in this folder (one file name a line). The mod only ever adds or\r\n"
               "# updates these files; delete one here and in this list to remove it. Your own files are never touched.\r\n", f);
    for (const auto& n : names) {
        const std::string u = Utf8(n);
        std::fputs(u.c_str(), f);
        std::fputs("\r\n", f);
    }
    const bool ok = std::fclose(f) == 0;
    return ok && ::MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

// Put the pack's songs in `assets`\radio. Returns the files written. Worker thread: files and the log only.
int CopyInto(const std::wstring& assets, const std::vector<std::wstring>& sources) {
    if (assets.empty()) {
        UE_LOGW("radio_songs: no asset folder (no user name, no LOCALAPPDATA) -- the pack's songs are not copied");
        return 0;
    }
    const std::wstring radio = assets + L"\\radio";
    ::CreateDirectoryW(assets.c_str(), nullptr);  // an existing folder is left as it is
    ::CreateDirectoryW(radio.c_str(), nullptr);
    if (!IsDir(radio)) {
        UE_LOGW("radio_songs: '%ls' could not be made -- the pack's songs are not copied", radio.c_str());
        return 0;
    }
    std::vector<std::wstring> ours = ReadMarker(radio);
    const size_t oursBefore = ours.size();
    std::vector<std::wstring> seen;
    int written = 0, kept = 0, foreign = 0;
    for (const std::wstring& dir : sources) {
        for (const std::wstring& name : Mp3sIn(dir)) {
            const std::wstring low = Lower(name);
            if (std::find(seen.begin(), seen.end(), low) != seen.end()) continue;  // the first folder's wins
            seen.push_back(low);
            if (!ValidName(name)) {
                UE_LOGW("radio_songs: '%ls' skipped -- a song's name must be plain ASCII with no path characters, so "
                        "every player's radio can name it", name.c_str());
                continue;
            }
            const std::wstring src = dir + L"\\" + name;
            const std::wstring dst = radio + L"\\" + name;
            const uint64_t have = SizeOf(dst), want = SizeOf(src);
            const bool isOurs = std::find(ours.begin(), ours.end(), low) != ours.end();
            if (want == kNoFile) continue;
            if (have == want) {
                ++kept;
                continue;
            }
            if (have != kNoFile && !isOurs) {
                ++foreign;
                UE_LOGI("radio_songs: '%ls' is already in the radio folder and is not the pack's -- left as it is",
                        name.c_str());
                continue;
            }
            // Copied beside the target under a name the game's list does not read, then moved into place, so a
            // list built mid-copy never holds half a song.
            const std::wstring part = dst + L".part";
            if (!::CopyFileW(src.c_str(), part.c_str(), FALSE) ||
                !::MoveFileExW(part.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                // A .part left behind is never listed (not an .mp3) and is overwritten by the next try.
                UE_LOGW("radio_songs: '%ls' could not be copied (Windows error %lu)", name.c_str(), ::GetLastError());
                continue;
            }
            ++written;
            if (!isOurs) ours.push_back(low);
        }
    }
    if (ours.size() != oursBefore && !WriteMarker(radio, ours))
        UE_LOGW("radio_songs: the list of the pack's songs in '%ls' could not be written", radio.c_str());
    UE_LOGI("radio_songs: '%ls': %d song(s) copied, %d already there, %d name(s) taken by the player's own files",
            radio.c_str(), written, kept, foreign);
    return written;
}

void StartJob(const std::wstring& assets) {
    g_jobDir = assets;
    g_jobWritten.store(0, std::memory_order_relaxed);
    g_job.store(1, std::memory_order_release);
    std::thread([dir = g_jobDir, sources = g_sources] {
        const int n = CopyInto(dir, sources);
        g_jobWritten.store(n, std::memory_order_relaxed);
        g_job.store(2, std::memory_order_release);
    }).detach();
}

}  // namespace

bool ValidName(const std::wstring& name) {
    if (name.size() < 5 || name.size() > static_cast<size_t>(coop::net::kRadioLinkMax)) return false;
    if (name[0] == L'.' || name[0] == L' ' || name.find(L"..") != std::wstring::npos) return false;
    for (const wchar_t c : name) {
        if (c < 0x20 || c > 0x7E) return false;
        if (std::wcschr(L"\\/:*?\"<>|", c)) return false;
    }
    return ::_wcsicmp(name.c_str() + name.size() - 4, L".mp3") == 0;
}

std::wstring PathOf(const std::wstring& name) {
    if (!ValidName(name)) return std::wstring();
    const std::wstring assets = MR::AssetFolder();
    if (assets.empty()) return std::wstring();
    std::wstring path = assets + L"\\radio\\" + name;
    if (SizeOf(path) == kNoFile) return std::wstring();
    std::replace(path.begin(), path.end(), L'\\', L'/');  // as the game's list writes it (normalizefilename)
    return path;
}

std::vector<std::wstring> List() {
    const std::wstring assets = MR::AssetFolder();
    if (assets.empty()) return {};
    return Mp3sIn(assets + L"\\radio");
}

std::vector<std::wstring> PackList() {
    const std::wstring assets = MR::AssetFolder();
    if (assets.empty()) return {};
    const std::wstring radio = assets + L"\\radio";
    const std::vector<std::wstring> ours = ReadMarker(radio);  // lower case
    std::vector<std::wstring> out;
    for (const std::wstring& name : Mp3sIn(radio))
        if (ValidName(name) && std::find(ours.begin(), ours.end(), Lower(name)) != ours.end()) out.push_back(name);
    return out;
}

namespace {

namespace SG = ue_wrap::script_gate;

// Every radio holds the one shared media player, and its ReceiveBeginPlay Closes that player: any radio, ATV or
// walkie that begins play mid-song (a spawn, a peer's copy, a prop put down) cut the song playing on another radio.
// Around that BeginPlay the radio's player member is nulled while another radio of this world has a track open, so
// its Close lands on nothing; after it, the member is put back and its sound bound as the BeginPlay would have.
UE_FACT_FN(kRowRadioBeginPlay, "radio_songs", L"prop_radio_internet_C", L"ReceiveBeginPlay", Declared);
constexpr int kTagBeginPlay = 0x52444C10;
bool g_beginWatched = false;
struct Kept {
    void* radio;
    void* player;
};
std::vector<Kept> g_kept;  // radios inside their BeginPlay with the player member nulled

SG::Verdict OnRadioBeginPlayPre(const SG::Call& call) {
    void* radio = call.object;
    void* player = MR::Player(radio);
    if (!player) return SG::Verdict::Run;
    // A walkie is no music radio: its BeginPlay neither closes the shared player nor binds its sound to it.
    if (coop::radio_item::IsWalkie(radio)) {
        if (MR::SetPlayerMember(radio, nullptr)) g_kept.push_back({radio, player});
        return SG::Verdict::Run;
    }
    bool other = false;
    for (void* r : MR::FindAll())
        if (r != radio && MR::Player(r) == player) other = true;
    if (!other || !(ue_wrap::tv::Duration(radio) > 0.0)) return SG::Verdict::Run;  // nothing open: the Close is harmless
    if (!MR::SetPlayerMember(radio, nullptr)) return SG::Verdict::Run;
    g_kept.push_back({radio, player});
    return SG::Verdict::Run;
}

void OnRadioBeginPlayPost(const SG::Call& call) {
    for (size_t i = g_kept.size(); i-- > 0;) {
        if (g_kept[i].radio != call.object) continue;
        const Kept k = g_kept[i];
        g_kept.erase(g_kept.begin() + static_cast<std::ptrdiff_t>(i));
        MR::SetPlayerMember(k.radio, k.player);
        if (coop::radio_item::IsWalkie(k.radio)) {
            const bool off = MR::UnbindSound(k.radio);
            UE_LOGI("radio_songs: a walkie began play -- its sound kept off the music player (%d)", off ? 1 : 0);
            return;
        }
        const bool bound = MR::BindSound(k.radio, k.player);
        UE_LOGI("radio_songs: a radio began play mid-song -- its BeginPlay's Close skipped, the song plays on (sound "
                "bound %d)", bound ? 1 : 0);
        return;
    }
}

}  // namespace

void Tick() {
    if (!g_beginWatched) {   // also with radio links off: a walkie must never take the music radio's sound
        g_beginWatched = true;
        if (!SG::WatchName(kRowRadioBeginPlay, kTagBeginPlay, &OnRadioBeginPlayPre, &OnRadioBeginPlayPost))
            UE_LOGW("radio_songs: the radio's BeginPlay watch was refused -- a radio that begins play mid-song still "
                    "cuts the song");
    }
    if (!On()) return;
    if (g_job.load(std::memory_order_acquire) == 0) {
        for (const std::wstring& dir : coop::skins::PakDirs())
            if (IsDir(dir + L"\\radio_music")) g_sources.push_back(dir + L"\\radio_music");
        if (g_sources.empty()) {
            UE_LOGI("radio_songs: no radio_music folder beside the pack -- no songs to put on the music radio");
            g_job.store(3, std::memory_order_release);
            g_noSources = true;
            return;
        }
        StartJob(MR::DefaultAssetFolder());
        return;
    }
    if (g_noSources) return;
    void* gm = ue_wrap::world_singleton::Gamemode();
    const uint64_t now = coop::net::NowMs();
    if (gm && gm != g_gmSeen) {  // read before the copy's state, so a copy finishing now marks this world's list
        g_gmSeen = gm;
        g_gmSeenAt = now;
        g_importTries = 0;
        // A new world builds its own list as it loads, from what is in the folder by then: a copy that finished
        // before is in it. A copy still running may land after, and marks the list again when it finishes.
        g_wroteSinceImport = false;
    }
    const int job = g_job.load(std::memory_order_acquire);
    if (job == 1) return;
    if (job == 2) {
        g_copiedDirs.push_back(g_jobDir);
        if (g_jobWritten.load(std::memory_order_relaxed) > 0) g_wroteSinceImport = true;
        g_job.store(3, std::memory_order_release);
    }
    if (!gm) return;
    if (gm == g_doneFor || now - g_gmSeenAt < kSettleMs) return;
    // A world that names its own asset folder reads its songs from there: they are copied there too, once.
    const std::wstring assets = MR::AssetFolder();
    const bool copied = std::any_of(g_copiedDirs.begin(), g_copiedDirs.end(),
                                    [&](const std::wstring& d) { return SameDir(d, assets); });
    if (!copied && !assets.empty()) {
        UE_LOGI("radio_songs: this world's asset folder is '%ls' -- the pack's songs are copied there too", assets.c_str());
        StartJob(assets);
        return;
    }
    if (!g_wroteSinceImport) {  // nothing was added since the list was last rebuilt: the world's own list holds it
        g_doneFor = gm;  // once per world
        return;
    }
    // A copy this process made landed after this world's own list was built: the list is built again. A rebuild that
    // did not run is tried again after another settle, up to kImportTries times for this world.
    const bool ran = MR::ImportRadio();
    ++g_importTries;
    if (ran) {
        g_wroteSinceImport = false;
        g_doneFor = gm;  // once per world
    } else if (g_importTries >= kImportTries) {
        g_doneFor = gm;  // given up for this world; the next world's own list reads the folder as it loads
        UE_LOGW("radio_songs: the gamemode's radio list could not be rebuilt (%d tries) -- the pack's songs copied "
                "since this world loaded show from the next world's load", g_importTries);
        return;
    } else {
        g_gmSeenAt = now;
    }
    UE_LOGI("radio_songs: the gamemode's radio list rebuilt with the pack's songs: %d (try %d)", ran ? 1 : 0,
            g_importTries);
}

}  // namespace coop::radio_songs
