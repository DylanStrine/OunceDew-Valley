// SPDX-License-Identifier: MIT
//
// For each streamed music file a mod adds, the game makes an OggStreamSoundEffect. That needs the length,
// and gets it by going through the whole file: 3.7 s for a big mod pack's 120 sounds, on the main thread while
// the game starts. The length is also in the header of the file's last page, and the channels
// and sample rate in the first page. If anything about those pages isn't as expected, the game reads the
// file as usual. (A file damaged in the middle gets its full length here, where the game would stop at the damage.) no_ogg_lengths.txt in the app folder turns this off.

using System.Buffers.Binary;
using System.Reflection.Emit;
using System.Runtime.CompilerServices;
using HarmonyLib;
using Microsoft.Xna.Framework.Audio;
using StardewModdingAPI;

namespace SwitchTweaks;

internal static class OggLengths
{
    private const int MaxPage = 27 + 255 + 255 * 255;
    private static readonly byte[] VorbisHeader = { 1, (byte)'v', (byte)'o', (byte)'r', (byte)'b', (byte)'i', (byte)'s' };

    private static AccessTools.FieldRef<OggStreamSoundEffect, long> Samples = null!;
    private static AccessTools.FieldRef<OggStreamSoundEffect, int> Rate = null!;
    private static AccessTools.FieldRef<OggStreamSoundEffect, AudioChannels> Channels = null!;

    /// <summary>Files read the quick way, and the usual way.</summary>
    public static int Quick, Usual;

    public static void Install(Harmony harmony, IMonitor monitor)
    {
        if (File.Exists("/switch/stardew/no_ogg_lengths.txt"))
            return;
        Samples = AccessTools.FieldRefAccess<OggStreamSoundEffect, long>("TotalSamplesPerChannel");
        Rate = AccessTools.FieldRefAccess<OggStreamSoundEffect, int>("SampleRate");
        Channels = AccessTools.FieldRefAccess<OggStreamSoundEffect, AudioChannels>("Channels");
        var constructor = AccessTools.Constructor(typeof(OggStreamSoundEffect), new[] { typeof(string) });
        RuntimeHelpers.PrepareMethod(constructor.MethodHandle); // compiled, or the patch would do nothing
        harmony.Patch(constructor, transpiler: new HarmonyMethod(typeof(OggLengths), nameof(Transpile)));
    }

    /// <summary>After the file name is stored: return if the quick way worked.</summary>
    internal static IEnumerable<CodeInstruction> Transpile(IEnumerable<CodeInstruction> instructions, ILGenerator generator)
    {
        var name = AccessTools.Field(typeof(OggStreamSoundEffect), "OggFileName");
        Label usual = generator.DefineLabel();
        bool next = false, done = false;
        foreach (var instruction in instructions)
        {
            if (next)
            {
                instruction.labels.Add(usual);
                next = false;
            }
            yield return instruction;
            if (!done && instruction.opcode == OpCodes.Stfld && Equals(instruction.operand, name))
            {
                yield return new CodeInstruction(OpCodes.Ldarg_0);
                yield return new CodeInstruction(OpCodes.Ldarg_1);
                yield return new CodeInstruction(OpCodes.Call, AccessTools.Method(typeof(OggLengths), nameof(Fill)));
                yield return new CodeInstruction(OpCodes.Brfalse, usual);
                yield return new CodeInstruction(OpCodes.Ret);
                next = done = true;
            }
        }
    }

    private static bool Fill(OggStreamSoundEffect effect, string path)
    {
        try
        {
            if (Read(path, out long samples, out int rate, out int channels))
            {
                Samples(effect) = samples;
                Rate(effect) = rate;
                Channels(effect) = channels == 2 ? AudioChannels.Stereo : AudioChannels.Mono;
                Quick++;
                return true;
            }
        }
        catch
        {
            // the game's own way gives the right error
        }
        Usual++;
        return false;
    }

    /// <summary>Reads a file's length (samples per channel), sample rate and channels from its first and last page.</summary>
    internal static bool Read(string path, out long samples, out int rate, out int channels)
    {
        samples = 0;
        rate = channels = 0;
        using var file = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, 1);

        // the first page has one packet, the 30-byte Vorbis header
        Span<byte> head = stackalloc byte[58];
        if (!Fill(file, head) || !IsPage(head) || (head[5] & 2) == 0 || head[26] != 1 || head[27] != 30 || !head.Slice(28, 7).SequenceEqual(VorbisHeader))
            return false;
        channels = head[39];
        rate = BinaryPrimitives.ReadInt32LittleEndian(head[40..]);
        uint stream = BinaryPrimitives.ReadUInt32LittleEndian(head[14..]);
        if (channels == 0 || rate <= 0)
            return false;

        // the last page ends at the file's end, is marked as the last, and belongs to the same stream
        byte[] tail = new byte[Math.Min(MaxPage, file.Length - head.Length)];
        file.Position = file.Length - tail.Length;
        if (!Fill(file, tail))
            return false;
        for (int at = tail.Length - 28; at >= 0; at--)
        {
            ReadOnlySpan<byte> page = tail.AsSpan(at);
            if (!IsPage(page))
                continue;
            int segments = page[26], length = 27 + segments;
            if (segments == 0 || length > page.Length)
                continue;
            for (int i = 0; i < segments; i++)
                length += page[27 + i];
            if (length != page.Length)
                continue;
            samples = BinaryPrimitives.ReadInt64LittleEndian(page[6..]);
            return (page[5] & 4) != 0 && BinaryPrimitives.ReadUInt32LittleEndian(page[14..]) == stream && samples > 0;
        }
        return false;
    }

    private static bool IsPage(ReadOnlySpan<byte> bytes) => bytes[0] == 'O' && bytes[1] == 'g' && bytes[2] == 'g' && bytes[3] == 'S' && bytes[4] == 0;

    private static bool Fill(Stream stream, Span<byte> buffer)
    {
        while (buffer.Length > 0)
        {
            int read = stream.Read(buffer);
            if (read <= 0)
                return false;
            buffer = buffer[read..];
        }
        return true;
    }
}
