// SPDX-License-Identifier: MIT
//
// See footstep_synth.h.

#include "footstep_synth.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <random>
#include <sstream>
#include <utility>

namespace rav {

namespace {

constexpr char   kMagic[] = "RAVFOOT1\n";
constexpr double kSigmaMax = 20.0, kSigmaMin = 0.001, kRho = 7.0;  // the noise levels, from loud to silent
constexpr double kDataScale = 0.5, kPreEmphasis = 0.9;             // how the training sounds were prepared

// A 2nd order Butterworth high pass at 100 Hz, forward then backward (no phase shift).
std::vector<double> HighPass(const std::vector<double>& x)
{
    const double k = std::tan(3.14159265358979323846 * 100.0 / kFootstepRate), q = std::sqrt(2.0);
    const double n = 1.0 / (1.0 + q * k + k * k);
    const double a1 = 2.0 * (k * k - 1.0) * n, a2 = (1.0 - q * k + k * k) * n;
    std::vector<double> y = x;
    for (int pass = 0; pass < 2; ++pass) {
        double x1 = 0.0, x2 = 0.0, y1 = 0.0, y2 = 0.0;
        for (double& v : y) {
            const double in = v;
            v = n * (in - 2.0 * x1 + x2) - a1 * y1 - a2 * y2;
            x2 = x1;
            x1 = in;
            y2 = y1;
            y1 = v;
        }
        std::reverse(y.begin(), y.end());
    }
    return y;
}

}  // namespace

int FootstepModel::MaterialIndex(const std::string& name) const
{
    const auto it = std::find(materials.begin(), materials.end(), name);
    return it == materials.end() ? -1 : static_cast<int>(it - materials.begin());
}

bool ParseFootstepModel(const std::string& bytes, FootstepModel* out)
{
    const size_t head = sizeof(kMagic) - 1;
    if (!out || bytes.compare(0, head, kMagic) != 0) return false;
    const size_t eol = bytes.find('\n', head);
    if (eol == std::string::npos) return false;
    FootstepModel      m;
    std::istringstream line(bytes.substr(head, eol - head));
    line.imbue(std::locale::classic());
    if (!(line >> m.level_lo >> m.level_hi)) return false;
    for (std::string name; line >> name;) m.materials.push_back(name);
    const size_t one = kFootstepSamples * sizeof(float);
    if (m.materials.empty() || bytes.size() != eol + 1 + m.materials.size() * one) return false;
    for (size_t i = 0; i < m.materials.size(); ++i) {
        std::vector<float> d(kFootstepSamples);
        std::memcpy(d.data(), bytes.data() + eol + 1 + i * one, one);
        for (float v : d)
            if (!std::isfinite(v)) return false;
        m.decay.push_back(std::move(d));
    }
    *out = std::move(m);
    return true;
}

double FootstepForce(double strength, bool land)
{
    if (!std::isfinite(strength) || strength <= 0.0) return 0.5;
    const double s = strength * (land ? 2.0 : 1.0);
    const double f = kFootstepMinForce + (kFootstepMaxForce - kFootstepMinForce) * std::log(s / 0.5) / std::log(10.0 / 0.5);
    return std::min(kFootstepMaxForce, std::max(kFootstepMinForce, f));
}

std::vector<float> FootstepNoise(uint64_t seed)
{
    std::mt19937_64                 rng(seed);
    std::normal_distribution<float> normal;
    std::vector<float>              out(kFootstepSamples);
    for (float& v : out) v = normal(rng);
    return out;
}

bool MakeFootstep(const FootstepModel& m, int material, double force, const std::vector<float>& noise,
                  const FootstepDenoise& denoise, const std::function<bool()>& tick, std::vector<float>* out)
{
    const size_t T = kFootstepSamples;
    if (!out || !denoise || noise.size() != T || material < 0 || static_cast<size_t>(material) >= m.decay.size()) return false;
    // From pure noise to the sound, each step going down one noise level (Heun's method, 2 runs of the network a step).
    std::vector<double> level;
    for (int i = 0; i < kFootstepSteps; ++i) {
        const double a = std::pow(kSigmaMax, 1.0 / kRho), b = std::pow(kSigmaMin, 1.0 / kRho);
        level.push_back(std::pow(a + (b - a) * i / (kFootstepSteps - 1), kRho));
    }
    level.push_back(0.0);
    std::vector<float> x(T), y(T), d(T), clean(T);
    for (size_t i = 0; i < T; ++i) x[i] = noise[i] * static_cast<float>(level[0]);
    for (int s = 0; s < kFootstepSteps; ++s) {
        const float a = static_cast<float>(level[static_cast<size_t>(s)]), b = static_cast<float>(level[static_cast<size_t>(s) + 1]);
        if ((tick && !tick()) || !denoise(x.data(), a, clean.data())) return false;
        for (size_t i = 0; i < T; ++i) {
            d[i] = (x[i] - clean[i]) / a;
            y[i] = x[i] + (b - a) * d[i];
        }
        if (b > 0.0f) {
            if ((tick && !tick()) || !denoise(y.data(), b, clean.data())) return false;
            for (size_t i = 0; i < T; ++i) x[i] += (b - a) * (d[i] + (y[i] - clean[i]) / b) * 0.5f;
        } else {
            x = y;
        }
    }
    // Back to a sound: its decay and its low end put back, short fades, then the level of its force.
    const std::vector<float>& decay = m.decay[static_cast<size_t>(material)];
    std::vector<double>       w(T);
    double                    last = 0.0;
    for (size_t i = 0; i < T; ++i) w[i] = last = x[i] / kDataScale * decay[i] + kPreEmphasis * last;
    for (size_t i = 0; i < 240; ++i) w[i] *= static_cast<double>(i) / 239.0;
    for (size_t i = 0; i < 960; ++i) w[T - 960 + i] *= 1.0 - static_cast<double>(i) / 959.0;
    const std::vector<double> h = HighPass(w);
    double                    sum = 0.0;
    for (size_t i = 480; i < 7680; ++i) sum += h[i] * h[i];
    const double db = m.level_lo + force * (m.level_hi - m.level_lo) - 10.0 * std::log10(sum / 7200.0 + 1e-14);
    double       gain = std::pow(10.0, db / 20.0), peak = 0.0;
    for (double v : w) peak = std::max(peak, std::fabs(v));
    if (!std::isfinite(gain) || !std::isfinite(peak)) return false;
    if (peak * gain > 0.99) gain = 0.99 / peak;  // never clipped
    out->resize(T);
    for (size_t i = 0; i < T; ++i) (*out)[i] = static_cast<float>(w[i] * gain);
    return true;
}

std::string FootstepWav(const std::vector<float>& x)
{
    std::string s;
    auto        num = [&s](uint32_t v, int bytes) {
        for (int i = 0; i < bytes; ++i) s.push_back(static_cast<char>((v >> (8 * i)) & 255u));
    };
    const uint32_t size = static_cast<uint32_t>(x.size() * 3), pad = size & 1u;
    s += "RIFF";
    num(36 + size + pad, 4);
    s += "WAVEfmt ";
    num(16, 4);
    num(1, 2);
    num(1, 2);
    num(kFootstepRate, 4);
    num(kFootstepRate * 3, 4);
    num(3, 2);
    num(24, 2);
    s += "data";
    num(size, 4);
    for (float v : x) num(static_cast<uint32_t>(std::lround(std::min(1.0f, std::max(-1.0f, v)) * 8388607.0f)), 3);
    if (pad) s.push_back('\0');
    return s;
}

}  // namespace rav
