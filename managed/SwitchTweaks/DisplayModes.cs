// SPDX-License-Identifier: MIT
//
// 4K docked mode (4k.txt), with the native host (host/source-mg/mg_sdl.c):
//  - The game draws at the screen's size, so at 3840x2160 everything would be half its usual
//    size. Game1.SetWindowSize sets Game1.zoomModifier (1, or 0.5 in split-screen) and then sizes
//    the game's render targets from zoomLevel and uiScale, which both multiply it. A transpiler
//    scales that value by the screen's height / 1080, so 4K looks like 1080p, only sharper; the
//    zoom and UI scale options still work as usual on top. In handheld mode the factor is 1.
//  - When the console is docked or undocked, the host resizes the screen and reports it as a
//    window-size change. In borderless fullscreen the game keeps its previous back-buffer size
//    (Game1.Window_ClientSizeChanged reads PreferredBackBuffer*), so the new size is applied
//    here, the next tick.

using System.Reflection.Emit;
using HarmonyLib;
using StardewModdingAPI;
using StardewValley;

namespace SwitchTweaks;

internal static class DisplayModes
{
    public static bool Enabled { get; } = File.Exists("/switch/stardew/4k.txt") && !File.Exists("/switch/stardew/vanilla.txt");

    private static IMonitor? Monitor;
    private static bool Patched;
    private static bool NeedResize;

    /// <summary>The zoom factor for the current back buffer: 2 at 2160 lines, 1 at 1080 or less.</summary>
    public static float Factor()
    {
        try
        {
            int h = Game1.graphics.GraphicsDevice.PresentationParameters.BackBufferHeight;
            return h > 1200 ? h / 1080f : 1f;
        }
        catch
        {
            return 1f;
        }
    }

    public static float ScaleZoomModifier(float value) => value * Factor();

    /// <summary>Patches Game1.SetWindowSize (any thread). The resize that applies it runs on the next tick.</summary>
    public static void Install(Harmony harmony, IMonitor monitor)
    {
        Monitor = monitor;
        var method = AccessTools.Method(typeof(Game1), nameof(Game1.SetWindowSize));
        harmony.Patch(method, transpiler: new HarmonyMethod(typeof(DisplayModes), nameof(Transpile)));
        Patched = true;
        NeedResize = true;
    }

    private static IEnumerable<CodeInstruction> Transpile(IEnumerable<CodeInstruction> instructions)
    {
        var field = AccessTools.Field(typeof(Game1), nameof(Game1.zoomModifier));
        var scale = AccessTools.Method(typeof(DisplayModes), nameof(ScaleZoomModifier));
        int count = 0;
        foreach (var instruction in instructions)
        {
            if (instruction.opcode == OpCodes.Stfld && instruction.operand is System.Reflection.FieldInfo f && f == field)
            {
                yield return new CodeInstruction(OpCodes.Call, scale);
                count++;
            }
            yield return instruction;
        }
        Monitor?.Log($"4K mode: zoom scaling added at {count} places in Game1.SetWindowSize.", LogLevel.Trace);
    }

    /// <summary>Main thread, each tick: applies a new screen size, and the patch once it's made.</summary>
    public static void OnUpdateTicked()
    {
        if (!Patched || Game1.options == null || Game1.graphics == null)
            return;
        var graphics = Game1.graphics;
        var bounds = Game1.game1.Window.ClientBounds;
        bool borderless = graphics.IsFullScreen && !graphics.HardwareModeSwitch;
        if (borderless && bounds.Width > 0 && bounds.Height > 0 &&
            (graphics.PreferredBackBufferWidth != bounds.Width || graphics.PreferredBackBufferHeight != bounds.Height))
        {
            graphics.PreferredBackBufferWidth = bounds.Width;
            graphics.PreferredBackBufferHeight = bounds.Height;
            NeedResize = true;
        }
        if (!NeedResize)
            return;
        NeedResize = false;
        GameRunner.instance.OnWindowSizeChange(null, null);
        Monitor?.Log($"4K mode: game size {graphics.PreferredBackBufferWidth}x{graphics.PreferredBackBufferHeight}, zoom factor {Factor():0.##}.", LogLevel.Trace);
    }
}
