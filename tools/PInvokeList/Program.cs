// Usage: PInvokeList <assembly>...   prints "assembly<TAB>module<TAB>entrypoint<TAB>type::method"
// for every P/Invoke, and with --refs also the assembly references.
using System.Reflection.Metadata;
using System.Reflection.PortableExecutable;

bool refs = args.Contains("--refs");
foreach (var path in args.Where(a => !a.StartsWith("--")))
{
    using var stream = File.OpenRead(path);
    using var pe = new PEReader(stream);
    if (!pe.HasMetadata) continue;
    var md = pe.GetMetadataReader();
    string name = Path.GetFileName(path);
    if (refs)
        foreach (var h in md.AssemblyReferences)
        {
            var r = md.GetAssemblyReference(h);
            Console.WriteLine($"{name}\tREF\t{md.GetString(r.Name)}\t{r.Version}");
        }
    foreach (var th in md.TypeDefinitions)
    {
        var type = md.GetTypeDefinition(th);
        foreach (var mh in type.GetMethods())
        {
            var method = md.GetMethodDefinition(mh);
            var import = method.GetImport();
            if (import.Module.IsNil) continue;
            var module = md.GetString(md.GetModuleReference(import.Module).Name);
            var entry = import.Name.IsNil ? md.GetString(method.Name) : md.GetString(import.Name);
            var sig = method.DecodeSignature(new Names(), null);
            Console.WriteLine($"{name}\t{module}\t{entry}\t{md.GetString(type.Namespace)}.{md.GetString(type.Name)}::{md.GetString(method.Name)}\t{sig.ReturnType}({string.Join(", ", sig.ParameterTypes)})");
        }
    }
}

sealed class Names : ISignatureTypeProvider<string, object?>
{
    public string GetPrimitiveType(PrimitiveTypeCode t) => t.ToString();
    public string GetTypeFromDefinition(MetadataReader r, TypeDefinitionHandle h, byte k) => r.GetString(r.GetTypeDefinition(h).Name);
    public string GetTypeFromReference(MetadataReader r, TypeReferenceHandle h, byte k) => r.GetString(r.GetTypeReference(h).Name);
    public string GetTypeFromSpecification(MetadataReader r, object? c, TypeSpecificationHandle h, byte k) => "spec";
    public string GetSZArrayType(string e) => e + "[]";
    public string GetArrayType(string e, ArrayShape s) => e + "[,]";
    public string GetByReferenceType(string e) => "ref " + e;
    public string GetPointerType(string e) => e + "*";
    public string GetGenericInstantiation(string g, System.Collections.Immutable.ImmutableArray<string> a) => g + "<" + string.Join(",", a) + ">";
    public string GetGenericTypeParameter(object? c, int i) => "T" + i;
    public string GetGenericMethodParameter(object? c, int i) => "M" + i;
    public string GetFunctionPointerType(MethodSignature<string> s) => "fnptr";
    public string GetModifiedType(string m, string u, bool r) => u;
    public string GetPinnedType(string e) => e;
}
