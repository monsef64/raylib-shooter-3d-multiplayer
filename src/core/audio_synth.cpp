#include "audio_synth.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace rc {
namespace {

constexpr int kSr = 44100;

// Deterministic xorshift RNG so generated sounds (and tests) are stable.
struct Rng {
    uint32_t state;
    explicit Rng(uint32_t seed) : state(seed ? seed : 0x1234567u) {}
    uint32_t Next() {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    }
    float White() { // [-1, 1]
        return static_cast<float>(static_cast<int32_t>(Next() >> 8)) / 8388608.0f;
    }
};

float SoftClip(float x) { return std::tanh(x * 1.15f); }

void Normalize(PcmSfx &sfx, float targetPeak) {
    float peak = PeakAbs(sfx);
    if (peak < 1e-6f) return;
    float scale = targetPeak / peak;
    for (float &s : sfx.samples) s = SoftClip(s * scale * 1.4f);
    // Re-normalise after soft clip so the peak lands on target.
    peak = PeakAbs(sfx);
    if (peak < 1e-6f) return;
    scale = targetPeak / peak;
    for (float &s : sfx.samples) s *= scale;
}

void FadeOut(PcmSfx &sfx, float seconds) {
    int n = static_cast<int>(seconds * sfx.sampleRate);
    int total = static_cast<int>(sfx.samples.size());
    n = std::min(n, total);
    for (int i = 0; i < n; i++) {
        int idx = total - n + i;
        float g = static_cast<float>(i) / static_cast<float>(std::max(1, n)); // 0 -> 1
        sfx.samples[idx] *= static_cast<float>(std::pow(1.0f - g, 1.5));
    }
}

PcmSfx MakeSilent(float seconds) {
    PcmSfx sfx;
    sfx.sampleRate = kSr;
    sfx.samples.assign(static_cast<size_t>(seconds * kSr), 0.0f);
    return sfx;
}

} // namespace

PcmSfx GenerateShot() {
    PcmSfx sfx = MakeSilent(0.35f);
    Rng rng(0xC0FFEEu);
    float lp = 0.0f;        // one-pole lowpassed noise (the "body")
    float phase = 0.0f;     // thump oscillator phase
    float prevWhite = 0.0f; // for a crude highpass on the crack
    for (size_t i = 0; i < sfx.samples.size(); i++) {
        float t = static_cast<float>(i) / kSr;
        float w = rng.White();

        lp += 0.22f * (w - lp);
        float hp = w - prevWhite * 0.96f; // crude differentiator-ish crack
        prevWhite = w;

        // Crack: first 4 ms, mostly high-frequency noise.
        float crackEnv = (t < 0.004f) ? (1.0f - t / 0.004f) : 0.0f;
        float crack = hp * crackEnv * crackEnv * 1.5f;

        // Body: lowpassed noise, ~0.22 s decay.
        float body = lp * std::exp(-t * 17.0f) * 1.5f;

        // Thump: pitch-dropping sine, 150 Hz -> 38 Hz.
        float freq = 38.0f + 112.0f * std::exp(-t * 26.0f);
        phase += freq * 2.0f * 3.14159265f / kSr;
        float thump = std::sin(phase) * std::exp(-t * 13.0f) * 0.85f;

        // Mechanism click ~14 ms in.
        float mech = 0.0f;
        if (t > 0.014f && t < 0.017f) mech = w * 0.35f * (1.0f - (t - 0.014f) / 0.003f);

        sfx.samples[i] = crack + body + thump + mech;
    }
    Normalize(sfx, 0.92f);
    FadeOut(sfx, 0.04f);
    return sfx;
}

