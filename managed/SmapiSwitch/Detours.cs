// SPDX-License-Identifier: MIT
//
// Harmony on the Switch 2.
//
// SMAPI's Harmony patches a method by writing a 16-byte jump ("ldr x15, #8; br x15; .quad
// target") at the start of its compiled code, through MonoMod.Common's DetourHelper. Two parts
// of that need the Switch 2's help:
//
//   - Writing. Code is RX only; kaiHEN publishes bytes from a staging buffer. MonoMod would
//     mprotect the page and write; here every write into code goes to the host's
//     Switch2Host.code_write (host/source/code_patch.c), and the protection calls do nothing.
//
//   - Finding the code. RuntimeMethodHandle.GetFunctionPointer often gives a precode (a small
//     stub that loads the real target from its data page and jumps there), and MonoMod.Common
//     22.x knows only older arm64 precode layouts. .NET 9's FixupPrecode and StubPrecode are
//     followed here to the method's compiled code, so the jump lands where every caller goes.
//     A virtual method nobody has called yet is compiled first (see GetFunctionPointer).
//
// The host turns tiered compilation off in SMAPI mode, so a patched method is not compiled again
// behind Harmony's back. Install() must run before SMAPI (and so Harmony) starts.

using System.Reflection;
using System.Runtime.InteropServices;
using MonoMod.RuntimeDetour;
using MonoMod.RuntimeDetour.Platforms;

namespace SmapiSwitch;

public static partial class Detours
{
    internal static Action<string> Log = _ => { };

    /// <summary>Make MonoMod (and so Harmony) use the Switch 2 platform classes.</summary>
    public static void Install(Action<string> log)
    {
        Log = log;
        FixForNet9();
        FixLocalBuilderForNet9();
        // Harmony saves each method's patch list with BinaryFormatter unless this switch is off,
        // and .NET 9 removed BinaryFormatter (it always throws). Off, Harmony uses JSON instead.
        // (.NET 9 SDK apps get this from their runtimeconfig; our host doesn't set it.)
        AppContext.SetSwitch("System.Runtime.Serialization.EnableUnsafeBinaryFormatterSerialization", false);
        Log("installing native platform");
        DetourHelper.Native = new SwitchNativePlatform();
        SelfCheck();
        Log("installing runtime platform (runs MonoMod's self-test)");
        DetourHelper.Runtime = new SwitchRuntimePlatform(); // its constructor runs MonoMod's detour self-test
        Log("Harmony support installed (MonoMod self-test passed)");
    }
}

public static partial class Detours
{
    private static int Dummy(int x) => x * 3 + 1;

    /// <summary>
    /// MonoMod.Common 22.x predates .NET 7. It finds DynamicMethod's return type field by its old
    /// names ("returnType", "m_returnType"); on .NET 9 the field is "_returnType", so the lookup
    /// gave null and every DynamicMethodDefinition.Generate died on a null reference (which, with
    /// no hardware-exception handling on the Switch 2, ends the process silently). Fill in the
    /// field before any of MonoMod's code using it is compiled (a static readonly field can be set
    /// only from IL, not by FieldInfo.SetValue).
    /// </summary>
    public static void FixForNet9()
    {
        Type generator = typeof(MonoMod.Utils.DMDEmitDynamicMethodGenerator);
        FieldInfo? lookup = generator.GetField("_DynamicMethod_returnType", BindingFlags.NonPublic | BindingFlags.Static);
        FieldInfo? actual = typeof(System.Reflection.Emit.DynamicMethod).GetField("_returnType", BindingFlags.NonPublic | BindingFlags.Instance);
        if (lookup == null || actual == null || lookup.GetValue(null) != null)
        {
            Log($"DynamicMethod return type fix not needed or not possible (lookup {lookup != null}, field {actual != null})");
            return;
        }
        var setter = new System.Reflection.Emit.DynamicMethod("SetReturnTypeField", typeof(void), new[] { typeof(FieldInfo) }, generator, true);
        var il = setter.GetILGenerator();
        il.Emit(System.Reflection.Emit.OpCodes.Ldarg_0);
        il.Emit(System.Reflection.Emit.OpCodes.Stsfld, lookup);
        il.Emit(System.Reflection.Emit.OpCodes.Ret);
        ((Action<FieldInfo>)setter.CreateDelegate(typeof(Action<FieldInfo>)))(actual);
        Log($"MonoMod fixed for .NET 9: DynamicMethod return type field is {lookup.GetValue(null)}");
    }

