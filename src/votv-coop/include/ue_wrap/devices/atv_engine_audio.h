// ue_wrap/devices/atv_engine_audio.h -- the ATV's own engine sound, driven on a copy nobody on this machine
// drives. The game starts audio_car_start_cue, audio_car_drive_loop and eff_atvExhaust only from the driver's own
// mount, and sets the loop's volume and pitch only from the driver's throttle timeline, so a watching peer's copy
// is silent. These calls drive the same components directly; isDriven, isDrive and the inputs are never written.
// Every name resolves on the instance's class; a miss leaves the feature silent. Game thread.

#pragma once

namespace ue_wrap::atv_engine_audio {

// The loop's volume and pitch multipliers as they stood before Start, for Stop to put back.
struct Saved {
    float volume = 1.f;
    float pitch  = 1.f;
    bool  valid  = false;
};

// Start the engine: the start cue, the loop and the exhaust, as the game's mount does. False, and nothing started,
// when the loop component does not resolve or its SetActive does not dispatch (said once).
bool Start(void* atv, Saved& saved);

// The loop's volume and pitch for a load in 0..1 (0 = idling, 1 = full speed). The pitch range is the game's own
// throttle range (0.5..1.0); the volume tops out at the game's 0.5 and has an idle floor so a standing ATV is heard.
void SetLoad(void* atv, float load);

// Stop the engine: the loop, the start cue and the exhaust off, the loop's multipliers put back, and the game's
// stop sound played when `stopCue`.
void Stop(void* atv, const Saved& saved, bool stopCue);

// Whether the loop component reports itself active. False on any miss.
bool LoopActive(void* atv);

// The loop and the exhaust back on without the start cue: the ATV's own tick can turn them off once.
void Reassert(void* atv);

// The headlights: the game's `lights` flag. SetLights writes it and runs the game's own "upd lights" (the lamps
// and the lamp material; a flat battery turns it back off there). No switch sound. False on any miss.
bool Lights(void* atv);
bool SetLights(void* atv, bool on);

// The game's own isDown (out of fuel, battery or health, underwater, or zapped). False on any miss.
bool IsDown(void* atv);

}  // namespace ue_wrap::atv_engine_audio
