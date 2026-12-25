// SPDX-License-Identifier: MIT
//
// Host tests of src/sound_home_plan.h: a placed sound goes with the sounds most like it. There is no end to the ways
// people lay out a session, so the rule is run on thousands of random layouts, not on chosen ones.

#include "sound_home_plan.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "sound_record.h"

using namespace rav;

static int g_fail = 0;
#define CHECK(c)                                                                 \
    do {                                                                         \
        if (!(c)) {                                                              \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);             \
            ++g_fail;                                                            \
        }                                                                        \
    } while (0)

static SoundKind Kind(const std::string& mat, const std::string& part, const std::string& owner = "walk")
{
    SoundKind k;
    k.Set("lib", "fs");
    k.Set("g:mat", mat);
    k.Set("rid", part);
    k.Set("owner", owner);
    return k;
}
static const std::vector<std::string> kLib = {"lib", "layer"};
static const std::vector<std::string> kMat = {"lib", "layer", "g:mat"};
using Homes = std::vector<std::string>;

static void TestRules()
{
    std::vector<PlacedSound> p;
    CHECK(RankHomes(p, Kind("wood", "heel"), kLib).empty());  // nothing yet: a new track

    // Where most of the same kind lives; one sound moved alone is an exception, not a rule.
    for (int i = 0; i < 3; ++i) p.push_back({Kind("wood", "heel"), "A", false});
    p.push_back({Kind("wood", "heel"), "special", true});
    CHECK((RankHomes(p, Kind("wood", "heel"), kLib) == Homes{"A", "special"}));

    // The user split heel and toe: another animation follows, whatever its material.
    p.clear();
    for (int i = 0; i < 4; ++i) {
        p.push_back({Kind("wood", "heel"), "heels", true});
        p.push_back({Kind("wood", "toe"), "toes", true});
    }
    CHECK((RankHomes(p, Kind("snow", "toe", "run"), kLib) == Homes{"toes"}));
    CHECK((RankHomes(p, Kind("wood", "heel", "run"), kLib) == Homes{"heels"}));

    // Another library, or another Blend layer, starts its own track.
    SoundKind cloth = Kind("wood", "heel");
    cloth.Set("lib", "cloth");
    CHECK(RankHomes(p, cloth, kLib).empty());
    SoundKind thud = Kind("wood", "heel");
    thud.Set("layer", "thud");
    CHECK(RankHomes(p, thud, kLib).empty());
}

static void TestSeparate()
{
    // Material ticked once wood and carpet share a track: carpet leaves, wood (the most there) stays.
    std::vector<PlacedSound> p;
    for (int i = 0; i < 5; ++i) p.push_back({Kind("wood", "heel"), "A", false});
    for (int i = 0; i < 2; ++i) p.push_back({Kind("carpet", "heel"), "A", false});
    CHECK(!IsMisplaced(p, "A", Kind("carpet", "heel"), kLib));
    CHECK(IsMisplaced(p, "A", Kind("carpet", "heel"), kMat));
    CHECK(!IsMisplaced(p, "A", Kind("wood", "heel"), kMat));
    CHECK(RankHomes(p, Kind("carpet", "heel"), kMat).empty());
    CHECK((RankHomes(p, Kind("wood", "toe"), kMat) == Homes{"A"}));
    // The user put carpet there himself: his choice wins over the tick.
    p.back().by_user = true;
    CHECK((RankHomes(p, Kind("carpet", "heel"), kMat) == Homes{"A"}));
    CHECK(!IsMisplaced(p, "A", Kind("carpet", "heel"), kMat));
}

static SoundNode Node(const std::string& uid, const std::string& parent, SoundNodeType t)
{
    SoundNode n;
    n.uid = n.name = uid;
    n.parent = parent;
    n.type = t;
    return n;
}

