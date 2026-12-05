using ICSharpCode.Decompiler;
using ICSharpCode.Decompiler.CSharp;
using ICSharpCode.Decompiler.TypeSystem;
using ICSharpCode.Decompiler.Metadata;

// Decomp <assembly> [type full names...]   (no types: list types)
var file = args[0];
var resolver = new UniversalAssemblyResolver(file, false, null);
resolver.AddSearchDirectory(Path.GetDirectoryName(Path.GetFullPath(file))!);
var dec = new CSharpDecompiler(file, resolver, new DecompilerSettings { ThrowOnAssemblyResolveErrors = false });
if (args.Length == 1)
{
    foreach (var t in dec.TypeSystem.MainModule.TypeDefinitions) Console.WriteLine(t.FullName);
    return;
}
var names = args[1] == "--all"
    ? dec.TypeSystem.MainModule.TypeDefinitions.Where(t => t.DeclaringTypeDefinition == null).Select(t => t.FullName).ToList()
    : args.Skip(1).ToList();
foreach (var name in names)
{
    try { Console.WriteLine(dec.DecompileTypeAsString(new FullTypeName(name))); }
    catch (Exception e) { Console.WriteLine($"// {name}: {e.GetType().Name}: {e.Message}"); }
}
