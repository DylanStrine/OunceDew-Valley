// SPDX-License-Identifier: MIT
//
// Farm Type Manager picks a place for each thing it spawns from a shuffled list of the area's tiles, and takes
// each tile it looked at out of the front of that list, which moves all the others up: a third of the time
// it takes each morning. This leaves the list as it is and remembers which tiles are out. It asks about the
// same tiles in the same order and picks the same ones. no_spawn_tiles.txt in the app folder turns it off.

using System.Reflection;
using System.Runtime.CompilerServices;
using HarmonyLib;
using Microsoft.Xna.Framework;
using StardewValley;

namespace SwitchTweaks;

/// <summary>What TileValidator.GetTile does, for a list without doubles (the mod makes it from a set).</summary>
internal sealed class TilePicker
{
    private readonly List<Vector2> Tiles;
    private readonly HashSet<Vector2> Invalid = new(), Used = new();
    private readonly HashSet<Point> Depleted = new();

    /// <summary>All tiles before this one are out.</summary>
    private int First;

    public TilePicker(List<Vector2> tiles) => this.Tiles = tiles;

    private bool IsOut(Vector2 tile) => this.Invalid.Contains(tile) || this.Used.Contains(tile);

    public Vector2? Pick(Point size, Func<Vector2, bool> isValid)
    {
        if (this.Depleted.Contains(size))
            return null;
        for (int i = this.First; i < this.Tiles.Count; i++)
        {
            Vector2 tile = this.Tiles[i];
            if (!this.IsOut(tile))
            {
                Vector2? bad = this.FirstBad(tile, size, isValid);
                if (bad == null)
                {
                    this.Used.Add(tile);
                    return tile;
                }
                this.Invalid.Add(bad.Value);
            }
            if (i == this.First && this.IsOut(tile))
                this.First++;
        }
        this.Depleted.Add(size);
        return null;
    }

    private Vector2? FirstBad(Vector2 tile, Point size, Func<Vector2, bool> isValid)
    {
        for (int x = 0; x < size.X; x++)
        {
            for (int y = 0; y < size.Y; y++)
            {
                var part = new Vector2(tile.X + x, tile.Y + y);
                if (this.Invalid.Contains(part) || !isValid(part))
                    return part;
            }
        }
        return null;
    }
}

#if !PICK_TEST
internal static class SpawnPlaces
{
    private delegate bool IsTileValid(GameLocation location, Vector2 tile, Point size, string strictTileChecking);

    private static IsTileValid? IsValid;
    private static readonly ConditionalWeakTable<object, TilePicker> Pickers = new();

    /// <summary>False if the mod isn't the version known here.</summary>
    public static bool Install(Harmony harmony, Type mod)
    {
        const BindingFlags flags = BindingFlags.Public | BindingFlags.NonPublic;
        Type? validator = mod.GetNestedType("TileValidator", flags);
        MethodInfo? get = validator?.GetMethod("GetTile", flags | BindingFlags.Instance, new[] { typeof(Point) });
        MethodInfo? valid = mod.GetNestedType("Utility", flags)?.GetMethod("IsTileValid", flags | BindingFlags.Static, new[] { typeof(GameLocation), typeof(Vector2), typeof(Point), typeof(string) });
        string[] fields = { "Location", "TileList", "StrictTileChecking", "InvalidTiles", "DepletedSizes" };
        if (get == null || get.ReturnType != typeof(Vector2?) || get.GetParameters()[0].Name != "size" || valid == null || valid.ReturnType != typeof(bool)
            || !validator!.GetFields(flags | BindingFlags.Instance).Select(f => f.Name).OrderBy(n => n).SequenceEqual(fields.OrderBy(n => n)))
            return false;
        IsValid = valid.CreateDelegate<IsTileValid>();
        harmony.Patch(get, prefix: new HarmonyMethod(typeof(SpawnPlaces), nameof(BeforeGetTile)));
        return true;
    }

    private static bool BeforeGetTile(object __instance, Point size, GameLocation ___Location, List<Vector2> ___TileList, string ___StrictTileChecking, ref Vector2? __result)
    {
        if (!Pickers.TryGetValue(__instance, out TilePicker? picker))
            Pickers.Add(__instance, picker = new TilePicker(___TileList));
        __result = picker.Pick(size, tile => IsValid!(___Location, tile, new Point(1, 1), ___StrictTileChecking));
        return false;
    }
}
#endif