    /// <summary>
    /// MonoMod.Common 22.x's CecilILGenerator (which Harmony emits its patched methods through)
    /// makes a LocalBuilder for each local by calling LocalBuilder's constructor. Since .NET 8
    /// LocalBuilder is abstract, so every patch failed ("Cannot create an instance of
    /// LocalBuilder because it is an abstract class"). Point it at our own LocalBuilder subclass,
    /// whose 4-parameter constructor (index, type, method, pinned) matches the call it makes.
    /// </summary>
    public static void FixLocalBuilderForNet9()
    {
        Type generator = typeof(MonoMod.Utils.Cil.CecilILGenerator);
        FieldInfo? constructor = generator.GetField("c_LocalBuilder", BindingFlags.NonPublic | BindingFlags.Static);
        FieldInfo? parameters = generator.GetField("c_LocalBuilder_params", BindingFlags.NonPublic | BindingFlags.Static);
        if (constructor == null || parameters == null || !typeof(System.Reflection.Emit.LocalBuilder).IsAbstract)
        {
            Log($"LocalBuilder fix not needed or not possible (fields {constructor != null}/{parameters != null})");
            return;
        }
        ConstructorInfo ours = typeof(SwitchLocalBuilder).GetConstructors()[0];
        var setter = new System.Reflection.Emit.DynamicMethod("SetLocalBuilderConstructor", typeof(void), new[] { typeof(ConstructorInfo) }, generator, true);
        var il = setter.GetILGenerator();
        il.Emit(System.Reflection.Emit.OpCodes.Ldarg_0);
        il.Emit(System.Reflection.Emit.OpCodes.Stsfld, constructor);
        il.Emit(System.Reflection.Emit.OpCodes.Ret);
        ((Action<ConstructorInfo>)setter.CreateDelegate(typeof(Action<ConstructorInfo>)))(ours);
        parameters.SetValue(null, ours.GetParameters().Length);
        Log($"MonoMod fixed for .NET 9: locals are {constructor.GetValue(null)}");
    }

    /// <summary>Step-by-step checks of what MonoMod's self-test does, to find a step that kills the process.</summary>
    private static void SelfCheck()
    {
        Log("check 1: plain DynamicMethod");
        var dm = new System.Reflection.Emit.DynamicMethod("SmapiSwitchCheck", typeof(int), new[] { typeof(int) });
        var il = dm.GetILGenerator();
        il.Emit(System.Reflection.Emit.OpCodes.Ldarg_0);
        il.Emit(System.Reflection.Emit.OpCodes.Ldc_I4_2);
        il.Emit(System.Reflection.Emit.OpCodes.Mul);
        il.Emit(System.Reflection.Emit.OpCodes.Ret);
        var f = (Func<int, int>)dm.CreateDelegate(typeof(Func<int, int>));
        Log($"check 1: 21*2 = {f(21)}");

        Log("check 2: MonoMod DynamicMethodDefinition of a method");
        MethodInfo dummy = typeof(Detours).GetMethod(nameof(Dummy), BindingFlags.NonPublic | BindingFlags.Static)!;
        using (var dmd = new MonoMod.Utils.DynamicMethodDefinition(dummy))
        {
            Log("check 2: definition made; generating");
            MethodInfo copy = dmd.Generate();
            Log($"check 2: generated {copy.GetType().Name}; invoking");
            Log($"check 2: copy(5) = {copy.Invoke(null, new object[] { 5 })}");
        }
    }
}

/// <summary>A local declared through MonoMod's CecilILGenerator (see FixLocalBuilderForNet9).</summary>
public sealed class SwitchLocalBuilder : System.Reflection.Emit.LocalBuilder
{
    private readonly int _index;
    private readonly Type _type;
    private readonly bool _pinned;

    public SwitchLocalBuilder(int index, Type type, MethodInfo? method, bool pinned)
    {
        _index = index;
        _type = type;
        _pinned = pinned;
    }

    public override int LocalIndex => _index;
    public override Type LocalType => _type;
    public override bool IsPinned => _pinned;
    protected override void SetLocalSymInfoCore(string name) { }
}

internal static unsafe partial class Host
{
    [LibraryImport("Switch2Host", EntryPoint = "code_write")]
    internal static partial int CodeWrite(IntPtr destination, byte* source, nuint size);

    [LibraryImport("Switch2Host", EntryPoint = "code_is_writable")]
    internal static partial int CodeIsWritable(IntPtr address);
}

