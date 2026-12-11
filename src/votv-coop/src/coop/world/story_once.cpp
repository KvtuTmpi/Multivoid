#include "coop/world/story_once.h"

#include "coop/atomic_file/atomic_file.h"
#include "coop/save/save_transfer.h"
#include "coop/text/utf8_codec.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/paths.h"

#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

namespace coop::story_once {
namespace {

std::set<std::string> g_mem;   // "<slot>\t<key>" said this run (covers a slotless New Game too)

std::wstring File() {
    const std::wstring dir = ue_wrap::paths::ModDataDir();
    return dir.empty() ? std::wstring() : dir + L"\\story_once.txt";
}

std::vector<std::string> ReadLines() {
    std::vector<std::string> lines;
    const std::wstring path = File();
    if (path.empty()) return lines;
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    std::string line;
    while (in && std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) lines.push_back(line);
    }
    return lines;
}

std::string Row(const char* key) {
    return coop::text::ToUtf8(coop::save_transfer::HostSlot()) + "\t" + key;
}

}  // namespace

bool Done(const char* key) {
    const std::string row = Row(key);
    if (g_mem.count(row)) return true;
    if (coop::save_transfer::HostSlot().empty()) return false;
    for (const std::string& l : ReadLines())
        if (l == row) {
            g_mem.insert(row);
            return true;
        }
    return false;
}

void Mark(const char* key) {
    const std::string row = Row(key);
    if (!g_mem.insert(row).second) return;
    UE_LOGI("story_once: '%s' said, never again in this save", key);
    const std::wstring path = File();
    if (coop::save_transfer::HostSlot().empty() || path.empty()) return;
    std::string bytes;
    for (const std::string& l : ReadLines()) {
        if (l == row) return;
        bytes += l + "\n";
    }
    bytes += row + "\n";
    const coop::atomic_file::Result r = coop::atomic_file::Write(std::filesystem::path(path), bytes,
                                                                 coop::atomic_file::Mode::Replace,
                                                                 coop::atomic_file::Sync::ToDisk);
    if (!r.ok()) UE_LOGW("story_once: '%s' was not kept on disk (%s)", key, coop::atomic_file::Describe(r).c_str());
}

}  // namespace coop::story_once
