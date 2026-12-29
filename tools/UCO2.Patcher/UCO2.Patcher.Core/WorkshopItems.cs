using System.IO.Compression;
using System.Text.Json;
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

    public const string DetailsUrl = "https://api.steampowered.com/ISteamRemoteStorage/GetPublishedFileDetails/v1/";

    // Steam's own data for an item: what a game shows (title, uploader, tags,
    // description, dates, preview). Steam won't give it to the spoofed AppId at run
    // time, so the patcher saves it beside the item as <id>.ini for UCO2 to serve.
    public sealed record ItemDetails(ulong Id, string Title, string Description, ulong Owner,
        string Tags, uint Created, uint Updated, string PreviewUrl, ulong PreviewHandle);

    // From Steam's public Web API (no key, no login).
    public static async Task<IReadOnlyList<ItemDetails>> FetchDetailsAsync(HttpClient http, IReadOnlyCollection<ulong> ids, CancellationToken ct = default)
    {
        if (ids.Count == 0) return [];
        var form = new List<KeyValuePair<string, string>> { new("itemcount", ids.Count.ToString()) };
        int i = 0;
        foreach (ulong id in ids) form.Add(new($"publishedfileids[{i++}]", id.ToString()));
        using HttpResponseMessage response = await http.PostAsync(DetailsUrl, new FormUrlEncodedContent(form), ct);
        response.EnsureSuccessStatusCode();
        return ParseDetails(await response.Content.ReadAsStringAsync(ct));
    }

    public static IReadOnlyList<ItemDetails> ParseDetails(string json)
    {
        var list = new List<ItemDetails>();
        using JsonDocument doc = JsonDocument.Parse(json);
        if (!doc.RootElement.TryGetProperty("response", out JsonElement response)
            || !response.TryGetProperty("publishedfiledetails", out JsonElement items)
            || items.ValueKind != JsonValueKind.Array)
            return list;
        foreach (JsonElement item in items.EnumerateArray())
        {
            ulong id = U64(item, "publishedfileid");
            // result 1 = OK; anything else (removed, private) has no details.
            if (id == 0 || U64(item, "result") != 1) continue;
            string tags = item.TryGetProperty("tags", out JsonElement t) && t.ValueKind == JsonValueKind.Array
                ? string.Join(",", t.EnumerateArray().Select(x => x.TryGetProperty("tag", out JsonElement v) ? v.GetString() : null)
                    .Where(x => !string.IsNullOrWhiteSpace(x)).Select(x => SingleLine(x).Replace(",", " ")))
                : "";
            list.Add(new ItemDetails(id, SingleLine(Str(item, "title")), Str(item, "description"), U64(item, "creator"), tags,
                (uint)U64(item, "time_created"), (uint)U64(item, "time_updated"), Str(item, "preview_url"), U64(item, "hcontent_preview")));
        }
        return list;
    }

    public static IReadOnlyDictionary<ulong, string> ParseTitles(string json) =>
        ParseDetails(json).Where(d => d.Title.Length > 0).ToDictionary(d => d.Id, d => d.Title);

    // <Folder>\<id>.ini, read by include/workshop_store.h (UTF-8, no BOM). A
    // description keeps its line breaks as \n; a backslash is doubled.
    public static string MetaIni(ItemDetails d)
    {
        string desc = d.Description.Replace("\\", "\\\\").Replace("\r\n", "\n").Replace('\r', '\n').Replace("\n", "\\n");
        if (desc.Length > 7900) desc = desc[..7900];
        var lines = new List<string>
        {
            "; Steam Workshop details for this item, written by UCO2.Patcher.",
            "[Item]",
            $"Title={d.Title}",
            $"Description={desc}",
            $"Owner={d.Owner}",
            $"Tags={d.Tags}",
            $"Created={d.Created}",
            $"Updated={d.Updated}",
            $"PreviewUrl={SingleLine(d.PreviewUrl)}",
            $"PreviewHandle={d.PreviewHandle}",
        };
        return string.Join("\r\n", lines) + "\r\n";
    }

    public static string MetaPath(string root, ulong id) => Path.Combine(root, id + ".ini");
    public static string PreviewPath(string root, ulong id) => Path.Combine(root, id + ".preview");

    private static string Str(JsonElement e, string name) =>
        e.TryGetProperty(name, out JsonElement v) && v.ValueKind == JsonValueKind.String ? v.GetString() ?? "" : "";

    // Steam sends 64-bit ids as strings and small numbers as numbers.
    private static ulong U64(JsonElement e, string name)
    {
        if (!e.TryGetProperty(name, out JsonElement v)) return 0;
        if (v.ValueKind == JsonValueKind.Number && v.TryGetUInt64(out ulong n)) return n;
        return v.ValueKind == JsonValueKind.String && ulong.TryParse(v.GetString(), out ulong s) ? s : 0;
    }

    // The box's text with blank names filled from titles; lines that already have a
    // name, comments and links are kept as typed (a link becomes "id=title").
    public static string FillNames(string text, IReadOnlyDictionary<ulong, string> titles)
    {
        var lines = new List<string>();
        foreach (string raw in (text ?? "").Replace("\r\n", "\n").Split('\n'))
        {
            IReadOnlyList<(ulong Id, string Name)> one = Parse(raw);
            if (one.Count == 1 && one[0].Name.Length == 0 && titles.TryGetValue(one[0].Id, out string? title))
                lines.Add($"{one[0].Id}={title}");
            else
                lines.Add(raw.TrimEnd());
        }
        while (lines.Count > 0 && lines[^1].Length == 0) lines.RemoveAt(lines.Count - 1);
        return string.Join(Environment.NewLine, lines);
    }

    // Titles can hold ; and # (ini comment marks to UCO2) and line breaks.
    private static string SingleLine(string? value) =>
        (value ?? "").Replace('\r', ' ').Replace('\n', ' ').Replace(';', ',').Replace('#', ' ').Trim();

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
