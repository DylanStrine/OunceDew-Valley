// SPDX-License-Identifier: MIT
//
// 4K docked mode, with the native host (host/source-mg/mg_sdl.c):
//  - The Resolution option in the game's menu has 1920 x 1080 and 3840 x 2160 (docked). The game only
//    lets you use it in exclusive fullscreen, and it lists what SDL knows (1080p at most). The choice is
//    kept as 4k.txt in the app folder, which the host reads at launch.
//  - The game draws at the screen's size, so at 3840x2160 everything would be half its usual
//    size. Game1.SetWindowSize sets Game1.zoomModifier (1, or 0.5 in split-screen) and then sizes
//    the game's render targets from zoomLevel and uiScale, which both multiply it. A transpiler
//    scales that value by the screen's height / 1080, so 4K looks like 1080p, only sharper; the
//    zoom and UI scale options still work as usual on top. In handheld mode the factor is 1.
//  - The game draws the world and the menus into two pictures of its own size (1920x1080 at 100% zoom) and
//    stretches them over the screen, so a bigger screen alone changes nothing. The transpiler also has those
//    two made at their size on the screen (host/source-mg/hires.c), so everything is really drawn at 4K.
//  - That needs the game's borderless mode: in its fullscreen mode it stays at 1920x1080. While 4K is chosen,
//    it's put back in borderless mode if it's in another one, also at launch.
//  - 2560 x 1440 is 4K mode with those two pictures at two thirds of that size (less than half the pixels),
//    stretched when they're put on the screen. 4k.txt has "1440" in it then.
//  - When the console is docked or undocked, the host resizes the screen and reports it as a
//    window-size change. In borderless fullscreen the game keeps its previous back-buffer size
//    (Game1.Window_ClientSizeChanged reads PreferredBackBuffer*), so the new size is applied
//    here, the next tick.

using System.Reflection.Emit;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using HarmonyLib;
using Microsoft.Xna.Framework.Graphics;
using StardewModdingAPI;
using StardewValley;
using StardewValley.Menus;

namespace SwitchTweaks;

internal static class DisplayModes
{
    private const string SwitchFile = "/switch/stardew/4k.txt";
    private const int ResolutionOption = 6; // in Options.setDropDownToProperValue and changeDropDownOption
    private const string Normal = "1920 x 1080", Docked1440 = "2560 x 1440 (docked)", Docked4K = "3840 x 2160 (docked)";

    /// <summary>Whether 4K is chosen (it's only used docked).</summary>
    private static bool Want4K = File.Exists(SwitchFile);

    /// <summary>Whether the game's pictures are only drawn at 1440 lines in 4K mode.</summary>
    private static bool Want1440 = Want4K && Read1440();

    private static bool Read1440()
    {
        try { return File.ReadAllText(SwitchFile).Trim() == "1440"; }
        catch { return false; }
    }

    /// <summary>Whether the game is drawing for a screen bigger than 1080p, which needs the graphics chip at full speed.</summary>
    public static bool BigScreen => Patched && Factor() > 1f;

    [DllImport("Switch2Host", EntryPoint = "set_4k")]
    private static extern void Set4K(int on);

    [DllImport("Switch2Host", EntryPoint = "next_texture_size")]
    private static extern void NextTextureSize(int width, int height);

