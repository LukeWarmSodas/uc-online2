namespace UCO2.Patcher.Core;

/// <summary>
/// Reads the DLL names an executable imports statically (the PE import directory). Used to pick a
/// name for the early-load proxy that the game will actually load: a proxy only runs if the exe,
/// or something it loads, imports a DLL of that name. Best effort -- packed exes can hide their
/// real imports, so an empty or short list means "unknown", not "imports nothing".
/// </summary>
public static class PeImports
{
    public static IReadOnlyList<string> Read(string exePath)
    {
        var names = new List<string>();
        try
        {
            byte[] d = File.ReadAllBytes(exePath);
            int pe = BitConverter.ToInt32(d, 0x3C);
            if (pe <= 0 || pe + 24 > d.Length || BitConverter.ToUInt32(d, pe) != 0x00004550) return names; // "PE\0\0"
            int opt = pe + 24;
            bool pe32Plus = BitConverter.ToUInt16(d, opt) == 0x20B;
            int dataDirs = opt + (pe32Plus ? 112 : 96);
            uint importRva = BitConverter.ToUInt32(d, dataDirs + 8); // directory 1 = imports
            if (importRva == 0) return names;

            int sectionCount = BitConverter.ToUInt16(d, pe + 6);
            int sections = opt + BitConverter.ToUInt16(d, pe + 20);
            int Offset(uint rva)
            {
                for (int i = 0; i < sectionCount; i++)
                {
                    int s = sections + 40 * i;
                    uint vsize = BitConverter.ToUInt32(d, s + 8), va = BitConverter.ToUInt32(d, s + 12);
                    uint rsize = BitConverter.ToUInt32(d, s + 16), raw = BitConverter.ToUInt32(d, s + 20);
                    if (rva >= va && rva < va + Math.Max(vsize, rsize)) return (int)(rva - va + raw);
                }
                return -1;
            }

            int desc = Offset(importRva);
            if (desc < 0) return names;
            // IMAGE_IMPORT_DESCRIPTOR is 20 bytes; the list ends with an all-zero entry
            for (int i = 0; i < 4096 && desc + 20 <= d.Length; i++, desc += 20)
            {
                uint nameRva = BitConverter.ToUInt32(d, desc + 12);
                if (nameRva == 0 && BitConverter.ToUInt32(d, desc) == 0) break;
                int n = Offset(nameRva);
                if (n < 0) continue;
                int end = Array.IndexOf(d, (byte)0, n);
                if (end > n) names.Add(System.Text.Encoding.ASCII.GetString(d, n, end - n));
            }
        }
        catch (Exception) { /* unreadable or malformed: treat as unknown */ }
        return names;
    }

    public static bool Imports(IReadOnlyList<string> imports, string dll) =>
        imports.Any(i => i.Equals(dll, StringComparison.OrdinalIgnoreCase));
}