static void TestLibrary()
{
    SoundStore  s;
    SwitchGroup g;
    g.uid = "mat";
    g.name = "Material";
    g.values.push_back({"vw", "Wood", {}});
    s.groups.push_back(g);
    SoundLibrary l;
    l.uid = "fs";
    l.name = "Footsteps";
    l.root = "sw";
    SoundNode sw = Node("sw", "", SoundNodeType::Switch);
    sw.group_uid = "mat";
    sw.cases.push_back({"vw", "bl", {}});
    l.nodes = {sw, Node("bl", "sw", SoundNodeType::Blend), Node("Thud", "bl", SoundNodeType::Sound), Node("Click", "bl", SoundNodeType::Sound)};
    s.libraries.push_back(l);
    const SoundKind k = LibraryKindOf(s, s.libraries[0], "Thud");
    CHECK(k.Get("lib") == "fs" && k.Get("g:mat") == "vw" && k.Get("layer") == "Thud" && k.Get("rid").empty());
    CHECK(NewHomeName(s, s.libraries[0], "Thud") == "Footsteps_Thud");
    CHECK((GroupsUsed(s.libraries[0]) == std::vector<std::string>{"mat"}));
    CHECK(SetSeparateGroup(s, "fs", "mat", true) && !SetSeparateGroup(s, "fs", "mat", true));
    CHECK(NewHomeName(s, s.libraries[0], "Thud") == "Footsteps_Wood_Thud");
    CHECK((SeparateKeys(s.libraries[0]) == std::vector<std::string>{"lib", "layer", "g:mat"}));
    // Saved with the project and in the .ravlib, as the words of the older Track template.
    CHECK((s.libraries[0].track_levels == std::vector<std::string>{"g:mat"}));
    CHECK(SetSeparateGroup(s, "fs", "mat", false) && s.libraries[0].track_levels.empty());
    s.libraries[0].track_levels = {"lib", "g:mat", "layer", "end", "g:mat"};  // an older template
    CHECK((SeparateGroups(s.libraries[0]) == std::vector<std::string>{"mat"}));
}

static void TestRandomLayouts()
{
    std::mt19937 rng(7);
    auto         chance = [&](double p) { return std::uniform_real_distribution<>(0, 1)(rng) < p; };
    auto         pick = [&](const std::vector<std::string>& v) { return v[rng() % v.size()]; };
    const std::vector<std::pair<std::string, std::vector<std::string>>> keys = {
        {"g:mat", {"wood", "concrete", "gravel", "snow", "carpet"}}, {"rid", {"heel", "toe", "scuff"}},
        {"part", {"", "tail"}}, {"g:shoe", {"boots", "sneakers"}}, {"owner", {"walk", "run", "turn"}}};
    int seen = 0, seen_ok = 0, fresh = 0, fresh_ok = 0;
    for (int n = 0; n < 4000; ++n) {
        std::map<std::string, std::string> merge;  // some values share one track in this layout
        std::vector<std::string>           by;     // the keys this layout separates
        for (const auto& k : keys) {
            if (chance(0.35)) by.push_back(k.first);
            for (const std::string& v : k.second) merge[k.first + v] = chance(0.25) ? k.second[0] : v;
        }
        auto sound = [&]() {
            SoundKind k;
            k.Set("lib", "fs");
            for (const auto& q : keys) k.Set(q.first, pick(q.second));
            return k;
        };
        auto track = [&](const SoundKind& k) {
            std::string t = "track";
            for (const std::string& b : by) t += "/" + merge[b + k.Get(b)];
            return t;
        };
        std::vector<PlacedSound> placed;
        for (int i = 0, c = 6 + static_cast<int>(rng() % 60); i < c; ++i) {
            const SoundKind k = sound();
            placed.push_back({k, track(k), chance(0.5)});
        }
        for (int j = 0; j < 12; ++j) {
            const SoundKind k = sound();
            const Homes     h = RankHomes(placed, k, kLib);
            CHECK(!h.empty());
            const bool same = std::any_of(placed.begin(), placed.end(), [&](const PlacedSound& p) { return p.kind == k; });
            const bool has = std::any_of(placed.begin(), placed.end(), [&](const PlacedSound& p) { return p.home == track(k); });
            if (same) ++seen, seen_ok += h[0] == track(k);
            else if (has) ++fresh, fresh_ok += h[0] == track(k);
        }
    }
    std::printf("random layouts: known kinds %.1f%% of %d, new kinds %.1f%% of %d\n", 100.0 * seen_ok / seen, seen,
                100.0 * fresh_ok / fresh, fresh);
    CHECK(seen_ok == seen);
    CHECK(fresh_ok > 0.85 * fresh);
}

int main()
{
    TestRules();
    TestSeparate();
    TestLibrary();
    TestRandomLayouts();
    if (g_fail) std::printf("%d failures\n", g_fail);
    else std::printf("all passed\n");
    return g_fail ? 1 : 0;
}