// M4 shot with the mechanical action cycle layered between shots, Squad-style:
// muzzle crack/thump, then bolt-carrier rear clack (~30 ms), buffer-spring
// shing (~55 ms), bolt-forward chamber clack (~88 ms) and a casing tink
// (~104 ms) -- so in full-auto the next crack lands right after the action
// sounds of the previous round. Three variants cycle to avoid repetition.
PcmSfx GenerateM4Shot(int variant) {
    const int v = ((variant % 3) + 3) % 3;
    PcmSfx sfx = MakeSilent(0.26f);
    Rng rng(0x4D4152u + static_cast<uint32_t>(v) * 0x9E37u);
    const float rearT = 0.030f + 0.004f * static_cast<float>(v);
    const float springT = 0.053f + 0.003f * static_cast<float>((v + 1) % 3);
    const float chamberT = 0.084f + 0.004f * static_cast<float>((v + 2) % 3);
    const float ejectT = 0.100f + 0.003f * static_cast<float>(v);
    const float rearAmp = 0.42f + 0.08f * static_cast<float>(v);
    const float chamberAmp = 0.55f + 0.07f * static_cast<float>((v + 1) % 3);
    float lp = 0.0f;
    float prevWhite = 0.0f;
    float phase = 0.0f;
    for (size_t i = 0; i < sfx.samples.size(); i++) {
        float t = static_cast<float>(i) / kSr;
        float w = rng.White();
        lp += 0.24f * (w - lp);
        float hp = w - prevWhite * 0.96f;
        prevWhite = w;

        float crackEnv = (t < 0.0035f) ? (1.0f - t / 0.0035f) : 0.0f;
        float crack = hp * crackEnv * crackEnv * 1.6f;
        float body = lp * std::exp(-t * 15.0f) * 1.45f;
        float freq = 42.0f + 105.0f * std::exp(-t * 30.0f);
        phase += freq * 2.0f * 3.14159265f / kSr;
        float thump = std::sin(phase) * std::exp(-t * 16.0f) * 0.8f;

        auto burst = [&](float start, float dur, float amp, float toneFreq, float decay) -> float {
            float dt = t - start;
            if (dt < 0.0f || dt > dur) return 0.0f;
            float env = std::exp(-dt * decay);
            return (w * 0.75f + std::sin(dt * 2.0f * 3.14159265f * toneFreq) * 0.55f) * amp * env;
        };
        float action = burst(rearT, 0.020f, rearAmp, 1750.0f, 150.0f) *
                       (1.0f + 0.05f * static_cast<float>(v)) +
                       burst(chamberT, 0.022f, chamberAmp, 950.0f, 120.0f) +
                       burst(ejectT, 0.025f, 0.26f, 4100.0f, 220.0f);
        // Buffer-spring "shing": short descending metallic sweep.
        float sdt = t - springT;
        if (sdt >= 0.0f && sdt < 0.035f) {
            float ph = sdt / 0.035f;
            float sfreq = 3000.0f - 900.0f * ph;
            float senv = std::sin(3.14159265f * ph);
            action += (std::sin(sdt * 2.0f * 3.14159265f * sfreq) * 0.055f + w * 0.025f) * senv;
        }
        sfx.samples[i] = crack + body + thump + action;
    }
    Normalize(sfx, 0.95f);
    FadeOut(sfx, 0.05f);
    return sfx;
}

// Boot footstep: heel thump (pitched sine drop + lowpassed noise), a short
// sole scrape, and a toe tap near the end. Left/right seeds differ so strides
// alternate subtly.
PcmSfx GenerateFootstep(bool leftFoot) {
    PcmSfx sfx = MakeSilent(0.17f);
    Rng rng(leftFoot ? 0x57E1u : 0xF007u);
    const float lpAlpha = leftFoot ? 0.16f : 0.13f;
    const float thumpStart = leftFoot ? 118.0f : 104.0f;
    float lp = 0.0f;
    float mid = 0.0f;
    float phase = 0.0f;
    for (size_t i = 0; i < sfx.samples.size(); i++) {
        float t = static_cast<float>(i) / kSr;
        float w = rng.White();
        lp += lpAlpha * (w - lp);
        mid += 0.55f * (w - mid);
        float freq = 48.0f + thumpStart * std::exp(-t * 26.0f);
        phase += freq * 2.0f * 3.14159265f / kSr;
        float heelEnv = std::exp(-t * 34.0f);
        float thump = std::sin(phase) * heelEnv * 0.85f;
        float scrapeEnv = (t < 0.015f) ? (t / 0.015f) : std::exp(-(t - 0.015f) * 20.0f);
        float scrape = (t < 0.13f) ? (mid - lp) * scrapeEnv * 0.35f : 0.0f;
        float toe = 0.0f;
        if (t > 0.105f && t < 0.118f) toe = w * 0.25f * (1.0f - (t - 0.105f) / 0.013f);
        sfx.samples[i] = thump + scrape + toe + lp * heelEnv * 0.25f;
    }
    Normalize(sfx, 0.78f);
    FadeOut(sfx, 0.03f);
    return sfx;
}

