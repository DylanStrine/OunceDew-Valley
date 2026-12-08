// SPDX-License-Identifier: MIT
//
// Farm Type Manager goes over its spawn areas at the start of each day, 3 to 4 s with a big mod pack. For
// each area it looks at every tile of the map for each kind of ground the area names (GetTilesByProperty),
// and many areas are on the same maps with the same kinds. While it goes over the areas, the kinds of
// ground of a map are now only read once. no_spawn_tiles.txt in the app folder turns this off.

using System.Reflection;
using HarmonyLib;
using Microsoft.Xna.Framework;
using StardewModdingAPI;
using StardewValley;

namespace SwitchTweaks;

internal static class SpawnTiles
{
    /// <summary>What's known of a location. Only good while its map, buildings and furniture stay the same, which can all have tile properties.</summary>
    private sealed class Ground
    {
        public xTile.Map? Map;
        public int Buildings, Furniture;
        public string[]? Types;
        public readonly Dictionary<string, Vector2[]> Tiles = new(StringComparer.OrdinalIgnoreCase);
    }

    /// <summary>Only while the mod goes over its areas.</summary>
    [ThreadStatic] private static Dictionary<GameLocation, Ground>? Known;

    public static void Install(Harmony harmony, IMonitor monitor)
    {
        if (File.Exists("/switch/stardew/no_spawn_tiles.txt") || AccessTools.TypeByName("FarmTypeManager.ModEntry") is not { } mod)
            return;
        const BindingFlags flags = BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
        MethodInfo? spawn = mod.GetNestedType("Generation", BindingFlags.Public | BindingFlags.NonPublic)?.GetMethod("SpawnTimedSpawns", flags);
        MethodInfo? tiles = mod.GetNestedType("Utility", BindingFlags.Public | BindingFlags.NonPublic)?.GetMethod("GetTilesByProperty", flags, new[] { typeof(GameLocation), typeof(string) });
        if (spawn == null || tiles == null || tiles.ReturnType != typeof(List<Vector2>) || tiles.GetParameters()[0].Name != "location" || tiles.GetParameters()[1].Name != "type")
        {
            monitor.Log("Farm Type Manager isn't the version known here; leaving it as it is.", LogLevel.Trace);
            return;
        }
        harmony.Patch(tiles, prefix: new HarmonyMethod(typeof(SpawnTiles), nameof(BeforeGetTiles)));
        harmony.Patch(spawn, prefix: new HarmonyMethod(typeof(SpawnTiles), nameof(BeforeSpawn)), finalizer: new HarmonyMethod(typeof(SpawnTiles), nameof(AfterSpawn)));
        bool places = SpawnPlaces.Install(harmony, mod);
        monitor.Log($"Farm Type Manager: each map's kinds of ground are read once while spawning{(places ? ", and places are picked without moving the list" : "")}.", LogLevel.Trace);
    }

    private static void BeforeSpawn() => Known = new Dictionary<GameLocation, Ground>(ReferenceEqualityComparer.Instance);

    private static void AfterSpawn() => Known = null;

    private static bool BeforeGetTiles(GameLocation location, string type, ref List<Vector2> __result)
    {
        if (Known == null || location?.Map == null || string.IsNullOrWhiteSpace(type))
            return true;
        if (!Known.TryGetValue(location, out Ground? ground) || ground.Map != location.Map || ground.Buildings != location.buildings.Count || ground.Furniture != location.furniture.Count)
            Known[location] = ground = new Ground { Map = location.Map, Buildings = location.buildings.Count, Furniture = location.furniture.Count };
        if (!ground.Tiles.TryGetValue(type, out Vector2[]? found))
            ground.Tiles[type] = found = Find(location, ground, type);
        __result = new List<Vector2>(found);
        return false;
    }

    /// <summary>The tiles the mod's own method finds, in the same order.</summary>
    private static Vector2[] Find(GameLocation location, Ground ground, string type)
    {
        int width = location.Map.DisplayWidth / 64, height = location.Map.DisplayHeight / 64;
        bool diggable = type.Equals("diggable", StringComparison.OrdinalIgnoreCase), all = type.Equals("all", StringComparison.OrdinalIgnoreCase);
        if (!diggable && !all && ground.Types == null)
        {
            ground.Types = new string[width * height];
            for (int y = 0; y < height; y++)
                for (int x = 0; x < width; x++)
                    ground.Types[y * width + x] = location.doesTileHavePropertyNoNull(x, y, "Type", "Back");
        }
        var found = new List<Vector2>();
        for (int y = 0; y < height; y++)
        {
            for (int x = 0; x < width; x++)
            {
                if (all || (diggable ? location.doesTileHaveProperty(x, y, "Diggable", "Back") != null : ground.Types![y * width + x].Equals(type, StringComparison.OrdinalIgnoreCase)))
                    found.Add(new Vector2(x, y));
            }
        }
        return found.ToArray();
    }
}
