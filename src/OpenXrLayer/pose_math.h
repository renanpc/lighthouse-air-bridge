#pragma once

#include <cmath>

#include <openxr/openxr.h>

#include "bridge_snapshot.h"

namespace pimax_lighthouse_layer {

struct RigidPose {
    double position[3]{};
    double orientation[4]{1.0, 0.0, 0.0, 0.0};  // w, x, y, z
};

inline void multiply_quaternion(const double a[4], const double b[4], double out[4]) {
    const double result[4] = {
        a[0] * b[0] - a[1] * b[1] - a[2] * b[2] - a[3] * b[3],
        a[0] * b[1] + a[1] * b[0] + a[2] * b[3] - a[3] * b[2],
        a[0] * b[2] - a[1] * b[3] + a[2] * b[0] + a[3] * b[1],
        a[0] * b[3] + a[1] * b[2] - a[2] * b[1] + a[3] * b[0]
    };
    for (int index = 0; index < 4; ++index) out[index] = result[index];
}

inline void rotate_vector(const double quaternion[4], const double vector[3], double out[3]) {
    const double tx = 2.0 * (quaternion[2] * vector[2] - quaternion[3] * vector[1]);
    const double ty = 2.0 * (quaternion[3] * vector[0] - quaternion[1] * vector[2]);
    const double tz = 2.0 * (quaternion[1] * vector[1] - quaternion[2] * vector[0]);
    const double result[3] = {
        vector[0] + quaternion[0] * tx + quaternion[2] * tz - quaternion[3] * ty,
        vector[1] + quaternion[0] * ty + quaternion[3] * tx - quaternion[1] * tz,
        vector[2] + quaternion[0] * tz + quaternion[1] * ty - quaternion[2] * tx
    };
    for (int index = 0; index < 3; ++index) out[index] = result[index];
}

inline bool normalize_pose(RigidPose& pose) {
    double norm{};
    for (double value : pose.position) {
        if (!std::isfinite(value) || std::abs(value) > 50.0) return false;
    }
    for (double value : pose.orientation) {
        if (!std::isfinite(value)) return false;
        norm += value * value;
    }
    if (norm < 0.8 || norm > 1.2) return false;
    norm = std::sqrt(norm);
    for (double& value : pose.orientation) value /= norm;
    return true;
}

inline RigidPose bridge_pose(const BridgePoseRecord& source) {
    return {{source.x, source.y, source.z}, {source.qw, source.qx, source.qy, source.qz}};
}

inline void z_up_to_y_up(RigidPose& pose) {
    constexpr double basis[4] = {0.7071067811865475244, -0.7071067811865475244, 0.0, 0.0};
    rotate_vector(basis, pose.position, pose.position);
    multiply_quaternion(basis, pose.orientation, pose.orientation);
}

inline bool align_controller_pose(
        const BridgePoseRecord& lighthouse_hmd,
        const XrPosef& native_hmd,
        const BridgePoseRecord& lighthouse_controller,
        RigidPose& output) {
    RigidPose lh_hmd = bridge_pose(lighthouse_hmd);
    RigidPose controller = bridge_pose(lighthouse_controller);
    RigidPose native{
        {native_hmd.position.x, native_hmd.position.y, native_hmd.position.z},
        {native_hmd.orientation.w, native_hmd.orientation.x,
            native_hmd.orientation.y, native_hmd.orientation.z}
    };
    if (!normalize_pose(lh_hmd) || !normalize_pose(controller) || !normalize_pose(native)) return false;
    z_up_to_y_up(lh_hmd);
    z_up_to_y_up(controller);

    const double inverse_lh[4] = {
        lh_hmd.orientation[0], -lh_hmd.orientation[1],
        -lh_hmd.orientation[2], -lh_hmd.orientation[3]
    };
    double alignment[4]{};
    multiply_quaternion(native.orientation, inverse_lh, alignment);
    double rotated_hmd[3]{};
    rotate_vector(alignment, lh_hmd.position, rotated_hmd);
    const double translation[3] = {
        native.position[0] - rotated_hmd[0],
        native.position[1] - rotated_hmd[1],
        native.position[2] - rotated_hmd[2]
    };

    rotate_vector(alignment, controller.position, output.position);
    for (int index = 0; index < 3; ++index) output.position[index] += translation[index];
    multiply_quaternion(alignment, controller.orientation, output.orientation);
    return normalize_pose(output);
}

inline XrPosef xr_pose(const RigidPose& pose) {
    return {
        {static_cast<float>(pose.orientation[1]), static_cast<float>(pose.orientation[2]),
            static_cast<float>(pose.orientation[3]), static_cast<float>(pose.orientation[0])},
        {static_cast<float>(pose.position[0]), static_cast<float>(pose.position[1]),
            static_cast<float>(pose.position[2])}
    };
}

}  // namespace pimax_lighthouse_layer
