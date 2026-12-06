// SPDX-License-Identifier: MIT
//
// Content Patcher Animations (1.2.4) notes each sprite drawn, so that it only animates textures seen
// in the last 300 ticks (5 s). Noting one means parsing the texture's asset name, and a busy farm
// draws thousands of sprites: about a fifth of the main thread's time on the console. Each texture is
// now noted in one picture out of 8, which is still many times within those 5 s.

using System.Reflection;
using System.Runtime.CompilerServices;
using HarmonyLib;
using Microsoft.Xna.Framework;
using Microsoft.Xna.Framework.Graphics;
using StardewModdingAPI;

namespace SwitchTweaks;

internal static class DrawTracking
{
    private const int Every = 8; // a power of 2

    private static int Pictures;

    /// <summary>Patches the mod if it's there and looks as expected. Main thread: the method runs whenever anything is drawn.</summary>
    public static void Install(Harmony harmony, IModHelper helper, IMonitor monitor)
    {
        Type? type = AccessTools.TypeByName("ContentPatcherAnimations.Patches.SpriteBatchPatcher");
        if (type == null)
            return;
        MethodInfo? method = type.GetMethod("After_Draw", BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic,
            new[] { typeof(Texture2D).MakeByRefType(), typeof(Rectangle?).MakeByRefType() });
        if (method == null || method.ReturnType != typeof(void) || method.GetParameters()[0].Name != "texture")
        {
            monitor.Log("Content Patcher Animations isn't the version known here; leaving it as it is.", LogLevel.Trace);
            return;
        }
        harmony.Patch(method, prefix: new HarmonyMethod(typeof(DrawTracking), nameof(Prefix)));
        helper.Events.Display.Rendered += (_, _) =>
        {
            if (Context.ScreenId == 0)
                Pictures++;
        };
        monitor.Log($"Content Patcher Animations: each texture is noted in one picture out of {Every}.", LogLevel.Trace);
    }

    private static bool Prefix(Texture2D? texture)
    {
        return texture != null && ((RuntimeHelpers.GetHashCode(texture) + Pictures) & (Every - 1)) == 0;
    }
}
