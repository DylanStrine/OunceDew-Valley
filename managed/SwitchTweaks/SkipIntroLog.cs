// SPDX-License-Identifier: MIT
//
// With debug_logs.txt: logs the "skip intro" box on the new character screen when it changes, and
// how it was when the screen closed, to find out why a new save plays the intro anyway.

using System.Reflection;
using StardewModdingAPI;
using StardewValley;
using StardewValley.Menus;

namespace SwitchTweaks;

internal static class SkipIntroLog
{
    private static readonly FieldInfo? SkipIntro = typeof(CharacterCustomization).GetField("skipIntro", BindingFlags.NonPublic | BindingFlags.Instance);
    private static CharacterCustomization? Menu;
    private static bool Last;

    public static void OnUpdateTicked(IMonitor monitor)
    {
        if (SkipIntro == null)
            return;
        var menu = Game1.activeClickableMenu is TitleMenu ? TitleMenu.subMenu as CharacterCustomization : null;
        if (menu != Menu)
        {
            if (Menu != null)
                monitor.Log($"New character screen closed at tick {Game1.ticks}: skip intro was {(bool)SkipIntro.GetValue(Menu)!}. Minigame: {Game1.currentMinigame?.GetType().Name ?? "none"}, game mode {Game1.gameMode}, new day {Game1.newDay}.", LogLevel.Trace);
            if (menu != null)
                monitor.Log($"New character screen {menu.source} opened at tick {Game1.ticks}: skip intro is {(bool)SkipIntro.GetValue(menu)!}.", LogLevel.Trace);
            Menu = menu;
            Last = menu != null && (bool)SkipIntro.GetValue(menu)!;
        }
        else if (menu != null && (bool)SkipIntro.GetValue(menu)! != Last)
        {
            Last = !Last;
            monitor.Log($"Skip intro set to {Last} at tick {Game1.ticks} (box drawn {(menu.skipIntroButton.sourceRect.X == 236 ? "ticked" : "empty")}).", LogLevel.Trace);
        }
    }
}
