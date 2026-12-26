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
    CHECK(std::fabs(FootstepForce(50.0) - 0.5) < 1e-6 && std::fabs(FootstepForce(NAN) - 0.5) < 1e-6);
    CHECK(FootstepForce(0.0) == kFootstepMinForce && FootstepForce(100.0) == kFootstepMaxForce);
    CHECK(FootstepForce(-5.0) == kFootstepMinForce && FootstepForce(20.0) < FootstepForce(80.0));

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

    // The transient: a hit then a quiet body. The hit goes down by what is asked, never under the body, which stays.
    std::vector<float> step(kFootstepSamples, 0.0f);
    for (int i = 0; i < kFootstepSamples; ++i)
        step[static_cast<size_t>(i)] = static_cast<float>(std::sin(i * 0.05) * (i > 2000 && i < 2400 ? 0.5 : 0.01));
    auto rms = [](const std::vector<float>& x, int a, int b) {
        double e = 0.0;
        for (int i = a; i < b; ++i) e += static_cast<double>(x[static_cast<size_t>(i)]) * x[static_cast<size_t>(i)];
        return 10.0 * std::log10(e / (b - a));
    };
    for (double db : {-6.0, -12.0, 5.0}) {
        std::vector<float> y = step;
        ShapeTransient(&y, db);
        CHECK(std::fabs(rms(y, 2100, 2300) - rms(step, 2100, 2300) - db) < 0.2);
        CHECK(std::fabs(rms(y, 6000, 9000) - rms(step, 6000, 9000)) < 0.5);
    }
    std::vector<float> flat = step, untouched = step, silent(kFootstepSamples, 0.0f);
    ShapeTransient(&flat, -60.0);
    CHECK(rms(flat, 2100, 2300) > rms(step, 6000, 9000) - 1.0 && rms(flat, 2100, 2300) < rms(step, 6000, 9000) + 6.0);
    ShapeTransient(&untouched, 0.0);
    CHECK(untouched == step);
    ShapeTransient(&silent, -12.0);
    CHECK(silent == std::vector<float>(kFootstepSamples, 0.0f));
    std::vector<float> loud = step;
    ShapeTransient(&loud, 12.0);
    for (float v : loud) CHECK(std::fabs(v) <= 0.991f);

    // The file name tells how a step was made.
    bool     same = false;
    uint32_t seed = 0;
    CHECK(FootstepFileName("hollow", 0.47, 0.0, 0x1a2b3c4d) == "Footstep_hollow_047_1a2b3c4d.wav");
    for (double db : {0.0, -0.3, -6.5, 4.0, -60.0}) {
        const std::string f = FootstepFileName("a_b", 0.05, db, 0xfffffffeu);
        CHECK(ReadFootstepFileName(f, "a_b", 0.05, db, &same, &seed) && same && seed == 0xfffffffeu);
        CHECK(ReadFootstepFileName(f, "a_b", 0.07, db, &same, &seed) && !same);
        CHECK(ReadFootstepFileName(f, "a_b", 0.05, db - 1.0, &same, &seed) && !same);
        CHECK(!ReadFootstepFileName(f, "a", 0.05, db, &same, &seed));
    }
    for (const char* f : {"", "Footstep_a_050.wav", "Footstep_a_050_1a2b3c4d-glued.wav", "my step.wav", "Footstep_a_050_1a2b3c4d.wav.wav"})
        CHECK(!ReadFootstepFileName(f, "a", 0.5, 0.0, &same, &seed));

    const std::string wav = FootstepWav({0.0f, 1.0f, -1.0f});
    CHECK(wav.size() == 44 + 10 && wav.compare(0, 4, "RIFF") == 0 && wav.compare(36, 4, "data") == 0);
    CHECK(wav.substr(47, 6) == std::string("\xFF\xFF\x7F\x01\x00\x80", 6));

    std::printf(g_fail ? "%d FAILED\n" : "footstep_synth: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
