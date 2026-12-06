// SPDX-License-Identifier: MIT
//
// With debug_logs.txt: every 10 s in a save, a line with the frame rate, how long the parts of a frame
// take on average, and how much is drawn. The hitch log only shows frames over 33 ms, so a game that
// is always a bit slow doesn't show there.

using StardewModdingAPI;

namespace SwitchTweaks;

internal static class FrameStats
{
    private const double Seconds = 10;

    /// <summary>Parts of a frame, timed by <see cref="MethodTimer"/> (some are inside others).</summary>
    public static readonly string[] Methods =
    {
        "Microsoft.Xna.Framework.Graphics.SpriteBatch:End",
        "Microsoft.Xna.Framework.GraphicsDeviceManager:EndDraw",
        "StardewValley.Game1:DrawWorld",
        "StardewValley.Game1:DrawLighting",
        "StardewValley.Game1:DrawLightmapOnScreen",
        "StardewValley.Game1:drawWeather",
        "StardewValley.Game1:drawHUD",
        "StardewValley.Game1:DrawMenu",
        "StardewValley.GameLocation:draw"
    };

    private static readonly Dictionary<string, (double ms, int calls)> Parts = new();
    private static readonly HashSet<string> Labels = new(Methods.Select(m => m[(m.LastIndexOf('.') + 1)..].Replace(':', '.')));
    private static int Frames, Draws, Slow;
    private static double Ms, UpdateMs, DrawMs, HandlerMs;
    private static long DrawCalls, Sprites, Textures, Targets;

    public static bool IsPart(string name) => Labels.Contains(name);

    /// <summary>What was drawn this frame (from the end of the draw, before the picture is shown).</summary>
    public static void AddDraw(Microsoft.Xna.Framework.Graphics.GraphicsMetrics metrics)
    {
        Draws++;
        DrawCalls += metrics.DrawCount;
        Sprites += metrics.SpriteCount;
        Textures += metrics.TextureCount;
        Targets += metrics.TargetCount;
    }

    public static void Reset()
    {
        Parts.Clear();
        Frames = Draws = Slow = 0;
        Ms = UpdateMs = DrawMs = HandlerMs = 0;
        DrawCalls = Sprites = Textures = Targets = 0;
    }

    public static void AddFrame(double ms, double updateMs, double drawMs, double handlerMs, List<(string name, double ms, int calls)> timed, bool boosted, IMonitor monitor)
    {
        Frames++;
        Ms += ms;
        UpdateMs += updateMs;
        DrawMs += drawMs;
        HandlerMs += handlerMs;
        if (ms > 18)
            Slow++;
        foreach (var t in timed)
        {
            if (!IsPart(t.name))
                continue;
            Parts.TryGetValue(t.name, out var sum);
            Parts[t.name] = (sum.ms + t.ms, sum.calls + t.calls);
        }
        if (Ms < Seconds * 1000)
            return;
        double d = Math.Max(1, Draws);
        monitor.Log(
            $"frames: {Frames * 1000 / Ms:0.0} updates and {Draws * 1000 / Ms:0.0} pictures a second, {Slow * 100 / Frames}% over 18 ms; average {Ms / Frames:0.0} ms: update {UpdateMs / Frames:0.0}, draw {DrawMs / d:0.0} a picture, mod handlers {HandlerMs / Frames:0.0}; " +
            $"a picture: {DrawCalls / d:0} draw calls, {Sprites / d:0} sprites, {Textures / d:0} texture changes, {Targets / d:0} target changes; " +
            string.Join(", ", Parts.OrderByDescending(p => p.Value.ms).Select(p => $"{p.Key} {p.Value.ms / d:0.0} ms ({p.Value.calls / d:0.#}x)")) +
            $" | CPU boost {(boosted ? "on" : "off")}, {StardewValley.Game1.currentLocation?.NameOrUniqueName}, menu {StardewValley.Game1.activeClickableMenu?.GetType().Name ?? "none"}",
            LogLevel.Trace);
        Reset();
    }
}
