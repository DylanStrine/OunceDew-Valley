// SPDX-License-Identifier: MIT
//
// Stage 1 of the Stardew PC-port spike: does .NET work well enough on Switch 2
// for Stardew Valley, SMAPI and Harmony? Each test prints PASS or FAIL with a
// time, to sdmc:/switch/dotnet-hello/hello.log. The tests go from basic to
// risky, and the riskiest one (a NullReferenceException from a null pointer,
// which needs fault handling) runs last, because it may end the process.

using System.Diagnostics;
using System.Reflection;
using System.Reflection.Emit;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text.Json;

namespace HelloSwitch2;

public static class Program
{
    // A rooted Unix path: .NET's Path.GetFullPath on Unix only treats paths starting with '/'
    // as rooted, and throws IndexOutOfRangeException on "sdmc:/...". libounce resolves
    // "/..." on the SD card, its default device.
    const string Dir = "/switch/dotnet-hello";
    static StreamWriter? _log;
    static int _pass, _fail;

    [UnmanagedCallersOnly]
    public static int Run()
    {
        try
        {
            _log = new StreamWriter(Path.Combine(Dir, "hello.log"), append: false) { AutoFlush = true };
            Log($"Hello from .NET {Environment.Version} on {RuntimeInformation.OSDescription} " +
                $"({RuntimeInformation.ProcessArchitecture}), {Environment.ProcessorCount} CPUs");
            Log($"Dynamic code supported: {RuntimeFeature.IsDynamicCodeSupported}, compiled: {RuntimeFeature.IsDynamicCodeCompiled}");

            Test("strings and collections", Strings);
            Test("exceptions (throw/catch/finally)", Exceptions);
            Test("file I/O on SD", FileIo);
            Test("threads and locks", Threads);
            Test("thread pool and Task.Run", TaskRun);
            Test("async/await with Task.Delay", () => AsyncTest().GetAwaiter().GetResult());
            Test("reflection: invoke and Activator", ReflectionBasics);
            Test("reflection: private field access", PrivateFields);
            // The first runtime-generated method threw OutOfMemoryException here; trace it.
            Test("System.Text.Json (reflection-based), traced", () => Traced(Json));
            Test("generics and generic virtual methods", Generics);
            Test("GC under allocation pressure", Gc);
            Test("JIT speed: CPU loop", CpuLoop);
            Test("Reflection.Emit: DynamicMethod", DynamicMethodTest);
            Test("Reflection.Emit: dynamic assembly and type", DynamicTypeTest);
            Test("method code pointer readable", CodePointer);
            Test("Reflection.Emit: skip-visibility getter, as System.Text.Json builds", EmitGetterLikeJson);
            Test("System.Text.Json again, after the Emit tests", Json);
            Test("Assembly.LoadFrom of a second DLL", LoadFromTest);

            // Many threads JIT at once, repeatedly. Before coreclr-rwblock-exact-release.patch
            // this could end the process with "The RW block to unmap was not found". In steps
            // from least to most concurrent, so a process that dies shows which step did it.
            Log($"--- {_pass} passed, {_fail} failed before the JIT stress tests ---");
            Test("JIT stress 1: thread pool test 5 more times", () => { for (int i = 0; i < 5; i++) TaskRun(); });
            Test("JIT stress 2: 300 DynamicMethods on one thread", () => StressDynamicMethods(1, 300));
            Test("JIT stress 3: 64 value-type generic instantiations on one thread", () => StressGenerics(1, 0));
            // Several threads at once died silently in step 4 (8 threads x 150 DynamicMethods), with
            // or without coreclr-rwblock-exact-release.patch. These steps narrow down what part of it
            // does that, from least to most like the original; the first one that dies tells.
            // Found: when two threads find a module's free DynamicMethod list empty at once, both
            // build a new chunk in DynamicMethodTable::AddMethodsToList and the loser backs its chunk
            // out, which zeroes the precodes' data in an interleaved stub heap with a direct write.
            // On Switch 2 that data page is read-only (inside a kaiHEN code mapping): a silent
            // fault. Fixed by patches/coreclr-interleaved-backout-kaihen.patch. These steps all died
            // before it, in this order; the last is the original step 4.
            Test("first 1b: one thread makes the first DynamicMethods owned by a new module (System.Collections)", () => Check(DynamicMethodsOwnedBy(typeof(LinkedList<>).Module, 32) == 32, "right results"));
            Test("first 2: 2 threads make the first DynamicMethods owned by a new module (System.Linq) at once, traced", () => Traced(() => FirstDynamicMethods(typeof(System.Linq.Enumerable).Module)));
            Test("mix 3: 2 threads reflection-invoke compiled methods (both make invoke stubs, DynamicMethods)", MixInvokeStubs);
            Test("JIT stress 4a-2: 2 threads x 64 new generic instantiations (Queue<T>), traced", () => Traced(() => StressGenerics(2, 3)));
            Test("JIT stress 4a-4: 4 threads x 64 new generic instantiations (LinkedList<T>), traced", () => Traced(() => StressGenerics(4, 4)));
            Test("JIT stress 4a-8: 8 threads x 64 new generic instantiations (List<T>, as 4a was), traced", () => Traced(() => StressGenerics(8, 1)));
            Test("JIT stress 4b: 8 threads build DynamicMethods and delegates at once, one thread compiles and calls them", StressDynamicCreateOnly);
            Test("JIT stress 4c: 8 threads x 150 DynamicMethods, all kept alive, no GC", () => StressDynamicMethods(8, 150, keepAlive: true, noGc: true));
            Test("JIT stress 4d: 8 threads x 150 DynamicMethods, all kept alive, GC on", () => StressDynamicMethods(8, 150, keepAlive: true, noGc: false));
            Test("JIT stress 4e: 8 threads x 150 DynamicMethods (the original step 4), traced", () => Traced(() => StressDynamicMethods(8, 150)));
            Test("JIT stress 5: 8 threads JIT DynamicMethods and generics together, 6 rounds, each round on modules none has used yet", RepeatedManyThreads);
            Log($"--- {_pass} passed, {_fail} failed before the null-pointer test ---");
            Log("Running the null-pointer test last. If nothing follows, the process died on it.");
            Test("NullReferenceException from a null pointer", NullReference);
            Log($"=== DONE: {_pass} passed, {_fail} failed ===");
            return _fail;
        }
        catch (Exception e)
        {
            Log("FATAL: " + e);
            return 100;
        }
    }

