// SPDX-License-Identifier: MIT
//
// NPC Map Locations (3.5.2) works out every NPC's place on the map twice a second, also when no map
// is showing. With 440 locations and a big mod pack's NPCs that took about 17 ms on the console, a
// small stutter each time. In single-player, skip it while neither the map page nor the mod's minimap
// shows, do it once when the map page opens, and every 2 s (not 0.5 s) for the minimap. In multiplayer
// nothing changes (the host sends the positions to the other players).

using System.Diagnostics;
using System.Reflection;
using HarmonyLib;
using StardewModdingAPI;
using StardewModdingAPI.Utilities;
using StardewValley;
using StardewValley.Menus;

namespace SwitchTweaks;

internal static class NpcMapUpdates
{
    private const double MinimapSeconds = 2;

    private static FieldInfo? ShowMinimap, IsModMapOpen;
    private static MethodInfo? UpdateNpcs;
    private static object? Mod;
    private static bool MapWasOpen;
    private static long LastRun;

    /// <summary>Patches the mod if it's there and looks as expected (any thread).</summary>
    public static void Install(Harmony harmony, IMonitor monitor)
    {
        Type? type = AccessTools.TypeByName("NPCMapLocations.ModEntry");
        if (type == null)
            return;
        const BindingFlags instance = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;
        ShowMinimap = type.GetField("ShowMinimap", instance);
        IsModMapOpen = type.GetField("IsModMapOpen", instance);
        UpdateNpcs = type.GetMethod("UpdateNpcs", instance, Type.EmptyTypes);
        if (ShowMinimap?.FieldType != typeof(PerScreen<bool>) || IsModMapOpen?.FieldType != typeof(PerScreen<bool>) || UpdateNpcs == null)
        {
            UpdateNpcs = null;
            monitor.Log("NPC Map Locations isn't the version known here; leaving it as it is.", LogLevel.Trace);
            return;
        }
        harmony.Patch(UpdateNpcs, prefix: new HarmonyMethod(typeof(NpcMapUpdates), nameof(Prefix)));
        monitor.Log("NPC Map Locations: positions are only worked out while a map shows.", LogLevel.Trace);
    }

    private static bool MapPageOpen() => Game1.activeClickableMenu is GameMenu menu && menu.currentTab == GameMenu.mapTab;

    private static bool Prefix(object __instance)
    {
        Mod = __instance;
        if (Game1.IsMultiplayer || Context.IsSplitScreen || MapPageOpen() || ((PerScreen<bool>)IsModMapOpen!.GetValue(__instance)!).Value)
            return true;
        if (!((PerScreen<bool>)ShowMinimap!.GetValue(__instance)!).Value)
            return false;
        long now = Stopwatch.GetTimestamp();
        if (now - LastRun < MinimapSeconds * Stopwatch.Frequency)
            return false;
        LastRun = now;
        return true;
    }

    /// <summary>Main thread, each tick: brings the positions up to date when the map page opens.</summary>
    public static void OnUpdateTicked(IMonitor monitor)
    {
        bool open = MapPageOpen();
        if (open == MapWasOpen)
            return;
        MapWasOpen = open;
        if (!open || Mod == null || !Context.IsWorldReady || Context.IsMultiplayer)
            return;
        try
        {
            UpdateNpcs!.Invoke(Mod, null);
        }
        catch (Exception ex)
        {
            monitor.Log($"Couldn't update NPC Map Locations: {ex}", LogLevel.Trace);
        }
    }
}
