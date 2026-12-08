// SPDX-License-Identifier: MIT
//
// Automate looks for machines on every tile of every location at the start of the day, about 2.5 s with a big
// mod pack, and nearly all of it goes to tiles with nothing on them. This answers for those before Automate sets
// up its search: nothing is on the tile, it isn't a fridge or the island's shipping bin, and the map has
// no action there (garbage cans). Any other tile goes to Automate as before. Only for the Automate version this
// was checked against, and only while no other mod adds kinds of machines to it.
// no_machine_tiles.txt in the app folder turns this off.

using System.Collections;
using System.Reflection;
using HarmonyLib;
using Microsoft.Xna.Framework;
using StardewModdingAPI;
using StardewValley;
using StardewValley.Locations;
using xTile.Layers;

namespace SwitchTweaks;

internal static class MachineTiles
{
    private const string Framework = "Pathoschild.Stardew.Automate.Framework.";
    private static FieldInfo? Factories, Entities;
    private static bool? OthersAnswer;

    // the location Automate is going over: one index object for each
    [ThreadStatic] private static object? Index;
    [ThreadStatic] private static IDictionary<Vector2, object[]>? Occupied;
    [ThreadStatic] private static Layer? Actions;

    public static void Install(Harmony harmony, IMonitor monitor)
    {
        if (File.Exists("/switch/stardew/no_machine_tiles.txt") || AccessTools.TypeByName(Framework + "MachineGroupFactory") is not { } factory)
            return;
        const BindingFlags flags = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;
        string version = factory.Assembly.GetName().Version?.ToString(3) ?? "?";
        Type? index = AccessTools.TypeByName(Framework + "LocationFloodFillIndex");
        MethodInfo? fill = factory.GetMethod("FloodFillGroup", flags);
        Factories = factory.GetField("AutomationFactories", flags);
        Entities = index?.GetField("Entities", flags);
        ParameterInfo[] args = fill?.GetParameters() ?? Array.Empty<ParameterInfo>();
        if (version != "2.6.1" || fill == null || fill.ReturnType != typeof(void) || args.Length != 5 || args[1].ParameterType != typeof(GameLocation)
            || args[2].ParameterType != typeof(Vector2).MakeByRefType() || args[3].ParameterType != index || Factories == null || !typeof(IList).IsAssignableFrom(Factories.FieldType)
            || Entities == null || !typeof(IDictionary<Vector2, object[]>).IsAssignableFrom(Entities.FieldType))
        {
            monitor.Log($"Automate {version} isn't the version known here; leaving it as it is.", LogLevel.Trace);
            return;
        }
        harmony.Patch(fill, prefix: new HarmonyMethod(typeof(MachineTiles), nameof(BeforeFill)));
        monitor.Log("Automate: empty tiles are passed over quickly.", LogLevel.Trace);
    }

    private static bool BeforeFill(object __instance, GameLocation __1, ref Vector2 __2, object __3)
    {
        if (!ReferenceEquals(Index, __3))
            Begin(__instance, __1, __3);
        return Occupied == null || !IsEmpty(__1, __2, Occupied, Actions);
    }

    private static void Begin(object factory, GameLocation location, object index)
    {
        Index = index;
        Occupied = null;
        Actions = null;
        var factories = (IList)Factories!.GetValue(factory)!;
        if (factories.Count != 1 || factories[0]?.GetType().FullName != Framework + "AutomationFactory" || location is FarmHouse or IslandFarmHouse or IslandWest)
            return;
        Occupied = (IDictionary<Vector2, object[]>?)Entities!.GetValue(index);
        // without buildings and furniture, which can have actions too, the map's layer says it all
        // (but a mod's own kind of location, or a mod's change to the method, could answer differently)
        OthersAnswer ??= Harmony.GetPatchInfo(AccessTools.Method(typeof(GameLocation), nameof(GameLocation.doesTileHaveProperty)))?.Owners.Any(p => p != "SMAPI.SwitchTileMemory") == true;
        if (OthersAnswer == false && location.buildings.Count == 0 && location.furniture.Count == 0 && location.GetType().Assembly == typeof(GameLocation).Assembly)
            Actions = location.map?.GetLayer("Buildings");
    }

    internal static bool IsEmpty(GameLocation location, Vector2 tile, IDictionary<Vector2, object[]> occupied, Layer? actions)
    {
        if (occupied.ContainsKey(tile))
            return false;
        int x = (int)tile.X, y = (int)tile.Y;
        if (actions != null && actions.Tiles[x, y] == null)
            return true;
        return string.IsNullOrWhiteSpace(location.doesTileHaveProperty(x, y, "Action", "Buildings"));
    }
}