    private static IMonitor? Monitor;
    private static bool Patched;
    private static bool NeedResize;
    private static int ModeWait, ModeTries;
    private static int CheckIn;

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
        // It's virtual and the game hasn't called it yet, so .NET only compiles it when its entry point was asked for.
        // Uncompiled, the patch would do nothing: the game would draw at 4K without the zoom, everything half as big.
        method.MethodHandle.GetFunctionPointer();
        RuntimeHelpers.PrepareMethod(method.MethodHandle);
        harmony.Patch(method, transpiler: new HarmonyMethod(typeof(DisplayModes), nameof(Transpile)));
        NeedResize = Want4K;
        Patched = true;
        harmony.Patch(AccessTools.Method(typeof(Options), nameof(Options.setDropDownToProperValue)), postfix: new HarmonyMethod(typeof(DisplayModes), nameof(AfterSetDropDown)));
        harmony.Patch(AccessTools.Method(typeof(Options), nameof(Options.changeDropDownOption)), prefix: new HarmonyMethod(typeof(DisplayModes), nameof(BeforeChangeDropDown)));
    }

    /// <summary>Fills the Resolution option.</summary>
    private static void AfterSetDropDown(OptionsDropDown dropDown)
    {
        if (dropDown.whichOption != ResolutionOption)
            return;
        dropDown.dropDownOptions.Clear();
        dropDown.dropDownDisplayOptions.Clear();
        foreach (string option in new[] { Normal, Docked1440, Docked4K })
        {
            dropDown.dropDownOptions.Add(option);
            dropDown.dropDownDisplayOptions.Add(option);
        }
        dropDown.selectedOption = !Want4K ? 0 : Want1440 ? 1 : 2;
        dropDown.greyedOut = false;
    }

    /// <summary>Applies the Resolution option instead of the game.</summary>
    private static bool BeforeChangeDropDown(int which, string value)
    {
        if (which != ResolutionOption || value is not (Normal or Docked1440 or Docked4K))
            return true;
        bool want = value != Normal, want1440 = value == Docked1440;
        try
        {
            // the game's picture only follows the screen's size in borderless mode
            if (!Game1.options.isCurrentlyWindowedBorderless())
                Game1.options.setWindowedOption(0);
            if (want == Want4K && want1440 == Want1440)
                return false;
            if (want != Want4K)
                Set4K(want ? 1 : 0);
            else
                NeedResize = true; // the same screen, but the pictures have to be made again
            Want4K = want;
            Want1440 = want1440;
            ModeTries = 0;
            if (want)
                File.WriteAllText(SwitchFile, want1440 ? "1440" : "");
            else
                File.Delete(SwitchFile);
            Monitor?.Log($"Resolution set to {value}.", LogLevel.Trace);
        }
        catch (Exception ex)
        {
            Monitor?.Log($"Couldn't change the resolution: {ex.Message}", LogLevel.Warn);
        }
        return false;
    }

    private static IEnumerable<CodeInstruction> Transpile(IEnumerable<CodeInstruction> instructions)
    {
        var field = AccessTools.Field(typeof(Game1), nameof(Game1.zoomModifier));
        var scale = AccessTools.Method(typeof(DisplayModes), nameof(ScaleZoomModifier));
        var make = AccessTools.Constructor(typeof(RenderTarget2D), new[] { typeof(GraphicsDevice), typeof(int), typeof(int), typeof(bool), typeof(SurfaceFormat), typeof(DepthFormat), typeof(int), typeof(RenderTargetUsage) });
        int count = 0, targets = 0;
        foreach (var instruction in instructions)
        {
            if (instruction.opcode == OpCodes.Stfld && instruction.operand is System.Reflection.FieldInfo f && f == field)
            {
                yield return new CodeInstruction(OpCodes.Call, scale);
                count++;
            }
            if (instruction.opcode == OpCodes.Newobj && Equals(instruction.operand, make))
            {
                // the first is Game1.screen, the second Game1.uiScreen
                instruction.opcode = OpCodes.Call;
                instruction.operand = AccessTools.Method(typeof(DisplayModes), targets++ == 0 ? nameof(MakeScreen) : nameof(MakeUiScreen));
            }
            yield return instruction;
        }
        Monitor?.Log($"4K mode: zoom scaling added at {count} places in Game1.SetWindowSize, and {targets} of 2 pictures made bigger.", targets == 2 ? LogLevel.Trace : LogLevel.Warn);
    }

    private static RenderTarget2D MakeScreen(GraphicsDevice device, int width, int height, bool mipMap, SurfaceFormat format, DepthFormat depth, int samples, RenderTargetUsage usage)
        => Make(Game1.options.zoomLevel, device, width, height, mipMap, format, depth, samples, usage);

    private static RenderTarget2D MakeUiScreen(GraphicsDevice device, int width, int height, bool mipMap, SurfaceFormat format, DepthFormat depth, int samples, RenderTargetUsage usage)
        => Make(Game1.options.uiScale, device, width, height, mipMap, format, depth, samples, usage);

    /// <summary>Makes one of the game's two pictures. At 4K it gets as many pixels as it covers on the screen when the game stretches it by <paramref name="scale"/>.</summary>
    private static RenderTarget2D Make(float scale, GraphicsDevice device, int width, int height, bool mipMap, SurfaceFormat format, DepthFormat depth, int samples, RenderTargetUsage usage)
    {
        bool bigger = Factor() > 1f && scale > 1f;
        if (bigger && Want1440)
            scale = Math.Max(1f, scale * 1440 / Game1.graphics.GraphicsDevice.PresentationParameters.BackBufferHeight);
        if (bigger)
            NextTextureSize((int)Math.Round(width * (double)scale), (int)Math.Round(height * (double)scale));
        try
        {
            return new RenderTarget2D(device, width, height, mipMap, format, depth, samples, usage);
        }
        finally
        {
            if (bigger)
                NextTextureSize(0, 0);
        }
    }

    /// <summary>Puts the game in borderless mode, which 4K needs, if it's in another one.</summary>
    private static void KeepBorderless()
    {
        if (!Want4K || ModeTries >= 10 || Game1.options.isCurrentlyWindowedBorderless())
        {
            ModeWait = 0;
            return;
        }
        // not while the game is starting, loading or saving, and not in the middle of its own switch
        if ((Game1.activeClickableMenu is not TitleMenu && Game1.gameMode != Game1.playingGameMode) || Game1.game1.IsSaving || ++ModeWait < 30)
            return;
        ModeWait = 0;
        ModeTries++;
        Monitor?.Log("4K mode: switching the game to borderless mode.", LogLevel.Trace);
        Game1.options.setWindowedOption(0);
    }

    /// <summary>After a new screen size: logs what the game made of it.</summary>
    private static void CheckSizes()
    {
        var screen = Game1.graphics.GraphicsDevice.PresentationParameters;
        float split = GameRunner.instance.gameInstances.Count > 1 ? 0.5f : 1f, want = split * Factor();
        bool right = Math.Abs(Game1.game1.zoomModifier - want) < 0.01f;
        Monitor?.Log($"4K mode: the game draws at {screen.BackBufferWidth}x{screen.BackBufferHeight}, zoom {Game1.options.zoomLevel:0.##}, UI scale {Game1.options.uiScale:0.##}, world {Game1.game1.screen?.Width}x{Game1.game1.screen?.Height}, UI {Game1.game1.uiScreen?.Width}x{Game1.game1.uiScreen?.Height}{(right ? "" : $". The zoom change is missing (it's {Game1.game1.zoomModifier}, not {want})")}.", right ? LogLevel.Trace : LogLevel.Warn);
    }

    /// <summary>Main thread, each tick: applies a new screen size, and the patch once it's made.</summary>
    public static void OnUpdateTicked()
    {
        if (!Patched || Game1.options == null || Game1.graphics == null)
            return;
        KeepBorderless();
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
        if (CheckIn > 0 && --CheckIn == 0)
            CheckSizes();
        if (!NeedResize)
            return;
        NeedResize = false;
        CheckIn = 30; // the game applies it when it draws
        GameRunner.instance.OnWindowSizeChange(null, null);
        Monitor?.Log($"4K mode: game size {graphics.PreferredBackBufferWidth}x{graphics.PreferredBackBufferHeight}, zoom factor {Factor():0.##}.", LogLevel.Trace);
    }
}
