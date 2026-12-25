// SPDX-License-Identifier: MIT
//
// Generated footsteps: the math around the network (src/footstep_synth.h). The network is replaced by the exact answer for
// plain noise, so the whole path runs without the model.

#include "footstep_synth.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

using namespace rav;

static int g_fail = 0;
#define CHECK(c) \
    do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++g_fail; } } while (0)

static std::string ModelBytes(int materials)
{
    std::string s = "RAVFOOT1\n-50 -30";
    for (int i = 0; i < materials; ++i) s += i ? " solid" : " hollow";
    s += "\n";
    for (int i = 0; i < materials; ++i)
        for (int k = 0; k < kFootstepSamples; ++k) {
            const float v = 0.05f * std::exp(-static_cast<float>(k) / 3000.0f);
            char        b[4];
            std::memcpy(b, &v, 4);
            s.append(b, 4);
        }
    return s;
}

static double Rms(const std::vector<float>& x)
{
    double e = 0.0;
    for (size_t i = 480; i < 7680; ++i) e += static_cast<double>(x[i]) * x[i];
    return 10.0 * std::log10(e / 7200.0 + 1e-20);
}

int main()
{
    FootstepModel     m;
    const std::string bytes = ModelBytes(2);
    CHECK(ParseFootstepModel(bytes, &m));
    CHECK(m.materials.size() == 2 && m.MaterialIndex("solid") == 1 && m.MaterialIndex("snow") == -1);
    CHECK(m.level_lo == -50.0 && m.level_hi == -30.0);
    FootstepModel bad;
    CHECK(!ParseFootstepModel(bytes.substr(0, bytes.size() - 1), &bad));
    CHECK(!ParseFootstepModel("RAVFOOT2\n0 1 a\n", &bad));
    CHECK(!ParseFootstepModel("", &bad) && bad.materials.empty());

    // The force: one scale, harder with the strength, held in the range the model knows.
    CHECK(FootstepForce(0.0, false) == 0.5 && FootstepForce(NAN, false) == 0.5);
    CHECK(FootstepForce(0.1, false) == kFootstepMinForce && FootstepForce(50.0, false) == kFootstepMaxForce);
    CHECK(FootstepForce(1.0, false) < FootstepForce(2.7, false) && FootstepForce(2.7, false) < FootstepForce(8.0, false));
    CHECK(FootstepForce(3.0, true) > FootstepForce(3.0, false));

    int  runs = 0;
    auto exact = [&](const float* x, float s, float* clean) {
        ++runs;
        for (int i = 0; i < kFootstepSamples; ++i) clean[i] = x[i] * 0.25f / (0.25f + s * s);
        return true;
    };
    std::vector<float> soft, hard, other;
    CHECK(MakeFootstep(m, 0, 0.1, FootstepNoise(1), exact, nullptr, &soft));
    CHECK(runs == 2 * kFootstepSteps - 1);
    CHECK(MakeFootstep(m, 0, 0.9, FootstepNoise(1), exact, nullptr, &hard));
    CHECK(MakeFootstep(m, 0, 0.9, FootstepNoise(2), exact, nullptr, &other));
    CHECK(soft.size() == static_cast<size_t>(kFootstepSamples));
    CHECK(std::fabs(Rms(hard) - Rms(soft) - 16.0) < 0.01);  // 0.8 of the 20 dB between the two levels
    CHECK(hard != other);                                    // another seed, another sound
    CHECK(soft.front() == 0.0f && soft.back() == 0.0f);
    float peak = 0.0f;
    for (float v : hard) peak = std::max(peak, std::fabs(v));
    CHECK(peak > 0.0f && peak < 1.0f);

    // Stopped, failed, bad input: no sound.
    int ticks = 0;
    CHECK(!MakeFootstep(m, 0, 0.5, FootstepNoise(1), exact, [&] { return ++ticks < 5; }, &soft) && ticks == 5);
    CHECK(!MakeFootstep(m, 0, 0.5, FootstepNoise(1), [](const float*, float, float*) { return false; }, nullptr, &soft));
    CHECK(!MakeFootstep(m, 2, 0.5, FootstepNoise(1), exact, nullptr, &soft));
    CHECK(!MakeFootstep(m, 0, 0.5, std::vector<float>(10), exact, nullptr, &soft));

    const std::string wav = FootstepWav({0.0f, 1.0f, -1.0f});
    CHECK(wav.size() == 44 + 10 && wav.compare(0, 4, "RIFF") == 0 && wav.compare(36, 4, "data") == 0);
    CHECK(wav.substr(47, 6) == std::string("\xFF\xFF\x7F\x01\x00\x80", 6));

    std::printf(g_fail ? "%d FAILED\n" : "footstep_synth: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
