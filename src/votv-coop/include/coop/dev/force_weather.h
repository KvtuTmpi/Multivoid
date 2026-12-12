// coop/dev/force_weather.h -- snow toggle (host-authoritative), driven by the
// ImGui dev menu (Host tools > World).
//
// Snow is the unambiguous weather visual (intComs_triggerSnow fans out to 53 BP
// listeners: particles + ground accumulation + sky tint). Host-only: the host
// broadcasts a WeatherState packet and the client mirrors via ApplyFromHost; a
// client SetSnow is a no-op (weather is host-authoritative).
//
// There is no hotkey for it: dev features live in the F1 menu rather than on
// ad-hoc keys. The action lives behind ui::dev_menu's Snow checkbox, which
// calls SetSnow().

#pragma once

namespace coop::net { class Session; }

namespace coop::dev::force_weather {

// Cache the Session pointer so SetSnow can verify host role. Called from harness
// boot. Mirrors restore_vitals::SetSession.
void SetSession(coop::net::Session* session);

// Set snow on/off. HOST-only -- on a client this logs + no-ops (weather is
// host-authoritative). Dispatches DebugForceSnow on the game thread; the host's
// POST observer broadcasts the WeatherState to clients. Safe off the game thread.
void SetSnow(bool on);

// Current snow toggle state (for the menu checkbox). Lock-free.
bool IsSnowOn();

// Link's Song of Storms (link_ocarina_host): start rain through the cycle's own causeRain + setRainProperties
// (weather_rain::DebugForceRain), so the host's POST observers broadcast the WeatherState to every peer. `thunder`
// = a thunderstorm: heavy rain and a high rainLightningChance, so the host's own timerLightning strikes (and
// weather_lightning carries each strike). The rain keeps a natural auto-stop chance, so it ends the game's way.
// HOST only (false on a client), GAME THREAD only (the ocarina's request already runs there).
bool StartStorm(bool thunder);

}  // namespace coop::dev::force_weather
