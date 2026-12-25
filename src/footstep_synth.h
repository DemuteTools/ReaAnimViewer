// SPDX-License-Identifier: MIT
//
// Generated footsteps, the math around the neural network (sound_generate.h runs the network): from noise to one footstep.
// Same steps and settings as the training project's renders, so RAV's sounds are the ones approved there.
// Pure (no REAPER, no network): host-tested (tests/footstep_synth_test.cpp).

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace rav {

constexpr int    kFootstepSamples = 16384;  // at 48 kHz
constexpr int    kFootstepRate = 48000;
constexpr int    kFootstepSteps = 50;       // the approved quality: fewer is faster but audibly worse
constexpr double kFootstepMinForce = 0.05, kFootstepMaxForce = 0.95;

// The model's own data (footsteps.dat): its sounds by name and, for each, the average decay it was trained with.
struct FootstepModel {
    std::vector<std::string>        materials;
    double                          level_lo = 0.0, level_hi = 0.0;  // dB: the levels of force 0 and force 1
    std::vector<std::vector<float>> decay;                           // per material, kFootstepSamples values
    int MaterialIndex(const std::string& name) const;                // -1 = unknown
};
// "RAVFOOT1", a text line `lo hi name name...`, then the decays as 32-bit floats. False (out untouched) when damaged.
bool ParseFootstepModel(const std::string& bytes, FootstepModel* out);

// A footstep's force (0.05..0.95) from its event's strength (leg/s): the same scale for every clip, so a run is always
// harder than a walk. Measured on the test clips: walks 1 to 2.7, runs 6 to 10. `land` = a jump's landing, whose
// strength is the hips' speed (about half a foot's). A strength that is not known gives the middle.
double FootstepForce(double strength, bool land);

// The network: the clean signal it sees in `x` at noise level `sigma` (both kFootstepSamples long). False = failed.
using FootstepDenoise = std::function<bool(const float* x, float sigma, float* clean)>;

// The random signal a footstep starts from (`seed`: another one gives another footstep).
std::vector<float> FootstepNoise(uint64_t seed);
// One footstep from that noise. `tick` is called between the network's runs; false stops. False = stopped or failed.
bool MakeFootstep(const FootstepModel& m, int material, double force, const std::vector<float>& noise,
                  const FootstepDenoise& denoise, const std::function<bool()>& tick, std::vector<float>* out);

// A mono 24-bit WAV file's bytes.
std::string FootstepWav(const std::vector<float>& x);

}  // namespace rav