PcmSfx GenerateHeadshot() {
    // Metallic helmet "dink": two decaying sine pings + a noise tick.
    PcmSfx sfx = MakeSilent(0.16f);
    Rng rng(0xBEEFu);
    for (size_t i = 0; i < sfx.samples.size(); i++) {
        float t = static_cast<float>(i) / kSr;
        float ping = std::sin(t * 2.0f * 3.14159265f * 2350.0f) * std::exp(-t * 38.0f);
        float ping2 = std::sin(t * 2.0f * 3.14159265f * 4100.0f) * std::exp(-t * 90.0f) * 0.6f;
        float tick = rng.White() * std::exp(-t * 140.0f) * 0.5f;
        float knock = std::sin(t * 2.0f * 3.14159265f * 340.0f) * std::exp(-t * 55.0f) * 0.45f;
        sfx.samples[i] = ping + ping2 + tick + knock;
    }
    Normalize(sfx, 0.85f);
    FadeOut(sfx, 0.02f);
    return sfx;
}

PcmSfx GenerateDodgeWhoosh() {
    // Airy dodge sweep: low-passed noise swelling up then down, with a
    // soft descending sine underlayer (body moving through air).
    PcmSfx sfx = MakeSilent(0.30f);
    Rng rng(0xD0D6u);
    float lp = 0.0f;
    float phase = 0.0f;
    for (size_t i = 0; i < sfx.samples.size(); i++) {
        float t = static_cast<float>(i) / kSr;
        float ph = t / 0.30f;
        float w = rng.White();
        float alpha = 0.05f + 0.38f * std::sin(3.14159265f * std::min(1.0f, ph));
        lp += alpha * (w - lp);
        float freq = 320.0f - 190.0f * ph;
        phase += freq * 2.0f * 3.14159265f / kSr;
        float body = std::sin(phase) * 0.18f;
        float env = std::pow(std::sin(3.14159265f * std::min(1.0f, ph)), 1.5f);
        sfx.samples[i] = (lp * 1.6f + body) * env;
    }
    Normalize(sfx, 0.8f);
    FadeOut(sfx, 0.03f);
    return sfx;
}

PcmSfx GenerateHitTick() {
    PcmSfx sfx = MakeSilent(0.07f);
    for (size_t i = 0; i < sfx.samples.size(); i++) {
        float t = static_cast<float>(i) / kSr;
        float env = std::exp(-t * 55.0f);
        float v = std::sin(t * 2.0f * 3.14159265f * 1900.0f) * env;
        sfx.samples[i] = v * 0.7f;
    }
    Normalize(sfx, 0.8f);
    FadeOut(sfx, 0.015f);
    return sfx;
}

PcmSfx GenerateKillConfirm() {
    PcmSfx sfx = MakeSilent(0.22f);
    for (size_t i = 0; i < sfx.samples.size(); i++) {
        float t = static_cast<float>(i) / kSr;
        float freq = (t < 0.09f) ? 1150.0f : 1750.0f;
        float localT = (t < 0.09f) ? t : (t - 0.09f);
        float env = std::exp(-localT * 22.0f);
        float v = std::sin(t * 2.0f * 3.14159265f * freq) * env;
        v += 0.35f * std::sin(t * 2.0f * 3.14159265f * freq * 2.0f) * env;
        sfx.samples[i] = v * 0.6f;
    }
    Normalize(sfx, 0.85f);
    FadeOut(sfx, 0.05f);
    return sfx;
}

PcmSfx GenerateReload() {
    PcmSfx sfx = MakeSilent(1.05f);
    Rng rng(0xBEEFu);
    float lp = 0.0f;
    const float clicks[3] = {0.02f, 0.42f, 0.78f};
    const float pitches[3] = {900.0f, 650.0f, 1250.0f};
    for (size_t i = 0; i < sfx.samples.size(); i++) {
        float t = static_cast<float>(i) / kSr;
        float w = rng.White();
        lp += 0.3f * (w - lp);
        float v = lp * 0.12f; // faint handling noise
        for (int c = 0; c < 3; c++) {
            float dt = t - clicks[c];
            if (dt >= 0.0f && dt < 0.045f) {
                float env = std::exp(-dt * 90.0f);
                v += (w * 0.8f + std::sin(dt * 2.0f * 3.14159265f * pitches[c]) * 0.6f) * env;
            }
        }
        sfx.samples[i] = v;
    }
    Normalize(sfx, 0.8f);
    FadeOut(sfx, 0.05f);
    return sfx;
}

