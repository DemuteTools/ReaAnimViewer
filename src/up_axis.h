// SPDX-License-Identifier: MIT
//
// The Up axis of a skeleton: Auto, Y-up or Z-up, remembered per skeleton in roles.txt
// (role_map_store.h), applied by the loader as a rotation through modelRoot (asset_loader.h).
//
//  - The loader first keeps the file's own axis and unit correction (assimp's FBX root node),
//    so most files arrive Y-up already.
//  - Auto: the file as loaded, unless its rest-pose feet -> head direction points along +Z
//    (rotated by Rx(-90)) or -Z (Rx(+90)). No guess (NoRoles) without a Head and a foot role.
//  - Y-up: the file as loaded. Z-up: Rx(-90) on top of it, (x, y, z) -> (x, z, -y).
// Always a rotation (det +1), never an axis swap: a swap would mirror left and right.
//
// Pure C++17, header-only, no glm. Host-tested (tests/up_axis_test.cpp).

#pragma once

#include <cmath>
#include <string>

namespace rav {

// The user's setting (roles.txt `up=`): Auto (default), or a manual override.
enum class UpAxisChoice { Auto, Y, Z };

// What the Auto guess found on the rest pose: nothing to fix (not along Z), a head along +Z / -Z,
// or nothing checked (NoRoles: no Head or no heel bone found; resolves like None).
enum class UpAxisGuess { None, PlusZ, MinusZ, NoRoles };

// The rotation applied: none, Rx(-90) (a +Z-up file), or Rx(+90) (a -Z-up file).
enum class UpAxisRotation { None, ZUp, MinusZUp };

inline const char* UpAxisKey(UpAxisChoice c)
{
    switch (c) {
    case UpAxisChoice::Y: return "y";
    case UpAxisChoice::Z: return "z";
    default: return "auto";
    }
}

// False (and *out untouched) for an unknown key.
inline bool UpAxisFromKey(const std::string& key, UpAxisChoice* out)
{
    UpAxisChoice c;
    if (key == "auto") c = UpAxisChoice::Auto;
    else if (key == "y") c = UpAxisChoice::Y;
    else if (key == "z") c = UpAxisChoice::Z;
    else return false;
    if (out) *out = c;
    return true;
}

// The Auto guess from the rest-pose positions of the feet (their midpoint, or the one foot found)
// and the head: the feet -> head direction within 45 degrees of +Z or -Z. None for a degenerate
// direction or any other one (Y-up, a lying rest pose along X).
inline UpAxisGuess GuessUpAxis(const float feet[3], const float head[3])
{
    const double dx = static_cast<double>(head[0]) - feet[0];
    const double dy = static_cast<double>(head[1]) - feet[1];
    const double dz = static_cast<double>(head[2]) - feet[2];
    const double len = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (!(len > 1e-9) || !std::isfinite(len)) return UpAxisGuess::None;
    const double c = dz / len;  // cosine to +Z
    if (c >= 0.7071) return UpAxisGuess::PlusZ;
    if (c <= -0.7071) return UpAxisGuess::MinusZ;
    return UpAxisGuess::None;
}

// The rotation for a setting and the Auto guess.
inline UpAxisRotation ResolveUpAxis(UpAxisChoice choice, UpAxisGuess guess)
{
    switch (choice) {
    case UpAxisChoice::Y: return UpAxisRotation::None;
    case UpAxisChoice::Z: return UpAxisRotation::ZUp;
    default:
        return guess == UpAxisGuess::PlusZ ? UpAxisRotation::ZUp
             : guess == UpAxisGuess::MinusZ ? UpAxisRotation::MinusZUp
                                            : UpAxisRotation::None;
    }
}

// The rotation as a column-major 4x4 (glm::make_mat4 order): identity, Rx(-90) or Rx(+90).
inline void UpAxisMatrix(UpAxisRotation r, float out[16])
{
    for (int i = 0; i < 16; ++i) out[i] = (i % 5 == 0) ? 1.0f : 0.0f;
    if (r == UpAxisRotation::None) return;
    // Rx(a): column 1 = (0, cos a, sin a), column 2 = (0, -sin a, cos a); cos = 0.
    const float s = (r == UpAxisRotation::ZUp) ? -1.0f : 1.0f;  // sin(-90) / sin(+90)
    out[5] = 0.0f;
    out[6] = s;
    out[9] = -s;
    out[10] = 0.0f;
}

// The Skeleton & roles window's label of the axis applied: "Y-up", "Z-up" or "-Z-up".
inline const char* UpAxisRotationLabel(UpAxisRotation r)
{
    switch (r) {
    case UpAxisRotation::ZUp: return "Z-up";
    case UpAxisRotation::MinusZUp: return "-Z-up";
    default: return "Y-up";
    }
}

}  // namespace rav