/// <summary>Native side: arm64 jumps, written through the host.</summary>
internal sealed unsafe class SwitchNativePlatform : IDetourNativePlatform
{
    private const byte AArch64 = 4; // DetourNativeARMPlatform.DetourType.AArch64
    private const uint JumpSize = 16;

    public NativeDetourData Create(IntPtr from, IntPtr to, byte? type = null) => new()
    {
        Method = from,
        Target = to,
        Type = type ?? AArch64,
        Size = JumpSize,
    };

    public void Free(NativeDetourData detour) { }

    public void Apply(NativeDetourData detour)
    {
        if (detour.Type != AArch64)
            throw new NotSupportedException($"Unknown detour type {detour.Type}");
        byte* jump = stackalloc byte[(int)JumpSize];
        *(uint*)jump = 0x5800004F;          // ldr x15, #8
        *(uint*)(jump + 4) = 0xD61F01E0;    // br x15
        *(ulong*)(jump + 8) = (ulong)detour.Target;
        Write(detour.Method, jump, JumpSize);
    }

    public void Copy(IntPtr src, IntPtr dst, byte type) => Write(dst, (byte*)src, JumpSize);

    public void MakeWritable(IntPtr src, uint size) { }
    public void MakeExecutable(IntPtr src, uint size) { }
    public void MakeReadWriteExecutable(IntPtr src, uint size) { }
    public void FlushICache(IntPtr src, uint size) { } // the host invalidates after each write

    // Only used for backups of overwritten bytes (data), not for code to run.
    public IntPtr MemAlloc(uint size) => Marshal.AllocHGlobal((int)size);
    public void MemFree(IntPtr ptr) => Marshal.FreeHGlobal(ptr);

    private static int _writes;

    private static void Write(IntPtr destination, byte* source, uint size)
    {
        bool trace = Interlocked.Increment(ref _writes) <= 40;
        if (trace)
            Detours.Log($"write {size} bytes at 0x{(long)destination:X} (code: {Host.CodeIsWritable(destination) != 0}), first word 0x{*(uint*)destination:X8}");
        if (Host.CodeIsWritable(destination) == 0)
        {
            // Not code (a MemAlloc'd backup): plain memory.
            Buffer.MemoryCopy(source, (void*)destination, size, size);
            return;
        }
        int result = Host.CodeWrite(destination, source, size);
        if (trace)
            Detours.Log($"  -> {result}, now 0x{*(uint*)destination:X8}");
        if (result != 0)
            throw new InvalidOperationException($"Can't patch code at 0x{(long)destination:X} (Switch2Host.code_write returned {result}).");
    }
}

/// <summary>Runtime side: MonoMod's .NET Core platform (no JIT hooks), with .NET 9 arm64 precodes followed.</summary>
internal sealed unsafe class SwitchRuntimePlatform : DetourRuntimeNETCorePlatform
{
    private static int _lookups, _compiledLate;
    private static readonly MethodInfo? GetMethodDescriptor =
        typeof(System.Reflection.Emit.DynamicMethod).GetMethod("GetMethodDescriptor", BindingFlags.NonPublic | BindingFlags.Instance);

    /// <summary>
    /// MonoMod gets a DynamicMethod's handle by compiling it first through RuntimeHelpers._CompileMethod,
    /// which .NET 9 doesn't have; its fallback, CreateDelegate(typeof(MulticastDelegate)), throws
    /// and catches an exception for every patch and lookup (hundreds at boot, each slow here). Get
    /// the handle directly and compile with RuntimeHelpers.PrepareMethod instead (checked on the
    /// Mac: it compiles Harmony's DynamicMethods without throwing).
    /// </summary>
    protected override RuntimeMethodHandle GetMethodHandle(MethodBase method)
    {
        if (method is System.Reflection.Emit.DynamicMethod dynamicMethod && GetMethodDescriptor != null)
        {
            var handle = (RuntimeMethodHandle)GetMethodDescriptor.Invoke(dynamicMethod, null)!;
            System.Runtime.CompilerServices.RuntimeHelpers.PrepareMethod(handle);
            return handle;
        }
        return base.GetMethodHandle(method);
    }

    /// <summary>
    /// The compiler may build a small method into its callers, and a patch on it then does nothing
    /// there. MonoMod marks every method it patches as "don't inline" for the .NET versions it
    /// knows; its base class for .NET Core doesn't. In .NET 9 the flag (mdfNotInline) is in the
    /// same place: MethodDesc.m_wFlags, 6 bytes in.
    /// </summary>
    protected override void DisableInlining(MethodBase method, RuntimeMethodHandle handle)
    {
        if (handle.Value != IntPtr.Zero)
            *((ushort*)handle.Value + 3) |= 0x2000;
    }