    static void Log(string line)
    {
        string text = $"[{DateTime.Now:HH:mm:ss.fff}] {line}";
        Console.WriteLine(text);
        _log?.WriteLine(text);
    }

    static void Test(string name, Action body)
    {
        // Only in native.log: shows which test was running if the process hangs.
        Console.WriteLine($"     start: {name}");
        var sw = Stopwatch.StartNew();
        try
        {
            body();
            _pass++;
            Log($"PASS {name} ({sw.Elapsed.TotalMilliseconds:F1} ms)");
        }
        catch (Exception e)
        {
            _fail++;
            Log($"FAIL {name} ({sw.Elapsed.TotalMilliseconds:F1} ms): {e.GetType().Name}: {e.Message}");
            // The whole exception, with inner exceptions and HResults.
            for (Exception? x = e; x != null; x = x.InnerException)
                Log($"     {(x == e ? "" : "inner: ")}{x.GetType().FullName} (0x{x.HResult:X8}): {x.Message}");
            Log("     " + e.ToString().Replace("\n", "\n     "));
        }
    }

    [DllImport("HelloNative", EntryPoint = "set_trace")] static extern void SetTrace(int on);
    [DllImport("HelloNative", EntryPoint = "publish_test")] static extern int PublishTest(int mode, int publishes);
    [DllImport("HelloNative", EntryPoint = "jit_stats")] static extern unsafe int JitStats(ulong* values, int count);

    // Runs body with the STS2 fork's CoreCLR tracing on (its fprintf messages and every JIT
    // compile go to native.log) and logs the kaiHEN JIT mapping counters before and after.
    static void Traced(Action body)
    {
        LogJitStats("before");
        SetTrace(1);
        try { body(); }
        finally
        {
            SetTrace(0);
            LogJitStats("after");
        }
    }

    static unsafe void LogJitStats(string when)
    {
        ulong* v = stackalloc ulong[18];
        int n = JitStats(v, 18);
        if (n < 18) { Log($"     kaiHEN JIT stats {when}: only {n} values"); return; }
        Log($"     kaiHEN JIT {when}: live mappings {v[17]}, create {v[9]} ({v[11] / 1024} KB, largest {v[12] / 1024} KB), " +
            $"close {v[13]}, map {v[5]}, publish {v[1]}");
    }

    static void Check(bool ok, string what)
    {
        if (!ok) throw new Exception("check failed: " + what);
    }

    static void Strings()
    {
        var d = new Dictionary<string, int>();
        for (int i = 0; i < 10000; i++) d["key" + i] = i;
        Check(d["key1234"] == 1234, "dictionary");
        var list = Enumerable.Range(0, 1000).Where(x => x % 3 == 0).Select(x => x * 2).ToList();
        Check(list.Count == 334 && list[^1] == 1998, "LINQ");
        Check(string.Format("{0:F2}", 3.14159) == "3.14", "format");
        Check("Stardew Valley".ToUpperInvariant() == "STARDEW VALLEY", "upper");
    }

    static void Exceptions()
    {
        bool caught = false, finallyRan = false;
        try { try { throw new InvalidOperationException("boom"); } finally { finallyRan = true; } }
        catch (InvalidOperationException e) when (e.Message == "boom") { caught = true; }
        Check(caught && finallyRan, "catch and finally");
        try { int[] a = new int[1]; a[GetTwo()] = 1; } catch (IndexOutOfRangeException) { caught = false; }
        Check(!caught, "bounds check exception");
        try { checked { int x = int.MaxValue; x += GetTwo(); } } catch (OverflowException) { caught = true; }
        Check(caught, "overflow exception");
    }

    [MethodImpl(MethodImplOptions.NoInlining)] static int GetTwo() => 2;

    static void FileIo()
    {
        string path = Path.Combine(Dir, "io-test.txt");
        File.WriteAllText(path, "Ridgeside Village\n");
        Check(File.ReadAllText(path) == "Ridgeside Village\n", "read back");
        Directory.CreateDirectory(Path.Combine(Dir, "subdir"));
        Check(Directory.GetFiles(Dir, "*.dll", SearchOption.AllDirectories).Length > 0, "enumerate");
        File.Delete(path);
        Check(!File.Exists(path), "delete");
    }

    static void Threads()
    {
        int counter = 0;
        object gate = new();
        var threads = Enumerable.Range(0, 4).Select(_ => new Thread(() =>
        {
            for (int i = 0; i < 10000; i++) lock (gate) counter++;
        })).ToList();
        threads.ForEach(t => t.Start());
        threads.ForEach(t => t.Join());
        Check(counter == 40000, $"counter {counter}");
    }

