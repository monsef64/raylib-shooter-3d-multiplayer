// audio_synth.h -- procedural sound generation (no audio assets required).
// All effects are synthesised sample-by-sample into mono float PCM at
// runtime; the same recipes (see tools/gen_sounds.py) can be exported to
// assets/sfx/*.wav. The game prefers the WAV files when present and falls
// back to this synthesis, so it never depends on external audio files.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace rc {

struct PcmSfx {
    int sampleRate = 44100;
    std::vector<float> samples; // mono, nominal range [-1, 1]
    bool Empty() const { return samples.empty(); }
    float Duration() const {
        return sampleRate > 0 ? static_cast<float>(samples.size()) / sampleRate : 0.0f;
    }
};

PcmSfx GenerateShot();        // layered gunshot: crack + noise body + thump
PcmSfx GenerateM4Shot(int variant); // M4 shot + bolt-cycle sequence between shots (3 variants)
PcmSfx GenerateFootstep(bool leftFoot); // boot heel thump + sole scrape + toe tap
PcmSfx GenerateHitTick();     // short confirmation blip when you land a hit
PcmSfx GenerateKillConfirm(); // two-tone chime on a kill
PcmSfx GenerateReload();      // mag out / mag in / charging-handle clicks
PcmSfx GenerateEmptyClick();  // dry-fire click
PcmSfx GenerateSpawnBlip();   // soft respawn cue
PcmSfx GeneratePistolShot();  // short sharp crack
PcmSfx GenerateKatanaSwing(); // knife whoosh (legacy name)
PcmSfx GenerateSniperShot();  // heavy long crack + echo tail
PcmSfx GenerateGrenadeThrow();// hand throw whoosh
PcmSfx GenerateExplosionBoom();// deep explosion rumble
PcmSfx GeneratePickupChime(); // pickup jingle
PcmSfx GenerateHeadshot();    // bright metallic "dink" for a headshot hit
PcmSfx GenerateDodgeWhoosh(); // airy sweep when a dodge-roll triggers

float PeakAbs(const PcmSfx &sfx);
double RmsLevel(const PcmSfx &sfx);

// Write a 16-bit PCM mono WAV. Used by tests and the export tool path.
bool WriteWav16(const std::string &path, const PcmSfx &sfx);

} // namespace rc
