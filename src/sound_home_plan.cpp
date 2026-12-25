// SPDX-License-Identifier: MIT
#include "sound_home_plan.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

#include "sound_record.h"
#include "sound_tracks_plan.h"

namespace rav {

namespace {

bool SameValues(const SoundKind& a, const SoundKind& b, const std::vector<std::string>& keys)
{
    return std::all_of(keys.begin(), keys.end(), [&](const std::string& k) { return a.Get(k) == b.Get(k); });
}

std::vector<std::string> ValuesOf(const SoundKind& k, const std::vector<std::string>& keys)
{
    std::vector<std::string> out;
    for (const std::string& key : keys) out.push_back(k.Get(key));
    return out;
}

// How mixed the values are: 0 = all the same.
double Entropy(const std::map<std::string, int>& counts, double n)
{
    double h = 0.0;
    for (const auto& c : counts) h -= c.second / n * std::log(c.second / n);
    return h;
}

// The tracks `kind` may go on, given the keys kept apart (RankHomes).
std::set<std::string> Qualifying(const std::vector<PlacedSound>& placed, const SoundKind& kind,
                                 const std::vector<std::string>& apart)
{
    std::map<std::string, std::map<std::vector<std::string>, int>> counts;  // track -> its values -> how many
    std::set<std::string>                                          chosen;  // the user put such a sound there
    const std::vector<std::string>                                 mine = ValuesOf(kind, apart);
    for (const PlacedSound& p : placed) {
        std::vector<std::string> v = ValuesOf(p.kind, apart);
        if (p.by_user && v == mine) chosen.insert(p.home);
        ++counts[p.home][std::move(v)];
    }
    std::set<std::string> out = chosen;
    for (const auto& h : counts) {
        const auto hit = h.second.find(mine);
        if (hit != h.second.end() &&
            std::all_of(h.second.begin(), h.second.end(), [&](const auto& c) { return c.second <= hit->second; }))
            out.insert(h.first);
    }
    return out;
}

}  // namespace

std::string SoundKind::Get(const std::string& key) const
{
    for (const auto& p : v)
        if (p.first == key) return p.second;
    return {};
}

void SoundKind::Set(const std::string& key, const std::string& value)
{
    auto at = std::lower_bound(v.begin(), v.end(), key, [](const auto& p, const std::string& k) { return p.first < k; });
    if (at != v.end() && at->first == key) at->second = value;
    else v.insert(at, {key, value});
}

SoundKind LibraryKindOf(const SoundStore& store, const SoundLibrary& lib, const std::string& sound_uid)
{
    SoundKind k;
    k.Set("lib", lib.uid);
    const BlendLayer layer = LayerOf(lib, sound_uid);
    if (layer.in_blend) k.Set("layer", layer.layer_uid);
    std::map<std::string, int> nested;
    for (const SwitchStep& s : SwitchPathOf(store, lib, sound_uid)) {
        const int n = ++nested[s.group_uid];
        k.Set("g:" + s.group_uid + (n > 1 ? "#" + std::to_string(n) : std::string()), s.value_uid);
    }
    return k;
}

std::vector<std::string> SeparateGroups(const SoundLibrary& lib)
{
    std::vector<std::string> out;
    for (const std::string& w : lib.track_levels)
        if (w.size() > 2 && w.compare(0, 2, "g:") == 0 && std::find(out.begin(), out.end(), w.substr(2)) == out.end())
            out.push_back(w.substr(2));
    return out;
}

bool SetSeparateGroup(SoundStore& store, const std::string& lib_uid, const std::string& group_uid, bool on)
{
    SoundLibrary* lib = FindLibrary(store, lib_uid);
    if (!lib || group_uid.empty()) return false;
    std::vector<std::string> groups = SeparateGroups(*lib);
    const auto               at = std::find(groups.begin(), groups.end(), group_uid);
    if ((at != groups.end()) == on) return false;
    if (on) groups.push_back(group_uid);
    else groups.erase(at);
    lib->track_levels.clear();
    for (const std::string& g : groups) lib->track_levels.push_back("g:" + g);
    return true;
}

std::vector<std::string> GroupsUsed(const SoundLibrary& lib)
{
    std::vector<std::string> out;
    for (const SoundNode& n : lib.nodes)
        if (n.type == SoundNodeType::Switch && !n.group_uid.empty() &&
            std::find(out.begin(), out.end(), n.group_uid) == out.end())
            out.push_back(n.group_uid);
    return out;
}

std::vector<std::string> SeparateKeys(const SoundLibrary& lib)
{
    std::vector<std::string> out = {"lib", "layer"};
    for (const std::string& g : SeparateGroups(lib)) out.push_back("g:" + g);
    return out;
}

std::vector<std::string> RankHomes(const std::vector<PlacedSound>& placed, const SoundKind& kind,
                                   const std::vector<std::string>& apart)
{
    const std::set<std::string> ok = Qualifying(placed, kind, apart);
    if (ok.empty()) return {};

    std::map<std::string, int> same;  // the very same kind, per track
    for (const PlacedSound& p : placed)
        if (ok.count(p.home) && p.kind == kind) ++same[p.home];
    if (!same.empty()) {
        std::vector<std::pair<std::string, int>> by(same.begin(), same.end());
        std::stable_sort(by.begin(), by.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        std::vector<std::string> out;
        for (const auto& b : by) out.push_back(b.first);
        return out;
    }

    // Never seen here: the likeness of each track's sounds.
    std::set<std::string>                          keys;
    std::map<std::string, std::vector<const PlacedSound*>> tracks;
    double                                         n = 0.0;
    for (const auto& p : kind.v) keys.insert(p.first);
    for (const PlacedSound& p : placed) {
        if (!ok.count(p.home)) continue;
        tracks[p.home].push_back(&p);
        for (const auto& kv : p.kind.v) keys.insert(kv.first);
        n += 1.0;
    }
    std::map<std::string, double> score;
    for (const std::string& key : keys) {
        const std::string                                 mine = kind.Get(key);
        std::map<std::string, int>                        all;
        std::map<std::string, std::map<std::string, int>> per;
        for (const auto& t : tracks)
            for (const PlacedSound* p : t.second) {
                const std::string value = p->kind.Get(key);
                ++all[value];
                ++per[t.first][value];
            }
        const double h = Entropy(all, n);
        if (h <= 0.0) continue;  // every sound has the same value: it says nothing
        double left = 0.0;
        for (const auto& t : tracks) left += t.second.size() / n * Entropy(per[t.first], static_cast<double>(t.second.size()));
        const double weight = 1.0 - left / h;
        for (const auto& t : tracks) score[t.first] += weight * std::log((per[t.first][mine] + 0.1) / (t.second.size() + 0.2));
    }
    std::string best = tracks.begin()->first;
    for (const auto& t : tracks)
        if (score[t.first] > score[best] + 1e-12 ||
            (std::fabs(score[t.first] - score[best]) <= 1e-12 && t.second.size() > tracks[best].size()))
            best = t.first;
    return {best};
}

bool IsMisplaced(const std::vector<PlacedSound>& placed, const std::string& home, const SoundKind& kind,
                 const std::vector<std::string>& apart)
{
    return Qualifying(placed, kind, apart).count(home) == 0;
}

std::string NewHomeName(const SoundStore& store, const SoundLibrary& lib, const std::string& sound_uid)
{
    const std::string             sep = TrackSeparatorOf(store);
    const std::vector<SwitchStep> path = SwitchPathOf(store, lib, sound_uid);
    std::string                   name = lib.name.empty() ? std::string("Sounds") : lib.name;
    for (const std::string& g : SeparateGroups(lib))
        for (const SwitchStep& s : path)
            if (s.group_uid == g) {
                name += sep + s.value_name;
                break;
            }
    const BlendLayer layer = LayerOf(lib, sound_uid);
    if (layer.in_blend) name += sep + layer.layer_name;
    return name;
}

}  // namespace rav