    static void TaskRun()
    {
        var tasks = Enumerable.Range(0, 16).Select(i => Task.Run(() => i * i)).ToArray();
        Task.WaitAll(tasks);
        Check(tasks.Sum(t => t.Result) == 1240, "sum of squares");
        long total = 0;
        Parallel.For(0, 1000, i => Interlocked.Add(ref total, i));
        Check(total == 499500, "Parallel.For");
    }

    // Runs body on `threads` threads that start together; progress goes to native.log only.
    static void RunTogether(int threads, string what, Action<int> body)
    {
        var sw = Stopwatch.StartNew();
        LogJitStats($"before {what}");
        var start = new Barrier(threads);
        var errors = new System.Collections.Concurrent.ConcurrentQueue<Exception>();
        var workers = Enumerable.Range(0, threads).Select(t => new Thread(() =>
        {
            try { start.SignalAndWait(); body(t); }
            catch (Exception e) { errors.Enqueue(e); }
        })).ToList();
        workers.ForEach(w => w.Start());
        workers.ForEach(w => w.Join());
        LogJitStats($"after {what}");
        Log($"     {what}: {threads} thread(s), {sw.ElapsedMilliseconds} ms");
        if (!errors.IsEmpty) throw new AggregateException(errors);
    }

    // Each DynamicMethod is a new JIT into the dynamic code heap (code, precode, maybe a jump stub).
    // mode 0: methods compiled and their invoke stubs made on this thread first, then the threads
    // invoke them. mode 1: new methods, each invoked once per thread (compiles the method; the
    // first reflection call needs no stub). mode 2: methods compiled on this thread first, then
    // the threads invoke each 3 times (each thread makes invoke stubs).
    static void Refl(int mode)
    {
        string[] names = { nameof(ReflA), nameof(ReflB), nameof(ReflC) };
        var generic = typeof(Program).GetMethod(names[mode], BindingFlags.NonPublic | BindingFlags.Static)!;
        var methods = new MethodInfo[64];
        for (int k = 0; k < 64; k++)
        {
            methods[k] = generic.MakeGenericMethod(typeof(ValueTuple<,>).MakeGenericType(Parts[k / 8], Parts[k % 8]));
            if (mode == 0)
                for (int n = 0; n < 3; n++) methods[k].Invoke(null, new object[] { k });
            else if (mode == 2)
                methods[k].CreateDelegate<Func<int, int>>()(k);
        }
        int calls = mode == 1 ? 1 : 3;
        long ok = 0;
        RunTogether(2, "reflection invoke", t =>
        {
            for (int k = t * 32; k < t * 32 + 32; k++)
            {
                if (k % 8 == 0) Console.WriteLine($"     thread {t}: {k}");
                for (int n = 0; n < calls; n++)
                    if ((int)methods[k].Invoke(null, new object[] { k })! == k * 3) Interlocked.Increment(ref ok);
            }
        });
        Check(ok == 64 * calls, $"right results {ok}");
    }

    static int DynamicMethodsOwnedBy(Module module, int count)
    {
        int ok = 0;
        for (int i = 0; i < count; i++)
        {
            var dm = new DynamicMethod($"Owned_{i}", typeof(int), new[] { typeof(int) }, module, skipVisibility: true);
            var il = dm.GetILGenerator();
            il.Emit(OpCodes.Ldarg_0);
            il.Emit(OpCodes.Ldc_I4, i);
            il.Emit(OpCodes.Add);
            il.Emit(OpCodes.Ret);
            if (((Func<int, int>)dm.CreateDelegate(typeof(Func<int, int>)))(1) == 1 + i) ok++;
        }
        return ok;
    }

    // The stress test for the AddMethodsToList race: every round, 8 threads at once make the first
    // DynamicMethods owned by a module none has used yet (the race on an empty free list) and
    // keep going past several chunk refills (the same race, later), while half of them also JIT
    // new generic instantiations. Modules are taken from the loaded assemblies.
    static void RepeatedManyThreads()
    {
        var used = new HashSet<Module> { typeof(object).Module, typeof(System.Linq.Enumerable).Module, typeof(LinkedList<>).Module };
        var modules = new List<Module>();
        foreach (var a in AppDomain.CurrentDomain.GetAssemblies())
            if (!a.IsDynamic && used.Add(a.ManifestModule)) modules.Add(a.ManifestModule);
        Console.WriteLine($"     {modules.Count} unused modules");
        int rounds = Math.Min(6, modules.Count);
        Check(rounds > 0, "a module to use");
        for (int r = 0; r < rounds; r++)
        {
            var module = modules[r];
            Console.WriteLine($"     round {r}: {module.Name}");
            long ok = 0;
            RunTogether(8, $"round {r}", t =>
            {
                Interlocked.Add(ref ok, DynamicMethodsOwnedBy(module, 48));
                if (t % 2 == 0) StressGenericsBody(t, r);
            });
            Check(ok == 8 * 48, $"round {r}: right results {ok}");
        }
    }

    static void FirstDynamicMethods(Module module)
    {
        long ok = 0;
        RunTogether(2, "first DynamicMethods of a module", t =>
        {
            Interlocked.Add(ref ok, DynamicMethodsOwnedBy(module, 32));
            Console.WriteLine($"     thread {t}: done");
        });
        Check(ok == 64, $"right results {ok}");
    }

