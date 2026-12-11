// coop/world/custom_content_force.cpp -- see coop/world/custom_content_force.h.

#include "coop/world/custom_content_force.h"

#include "coop/config/config.h"
#include "coop/net/net_clock.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/world/game_rules.h"

#include <cstdint>

namespace coop::custom_content_force {
namespace {

namespace GR = ue_wrap::game_rules;

constexpr uint64_t kStepMs = 1000;

uint64_t g_nextMs = 0;
bool     g_forced = false;  // this module turned the rule on, and it has not been put back

// Put the rule back off where this module turned it on.
void Restore(const char* why) {
    if (!g_forced) return;
    g_forced = false;
    if (GR::ReadCustomContent() == 1 && GR::ForceCustomContent(false))
        UE_LOGI("custom_content_force: %s -- the world rule Custom Content is the save's again (off)", why);
}

}  // namespace

void Tick() {
    const uint64_t now = coop::net::NowMs();
    if (now < g_nextMs) return;
    g_nextMs = now + kStepMs;
    if (!coop::config::ResolveFlag(::coop::config_registry::rows::net_force_custom_content)) {
        Restore("net.force_custom_content off");
        return;
    }
    // 0 off, 1 on, -1 while the GameInstance's rules are not resolvable (booting): try again next second.
    if (GR::ReadCustomContent() != 0) return;
    if (!GR::ForceCustomContent(true)) return;
    g_forced = true;
    UE_LOGI("custom_content_force: the world rule Custom Content was off -- forced on in this running game "
            "(net.force_custom_content; the save's own copy is not written)");
}

void OnDisconnect() {
    Restore("session ended");
    g_nextMs = 0;
}

}  // namespace coop::custom_content_force
