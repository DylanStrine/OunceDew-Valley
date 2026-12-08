// SPDX-License-Identifier: MIT
//
// The game's .xnb files are LZX-compressed. MonoGame unpacks them in C#, a byte at a time through a Stream,
// and then reads the result through a stream that makes a little array for each single byte. Here the host
// unpacks them (host/source-mg/lzx.c), and the result is read from a plain MemoryStream. Anything the host
// doesn't take goes to MonoGame's own decoder. managed_xnb.txt in the app folder turns this off.

using System.Buffers;
using System.Reflection;
using System.Reflection.Emit;
using System.Runtime.InteropServices;
using HarmonyLib;
using Microsoft.Xna.Framework.Content;
using StardewModdingAPI;

namespace SwitchTweaks;

internal static class XnbFiles
{
    [DllImport("Switch2Host", EntryPoint = "lzx_unpack")]
    private static extern unsafe int Unpack(byte* packed, int packedLength, byte* unpacked, int unpackedLength);

    private static ConstructorInfo? Decoder;
    private static Func<Stream, int, int, Stream>? MakeDecoder;

    public static void Install(Harmony harmony, IMonitor monitor)
    {
        if (File.Exists("/switch/stardew/managed_xnb.txt"))
            return;
        unsafe
        {
            byte nothing = 0;
            _ = Unpack(&nothing, 0, &nothing, 0); // throws if stardew.nro is older than this mod
        }
        Decoder = AccessTools.TypeByName("MonoGame.Framework.Utilities.LzxDecoderStream")?.GetConstructor(new[] { typeof(Stream), typeof(int), typeof(int) });
        MethodInfo? read = AccessTools.Method(typeof(ContentManager), "GetContentReaderFromXnb");
        if (Decoder == null || read == null)
        {
            monitor.Log("MonoGame isn't the version known here; it unpacks .xnb files itself.", LogLevel.Trace);
            return;
        }
        var make = new DynamicMethod("MakeLzxDecoderStream", typeof(Stream), new[] { typeof(Stream), typeof(int), typeof(int) }, typeof(ContentManager).Module, skipVisibility: true);
        ILGenerator il = make.GetILGenerator();
        il.Emit(OpCodes.Ldarg_0);
        il.Emit(OpCodes.Ldarg_1);
        il.Emit(OpCodes.Ldarg_2);
        il.Emit(OpCodes.Newobj, Decoder);
        il.Emit(OpCodes.Ret);
        MakeDecoder = make.CreateDelegate<Func<Stream, int, int, Stream>>();
        harmony.Patch(read, transpiler: new HarmonyMethod(typeof(XnbFiles), nameof(Transpile)));
        monitor.Log("The host unpacks .xnb files.", LogLevel.Trace);
    }

    private static IEnumerable<CodeInstruction> Transpile(IEnumerable<CodeInstruction> code)
    {
        foreach (CodeInstruction instruction in code)
        {
            if (instruction.opcode == OpCodes.Newobj && Equals(instruction.operand, Decoder))
            {
                instruction.opcode = OpCodes.Call;
                instruction.operand = AccessTools.Method(typeof(XnbFiles), nameof(Open));
            }
            yield return instruction;
        }
    }

    /// <summary>The unpacked file. Called on several threads.</summary>
    private static Stream Open(Stream input, int decompressedSize, int compressedSize)
    {
        if (input.CanSeek && decompressedSize > 0 && compressedSize > 0 && compressedSize <= input.Length - input.Position)
        {
            long start = input.Position;
            byte[] packed = ArrayPool<byte>.Shared.Rent(compressedSize);
            try
            {
                int got = 0;
                while (got < compressedSize)
                {
                    int n = input.Read(packed, got, compressedSize - got);
                    if (n <= 0)
                        break;
                    got += n;
                }
                if (got == compressedSize)
                {
                    byte[] unpacked = GC.AllocateUninitializedArray<byte>(decompressedSize);
                    if (TryUnpack(packed, compressedSize, unpacked))
                        return new MemoryStream(unpacked, 0, unpacked.Length, writable: false, publiclyVisible: true);
                }
            }
            finally
            {
                ArrayPool<byte>.Shared.Return(packed);
            }
            input.Position = start;
        }
        return MakeDecoder!(input, decompressedSize, compressedSize);
    }

    private static unsafe bool TryUnpack(byte[] packed, int packedLength, byte[] unpacked)
    {
        fixed (byte* from = packed, to = unpacked)
            return Unpack(from, packedLength, to, unpacked.Length) != 0;
    }
}