    static void DynLikeStubs(int threads)
    {
        long ok = 0;
        var abs = typeof(Math).GetMethod(nameof(Math.Abs), new[] { typeof(int) })!;
        RunTogether(threads, "CoreLib DynamicMethods", t =>
        {
            for (int i = 0; i < 64; i++)
            {
                if (i % 16 == 0) Console.WriteLine($"     thread {t}: {i}");
                int constant = 13000000 + t * 100000 + i;
                var dm = new DynamicMethod($"StubLike_{t}_{i}", typeof(int), new[] { typeof(int) }, typeof(object).Module, skipVisibility: true);
                var il = dm.GetILGenerator();
                il.Emit(OpCodes.Ldarg_0);
                il.Emit(OpCodes.Ldc_I4, constant);
                il.Emit(OpCodes.Add);
                il.Emit(OpCodes.Call, abs);
                il.Emit(OpCodes.Ret);
                var f = (Func<int, int>)dm.CreateDelegate(typeof(Func<int, int>));
                if (f(1) == Math.Abs(1 + constant)) Interlocked.Increment(ref ok);
            }
        });
        Check(ok == threads * 64, $"right results {ok}");
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    static int ReflA<T>(int value) where T : struct { var a = new T[3]; return value * a.Length; }
    [MethodImpl(MethodImplOptions.NoInlining)]
    static int ReflB<T>(int value) where T : struct { var a = new T[3]; return value * a.Length; }
    [MethodImpl(MethodImplOptions.NoInlining)]
    static int ReflC<T>(int value) where T : struct { var a = new T[3]; return value * a.Length; }

    static void DynCreate(int threads)
    {
        var made = new System.Collections.Concurrent.ConcurrentQueue<(int constant, Func<int, int> f)>();
        RunTogether(threads, "DynamicMethod creation", t =>
        {
            for (int i = 0; i < 64; i++)
            {
                if (i % 16 == 0) Console.WriteLine($"     thread {t}: created {i}");
                int constant = 11000000 + t * 100000 + i;
                made.Enqueue((constant, MakeDynamicMethod(constant)));
            }
        });
        Console.WriteLine("     calling them on this thread");
        int ok = 0;
        foreach (var (constant, f) in made)
            if (f(1) == Math.Abs(1 + constant)) ok++;
        Check(ok == threads * 64, $"right results {ok}");
    }

    static void DynCompile(int threads)
    {
        var sets = new (int constant, Func<int, int> f)[threads][];
        for (int t = 0; t < threads; t++)
        {
            sets[t] = new (int, Func<int, int>)[64];
            for (int i = 0; i < 64; i++)
            {
                int constant = 12000000 + t * 100000 + i;
                sets[t][i] = (constant, MakeDynamicMethod(constant));
            }
        }
        long ok = 0;
        RunTogether(threads, "DynamicMethod compiles", t =>
        {
            for (int i = 0; i < 64; i++)
            {
                if (i % 16 == 0) Console.WriteLine($"     thread {t}: compiling {i}");
                var (constant, f) = sets[t][i];
                if (f(1) == Math.Abs(1 + constant)) Interlocked.Increment(ref ok);
            }
        });
        Check(ok == threads * 64, $"right results {ok}");
    }

    static readonly Type[] Parts = { typeof(int), typeof(long), typeof(short), typeof(byte), typeof(double), typeof(float), typeof(char), typeof(bool) };

    static void MixTypes()
    {
        var generic = typeof(Program).GetMethod(nameof(MixA), BindingFlags.NonPublic | BindingFlags.Static)!;
        long ok = 0;
        RunTogether(2, "types", t =>
        {
            for (int k = t * 32; k < t * 32 + 32; k++)
            {
                if (k % 8 == 0) Console.WriteLine($"     thread {t}: {k}");
                var tuple = typeof(ValueTuple<,>).MakeGenericType(Parts[k / 8], Parts[k % 8]);
                var f = generic.MakeGenericMethod(tuple).CreateDelegate<Func<int, int>>();
                if (f(k) == k * 3) Interlocked.Increment(ref ok);
            }
        });
        Check(ok == 64, $"right results {ok}");
    }

    static void MixDynamicAndNormal()
    {
        var generic = typeof(Program).GetMethod(nameof(MixB), BindingFlags.NonPublic | BindingFlags.Static)!;
        var calls = new Func<int, int>[64];
        for (int k = 0; k < 64; k++)
            calls[k] = generic.MakeGenericMethod(typeof(ValueTuple<,>).MakeGenericType(Parts[k / 8], Parts[k % 8])).CreateDelegate<Func<int, int>>();
        long ok = 0;
        RunTogether(2, "dynamic and normal", t =>
        {
            for (int k = 0; k < 64; k++)
            {
                if (k % 16 == 0) Console.WriteLine($"     thread {t}: {k}");
                if (t == 0)
                {
                    int constant = 9000000 + k;
                    if (MakeDynamicMethod(constant)(1) == Math.Abs(1 + constant)) Interlocked.Increment(ref ok);
                }
                else if (calls[k](k) == k * 3) Interlocked.Increment(ref ok);
            }
        });
        Check(ok == 128, $"right results {ok}");
    }

    static void MixInvokeStubs()
    {
        // MixA's 64 instantiations were compiled by mix 1; MethodInfo.Invoke emits an invoke stub
        // (a DynamicMethod) from the second call on.
        var generic = typeof(Program).GetMethod(nameof(MixA), BindingFlags.NonPublic | BindingFlags.Static)!;
        var methods = new MethodInfo[64];
        for (int k = 0; k < 64; k++)
            methods[k] = generic.MakeGenericMethod(typeof(ValueTuple<,>).MakeGenericType(Parts[k / 8], Parts[k % 8]));
        long ok = 0;
        RunTogether(2, "invoke stubs", t =>
        {
            for (int k = t * 32; k < t * 32 + 32; k++)
            {
                if (k % 8 == 0) Console.WriteLine($"     thread {t}: {k}");
                for (int n = 0; n < 3; n++)
                    if ((int)methods[k].Invoke(null, new object[] { k })! == k * 3) Interlocked.Increment(ref ok);
            }
        });
        Check(ok == 192, $"right results {ok}");
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    static int MixA<T>(int value) where T : struct
    {
        var a = new T[3];
        int n = 0;
        foreach (var x in a) if (EqualityComparer<T>.Default.Equals(x, default)) n++;
        return value * n;
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    static int MixB<T>(int value) where T : struct
    {
        var a = new T[3];
        int n = 0;
        foreach (var x in a) if (EqualityComparer<T>.Default.Equals(x, default)) n++;
        return value * n;
    }

    // For each of 32 new instantiations of a generic method: with together, all threads call it
    // at the same moment (they race to compile it and to install the code); otherwise thread 0
    // calls it first and the others only after it returned.
    static void SameMethod(int threads, int variant, bool together)
    {
        Type[] parts = { typeof(int), typeof(long), typeof(short), typeof(byte), typeof(double), typeof(float), typeof(char), typeof(bool) };
        string[] names = { nameof(SameA), nameof(SameB), nameof(SameC) };
        var generic = typeof(Program).GetMethod(names[variant], BindingFlags.NonPublic | BindingFlags.Static)!;
        var calls = new Func<int, int>[32];
        for (int k = 0; k < calls.Length; k++)
        {
            var tuple = typeof(ValueTuple<,>).MakeGenericType(parts[k / 8], parts[k % 8]);
            calls[k] = generic.MakeGenericMethod(tuple).CreateDelegate<Func<int, int>>();
        }
        var step = new Barrier(threads);
        long ok = 0;
        RunTogether(threads, "same-method calls", t =>
        {
            for (int k = 0; k < calls.Length; k++)
            {
                if (t == 0 && k % 8 == 0) Console.WriteLine($"     method {k}");
                if (!together && t != 0) step.SignalAndWait();
                if (calls[k](k) == k * 3) Interlocked.Increment(ref ok);
                if (!together && t == 0) step.SignalAndWait();
                step.SignalAndWait();
            }
        });
        Check(ok == threads * calls.Length, $"right results {ok}");
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    static int SameA<T>(int value) where T : struct
    {
        var a = new T[3];
        int n = 0;
        foreach (var x in a) if (EqualityComparer<T>.Default.Equals(x, default)) n++;
        return value * n;
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    static int SameB<T>(int value) where T : struct
    {
        var a = new T[3];
        int n = 0;
        foreach (var x in a) if (EqualityComparer<T>.Default.Equals(x, default)) n++;
        return value * n;
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    static int SameC<T>(int value) where T : struct
    {
        var a = new T[3];
        int n = 0;
        foreach (var x in a) if (EqualityComparer<T>.Default.Equals(x, default)) n++;
        return value * n;
    }

    // Allocation churn on several threads at once, so collections happen while other threads run
    // managed code. The worker is compiled first on this thread, so no JIT happens during the run.
    static void GcThreads(int threads)
    {
        GcWorker(1);
        int gcBefore = GC.CollectionCount(0);
        long checksum = 0;
        RunTogether(threads, "allocation", t =>
        {
            long sum = GcWorker(400);
            Interlocked.Add(ref checksum, sum);
            Console.WriteLine($"     thread {t}: done");
        });
        Log($"     gen0 collections during the step: {GC.CollectionCount(0) - gcBefore}, gen2: {GC.CollectionCount(2)}");
        Check(checksum == threads * 400L * 1000, $"checksum {checksum}");
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    static long GcWorker(int rounds)
    {
        long sum = 0;
        var keep = new List<int[]>();
        for (int r = 0; r < rounds; r++)
        {
            for (int i = 0; i < 1000; i++)
            {
                var a = new int[64];
                a[0] = 1;
                sum += a[0];
                if ((i & 63) == 0) keep.Add(a);
            }
            if (keep.Count > 200) keep.Clear();
        }
        return sum;
    }

    // Runs body inside a no-GC region, if the runtime allows one of that size.
    static void NoGc(Action body)
    {
        bool on = false;
        try { on = GC.TryStartNoGCRegion(64L << 20); }
        catch (Exception e) { Log($"     no-GC region not available: {e.GetType().Name}: {e.Message}"); }
        Log($"     no-GC region: {(on ? "on" : "off")}");
        int gcBefore = GC.CollectionCount(0);
        try { body(); }
        finally
        {
            if (on && System.Runtime.GCSettings.LatencyMode == System.Runtime.GCLatencyMode.NoGCRegion)
                GC.EndNoGCRegion();
            Log($"     gen0 collections during the step: {GC.CollectionCount(0) - gcBefore}");
        }
    }

    static void PublishStep(int mode)
    {
        int done = PublishTest(mode, 2000);
        Check(done == 2000, $"publishes done: {done}");
    }

    static int _dmSerial;

    // A new DynamicMethod returning abs(x + constant). Each gets a unique name and constant.
    static Func<int, int> MakeDynamicMethod(int constant)
    {
        var abs = typeof(Math).GetMethod(nameof(Math.Abs), new[] { typeof(int) })!;
        var dm = new DynamicMethod($"Stress_{Interlocked.Increment(ref _dmSerial)}", typeof(int), new[] { typeof(int) }, typeof(Program).Module);
        var il = dm.GetILGenerator();
        il.Emit(OpCodes.Ldarg_0);
        il.Emit(OpCodes.Ldc_I4, constant);
        il.Emit(OpCodes.Add);
        il.Emit(OpCodes.Call, abs);
        il.Emit(OpCodes.Ret);
        return (Func<int, int>)dm.CreateDelegate(typeof(Func<int, int>));
    }

    // keepAlive: hold every delegate until the end, so no DynamicMethod's code is freed (by the
    // finalizer thread) while others compile. noGc: run inside a no-GC region, if one is allowed.
    static void StressDynamicMethods(int threads, int perThread, bool keepAlive = false, bool noGc = false)
    {
        long total = 0;
        var alive = new System.Collections.Concurrent.ConcurrentBag<Func<int, int>>();
        bool inNoGc = false;
        if (noGc)
        {
            try { inNoGc = GC.TryStartNoGCRegion(64L << 20); }
            catch (Exception e) { Log($"     no-GC region not available: {e.GetType().Name}: {e.Message}"); }
            Log($"     no-GC region: {(inNoGc ? "on" : "off")}");
        }
        int gcBefore = GC.CollectionCount(0);
        try
        {
            RunTogether(threads, "DynamicMethods", t =>
            {
                for (int i = 0; i < perThread; i++)
                {
                    if (i % 25 == 0) Console.WriteLine($"     thread {t}: DynamicMethod {i}");
                    int constant = t * 100000 + i + threads * 1000000;
                    var f = MakeDynamicMethod(constant);
                    if (f(1) != Math.Abs(1 + constant)) throw new Exception($"wrong result from DynamicMethod {t}/{i}");
                    if (keepAlive) alive.Add(f);
                    Interlocked.Increment(ref total);
                }
            });
        }
        finally
        {
            if (inNoGc && System.Runtime.GCSettings.LatencyMode == System.Runtime.GCLatencyMode.NoGCRegion)
                GC.EndNoGCRegion();
        }
        Log($"     gen0 collections during the step: {GC.CollectionCount(0) - gcBefore}");
        Check(total == threads * perThread, $"compiled {total}");
        GC.KeepAlive(alive);
    }

    // 8 threads build DynamicMethods and their delegates at once (method descs, precodes, IL),
    // but none is compiled until this thread calls them one by one afterwards.
    static void StressDynamicCreateOnly()
    {
        const int threads = 8, perThread = 50;
        var made = new System.Collections.Concurrent.ConcurrentQueue<(int constant, Func<int, int> f)>();
        RunTogether(threads, "DynamicMethod creation", t =>
        {
            for (int i = 0; i < perThread; i++)
            {
                if (i % 25 == 0) Console.WriteLine($"     thread {t}: created {i}");
                int constant = 7000000 + t * 100000 + i;
                made.Enqueue((constant, MakeDynamicMethod(constant)));
            }
        });
        Console.WriteLine("     calling them on one thread");
        int called = 0;
        foreach (var (constant, f) in made)
        {
            if (f(1) != Math.Abs(1 + constant)) throw new Exception($"wrong result for {constant}");
            called++;
        }
        Check(called == threads * perThread, $"called {called}");
    }

    // Each generic method over a distinct value type gets its own JIT, plus reflection invoke
    // stubs. variant picks a generic method no earlier step used, so every instantiation is new.
    // With several threads, each walks the 64 ValueTuple<A, B> combinations from a different
    // start, so they also race to compile the same ones.
    static void StressGenerics(int threads, int variant)
    {
        Type[] parts = { typeof(int), typeof(long), typeof(short), typeof(byte), typeof(double), typeof(float), typeof(char), typeof(bool) };
        string[] names = { nameof(StressGeneric), nameof(StressGeneric2), nameof(StressGeneric3), nameof(StressGeneric4), nameof(StressGeneric5), nameof(StressGeneric6), nameof(StressGeneric7) };
        var generic = typeof(Program).GetMethod(names[variant], BindingFlags.NonPublic | BindingFlags.Static)!;
        long calls = 0;
        RunTogether(threads, "generics", t =>
        {
            for (int i = 0; i < 64; i++)
            {
                if (i % 16 == 0) Console.WriteLine($"     thread {t}: generic {i}");
                int combo = (t * 8 + i) % 64;
                var tuple = typeof(ValueTuple<,>).MakeGenericType(parts[combo / 8], parts[combo % 8]);
                var m = generic.MakeGenericMethod(tuple);
                if ((int)m.Invoke(null, new object[] { i })! != i * 3) throw new Exception($"wrong result from {m}");
                Interlocked.Increment(ref calls);
            }
        });
        Check(calls == threads * 64, $"calls {calls}");
    }

    // 16 generic instantiations no other step or round makes: List<(a, b, c)> with c fixed per round.
    static void StressGenericsBody(int thread, int round)
    {
        Type[] parts = { typeof(int), typeof(long), typeof(short), typeof(byte), typeof(double), typeof(float), typeof(char), typeof(bool) };
        var generic = typeof(Program).GetMethod(nameof(StressGeneric2), BindingFlags.NonPublic | BindingFlags.Static)!;
        for (int i = 0; i < 16; i++)
        {
            int combo = (thread * 16 + i) % 64;
            var tuple = typeof(ValueTuple<,,>).MakeGenericType(parts[combo / 8], parts[combo % 8], parts[round % 8]);
            if ((int)generic.MakeGenericMethod(tuple).Invoke(null, new object[] { i })! != i * 3)
                throw new Exception($"wrong result from generic {tuple}");
        }
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    static int StressGeneric2<T>(int value) where T : struct
    {
        var list = new List<T> { default, default, default };
        return value * list.Count;
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    static int StressGeneric6<T>(int value) where T : struct
    {
        // A collection no other step instantiates, so its methods are compiled here too.
        var d = new Dictionary<T, int>(); d[default] = 1; d[default] = 2; d.TryAdd(default, 3);
        return value * (d.Count + 2);
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    static int StressGeneric7<T>(int value) where T : struct
    {
        // A collection no other step instantiates, so its methods are compiled here too.
        var h = new HashSet<T>(); h.Add(default); h.Add(default);
        return value * (h.Count + 2);
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    static int StressGeneric3<T>(int value) where T : struct
    {
        // A collection no other step instantiates, so its methods are compiled here too.
        var s = new Stack<T>(); s.Push(default); s.Push(default); s.Push(default);
        return value * s.Count;
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    static int StressGeneric4<T>(int value) where T : struct
    {
        // A collection no other step instantiates, so its methods are compiled here too.
        var q = new Queue<T>(); q.Enqueue(default); q.Enqueue(default); q.Enqueue(default);
        return value * q.Count;
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    static int StressGeneric5<T>(int value) where T : struct
    {
        // A collection no other step instantiates, so its methods are compiled here too.
        var l = new LinkedList<T>(); l.AddLast(default(T)); l.AddLast(default(T)); l.AddLast(default(T));
        return value * l.Count;
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    static int StressGeneric<T>(int value) where T : struct
    {
        // Something that depends on T, so each value-type instantiation gets its own code.
        T[] array = new T[3];
        int count = 0;
        foreach (var item in array) if (EqualityComparer<T>.Default.Equals(item, default)) count++;
        return value * count;
    }

    static async Task AsyncTest()
    {
        var sw = Stopwatch.StartNew();
        await Task.Delay(100);
        int v = await Task.Run(async () => { await Task.Yield(); return 42; });
        Check(v == 42, "await result");
        Check(sw.ElapsedMilliseconds >= 90, $"delay too short: {sw.ElapsedMilliseconds} ms");
    }

    public class Farmer
    {
        private int _gold = 500;
        public string Name { get; set; } = "Farmer";
        public int AddGold(int amount) => _gold += amount;
    }

    static void ReflectionBasics()
    {
        Type t = Type.GetType("HelloSwitch2.Program+Farmer")!;
        object f = Activator.CreateInstance(t)!;
        var m = t.GetMethod("AddGold")!;
        Check((int)m.Invoke(f, new object[] { 250 })! == 750, "Invoke");
        t.GetProperty("Name")!.SetValue(f, "Abigail");
        Check(((Farmer)f).Name == "Abigail", "property");
    }

    static void PrivateFields()
    {
        // SMAPI's IReflectionHelper does exactly this a lot.
        var f = new Farmer();
        var field = typeof(Farmer).GetField("_gold", BindingFlags.NonPublic | BindingFlags.Instance)!;
        field.SetValue(f, 9999);
        Check((int)field.GetValue(f)! == 9999, "private field");
    }

    record SaveInfo(string Farm, int Day, List<string> Npcs);

    static void Json()
    {
        var info = new SaveInfo("Summit", 28, new() { "Maddie", "Ian", "Philip" });
        string json = JsonSerializer.Serialize(info);
        var back = JsonSerializer.Deserialize<SaveInfo>(json)!;
        Check(back.Farm == "Summit" && back.Npcs.Count == 3, "round trip");
    }

    interface IVisitor { T Visit<T>(T value); }
    class Doubler : IVisitor { public T Visit<T>(T value) => value is int i ? (T)(object)(i * 2) : value; }

    static void Generics()
    {
        IVisitor v = new Doubler();
        Check(v.Visit(21) == 42 && v.Visit("x") == "x", "generic virtual method");
        var cache = new Dictionary<Type, List<object>>();
        cache[typeof(long)] = new List<object> { 1L };
        Check(cache[typeof(long)].Count == 1, "generic collections of types");
    }

    static void Gc()
    {
        long before = GC.GetTotalMemory(false);
        var keep = new List<byte[]>();
        for (int i = 0; i < 2000; i++)
        {
            var b = new byte[64 * 1024];
            if (i % 100 == 0) keep.Add(b);
        }
        GC.Collect();
        GC.WaitForPendingFinalizers();
        Log($"     GC: before {before / 1024} KB, after {GC.GetTotalMemory(true) / 1024} KB, " +
            $"collections gen0={GC.CollectionCount(0)} gen1={GC.CollectionCount(1)} gen2={GC.CollectionCount(2)}");
        Check(keep.Count == 20, "kept arrays");
    }

    static void CpuLoop()
    {
        var sw = Stopwatch.StartNew();
        double acc = 0;
        for (int i = 1; i < 20_000_000; i++) acc += Math.Sqrt(i) / i;
        Log($"     20M sqrt iterations in {sw.ElapsedMilliseconds} ms (acc {acc:F3})");
        Check(acc > 0, "result");
    }

    static void DynamicMethodTest()
    {
        // Harmony builds its patched methods with DynamicMethod, so SMAPI needs this.
        var dm = new DynamicMethod("AddOne", typeof(int), new[] { typeof(int) }, typeof(Program).Module);
        var il = dm.GetILGenerator();
        il.Emit(OpCodes.Ldarg_0);
        il.Emit(OpCodes.Ldc_I4_1);
        il.Emit(OpCodes.Add);
        il.Emit(OpCodes.Ret);
        var f = (Func<int, int>)dm.CreateDelegate(typeof(Func<int, int>));
        Check(f(41) == 42, "emitted method result");
    }

    static void DynamicTypeTest()
    {
        var ab = AssemblyBuilder.DefineDynamicAssembly(new AssemblyName("Dyn"), AssemblyBuilderAccess.Run);
        var mb = ab.DefineDynamicModule("Dyn");
        var tb = mb.DefineType("Greeter", TypeAttributes.Public);
        var m = tb.DefineMethod("Hi", MethodAttributes.Public | MethodAttributes.Static, typeof(string), Type.EmptyTypes);
        var il = m.GetILGenerator();
        il.Emit(OpCodes.Ldstr, "hi from emitted code");
        il.Emit(OpCodes.Ret);
        var t = tb.CreateType()!;
        Check((string)t.GetMethod("Hi")!.Invoke(null, null)! == "hi from emitted code", "emitted type");
    }

    static void EmitGetterLikeJson()
    {
        // System.Text.Json's ReflectionEmitMemberAccessor makes getters like this one, owned by
        // its own module with skipVisibility. Its "FarmGetter" threw OutOfMemoryException.
        var getter = typeof(SaveInfo).GetProperty(nameof(SaveInfo.Farm))!.GetGetMethod(true)!;
        var dm = new DynamicMethod("FarmGetter", typeof(object), new[] { typeof(object) },
            typeof(JsonSerializer).Module, skipVisibility: true);
        var il = dm.GetILGenerator();
        il.Emit(OpCodes.Ldarg_0);
        il.Emit(OpCodes.Castclass, typeof(SaveInfo));
        il.Emit(OpCodes.Callvirt, getter);
        il.Emit(OpCodes.Ret);
        var f = (Func<object, object>)dm.CreateDelegate(typeof(Func<object, object>));
        Check((string)f(new SaveInfo("Summit", 1, new()))! == "Summit", "emitted getter result");
    }

    [MethodImpl(MethodImplOptions.NoInlining)] static int Target(int x) => x + 1;

    static unsafe void CodePointer()
    {
        // Harmony finds a method's native code like this before it patches it.
        Target(1);
        var mh = typeof(Program).GetMethod(nameof(Target), BindingFlags.NonPublic | BindingFlags.Static)!.MethodHandle;
        RuntimeHelpers.PrepareMethod(mh);
        byte* p = (byte*)mh.GetFunctionPointer();
        Log($"     Target code at 0x{(ulong)p:X}, first word 0x{*(uint*)p:X8}");
        Check(p != null, "pointer");
    }

    static void LoadFromTest()
    {
        // SMAPI loads every mod with Assembly.LoadFrom. Load our own file again under another path.
        string copy = Path.Combine(Dir, "subdir", "HelloCopy.dll");
        File.Copy(Path.Combine(Dir, "HelloSwitch2.dll"), copy, overwrite: true);
        var ctx = new System.Runtime.Loader.AssemblyLoadContext("mods", isCollectible: false);
        var asm = ctx.LoadFromAssemblyPath(copy);
        Check(asm.GetType("HelloSwitch2.Program") != null, "type in loaded copy");
    }

    class Holder { public int Value; public Holder? Next; public virtual int Virt() => 1; public int[]? Items; }
    interface IThing { int Get(); }
    class Thing : IThing { public int Get() => 2; }
    struct Big { public long A, B, C, D; }
    class BigHolder { public Big Data; }
    [MethodImpl(MethodImplOptions.NoInlining)] static T? Null<T>() where T : class => null;
    [MethodImpl(MethodImplOptions.NoInlining)] static Holder? GetNull() => null;

    static void NullReference()
    {
        // CoreCLR turns a null dereference into a NullReferenceException by catching the
        // hardware fault. The Switch 2 can't deliver faults to the process, so our runtime's JIT
        // checks for null explicitly (patches/coreclr-switch2-explicit-null-checks.patch). Each
        // case is a different kind of access the JIT compiles differently.
        var cases = new (string Name, Action Body)[]
        {
            ("field load", () => { int v = GetNull()!.Value; }),
            ("field store", () => { GetNull()!.Value = 5; }),
            ("reference field store (write barrier)", () => { GetNull()!.Next = new Holder(); }),
            ("virtual call", () => { GetNull()!.Virt(); }),
            ("interface call", () => { Null<IThing>()!.Get(); }),
            ("array length", () => { int n = Null<int[]>()!.Length; }),
            ("array element", () => { int n = Null<int[]>()![3]; }),
            ("array element store", () => { Null<object[]>()![1] = "x"; }),
            ("string length", () => { int n = Null<string>()!.Length; }),
            ("delegate invoke", () => { Null<Func<int>>()!(); }),
            ("struct field copy", () => { Big b = Null<BigHolder>()!.Data; }),
            ("non-virtual instance call", () => { Null<string>()!.Equals("x"); }),
            ("GetType", () => { Null<object>()!.GetType(); }),
            ("unbox", () => { int n = (int)Null<object>()!; }),
            ("nested field", () => { int v = new Holder().Next!.Value; }),
            ("array field element", () => { int v = new Holder().Items![0]; }),
        };
        int missed = 0;
        foreach (var (name, body) in cases)
        {
            bool caught = false;
            string what = "no exception";
            try { body(); }
            catch (NullReferenceException) { caught = true; what = "NullReferenceException"; }
            catch (Exception e) { what = e.GetType().Name; }
            Log($"     null {name}: {what}");
            if (!caught) missed++;
        }
        Check(missed == 0, $"{missed} kinds of null access weren't caught");
    }
}
