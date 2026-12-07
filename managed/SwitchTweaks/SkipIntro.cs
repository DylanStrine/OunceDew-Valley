// SPDX-License-Identifier: MIT
//
// New save with "Skip intro" ticked. The game then makes the whole world inside the click on OK:
//  - With the intro, GrandpaStory first gives the game and the player a temporary FarmHouse location,
//    and the world is made after that. Without it, both have no location while the world is made and
//    mods react to it. On a PC a null reference there is an error that SMAPI catches and logs; here it
//    ends the game, since homebrew gets no CPU exceptions. So the same temporary location is set first.
//  - The character screen would stand still while the world loads (most of a minute with many mods).
//    The click only notes it, a frame with a loading message is shown, and then the world is made.

using HarmonyLib;
using Microsoft.Xna.Framework;
using StardewModdingAPI;
using StardewModdingAPI.Events;
using StardewValley;
using StardewValley.BellsAndWhistles;
using StardewValley.Menus;

namespace SwitchTweaks;

internal static class SkipIntro
{
    /// <summary>Frames with the message to draw first, so it's on the screen and not only in a back buffer.</summary>
    private const int FramesToShow = 3;

    private static IMonitor Monitor = null!;
    private static TitleMenu? Waiting;
    private static IClickableMenu? Screen;
    private static int Frames, Ticks;
    private static bool Running;

    /// <summary>Main thread, in GameLaunched (the patched method can only run from the title).</summary>
    public static void Install(Harmony harmony, IModHelper helper, IMonitor monitor)
    {
        Monitor = monitor;
        harmony.Patch(AccessTools.Method(typeof(TitleMenu), nameof(TitleMenu.createdNewCharacter)), prefix: new HarmonyMethod(typeof(SkipIntro), nameof(Prefix)));
        helper.Events.Display.RenderedActiveMenu += OnRenderedActiveMenu;
        helper.Events.GameLoop.UpdateTicking += OnUpdateTicking;
    }

    private static bool Prefix(TitleMenu __instance, bool skipIntro)
    {
        if (!Running)
            Monitor.Log($"New character made, skip intro: {skipIntro}.", LogLevel.Trace);
        if (Running || !skipIntro)
            return true;
        Waiting = __instance;
        Screen = TitleMenu.subMenu;
        Frames = Ticks = 0;
        return false;
    }

    private static void OnRenderedActiveMenu(object? sender, RenderedActiveMenuEventArgs e)
    {
        if (Waiting == null)
            return;
        e.SpriteBatch.Draw(Game1.fadeToBlackRect, new Rectangle(0, 0, Game1.uiViewport.Width, Game1.uiViewport.Height), Color.Black * 0.75f);
        SpriteText.drawStringHorizontallyCenteredAt(e.SpriteBatch, Game1.content.LoadString("Strings\\StringsFromCSFiles:Game1.cs.3688") + "...", Game1.uiViewport.Width / 2, Game1.uiViewport.Height / 2 - 32, color: Color.White);
        Frames++;
    }

    private static void OnUpdateTicking(object? sender, UpdateTickingEventArgs e)
    {
        if (Waiting == null || (Frames < FramesToShow && ++Ticks < 60))
            return;
        var menu = Waiting;
        var screen = Screen;
        Waiting = null;
        Screen = null;
        if (Game1.activeClickableMenu != menu || TitleMenu.subMenu != screen)
            return; // went back in the meantime

        Running = true;
        Game1.PushUIMode(); // as for the click
        try
        {
            // as in GrandpaStory's constructor
            Game1.currentLocation = new GameLocation("Maps\\FarmHouse", "Temp");
            Game1.currentLocation.map.LoadTileSheets(Game1.mapDisplayDevice);
            Game1.player.currentLocation = Game1.currentLocation;
            Monitor.Log("Skip intro: making the world.", LogLevel.Trace);
            menu.createdNewCharacter(true);
            Monitor.Log($"Skip intro: world made, in {Game1.currentLocation?.NameOrUniqueName ?? "no location"} (player in {Game1.player.currentLocation?.NameOrUniqueName ?? "no location"}), game mode {Game1.gameMode}. The first day starts next.", LogLevel.Trace);
        }
        catch (Exception ex)
        {
            Monitor.Log($"Couldn't start the new save without the intro, so the intro plays: {ex}", LogLevel.Error);
            menu.transitioningCharacterCreationMenu = true;
        }
        finally
        {
            Game1.PopUIMode();
            Running = false;
        }
    }
}
