using System.IO.Compression;
using System.Text.RegularExpressions;

namespace UCO2.Patcher.Core;

// [Workshop]: Steam Workshop items UCO2 reports as subscribed and serves from
// <ini folder>\<Folder>\<id>\ (include/workshop_store.h on the DLL side).
//
// Getting the files: SteamCMD, run with the user's OWN login in its own console
// window (the user types the password and Steam Guard code there; the patcher
// never sees them). Workshop items for a paid game sit in an encrypted depot, so
// SteamCMD only downloads them for an account that owns the game -- being
// subscribed is not enough ("Missing decryption key").
public static partial class WorkshopItems
{
    public const string DefaultFolder = "uco_workshop";
    public const string SteamCmdZipUrl = "https://steamcdn-a.akamaihd.net/client/installer/steamcmd.zip";

    // One "id=name" per line (name optional). Blank lines and ; / # comments are
    // skipped, as are ids that are not positive numbers. A full Workshop link
    // (…filedetails/?id=123) is accepted too. Later duplicates are dropped.
    public static IReadOnlyList<(ulong Id, string Name)> Parse(string? text)
    {
        var list = new List<(ulong, string)>();
        var seen = new HashSet<ulong>();
        if (string.IsNullOrWhiteSpace(text)) return list;
        foreach (string raw in text.Replace("\r\n", "\n").Split('\n'))
        {
            string line = raw.Trim();
            if (line.Length == 0 || line.StartsWith(';') || line.StartsWith('#')) continue;
            string idPart, name;
            Match link = LinkRegex().Match(line);
            if (link.Success)
            {
                idPart = link.Groups[1].Value;
                name = "";
            }
            else
            {
                int eq = line.IndexOf('=');
                idPart = eq >= 0 ? line[..eq].Trim() : line;
                name = eq >= 0 ? line[(eq + 1)..].Trim() : "";
            }
            if (!ulong.TryParse(idPart, out ulong id) || id == 0 || !seen.Add(id)) continue;
            list.Add((id, name));
        }
        return list;
    }

    // Same resolution as the DLL: relative to the ini's folder unless absolute.
    public static string LocalRoot(string configDirectory, string? folderSetting)
    {
        string folder = string.IsNullOrWhiteSpace(folderSetting) ? DefaultFolder : folderSetting.Trim();
        return Path.GetFullPath(Path.IsPathRooted(folder) ? folder : Path.Combine(configDirectory, folder));
    }

    public static string LocalFolder(string configDirectory, string? folderSetting, ulong id) =>
        Path.Combine(LocalRoot(configDirectory, folderSetting), id.ToString());

    // Steam account names are letters, digits and underscores. Checked because the
    // name goes on SteamCMD's command line.
    public static bool IsValidAccountName(string? name) =>
        !string.IsNullOrWhiteSpace(name) && AccountRegex().IsMatch(name.Trim());

    public static string SteamCmdArguments(string accountName, uint appId, IEnumerable<ulong> ids)
    {
        if (!IsValidAccountName(accountName)) throw new ArgumentException("Not a valid Steam account name.", nameof(accountName));
        if (appId == 0) throw new ArgumentException("The game's AppId is needed.", nameof(appId));
        var parts = new List<string> { "+login", accountName.Trim() };
        foreach (ulong id in ids) parts.AddRange(["+workshop_download_item", appId.ToString(), id.ToString()]);
        parts.Add("+quit");
        return string.Join(' ', parts);
    }

    public static string SteamCmdExe(string steamCmdDirectory) => Path.Combine(steamCmdDirectory, "steamcmd.exe");

    public static string DownloadedFolder(string steamCmdDirectory, uint appId, ulong id) =>
        Path.Combine(steamCmdDirectory, "steamapps", "workshop", "content", appId.ToString(), id.ToString());

    // Replace <to> with a copy of <from>. Returns the number of files copied.
    public static int CopyItem(string from, string to)
    {
        if (!Directory.Exists(from)) throw new DirectoryNotFoundException(from);
        if (Directory.Exists(to)) Directory.Delete(to, recursive: true);
        int files = 0;
        foreach (string dir in Directory.EnumerateDirectories(from, "*", SearchOption.AllDirectories))
            Directory.CreateDirectory(Path.Combine(to, Path.GetRelativePath(from, dir)));
        Directory.CreateDirectory(to);
        foreach (string file in Directory.EnumerateFiles(from, "*", SearchOption.AllDirectories))
        {
            File.Copy(file, Path.Combine(to, Path.GetRelativePath(from, file)), overwrite: true);
            files++;
        }
        return files;
    }

    // Why an item did not download, from SteamCMD's own workshop log.
    public static string ExplainFailure(string steamCmdDirectory, uint appId, ulong id)
    {
        string log = Path.Combine(steamCmdDirectory, "logs", "workshop_log.txt");
        string tag = $"[AppID {appId}]";
        // Per attempt: "Download item <id> requested", then "Update canceled: <why>",
        // then "Download item <id> result : Failure". The canceled line has the
        // reason, so it wins over the result line that follows it.
        string? reason = null, result = null;
        if (File.Exists(log))
        {
            using var stream = new FileStream(log, FileMode.Open, FileAccess.Read, FileShare.ReadWrite);
            using var reader = new StreamReader(stream);
            bool forItem = false;
            while (reader.ReadLine() is { } line)
            {
                if (!line.Contains(tag)) continue;
                if (line.Contains($"item {id} requested")) { forItem = true; reason = null; result = null; }
                if (!forItem) continue;
                if (line.Contains("Update canceled")) reason = line;
                else if (line.Contains($"item {id} result :")) result = line;
            }
        }
        string? last = reason ?? result;
        if (last is null) return "SteamCMD did not download it (no log entry; was the login completed?).";
        if (last.Contains("Missing decryption key"))
            return "Missing decryption key: this Steam account does not own the game. Workshop files for paid games only download for an account that owns it.";
        if (last.Contains("No Connection") || last.Contains("Timeout"))
            return "SteamCMD could not reach Steam: " + last;
        int bracket = last.IndexOf(']', last.IndexOf(tag, StringComparison.Ordinal) + 1);
        return "SteamCMD: " + (bracket >= 0 ? last[(bracket + 1)..].Trim() : last.Trim());
    }

    // Extract steamcmd.exe from Valve's zip into steamCmdDirectory.
    public static void ExtractSteamCmd(string zipPath, string steamCmdDirectory)
    {
        Directory.CreateDirectory(steamCmdDirectory);
        using ZipArchive zip = ZipFile.OpenRead(zipPath);
        ZipArchiveEntry entry = zip.Entries.FirstOrDefault(e => e.FullName.Equals("steamcmd.exe", StringComparison.OrdinalIgnoreCase))
            ?? throw new InvalidDataException("steamcmd.zip does not contain steamcmd.exe.");
        entry.ExtractToFile(SteamCmdExe(steamCmdDirectory), overwrite: true);
    }

    [GeneratedRegex(@"filedetails/\?(?:.*&)?id=(\d+)", RegexOptions.IgnoreCase)]
    private static partial Regex LinkRegex();

    [GeneratedRegex(@"^[A-Za-z0-9_]{1,64}$")]
    private static partial Regex AccountRegex();
}
