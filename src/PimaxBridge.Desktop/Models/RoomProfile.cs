namespace PimaxBridge.Desktop.Models;

public sealed class RoomProfile
{
    public int SchemaVersion { get; set; } = 1;
    public Guid Id { get; set; } = Guid.NewGuid();
    public string DisplayName { get; set; } = "Default room";
    public double EyeHeightMeters { get; set; } = 1.70;
    public double FloorHeightOffsetMeters { get; set; }
    public double[] CenterMeters { get; set; } = [0.0, 0.0, 0.0];
    public double[] Forward { get; set; } = [0.0, 0.0, -1.0];
    public double[] TransformRoomFromLighthouse { get; set; } =
    [
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        0.0, 0.0, 0.0, 1.0
    ];
    public DateTimeOffset CreatedAt { get; set; } = DateTimeOffset.UtcNow;
    public DateTimeOffset ModifiedAt { get; set; } = DateTimeOffset.UtcNow;
}
