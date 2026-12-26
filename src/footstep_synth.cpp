// SPDX-License-Identifier: MIT
//
// See footstep_synth.h.

#include "footstep_synth.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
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

double FootstepForce(double intensity)
{
    if (!std::isfinite(intensity)) intensity = 50.0;
    return kFootstepMinForce + (kFootstepMaxForce - kFootstepMinForce) * std::min(100.0, std::max(0.0, intensity)) / 100.0;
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

void ShapeTransient(std::vector<float>* x, double db)
{
    const int n = x ? static_cast<int>(x->size()) : 0;
    if (n == 0 || !std::isfinite(db) || std::fabs(db) < 0.05) return;
    // The mean over `half` samples on each side.
    auto smooth = [n](const std::vector<double>& v, int half) {
        std::vector<double> sum(static_cast<size_t>(n) + 1, 0.0), out(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) sum[static_cast<size_t>(i) + 1] = sum[static_cast<size_t>(i)] + v[static_cast<size_t>(i)];
        for (int i = 0; i < n; ++i) {
            const int a = std::max(0, i - half), b = std::min(n, i + half + 1);
            out[static_cast<size_t>(i)] = (sum[static_cast<size_t>(b)] - sum[static_cast<size_t>(a)]) / (b - a);
        }
        return out;
    };
    std::vector<double> power(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) power[static_cast<size_t>(i)] = static_cast<double>((*x)[static_cast<size_t>(i)]) * (*x)[static_cast<size_t>(i)];
    const std::vector<double> level = smooth(smooth(power, kFootstepRate / 500), kFootstepRate / 500);  // over about 4 ms
    const int                 hit = static_cast<int>(std::max_element(level.begin(), level.end()) - level.begin());
    double                    body = 0.0;  // the level right after the transient, 15 to 60 ms after its top
    int                       count = 0;
    for (int i = hit + kFootstepRate * 15 / 1000; i < std::min(n, hit + kFootstepRate * 60 / 1000); ++i, ++count) body += power[static_cast<size_t>(i)];
    if (count == 0 || !(body > 0.0)) return;
    body /= count;
    std::vector<double> gain(static_cast<size_t>(n));  // dB
    for (int i = 0; i < n; ++i) {
        const double over = 10.0 * std::log10(level[static_cast<size_t>(i)] / body + 1e-12);  // dB above the body
        gain[static_cast<size_t>(i)] = std::clamp(over, 0.0, std::fabs(db)) * (db < 0.0 ? -1.0 : 1.0);
    }
    gain = smooth(gain, kFootstepRate / 1000);  // no step in it
    double peak = 0.0;
    for (int i = 0; i < n; ++i) {
        float& v = (*x)[static_cast<size_t>(i)];
        v = static_cast<float>(v * std::pow(10.0, gain[static_cast<size_t>(i)] / 20.0));
        peak = std::max(peak, std::fabs(static_cast<double>(v)));
    }
    if (peak > 0.99)  // never clipped
        for (float& v : *x) v = static_cast<float>(v * 0.99 / peak);
}

namespace {
int ForcePercent(double force) { return static_cast<int>(force * 100.0 + 0.5); }
int TransientTenths(double db) { return static_cast<int>(std::lround(std::clamp(db, -200.0, 200.0) * 10.0)); }
}  // namespace

std::string FootstepFileName(const std::string& gen, double force, double transient_db, uint32_t seed)
{
    char      t[80];
    const int tenths = TransientTenths(transient_db);
    if (tenths == 0) std::snprintf(t, sizeof t, "_%03d_%08x.wav", ForcePercent(force), static_cast<unsigned>(seed));
    else
        std::snprintf(t, sizeof t, "_%03d_%c%d.%ddB_%08x.wav", ForcePercent(force), tenths < 0 ? '-' : '+', std::abs(tenths) / 10,
                      std::abs(tenths) % 10, static_cast<unsigned>(seed));
    return "Footstep_" + gen + t;
}

bool ReadFootstepFileName(const std::string& name, const std::string& gen, double force, double transient_db, bool* same, uint32_t* seed)
{
    const std::string head = "Footstep_" + gen + "_";
    if (name.compare(0, head.size(), head) != 0) return false;
    int      percent = 0, whole = 0, tenth = 0, end = 0;
    char     sign = '+';
    unsigned s = 0;
    const char* t = name.c_str() + head.size();
    if (std::sscanf(t, "%3d_%c%d.%1ddB_%8x.wav%n", &percent, &sign, &whole, &tenth, &s, &end) != 5 || t[end] != '\0' || end == 0 ||
        (sign != '-' && sign != '+')) {
        whole = tenth = end = 0;
        sign = '+';
        if (std::sscanf(t, "%3d_%8x.wav%n", &percent, &s, &end) != 2 || end == 0 || t[end] != '\0') return false;
    }
    if (same) *same = percent == ForcePercent(force) && (whole * 10 + tenth) * (sign == '-' ? -1 : 1) == TransientTenths(transient_db);
    if (seed) *seed = s;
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
