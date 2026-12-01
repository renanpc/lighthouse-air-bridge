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

inline RigidPose rigid_pose(const XrPosef& source) {
    return {{source.position.x, source.position.y, source.position.z},
        {source.orientation.w, source.orientation.x, source.orientation.y, source.orientation.z}};
}

inline RigidPose compose(const RigidPose& parent, const RigidPose& child) {
    RigidPose result{};
    rotate_vector(parent.orientation, child.position, result.position);
    for (int axis = 0; axis < 3; ++axis) result.position[axis] += parent.position[axis];
    multiply_quaternion(parent.orientation, child.orientation, result.orientation);
    return result;
}

inline RigidPose inverse(const RigidPose& pose) {
    RigidPose result{{}, {pose.orientation[0], -pose.orientation[1],
        -pose.orientation[2], -pose.orientation[3]}};
    const double position[] = {-pose.position[0], -pose.position[1], -pose.position[2]};
    rotate_vector(result.orientation, position, result.position);
    return result;
}

inline void z_up_to_y_up(RigidPose& pose) {
    constexpr double basis[4] = {0.7071067811865475244, -0.7071067811865475244, 0.0, 0.0};
    rotate_vector(basis, pose.position, pose.position);
    multiply_quaternion(basis, pose.orientation, pose.orientation);
}

inline bool stayed_still(const RigidPose& initial, const RigidPose& current) {
    double distance_squared{};
    double dot{};
    for (int axis = 0; axis < 3; ++axis) {
        const double difference = initial.position[axis] - current.position[axis];
        distance_squared += difference * difference;
    }
    for (int i = 0; i < 4; ++i) dot += initial.orientation[i] * current.orientation[i];
    // At most a centimetre of translation and approximately 1.5 degrees of rotation.
    return distance_squared <= 0.0001 && std::abs(dot) >= 0.999914;
}

inline bool apply_room_profile(const BridgeRoomProfile& room, RigidPose& pose) {
    if (!std::isfinite(room.center[0]) || !std::isfinite(room.center[2]) ||
            !std::isfinite(room.forward[0]) || !std::isfinite(room.forward[2]) ||
            !std::isfinite(room.floor_offset)) return false;
    const double yaw = std::hypot(room.forward[0], room.forward[2]) > 1e-6
        ? std::atan2(room.forward[0], -room.forward[2]) : 0.0;
    const RigidPose rotation{{}, {std::cos(yaw / 2), 0.0, std::sin(yaw / 2), 0.0}};
    pose.position[0] -= room.center[0];
    pose.position[1] += room.floor_offset;
    pose.position[2] -= room.center[2];
    pose = compose(rotation, pose);
    return normalize_pose(pose);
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
