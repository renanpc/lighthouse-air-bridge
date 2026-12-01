using PimaxBridge.Desktop.Models;

namespace PimaxBridge.Desktop.Services;

public static class RoomPoseTransform
{
    public static TrackedPose FromLighthouseCoordinates(TrackedPose pose)
    {
        // Rotate the tracking world by -90 degrees about X to match OpenXR.
        const double halfSqrtTwo = 0.7071067811865475244;
        MultiplyQuaternion(halfSqrtTwo, -halfSqrtTwo, 0, 0, pose.Qw, pose.Qx, pose.Qy, pose.Qz,
            out var qw, out var qx, out var qy, out var qz);
        return pose with { Y = pose.Z, Z = -pose.Y, Qw = qw, Qx = qx, Qy = qy, Qz = qz };
    }

    public static TrackedPose Apply(TrackedPose pose, RoomProfile profile)
    {
        var center = ValidVector(profile.CenterMeters, [0.0, 0.0, 0.0]);
        var forward = NormalizedHorizontal(ValidVector(profile.Forward, [0.0, 0.0, -1.0]));
        var yaw = Math.Atan2(forward[0], -forward[2]);
        var cos = Math.Cos(yaw);
        var sin = Math.Sin(yaw);
        var dx = pose.X - center[0];
        var dz = pose.Z - center[2];

        var yawHalf = yaw * 0.5;
        var rw = Math.Cos(yawHalf);
        var ry = Math.Sin(yawHalf);
        MultiplyQuaternion(rw, 0, ry, 0, pose.Qw, pose.Qx, pose.Qy, pose.Qz,
            out var qw, out var qx, out var qy, out var qz);

        return pose with
        {
            X = cos * dx + sin * dz,
            Y = pose.Y + profile.FloorHeightOffsetMeters,
            Z = -sin * dx + cos * dz,
            Qw = qw,
            Qx = qx,
            Qy = qy,
            Qz = qz
        };
    }

    public static double[] ForwardFromPose(TrackedPose pose)
    {
        // Rotate the OpenXR-style local forward vector (0, 0, -1) by w,x,y,z.
        var x = -2.0 * (pose.Qx * pose.Qz + pose.Qw * pose.Qy);
        var z = -(1.0 - 2.0 * (pose.Qx * pose.Qx + pose.Qy * pose.Qy));
        return NormalizedHorizontal([x, 0.0, z]);
    }

    private static double[] ValidVector(double[]? value, double[] fallback) =>
        value is { Length: >= 3 } && value.Take(3).All(double.IsFinite)
            ? [value[0], value[1], value[2]]
            : fallback;

    private static double[] NormalizedHorizontal(double[] value)
    {
        var length = Math.Sqrt(value[0] * value[0] + value[2] * value[2]);
        return length > 1e-6 ? [value[0] / length, 0.0, value[2] / length] : [0.0, 0.0, -1.0];
    }

    private static void MultiplyQuaternion(
        double aw, double ax, double ay, double az,
        double bw, double bx, double by, double bz,
        out double w, out double x, out double y, out double z)
    {
        w = aw * bw - ax * bx - ay * by - az * bz;
        x = aw * bx + ax * bw + ay * bz - az * by;
        y = aw * by - ax * bz + ay * bw + az * bx;
        z = aw * bz + ax * by - ay * bx + az * bw;
    }
}
