// SPDX-License-Identifier: MIT
//
// The Built-in Parameter Intensity (0..100, intensity.h) read by a library: a node's volume curve (Intensity -> dB, on
// top of its volume) and a Switch Group whose value follows it. Pure, header only: sound_switch.cpp reads both.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "sound_model.h"

namespace rav {

constexpr double kCurveMinDb = -48.0, kCurveMaxDb = 12.0;
constexpr int    kCurveShapeCount = 5;

inline const char* CurveShapeName(CurveShape s)
{
    static const char* const k[kCurveShapeCount] = {"Linear", "Log", "Exp", "S", "Constant"};
    const int                i = static_cast<int>(s);
    return i >= 0 && i < kCurveShapeCount ? k[i] : k[0];
}

// How far along a segment `u` (0..1) reaches: fast first (Log), slow first (Exp), eased (S), held to its end (Constant).
inline double CurveShapeAt(CurveShape s, double u)
{
    u = std::clamp(u, 0.0, 1.0);
    switch (s) {
    case CurveShape::Log: return 1.0 - std::pow(1.0 - u, 2.5);
    case CurveShape::Exp: return std::pow(u, 2.5);
    case CurveShape::S: return u * u * (3.0 - 2.0 * u);
    case CurveShape::Constant: return u >= 1.0 ? 1.0 : 0.0;
    default: return u;
    }
}

// The curve a volume starts with: 12 dB quieter at 0, as it is at 100.
inline std::vector<LevelPoint> NewLevelCurve()
{
    return {{0.0, -12.0, CurveShape::Linear}, {100.0, 0.0, CurveShape::Linear}};
}

// The curve's dB at an Intensity; 0 without a curve.
inline double LevelDb(const std::vector<LevelPoint>& c, double intensity)
{
    if (c.empty() || !std::isfinite(intensity)) return 0.0;
    if (intensity <= c.front().x) return c.front().db;
    for (size_t i = 0; i + 1 < c.size(); ++i) {
        if (intensity >= c[i + 1].x) continue;
        const double w = c[i + 1].x - c[i].x;
        return c[i].db + (c[i + 1].db - c[i].db) * CurveShapeAt(c[i].shape, w > 0.0 ? (intensity - c[i].x) / w : 1.0);
    }
    return c.back().db;
}

// `of` a node and its parents, summed.
template <class Of>
double PathSum(const SoundLibrary& lib, const std::string& node, const Of& of)
{
    double      db = 0.0;
    std::string uid = node;
    for (size_t guard = 0; guard <= lib.nodes.size() && !uid.empty(); ++guard) {
        const SoundNode* n = nullptr;
        for (const SoundNode& x : lib.nodes)
            if (x.uid == uid) n = &x;
        if (!n) break;
        db += of(*n);
        uid = n->parent;
    }
    return db;
}

// The curves of a node and its parents at an Intensity, summed as their volumes are.
inline double PathLevelDb(const SoundLibrary& lib, const std::string& node, double intensity)
{
    return PathSum(lib, node, [&](const SoundNode& n) { return LevelDb(n.level_curve, intensity); });
}

// The dB of a generated sound's transient at an Intensity.
inline double PathTransientDb(const SoundLibrary& lib, const std::string& node, double intensity)
{
    return PathSum(lib, node, [&](const SoundNode& n) { return n.transient_db + LevelDb(n.transient_curve, intensity); });
}

// "0/-12/0,100/0/0" (x / dB / shape per point), and back. False for text that is no curve: two points at least, x rising
// from 0 to 100.
inline std::string LevelCurveText(const std::vector<LevelPoint>& c)
{
    std::string out;
    for (const LevelPoint& p : c) {
        char buf[64];
        std::snprintf(buf, sizeof buf, "%s%.6g/%.6g/%d", out.empty() ? "" : ",", p.x, p.db, static_cast<int>(p.shape));
        out += buf;
    }
    return out;
}

inline bool ReadLevelCurve(const std::string& text, std::vector<LevelPoint>* out)
{
    std::vector<LevelPoint> c;
    const char*             s = text.c_str();
    while (*s) {
        char*  end = nullptr;
        double v[3] = {};
        for (int k = 0; k < 3; ++k) {
            v[k] = std::strtod(s, &end);
            if (end == s || !std::isfinite(v[k]) || *end != (k < 2 ? '/' : *end)) return false;
            s = end + (k < 2 ? 1 : 0);
        }
        if (v[2] < 0.0 || v[2] >= kCurveShapeCount || (*s && *s != ',')) return false;
        if (*s) ++s;
        c.push_back({v[0], std::clamp(v[1], kCurveMinDb, kCurveMaxDb), static_cast<CurveShape>(static_cast<int>(v[2]))});
    }
    if (c.size() < 2 || c.front().x != 0.0 || c.back().x != 100.0) return false;
    for (size_t i = 1; i < c.size(); ++i)
        if (!(c[i].x > c[i - 1].x)) return false;
    *out = std::move(c);
    return true;
}

// ---- A Switch Group that follows Intensity -------------------------------------------------------------------------

// Where each value but the first starts (0..100), the values in the group's order, the softest first: the group's own
// limits when they fit its values, else equal shares.
inline std::vector<double> IntensityCuts(const SwitchGroup& g)
{
    const size_t n = g.values.size();
    if (n < 2) return {};
    bool own = g.cuts.size() == n - 1;
    for (size_t i = 0; own && i < g.cuts.size(); ++i)
        own = std::isfinite(g.cuts[i]) && g.cuts[i] > (i ? g.cuts[i - 1] : 0.0) && g.cuts[i] < 100.0;
    if (own) return g.cuts;
    std::vector<double> even;
    for (size_t i = 1; i < n; ++i) even.push_back(100.0 * static_cast<double>(i) / static_cast<double>(n));
    return even;
}

// The value an Intensity plays ("" for a group with none).
inline std::string IntensityValue(const SwitchGroup& g, double intensity)
{
    if (g.values.empty()) return {};
    size_t i = 0;
    for (double c : IntensityCuts(g))
        if (intensity >= c) ++i;
    return g.values[std::min(i, g.values.size() - 1)].uid;
}

}  // namespace rav