PcmSfx GenerateEmptyClick() {
    PcmSfx sfx = MakeSilent(0.05f);
    Rng rng(0xD00Du);
    for (size_t i = 0; i < sfx.samples.size(); i++) {
        float t = static_cast<float>(i) / kSr;
        float env = std::exp(-t * 140.0f);
        sfx.samples[i] = (rng.White() * 0.8f + std::sin(t * 2.0f * 3.14159265f * 2400.0f) * 0.4f) * env;
    }
    Normalize(sfx, 0.7f);
    FadeOut(sfx, 0.01f);
    return sfx;
}

PcmSfx GenerateSpawnBlip() {
    PcmSfx sfx = MakeSilent(0.16f);
    for (size_t i = 0; i < sfx.samples.size(); i++) {
        float t = static_cast<float>(i) / kSr;
        float freq = 520.0f + 700.0f * (t / 0.16f);
        float env = std::sin(3.14159265f * std::min(1.0f, t / 0.16f));
        sfx.samples[i] = std::sin(t * 2.0f * 3.14159265f * freq) * env * 0.5f;
    }
    Normalize(sfx, 0.7f);
    FadeOut(sfx, 0.02f);
    return sfx;
}

PcmSfx GeneratePistolShot() {
    PcmSfx sfx = MakeSilent(0.18f);
    Rng rng(0x5157u);
    float phase = 0.0f;
    float prevWhite = 0.0f;
    for (size_t i = 0; i < sfx.samples.size(); i++) {
        float t = static_cast<float>(i) / kSr;
        float w = rng.White();
        float hp = w - prevWhite * 0.96f;
        prevWhite = w;
        float crackEnv = (t < 0.003f) ? (1.0f - t / 0.003f) : 0.0f;
        float crack = hp * crackEnv * crackEnv * 1.6f;
        float freq = 60.0f + 130.0f * std::exp(-t * 40.0f);
        phase += freq * 2.0f * 3.14159265f / kSr;
        float thump = std::sin(phase) * std::exp(-t * 30.0f) * 0.7f;
        sfx.samples[i] = crack + thump + w * std::exp(-t * 60.0f) * 0.4f;
    }
    Normalize(sfx, 0.9f);
    FadeOut(sfx, 0.02f);
    return sfx;
}

PcmSfx GenerateKatanaSwing() {
    PcmSfx sfx = MakeSilent(0.24f);
    Rng rng(0x1357u);
    float lp = 0.0f;
    float phase = 0.0f;
    for (size_t i = 0; i < sfx.samples.size(); i++) {
        float t = static_cast<float>(i) / kSr;
        float ph = t / 0.24f;
        float w = rng.White();
        float alpha = 0.04f + 0.5f * ph;
        lp += alpha * (w - lp);
        float freq = 2400.0f + 1800.0f * ph;
        phase += freq * 2.0f * 3.14159265f / kSr;
        float ring = std::sin(phase) * 0.12f;
        float env = std::sin(3.14159265f * std::min(1.0f, ph));
        sfx.samples[i] = (lp * 1.7f + ring) * env;
    }
    Normalize(sfx, 0.8f);
    FadeOut(sfx, 0.03f);
    return sfx;
}

PcmSfx GenerateSniperShot() {
    PcmSfx sfx = MakeSilent(0.85f);
    Rng rng(0x5177u);
    float lp = 0.0f;
    float phase = 0.0f;
    for (size_t i = 0; i < sfx.samples.size(); i++) {
        float t = static_cast<float>(i) / kSr;
        float w = rng.White();
        float crack = w * std::exp(-t * 90.0f) * 1.8f;
        lp += 0.10f * (w - lp);
        float boom = lp * 1.6f * std::exp(-t * 7.0f);
        phase += 52.0f * 2.0f * 3.14159265f / kSr;
        float thump = std::sin(phase) * std::exp(-t * 14.0f) * 0.8f;
        // quiet echo tail so the shot still carries across the map
        float echo = 0.0f;
        size_t back = static_cast<size_t>(0.16f * kSr);
        if (i > back) echo = sfx.samples[i - back] * 0.22f;
        sfx.samples[i] = crack + boom + thump + echo;
    }
    Normalize(sfx, 0.95f);
    FadeOut(sfx, 0.10f);
    return sfx;
}

