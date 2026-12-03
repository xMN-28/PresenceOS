using System.Runtime.InteropServices;
using System.Text.Json;

namespace PresenceOS.Fluent;

internal enum ActionId : uint
{
    Open, Pause, Resume, Lock, Retry, ToggleGame, Enroll, Sample, CancelEnroll,
    Delete, Test, Apply, PreviewOn, PreviewOff, ClearHistory, Exit
}
internal enum Field
{
    Startup, StartHidden, CloseToTray, Automatic, Absence, NormalRate, GameRate,
    AuthRate, Reserved, PowerOff, Mute, GameMode, AutoGame, History, RecoveryKey,
    RecoveryCount, NativeTimeout, Width, Height, Rotation, Mirror, Similarity, Challenge
}

internal sealed class Snapshot
{
    public int State { get; init; }
    public string Label { get; init; } = "Engine unavailable";
    public string Detail { get; init; } = "";
    public string Reason { get; init; } = "—";
    public string CameraId { get; init; } = "";
    public uint TrustedTrack { get; init; }
    public int EnrollmentStep { get; init; }
    public int Liveness { get; init; }
    public float LiveScore { get; init; } = -1;
    public float Similarity { get; init; } = -2;
    public uint Models { get; init; }
    public bool Enrolled { get; init; }
    public bool Paused { get; init; }
    public bool CanLock { get; init; }
    public bool Gaming { get; init; }
    public bool Camera { get; init; }
    public bool Synthetic { get; init; }
    public bool SampleReady { get; init; }
    public float[] Seat { get; init; } = [.12f, .10f, .76f, .88f];
    public uint[] Values { get; init; } = [1,1,1,1,1500,3,2,15,15,1,1,0,1,1,190,5,0,640,480,0,1,46,1];
    public double[] Metrics { get; init; } = new double[7];
    public Person[] People { get; init; } = [];
    public float[][] Faces { get; init; } = [];
    public CameraDevice[] Devices { get; init; } = [];
    public string[] History { get; init; } = [];
    public uint Get(Field field) => Values[(int)field];
}
internal sealed record Person(uint Id, float Detection, float Continuity, float[] Bounds);
internal sealed record CameraDevice(string Name, string Id);

internal sealed class Engine(nint window)
{
    private readonly char[] _json = new char[24576];
    internal readonly byte[] Pixels = new byte[360 * 240 * 4];
    private const string Bridge = "PresenceOSUiBridge.dll";
    private nint _broker;

    [DllImport(Bridge)] private static extern nint PresenceBind(nint window);
    [DllImport(Bridge)] private static extern unsafe uint PresenceRead(char* json, uint capacity,
        byte* bitmap, uint bitmapCapacity, out uint width, out uint height);
    [DllImport(Bridge)] private static extern bool PresenceCommand(nint window, ActionId action);
    [DllImport(Bridge, CharSet = CharSet.Unicode)] private static extern unsafe bool PresenceApply(
        nint window, uint* values, uint count, string camera, float* seat);
    [DllImport("user32.dll")] internal static extern bool IsIconic(nint window);

    public void Bind()
    {
        _broker = PresenceBind(window);
        if (_broker == 0) throw new InvalidOperationException("Settings broker could not be created.");
    }
    public bool Send(ActionId action) => PresenceCommand(window, action);
    public unsafe bool Apply(Snapshot current, IReadOnlyDictionary<Field, uint> edits, string camera, float[] seat)
    {
        var values = (uint[])current.Values.Clone();
        foreach (var item in edits) values[(int)item.Key] = item.Value;
        fixed (uint* start = values)
        fixed (float* region = seat)
            return PresenceApply(window, start, (uint)values.Length, camera, region);
    }
    public unsafe Snapshot? Read(bool preview, out uint width, out uint height)
    {
        fixed (char* json = _json)
        fixed (byte* pixels = Pixels)
        {
            var length = PresenceRead(json, (uint)_json.Length, preview ? pixels : null,
                (uint)Pixels.Length / 4, out width, out height);
            return length == 0 ? null : JsonSerializer.Deserialize<Snapshot>(_json.AsSpan(0, (int)length));
        }
    }
}
