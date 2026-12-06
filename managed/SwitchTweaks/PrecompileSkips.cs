// SPDX-License-Identifier: MIT
//
// Which assemblies Precompile leaves out. On the console, all three precompiling threads stopped for
// good while compiling methods of one mod that uses a type the game no longer has
// (StardewValley.Locations.BuildableGameLocation), right after the runtime's TypeLoadExceptions for
// it. The check reads the assemblies' metadata, so it doesn't load the types (or throw) itself.

using System.Reflection;
using System.Reflection.Metadata;

namespace SwitchTweaks;

internal static class PrecompileSkips
{
    /// <summary>The assemblies to leave out, with the reason.</summary>
    public static Dictionary<string, string> Find(IEnumerable<Assembly> assemblies, string[] gameAssemblies, string skipFile)
    {
        var skips = new Dictionary<string, string>();
        try
        {
            if (File.Exists(skipFile))
                foreach (string line in File.ReadAllLines(skipFile))
                    if (line.Trim() is { Length: > 0 } name && !gameAssemblies.Contains(name))
                        skips[name] = "got stuck in an earlier run";
        }
        catch
        {
            // no list
        }

        var list = assemblies.ToArray();
        var known = new Dictionary<string, HashSet<string>>();
        foreach (Assembly assembly in list.Where(a => gameAssemblies.Contains(a.GetName().Name)))
        {
            try
            {
                known[assembly.GetName().Name!] = DefinedTypes(assembly);
            }
            catch
            {
                // not checked against
            }
        }
        foreach (Assembly assembly in list)
        {
            string name = assembly.GetName().Name ?? "";
            if (gameAssemblies.Contains(name) || skips.ContainsKey(name))
                continue;
            try
            {
                if (MissingType(assembly, known) is { } missing)
                    skips[name] = "uses missing type " + missing;
            }
            catch
            {
                // can't tell: precompile it
            }
        }
        return skips;
    }

    /// <summary>Adds assemblies a worker got stuck on to the list for the next start.</summary>
    public static void Remember(string skipFile, IEnumerable<string?> names, string[] gameAssemblies)
    {
        try
        {
            var old = File.Exists(skipFile) ? File.ReadAllLines(skipFile) : Array.Empty<string>();
            File.WriteAllLines(skipFile, old.Concat(names.Where(n => !string.IsNullOrEmpty(n) && !gameAssemblies.Contains(n))!).Distinct()!);
        }
        catch
        {
            // try again next time
        }
    }

    private static unsafe MetadataReader Reader(Assembly assembly)
    {
        if (!assembly.TryGetRawMetadata(out byte* blob, out int length))
            throw new InvalidOperationException("no metadata");
        return new MetadataReader(blob, length);
    }

    private static HashSet<string> DefinedTypes(Assembly assembly)
    {
        MetadataReader reader = Reader(assembly);
        var names = new HashSet<string>();
        foreach (TypeDefinitionHandle handle in reader.TypeDefinitions)
            names.Add(Name(reader, handle));
        foreach (ExportedTypeHandle handle in reader.ExportedTypes)
        {
            ExportedType type = reader.GetExportedType(handle);
            names.Add(Join(reader.GetString(type.Namespace), reader.GetString(type.Name)));
        }
        GC.KeepAlive(assembly);
        return names;
    }

    private static string? MissingType(Assembly assembly, Dictionary<string, HashSet<string>> known)
    {
        MetadataReader reader = Reader(assembly);
        foreach (TypeReferenceHandle handle in reader.TypeReferences)
        {
            var (scope, name) = Resolve(reader, handle);
            if (scope != null && known.TryGetValue(scope, out var types) && !types.Contains(name))
                return name;
        }
        GC.KeepAlive(assembly);
        return null;
    }

    private static string Name(MetadataReader reader, TypeDefinitionHandle handle)
    {
        TypeDefinition type = reader.GetTypeDefinition(handle);
        TypeDefinitionHandle parent = type.GetDeclaringType();
        return parent.IsNil ? Join(reader.GetString(type.Namespace), reader.GetString(type.Name)) : Name(reader, parent) + "+" + reader.GetString(type.Name);
    }

    private static (string? scope, string name) Resolve(MetadataReader reader, TypeReferenceHandle handle)
    {
        TypeReference type = reader.GetTypeReference(handle);
        string name = Join(reader.GetString(type.Namespace), reader.GetString(type.Name));
        if (type.ResolutionScope.Kind == HandleKind.TypeReference)
        {
            var (scope, parent) = Resolve(reader, (TypeReferenceHandle)type.ResolutionScope);
            return (scope, parent + "+" + name);
        }
        return type.ResolutionScope.Kind == HandleKind.AssemblyReference
            ? (reader.GetString(reader.GetAssemblyReference((AssemblyReferenceHandle)type.ResolutionScope).Name), name)
            : (null, name);
    }

    private static string Join(string ns, string name) => ns.Length == 0 ? name : ns + "." + name;
}