PcmSfx GenerateGrenadeThrow() {
    PcmSfx sfx = MakeSilent(0.30f);
    Rng rng(0x8642u);
    float lp = 0.0f;
    for (size_t i = 0; i < sfx.samples.size(); i++) {
        float t = static_cast<float>(i) / kSr;
        float ph = t / 0.30f;
        float w = rng.White();
        float alpha = 0.05f + 0.45f * ph;
        lp += alpha * (w - lp);
        float env = std::sin(3.14159265f * std::min(1.0f, ph));
        sfx.samples[i] = lp * 1.5f * env;
    }
    Normalize(sfx, 0.75f);
    FadeOut(sfx, 0.04f);
    return sfx;
}

PcmSfx GenerateExplosionBoom() {
    PcmSfx sfx = MakeSilent(0.9f);
    Rng rng(0x9753u);
    float lp = 0.0f;
    float phase = 0.0f;
    for (size_t i = 0; i < sfx.samples.size(); i++) {
        float t = static_cast<float>(i) / kSr;
        float w = rng.White();
        lp += 0.13f * (w - lp);
        float freq = 30.0f + 55.0f * std::exp(-t * 4.0f);
        phase += freq * 2.0f * 3.14159265f / kSr;
        float boom = std::sin(phase) * 0.85f;
        sfx.samples[i] = (lp * 1.9f + boom) * std::exp(-t * 4.2f);
    }
    Normalize(sfx, 0.95f);
    FadeOut(sfx, 0.12f);
    return sfx;
}

PcmSfx GeneratePickupChime() {
    PcmSfx sfx = MakeSilent(0.18f);
    float phase = 0.0f;
    for (size_t i = 0; i < sfx.samples.size(); i++) {
        float t = static_cast<float>(i) / kSr;
        float freq = (t < 0.08f) ? 880.0f : 1320.0f;
        float localT = (t < 0.08f) ? t : (t - 0.08f);
        phase += freq * 2.0f * 3.14159265f / kSr;
        float env = std::exp(-localT * 18.0f);
        sfx.samples[i] = std::sin(phase) * env * 0.6f;
    }
    Normalize(sfx, 0.8f);
    FadeOut(sfx, 0.04f);
    return sfx;
}

float PeakAbs(const PcmSfx &sfx) {
    float peak = 0.0f;
    for (float s : sfx.samples) peak = std::max(peak, std::abs(s));
    return peak;
}

double RmsLevel(const PcmSfx &sfx) {
    if (sfx.samples.empty()) return 0.0;
    double sum = 0.0;
    for (float s : sfx.samples) sum += static_cast<double>(s) * s;
    return std::sqrt(sum / static_cast<double>(sfx.samples.size()));
}

bool WriteWav16(const std::string &path, const PcmSfx &sfx) {
    FILE *f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const uint32_t sampleRate = static_cast<uint32_t>(sfx.sampleRate);
    const uint32_t dataBytes = static_cast<uint32_t>(sfx.samples.size() * 2);
    auto w32 = [&](uint32_t v) {
        uint8_t b[4] = {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8),
                        static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)};
        std::fwrite(b, 1, 4, f);
    };
    auto w16 = [&](uint16_t v) {
        uint8_t b[2] = {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8)};
        std::fwrite(b, 1, 2, f);
    };
    std::fwrite("RIFF", 1, 4, f);
    w32(36 + dataBytes);
    std::fwrite("WAVE", 1, 4, f);
    std::fwrite("fmt ", 1, 4, f);
    w32(16);
    w16(1); // PCM
    w16(1); // mono
    w32(sampleRate);
    w32(sampleRate * 2); // byte rate
    w16(2);              // block align
    w16(16);             // bits per sample
    std::fwrite("data", 1, 4, f);
    w32(dataBytes);
    for (float s : sfx.samples) {
        float clamped = std::max(-1.0f, std::min(1.0f, s));
        int16_t v = static_cast<int16_t>(clamped * 32767.0f);
        std::fwrite(&v, 2, 1, f);
    }
    std::fclose(f);
    return true;
}

} // namespace rc
