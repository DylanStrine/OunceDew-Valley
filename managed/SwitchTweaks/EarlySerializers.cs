// SPDX-License-Identifier: MIT
//
// SpaceCore replaces the game's save serializers with ones that know the mods' own types, the first
// time the list of saves is opened. Generating their code took about 8 s on the main thread, with the
// screen frozen. Here the same serializers are made on two spare threads as soon as all mods have
// registered their types, while Content Patcher keeps the main thread busy anyway. SpaceCore still
// decides when they're used: when it's about to make one, it finds the finished one in its own lookup.
// If anything differs from what was expected (another type was registered since, say), SpaceCore
// makes its own as before.

using System.Collections;
using System.Diagnostics;
using System.Reflection;
using System.Xml.Serialization;
using HarmonyLib;
using StardewModdingAPI;
using StardewValley;
using StardewValley.Quests;

namespace SwitchTweaks;

internal static class EarlySerializers
{
    private sealed class Job
    {
        public Type Type = null!;
        public Type[] Extra = null!;
        public XmlSerializer? Result;
        public readonly ManualResetEventSlim Finished = new();
    }

    private const BindingFlags All = BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
    private static readonly Dictionary<Type, Job> Jobs = new();
    private static IMonitor Monitor = null!;
    private static FieldInfo? ModTypes, Done;

    /// <summary>Starts making the serializers, if SpaceCore is there and looks as expected. Main thread, after all mods had their GameLaunched event.</summary>
    public static void Start(IMonitor monitor)
    {
        Monitor = monitor;
        Type? type = AccessTools.TypeByName("SpaceCore.Framework.SerializerManager");
        if (type == null)
            return;
        ModTypes = AccessTools.TypeByName("SpaceCore.SpaceCore")?.GetField("ModTypes", All);
        Done = type.GetField("serializersAlreadyDone", All);
        MethodInfo? method = type.GetMethod("InitializeSerializer", All, new[] { typeof(Type), typeof(Type[]) });
        object? manager = AccessTools.TypeByName("SpaceCore.Patches.LoadGameMenuPatcher")?.GetField("SerializerManager", All)?.GetValue(null);
        Type[]? Extra(string name) => type.GetField(name, All)?.GetValue(manager) as Type[];
        if (manager == null || ModTypes?.FieldType != typeof(List<Type>) || Done?.FieldType != typeof(Dictionary<Type, XmlSerializer>) || method?.ReturnType != typeof(XmlSerializer)
            || method.GetParameters()[0].Name != "baseType" || method.GetParameters()[1].Name != "extra"
            || Extra("VanillaMainTypes") is not { } main || Extra("VanillaFarmerTypes") is not { } farmer
            || Extra("VanillaGameLocationTypes") is not { } location || Extra("VanillaDescriptionElementTypes") is not { } description)
        {
            monitor.Log("SpaceCore isn't the version known here; it makes its save serializers itself.", LogLevel.Trace);
            return;
        }
        if (((ICollection)ModTypes.GetValue(null)!).Count == 0)
            return; // SpaceCore won't make any

        Job Add(Type t, Type[] extra) => Jobs[t] = new Job { Type = t, Extra = AllTypes(extra) };
        Job[] first = { Add(typeof(SaveGame), main) };
        Job[] second = { Add(typeof(Farmer), farmer), Add(typeof(GameLocation), location), Add(typeof(DescriptionElement), description) };
        new Harmony("SwitchTweaks.EarlySerializers").Patch(method, prefix: new HarmonyMethod(typeof(EarlySerializers), nameof(Prefix)));
        Run(first);
        Run(second);
    }

    /// <summary>The types as SpaceCore puts them together.</summary>
    private static Type[] AllTypes(Type[]? extra) => (extra ?? Type.EmptyTypes).Concat((List<Type>)ModTypes!.GetValue(null)!).ToArray();

    private static void Run(Job[] jobs)
    {
        new Thread(() =>
        {
            foreach (Job job in jobs)
            {
                long start = Stopwatch.GetTimestamp();
                try
                {
                    job.Result = new XmlSerializer(job.Type, job.Extra);
                    Monitor.Log($"Save serializer for {job.Type.Name} ready in {(Stopwatch.GetTimestamp() - start) / (double)Stopwatch.Frequency:0.0} s on a spare thread.", LogLevel.Trace);
                }
                catch (Exception ex)
                {
                    Monitor.Log($"Couldn't make the save serializer for {job.Type.Name} early, so SpaceCore will: {ex.Message}", LogLevel.Trace);
                }
                finally
                {
                    job.Finished.Set();
                }
            }
        }, 4 * 1024 * 1024) { IsBackground = true, Name = "SwitchTweaks serializers" }.Start();
    }

    private static void Prefix(object __instance, Type baseType, Type[]? extra)
    {
        try
        {
            var done = (Dictionary<Type, XmlSerializer>)Done!.GetValue(__instance)!;
            if (done.ContainsKey(baseType) || !Jobs.Remove(baseType, out Job? job))
                return;
            if (!AllTypes(extra).SequenceEqual(job.Extra))
            {
                Monitor.Log($"The mods' types changed, so SpaceCore makes the save serializer for {baseType.Name} itself.", LogLevel.Trace);
                return;
            }
            job.Finished.Wait();
            if (job.Result != null)
                done.Add(baseType, job.Result);
        }
        catch (Exception ex)
        {
            Monitor.Log($"Couldn't hand over the save serializer for {baseType.Name}, so SpaceCore will make it: {ex.Message}", LogLevel.Trace);
        }
    }
}
