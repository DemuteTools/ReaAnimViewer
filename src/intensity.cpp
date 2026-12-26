// SPDX-License-Identifier: MIT
//
// See intensity.h.

#include "intensity.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "auto_detect.h"
#include "auto_types.h"
#include "event_list.h"
#include "tagging_signal.h"

namespace rav {

namespace {

constexpr double kRange = 20.0;     // a signal reads 0 at a twentieth of its peak
constexpr double kLegMetres = 0.9;  // a rule measures metres: an adult's leg, for the scale of Step

std::vector<std::string> Lines(const std::string& s)
{
    std::vector<std::string> out;
    for (size_t at = 0; at < s.size();) {
        const size_t e = s.find('\n', at);
        out.push_back(s.substr(at, e == std::string::npos ? std::string::npos : e - at));
        if (e == std::string::npos) break;
        at = e + 1;
    }
    return out;
}

std::string Joined(const std::vector<std::string>& lines)
{
    std::string out;
    for (const std::string& l : lines) out += l + "\n";
    return out;
}

std::string Trimmed(const std::string& l)
{
    const size_t a = l.find_first_not_of(" \t\r");
    return a == std::string::npos ? std::string() : l.substr(a, l.find_last_not_of(" \t\r") - a + 1);
}

bool Word(const std::string& line, const char* w)
{
    const std::string t = Trimmed(line), k = w;
    return t.compare(0, k.size(), k) == 0 && (t.size() == k.size() || t[k.size()] == ' ');
}

struct TakeLines {
    size_t end = 0;                      // past the take's last line
    size_t src0 = 0, src1 = 0;           // its <SOURCE block [src0, src1), src1 0 = none
    size_t env0 = 0, env1 = 0;           // its <VOLENV block, env1 0 = none
    bool   found = false;
};

// The lines of take `take` of an item chunk: the first take follows the item's own fields, the others start at "TAKE".
TakeLines FindTake(const std::vector<std::string>& l, int take)
{
    TakeLines r;
    int       depth = 0, k = 0;
    size_t    open = 0;
    for (size_t i = 0; i < l.size(); ++i) {
        const std::string t = Trimmed(l[i]);
        if (t.empty()) continue;
        if (t[0] == '<') {
            if (++depth == 2) open = i;
            continue;
        }
        if (t == ">") {
            --depth;
            if (depth == 0) {
                if (k == take) r.found = true, r.end = i;
                return r;
            }
            if (depth == 1 && k == take) {
                if (Word(l[open], "<SOURCE")) r.src0 = open, r.src1 = i + 1;
                if (Word(l[open], "<VOLENV")) r.env0 = open, r.env1 = i + 1;
            }
            continue;
        }
        if (depth == 1 && Word(l[i], "TAKE")) {
            if (k == take) {
                r.found = true;
                r.end = i;
                return r;
            }
            ++k;
        }
    }
    return r;
}

double Db(double amp) { return 20.0 * std::log10(std::max(amp, 1e-6)); }

// The points between a and b that a straight line would leave more than 0.4 dB away.
void Simplify(const std::vector<EnvPoint>& in, size_t a, size_t b, std::vector<char>& keep)
{
    if (b <= a + 1) return;
    double worst = 0.4;
    size_t at = 0;
    for (size_t i = a + 1; i < b; ++i) {
        const double u = (in[i].t - in[a].t) / std::max(1e-9, in[b].t - in[a].t);
        const double e = std::fabs(Db(in[a].amp + (in[b].amp - in[a].amp) * u) - Db(in[i].amp));
        if (e > worst) worst = e, at = i;
    }
    if (!at) return;
    keep[at] = 1;
    Simplify(in, a, at, keep);
    Simplify(in, at, b, keep);
}

}  // namespace

double EventIntensity(const Block& b, double strength)
{
    if (!std::isfinite(strength) || strength <= 0.0) return kNoIntensity;
    AutoKind k = AutoKind::Step;
    char     side = 'B';
    if (AutoBlockKind(b, &k, &side)) return AutoIntensity(AutoTypeOfKind(k), strength);
    if (IsAutoBlock(b)) return kNoIntensity;
    // A rule: its strength is a total speed unless its signal says otherwise.
    SignalSpec s = b.strength_signal;
    if (s.bones.empty() && !b.conditions.empty()) {
        s = b.conditions.front().signal;
        s.measure = Measure::Speed;
    }
    if (UnitOf(s) != SignalUnit::MetrePerSecond) return kNoIntensity;
    return AutoIntensity(AutoType::Step, strength / kLegMetres);
}

double ShownIntensity(const std::vector<ShownEvent>& shown, const std::vector<Block>& blocks, const ShownEvent& e)
{
    if (e.block < 0 || static_cast<size_t>(e.block) >= blocks.size()) return kNoIntensity;
    double strength = e.strength;
    if (e.kind == ShownKind::User && !(strength > 0.0)) {
        double best = 0.5;  // s
        for (const ShownEvent& x : shown)
            if (x.kind == ShownKind::Suppressed && x.block == e.block && x.strength > 0.0 && std::fabs(x.t - e.t) < best) {
                best = std::fabs(x.t - e.t);
                strength = x.strength;
            }
    }
    return EventIntensity(blocks[static_cast<size_t>(e.block)], strength);
}

double StopTimeOf(const std::vector<ShownEvent>& shown, const std::vector<Block>& blocks, size_t event, bool* at_stop)
{
    if (at_stop) *at_stop = false;
    auto kind_of = [&](const ShownEvent& e, AutoKind* k, char* side) {
        return (e.kind == ShownKind::Detected || e.kind == ShownKind::User) && e.block >= 0 &&
               static_cast<size_t>(e.block) < blocks.size() && AutoBlockKind(blocks[static_cast<size_t>(e.block)], k, side);
    };
    AutoKind k = AutoKind::Step;
    char     side = 'B';
    if (event >= shown.size() || !kind_of(shown[event], &k, &side)) return -1.0;
    if (AutoStartKindOfStop(k) != k) {
        if (at_stop) *at_stop = true;
        return -1.0;
    }
    const AutoKind stop = AutoStopKindOf(k);
    if (stop == k) return -1.0;
    const double t = shown[event].t;
    double       end = -1.0, next = -1.0;
    for (const ShownEvent& e : shown) {
        AutoKind ek = AutoKind::Step;
        char     es = 'B';
        if (e.t <= t || !kind_of(e, &ek, &es) || es != side) continue;
        if (ek == stop && blocks[static_cast<size_t>(e.block)].enabled && (end < 0.0 || e.t < end)) end = e.t;
        if (ek == k && (next < 0.0 || e.t < next)) next = e.t;
    }
    return end >= 0.0 && (next < 0.0 || end <= next + 1e-9) ? end : -1.0;
}

std::vector<TimedValue> SpanIntensity(const std::vector<double>& lane, double rate_hz, double t0, double t1, double peak)
{
    std::vector<TimedValue> out;
    if (!(rate_hz > 0.0) || !(t1 > t0) || lane.empty()) return out;
    const double step = std::max(1.0 / rate_hz, 0.005);
    const int    n = std::max(2, static_cast<int>(std::ceil((t1 - t0) / step)));
    double       top = 0.0;
    for (int i = 0; i <= n; ++i) {
        const double t = (t1 - t0) * i / n;
        const double v = std::fabs(InterpSample(lane, (t0 + t) * rate_hz));
        out.push_back({t, std::isfinite(v) ? v : 0.0});
        top = std::max(top, out.back().v);
    }
    for (TimedValue& p : out)
        p.v = top > 0.0 ? peak * std::clamp(1.0 + std::log(std::max(p.v, 1e-12) / top) / std::log(kRange), 0.0, 1.0) : peak;
    return out;
}

std::vector<EnvPoint> SpanEnvelope(const std::vector<TimedValue>& span, const std::function<double(double)>& db_at, double length)
{
    std::vector<EnvPoint> all, out;
    if (span.size() < 2 || !(length > 0.0) || !(span.back().t > 0.0)) return out;
    for (const TimedValue& p : span) all.push_back({p.t / span.back().t * length, std::pow(10.0, db_at(p.v) / 20.0)});
    std::vector<char> keep(all.size(), 0);
    keep.front() = keep.back() = 1;
    Simplify(all, 0, all.size() - 1, keep);
    for (size_t i = 0; i < all.size(); ++i)
        if (keep[i]) out.push_back({std::round(all[i].t * 1e4) / 1e4, std::round(all[i].amp * 1e6) / 1e6});  // as EnvelopeHash reads it
    return out;
}

std::vector<EnvPoint> StretchEnvelope(std::vector<EnvPoint> env, double k)
{
    if (k > 0.0 && std::isfinite(k))
        for (EnvPoint& p : env) p.t *= k;
    return env;
}

uint32_t EnvelopeHash(const std::vector<EnvPoint>& env)
{
    if (env.empty()) return 0;
    uint32_t h = 2166136261u;
    auto     add = [&h](double v) {
        const long long n = std::llround(v);
        for (int i = 0; i < 8; ++i) h = (h ^ static_cast<uint32_t>((n >> (8 * i)) & 0xFF)) * 16777619u;
    };
    for (const EnvPoint& p : env) {
        add(p.t * 1e4);
        add(p.amp * 1e6);
    }
    return h ? h : 1u;
}

std::vector<EnvPoint> ChunkTakeVolume(const std::string& chunk, int take, bool* fader)
{
    if (fader) *fader = false;
    std::vector<EnvPoint>          out;
    const std::vector<std::string> l = Lines(chunk);
    const TakeLines                t = FindTake(l, take);
    if (!t.found || !t.env1) return out;
    for (size_t i = t.env0 + 1; i + 1 < t.env1; ++i) {
        const std::string s = Trimmed(l[i]);
        if (Word(s, "ACT") && s.size() > 4 && std::atoi(s.c_str() + 4) == 0) return {};
        if (Word(s, "VOLTYPE") && fader) *fader = std::atoi(s.c_str() + 7) != 0;
        if (!Word(s, "PT")) continue;
        char*        end = nullptr;
        const double at = std::strtod(s.c_str() + 2, &end);
        out.push_back({at, std::strtod(end, nullptr)});
    }
    return out;
}

std::string ChunkWithTakeVolume(const std::string& chunk, int take, const std::vector<EnvPoint>& env)
{
    std::vector<std::string> l = Lines(chunk);
    TakeLines                t = FindTake(l, take);
    if (!t.found) return chunk;
    std::vector<std::string> block;
    if (!env.empty()) {
        block = {"<VOLENV", "ACT 1 -1", "VIS 1 1 1", "LANEHEIGHT 0 0", "ARM 0", "DEFSHAPE 0 -1 -1"};
        for (const EnvPoint& p : env) {
            char buf[96];
            std::snprintf(buf, sizeof buf, "PT %.10g %.10g 0", p.t, p.amp);
            block.push_back(buf);
        }
        block.push_back(">");
    }
    size_t at = t.src1 ? t.src1 : t.end;
    if (t.env1) {
        l.erase(l.begin() + static_cast<long>(t.env0), l.begin() + static_cast<long>(t.env1));
        at = t.env0;
    }
    l.insert(l.begin() + static_cast<long>(at), block.begin(), block.end());
    return Joined(l);
}

std::string ChunkWithLoopedPart(const std::string& chunk, int take, double start, double length)
{
    std::vector<std::string> l = Lines(chunk);
    const TakeLines          t = FindTake(l, take);
    if (!t.found || !t.src1 || !(length > 0.0)) return {};
    char buf[128];
    std::snprintf(buf, sizeof buf, "LENGTH %.10g", length);
    const std::string len = buf;
    if (Trimmed(l[t.src0]) == "<SOURCE SECTION") {  // already a part of a file: a part of that part
        for (size_t i = t.src0 + 1; i < t.src1 && Trimmed(l[i])[0] != '<'; ++i) {
            if (Word(l[i], "LENGTH")) l[i] = len;
            if (Word(l[i], "STARTPOS")) start += std::atof(Trimmed(l[i]).c_str() + 8);
        }
        for (size_t i = t.src0 + 1; i < t.src1 && Trimmed(l[i])[0] != '<'; ++i)
            if (Word(l[i], "STARTPOS")) {
                std::snprintf(buf, sizeof buf, "STARTPOS %.10g", start);
                l[i] = buf;
            }
        return Joined(l);
    }
    l.insert(l.begin() + static_cast<long>(t.src1), ">");
    std::snprintf(buf, sizeof buf, "STARTPOS %.10g", start);
    std::snprintf(buf + 64, 64, "OVERLAP %.6g", std::min(0.01, length * 0.25));
    const std::vector<std::string> head = {"<SOURCE SECTION", len, buf, buf + 64};
    l.insert(l.begin() + static_cast<long>(t.src0), head.begin(), head.end());
    return Joined(l);
}

}  // namespace rav
