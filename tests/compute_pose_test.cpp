// SPDX-License-Identifier: MIT
//
// Host test of the pose sampler's skipped-ancestor transform (src/animation.h ComputePose,
// SceneBone::preTransform): a root with a non-identity preTransform and a keyed channel, one
// child: global[0] = preTransform * local, global[1] = global[0] * child local; an identity
// preTransform gives the plain parent * local result. Needs glm (tests/CMakeLists.txt finds it).
//
// animation.h and scene.h are Windows-only (#ifdef _WIN32, and scene.h pulls gl_loader.h). As in
// tools/fbx_dump (win32_prelude.h), the system and glm headers are included first, without
// _WIN32, then _WIN32 is defined and the stubs folder supplies <windows.h> and <gl/GL.h>.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#ifndef _WIN32
#define _WIN32 1
#endif
#include "animation.h"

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

bool Near(const glm::mat4& a, const glm::mat4& b)
{
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r)
            if (std::fabs(a[c][r] - b[c][r]) > 1e-5f) return false;
    return true;
}

}  // namespace

int main()
{
    // Root: keyed translation (0,1,0) -> (2,1,0) over 1 s and a 90 degree turn about Y; child at (0,0.5,0).
    SceneSkeleton skel;
    skel.bones.resize(2);
    skel.bones[0].parentIdx = -1;
    skel.bones[1].parentIdx = 0;
    SceneAnimation anim;
    anim.duration = 1.0f;
    anim.channels.resize(2);
    anim.channels[0].translation = {{0.0f, glm::vec3(0, 1, 0)}, {1.0f, glm::vec3(2, 1, 0)}};
    anim.channels[0].rotation = {{0.0f, glm::angleAxis(glm::radians(90.0f), glm::vec3(0, 1, 0))}};
    anim.channels[1].translation = {{0.0f, glm::vec3(0, 0.5f, 0)}};

    const float t = 0.5f;
    const glm::mat4 root_local = ComposeLocal(anim.channels[0], t);
    const glm::mat4 child_local = ComposeLocal(anim.channels[1], t);
    std::vector<glm::mat4> palette(2), global(2);

    // Identity preTransform: the plain result.
    ComputePose(skel, anim, t, palette, global);
    CHECK(Near(global[0], root_local));
    CHECK(Near(global[1], root_local * child_local));

    // A file root correction (Rx(-90) and a x100 unit scale) on the root: kept under its keys.
    const glm::mat4 pre = glm::rotate(glm::mat4(1.0f), glm::radians(-90.0f), glm::vec3(1, 0, 0)) *
                          glm::scale(glm::mat4(1.0f), glm::vec3(100.0f));
    skel.bones[0].preTransform = pre;
    ComputePose(skel, anim, t, palette, global);
    CHECK(Near(global[0], pre * root_local));
    CHECK(Near(global[1], global[0] * child_local));
    CHECK(!Near(global[0], root_local));  // the keys no longer drop it
    // The child's position: (1, 1, 0) + 0.5 up, scaled x100, then Rx(-90): (x, y, z) -> (x, z, -y).
    const glm::vec3 p(global[1][3]);
    CHECK(std::fabs(p.x - 100.0f) < 1e-3f && std::fabs(p.y - 0.0f) < 1e-3f && std::fabs(p.z + 150.0f) < 1e-3f);

    // The palette folds the inverse bind as before.
    CHECK(Near(palette[1], global[1] * skel.bones[1].inverseBindMatrix));

    if (g_fails) {
        std::printf("compute_pose_test: %d failure(s)\n", g_fails);
        return 1;
    }
    std::printf("compute_pose_test: all passed\n");
    return 0;
}
