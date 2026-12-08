// SPDX-License-Identifier: MIT
//
// xTile reads the properties of a map's tiles with a new decoder object, a new string and several small reads
// for each name and value, though a map has the same few names and values thousands of times ("Type", "Stone").
// This reads them with a table of the short strings seen before, so they're also in memory only once.
// no_map_properties.txt in the app folder turns it off.

using System.Reflection;
using System.Text;
using HarmonyLib;
using StardewModdingAPI;
using xTile;
using xTile.ObjectModel;

namespace SwitchTweaks;

internal static class MapProperties
{
    private const int Longest = 48;

    [ThreadStatic] private static string?[]? Seen;
    [ThreadStatic] private static byte[]? Buffer;

    public static void Install(Harmony harmony, IMonitor monitor)
    {
        if (File.Exists("/switch/stardew/no_map_properties.txt"))
            return;
        MethodInfo? load = typeof(Map).Assembly.GetType("xTile.Format.TbinFormat")?.GetMethod("LoadProperties", BindingFlags.Instance | BindingFlags.NonPublic, new[] { typeof(Stream), typeof(Component) });
        if (load == null)
            throw new InvalidOperationException("it isn't the version known here");
        harmony.Patch(load, prefix: new HarmonyMethod(typeof(MapProperties), nameof(BeforeLoad)));
        monitor.Log("Map properties: names and values seen before are used again.", LogLevel.Trace);
    }

    private static bool BeforeLoad(Stream __0, Component __1)
    {
        Read(__0, __1);
        return false;
    }

    internal static void Read(Stream stream, Component component)
    {
        int count = ReadInt(stream);
        if (count <= 0)
            return;
        IPropertyCollection properties = component.Properties;
        while (count-- > 0)
        {
            string key = ReadString(stream);
            switch ((byte)stream.ReadByte())
            {
                case 0:
                    properties[key] = stream.ReadByte() > 0;
                    break;
                case 1:
                    properties[key] = ReadInt(stream);
                    break;
                case 2:
                    properties[key] = BitConverter.Int32BitsToSingle(ReadInt(stream));
                    break;
                case 3:
                    properties[key] = ReadString(stream);
                    break;
            }
        }
    }

    private static void Fill(Stream stream, Span<byte> to)
    {
        if (stream.Read(to) != to.Length)
            throw new EndOfStreamException($"Unexpected end of file while reading sequence of length: {to.Length}");
    }

    private static int ReadInt(Stream stream)
    {
        Span<byte> bytes = stackalloc byte[4];
        Fill(stream, bytes);
        return bytes[0] | bytes[1] << 8 | bytes[2] << 16 | bytes[3] << 24;
    }

    private static string ReadString(Stream stream)
    {
        int length = ReadInt(stream);
        if (length == 0)
            return "";
        if (Buffer == null || Buffer.Length < length)
            Buffer = new byte[Math.Max(length, 1024)];
        Span<byte> bytes = Buffer.AsSpan(0, length);
        Fill(stream, bytes);
        if (length > Longest)
            return Encoding.UTF8.GetString(bytes);

        uint hash = 2166136261, all = 0;
        foreach (byte b in bytes)
        {
            hash = (hash ^ b) * 16777619;
            all |= b;
        }
        if (all >= 0x80)
            return Encoding.UTF8.GetString(bytes);
        ref string? slot = ref (Seen ??= new string?[2048])[(hash ^ hash >> 15) & 2047];
        if (slot == null || !IsSame(slot, bytes))
            slot = Encoding.UTF8.GetString(bytes);
        return slot;
    }

    private static bool IsSame(string text, ReadOnlySpan<byte> bytes)
    {
        if (text.Length != bytes.Length)
            return false;
        for (int i = 0; i < text.Length; i++)
        {
            if (text[i] != bytes[i])
                return false;
        }
        return true;
    }
}