    protected override IntPtr GetFunctionPointer(MethodBase method, RuntimeMethodHandle handle)
    {
        IntPtr first = base.GetFunctionPointer(method, handle);
        IntPtr start = Follow(first);
        if (IsUncompiled(start))
        {
            // MonoMod has the method compiled before this, but .NET 9 skips that for a virtual method that has
            // no entry point yet (nobody called it). Asking for the function pointer just made one, so now it
            // works. Without this the jump goes into a stub that normal virtual calls never use.
            try
            {
                var arguments = method.DeclaringType?.GetGenericArguments() ?? Type.EmptyTypes;
                if (method.IsGenericMethod)
                    arguments = arguments.Concat(method.GetGenericArguments()).ToArray();
                if (arguments.Length > 0)
                    PrepareMethod(method, handle, arguments.Select(p => p.TypeHandle).ToArray());
                else
                    PrepareMethod(method, handle);
            }
            catch (Exception ex)
            {
                Detours.Log($"couldn't compile {method.DeclaringType?.FullName}.{method.Name}: {ex.Message}");
            }
            start = Follow(first);
            if (IsUncompiled(start))
                Detours.Log($"{method.DeclaringType?.FullName}.{method.Name} isn't compiled: a patch on it may do nothing");
            else if (Interlocked.Increment(ref _compiledLate) <= 200)
                Detours.Log($"compiled {method.DeclaringType?.FullName}.{method.Name} for its patch");
        }
        if (Interlocked.Increment(ref _lookups) <= 40)
            Detours.Log($"code of {method.DeclaringType?.Name}.{method.Name}: 0x{(long)first:X} -> 0x{(long)start:X}");
        return start;
    }

    /// <summary>Follow precodes to the compiled code, or to a precode that isn't compiled yet.</summary>
    private static IntPtr Follow(IntPtr start)
    {
        for (int hop = 0; hop < 8; hop++)
        {
            IntPtr next = FollowPrecode(start);
            if (next == start)
                break;
            start = next;
        }
        return start;
    }

    /// <summary>Whether <paramref name="code"/> is a FixupPrecode that still points at its own fixup.</summary>
    private static bool IsUncompiled(IntPtr code)
    {
        uint* insn = (uint*)code;
        return TryLiteralLoad(code, insn[0], out int reg, out IntPtr slot) && reg == 11 && slot - code >= 0x100 && insn[1] == Br(reg)
            && *(IntPtr*)slot == code + 8;
    }

    /// <summary>If <paramref name="code"/> is a .NET 9 arm64 precode with a compiled target, get the target.</summary>
    private static IntPtr FollowPrecode(IntPtr code)
    {
        uint* insn = (uint*)code;

        // Precodes keep their data a stub page (a page or more) after the code; our own detour jump
        // ("ldr x15, #8; br x15") keeps it inline, and is not followed.
        // FixupPrecode: ldr x11, Target; br x11; ldr x12, MethodDesc; ldr x11, FixupThunk; br x11
        if (TryLiteralLoad(code, insn[0], out int reg, out IntPtr slot) && reg == 11 && slot - code >= 0x100 && insn[1] == Br(reg))
        {
            IntPtr target = *(IntPtr*)slot;
            return target == code + 8 ? code : target; // still pointing at its own fixup: not compiled
        }

        // StubPrecode: ldr x10, Target; ldr x12, MethodDesc; br x10
        if (TryLiteralLoad(code, insn[0], out reg, out slot) && reg == 10 && slot - code >= 0x100 &&
            TryLiteralLoad(code + 4, insn[1], out _, out _) && insn[2] == Br(reg))
            return *(IntPtr*)slot;

        return code;
    }

    /// <summary>Decode "ldr Xt, label" (64-bit literal load).</summary>
    private static bool TryLiteralLoad(IntPtr pc, uint insn, out int reg, out IntPtr address)
    {
        reg = (int)(insn & 0x1F);
        address = IntPtr.Zero;
        if ((insn & 0xFF000000) != 0x58000000)
            return false;
        int imm19 = (int)((insn >> 5) & 0x7FFFF);
        if ((imm19 & 0x40000) != 0)
            imm19 -= 0x80000;
        address = pc + imm19 * 4;
        return true;
    }

    private static uint Br(int reg) => 0xD61F0000u | ((uint)reg << 5);
}
