// SPDX-License-Identifier: MIT
//
// Host test of the Up axis (src/up_axis.h): the Z-up rotation maps +Z to +Y and keeps
// handedness (a rotation, det +1, never a mirroring swap), the -Z one maps -Z to +Y, the
// Auto guess on the rest pose's feet -> head direction, the setting over the guess, and the
// roles.txt keys. No REAPER, no Windows, no glm.
//   c++ -std=c++17 -I src tests/up_axis_test.cpp -o t && ./t

#include "up_axis.h"

#include <cmath>
#include <cstdio>
#include <string>

using namespace rav;

namespace {

int g_fails = 0;

#define CHECK(c)                                                    \
    do {                                                            \
        if (!(c)) {                                                 \
            std::printf("FAIL line %d: %s\n", __LINE__, #c);        \
            ++g_fails;                                              \
        }                                                           \
    } while (0)

bool Near(float a, float b)
{
    return std::fabs(a - b) < 1e-6f;
}

// m (column-major 4x4) * (x, y, z, 1).
void Apply(const float m[16], const float v[3], float out[3])
{
    for (int r = 0; r < 3; ++r) out[r] = m[r] * v[0] + m[4 + r] * v[1] + m[8 + r] * v[2] + m[12 + r];
}

float Det3(const float m[16])
{
    // The upper-left 3x3, column-major: a(c, r) = m[c * 4 + r].
    auto a = [&](int r, int c) { return m[c * 4 + r]; };
    return a(0, 0) * (a(1, 1) * a(2, 2) - a(1, 2) * a(2, 1)) - a(0, 1) * (a(1, 0) * a(2, 2) - a(1, 2) * a(2, 0)) +
           a(0, 2) * (a(1, 0) * a(2, 1) - a(1, 1) * a(2, 0));
}

bool MapsTo(UpAxisRotation r, const float v[3], float x, float y, float z)
{
    float m[16], o[3];
    UpAxisMatrix(r, m);
    Apply(m, v, o);
    return Near(o[0], x) && Near(o[1], y) && Near(o[2], z);
}

}  // namespace

int main()
{
    // ---- The rotations ----
    {
        const float pz[3] = {0, 0, 1}, nz[3] = {0, 0, -1}, py[3] = {0, 1, 0}, px[3] = {1, 0, 0};
        const float p[3] = {2, 3, 5};
        // Z-up: Rx(-90), (x, y, z) -> (x, z, -y).
        CHECK(MapsTo(UpAxisRotation::ZUp, pz, 0, 1, 0));
        CHECK(MapsTo(UpAxisRotation::ZUp, py, 0, 0, -1));
        CHECK(MapsTo(UpAxisRotation::ZUp, px, 1, 0, 0));  // left / right never flips
        CHECK(MapsTo(UpAxisRotation::ZUp, p, 2, 5, -3));
        // -Z-up: Rx(+90), (x, y, z) -> (x, -z, y).
        CHECK(MapsTo(UpAxisRotation::MinusZUp, nz, 0, 1, 0));
        CHECK(MapsTo(UpAxisRotation::MinusZUp, px, 1, 0, 0));
        CHECK(MapsTo(UpAxisRotation::MinusZUp, p, 2, -5, 3));
        // None: identity.
        CHECK(MapsTo(UpAxisRotation::None, p, 2, 3, 5));
        // Rotations: det +1 (an axis swap would be -1, a mirror).
        for (UpAxisRotation r : {UpAxisRotation::None, UpAxisRotation::ZUp, UpAxisRotation::MinusZUp}) {
            float m[16];
            UpAxisMatrix(r, m);
            CHECK(Near(Det3(m), 1.0f));
            CHECK(Near(m[15], 1.0f) && Near(m[12], 0.0f) && Near(m[13], 0.0f) && Near(m[14], 0.0f));
        }
        // Z-up then -Z-up is the identity.
        float a[16], b[16], o[3], t[3];
        UpAxisMatrix(UpAxisRotation::ZUp, a);
        UpAxisMatrix(UpAxisRotation::MinusZUp, b);
        Apply(a, p, t);
        Apply(b, t, o);
        CHECK(Near(o[0], 2) && Near(o[1], 3) && Near(o[2], 5));
    }

    // ---- The Auto guess: feet -> head along +Z, -Z, or neither ----
    {
        const float feet[3] = {10, -4, 0};
        const float head_pz[3] = {12, -2, 170};   // standing along +Z (a little lean)
        const float head_nz[3] = {10, -4, -170};  // along -Z
        const float head_py[3] = {10, 166, 5};    // Y-up
        const float head_px[3] = {180, -4, 0};    // lying along X
        const float head_45[3] = {10, 100, 90};   // about 49 degrees off +Z: not quite along Y either
        const float head_in[3] = {10, 92, 100};   // (0, 96, 100) from the feet: 43.8 degrees off +Z, just inside
        const float head_out[3] = {10, 100, 100}; // (0, 104, 100): 46.1 degrees off +Z, just outside
        CHECK(GuessUpAxis(feet, head_pz) == UpAxisGuess::PlusZ);
        CHECK(GuessUpAxis(feet, head_nz) == UpAxisGuess::MinusZ);
        CHECK(GuessUpAxis(feet, head_py) == UpAxisGuess::None);
        CHECK(GuessUpAxis(feet, head_px) == UpAxisGuess::None);
        CHECK(GuessUpAxis(feet, head_45) == UpAxisGuess::None);
        CHECK(GuessUpAxis(feet, head_in) == UpAxisGuess::PlusZ);
        CHECK(GuessUpAxis(feet, head_out) == UpAxisGuess::None);
        CHECK(GuessUpAxis(feet, feet) == UpAxisGuess::None);  // degenerate
        const float nan_head[3] = {0, 0, std::nanf("")};
        CHECK(GuessUpAxis(feet, nan_head) == UpAxisGuess::None);
    }

    // ---- The setting over the guess ----
    {
        CHECK(ResolveUpAxis(UpAxisChoice::Auto, UpAxisGuess::None) == UpAxisRotation::None);
        CHECK(ResolveUpAxis(UpAxisChoice::Auto, UpAxisGuess::PlusZ) == UpAxisRotation::ZUp);
        CHECK(ResolveUpAxis(UpAxisChoice::Auto, UpAxisGuess::MinusZ) == UpAxisRotation::MinusZUp);
        CHECK(ResolveUpAxis(UpAxisChoice::Auto, UpAxisGuess::NoRoles) == UpAxisRotation::None);
        for (UpAxisGuess g : {UpAxisGuess::None, UpAxisGuess::PlusZ, UpAxisGuess::MinusZ, UpAxisGuess::NoRoles}) {
            CHECK(ResolveUpAxis(UpAxisChoice::Y, g) == UpAxisRotation::None);
            CHECK(ResolveUpAxis(UpAxisChoice::Z, g) == UpAxisRotation::ZUp);
        }
        CHECK(std::string(UpAxisRotationLabel(UpAxisRotation::None)) == "Y-up");
        CHECK(std::string(UpAxisRotationLabel(UpAxisRotation::ZUp)) == "Z-up");
    }

    // ---- The roles.txt keys ----
    {
        for (UpAxisChoice c : {UpAxisChoice::Auto, UpAxisChoice::Y, UpAxisChoice::Z}) {
            UpAxisChoice back = UpAxisChoice::Auto;
            CHECK(UpAxisFromKey(UpAxisKey(c), &back) && back == c);
        }
        UpAxisChoice keep = UpAxisChoice::Z;
        CHECK(!UpAxisFromKey("x", &keep) && keep == UpAxisChoice::Z);
        CHECK(!UpAxisFromKey("", &keep) && !UpAxisFromKey("Z", &keep));
    }

    if (g_fails) {
        std::printf("up_axis_test: %d failure(s)\n", g_fails);
        return 1;
    }
    std::printf("up_axis_test: all passed\n");
    return 0;
}
