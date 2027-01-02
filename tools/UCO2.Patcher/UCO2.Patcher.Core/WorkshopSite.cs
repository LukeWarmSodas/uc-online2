using System.IO.Compression;
using System.Net;
using System.Text;
using System.Text.Json;

namespace UCO2.Patcher.Core;

// Workshop files from SteamWorkshop.site's public REST API v1
// (https://steamworkshop.site/api, keyless, 1,000 jobs per IP per UTC day).
// It downloads the item on its own servers and hands back a ZIP, so it works
// for games the user's account doesn't own, where SteamCMD gets "Missing
// decryption key". The patcher tries it first and falls back to SteamCMD for
// anything it can't get.
//
// It is a third party: the files are not checked against Valve. Extraction
// keeps every entry inside the item's folder.
public static class WorkshopSite
{
    public const string BaseUrl = "https://steamworkshop.site/api/v1";
    public const string Name = "SteamWorkshop.site";

    public sealed record Job(string Id, string Status, double Progress, string? Error);

    public static bool IsFinished(Job job) => job.Status is "done" or "error";

    // POST /jobs answers {"job":{...}} (202, or 200 for an idempotent replay);
    // GET /jobs/{id} answers the same shape. Errors are {"error":{"code","message"}}.
    public static Job ParseJob(string json)
    {
        using JsonDocument doc = JsonDocument.Parse(json);
        JsonElement root = doc.RootElement;
        JsonElement job = root.TryGetProperty("job", out JsonElement j) ? j : root;
        string id = Str(job, "id") ?? throw new InvalidDataException(ErrorMessage(json) ?? "No job in the answer.");
        string status = Str(job, "status") ?? Str(job, "state") ?? "";
        double progress = job.TryGetProperty("progress", out JsonElement p) && p.ValueKind == JsonValueKind.Number ? p.GetDouble() : 0;
        string? error = null;
        if (job.TryGetProperty("error", out JsonElement e))
            error = e.ValueKind == JsonValueKind.String ? e.GetString()
                  : e.ValueKind == JsonValueKind.Object ? Str(e, "message") ?? Str(e, "code") : null;
        error ??= Str(job, "error_message") ?? Str(job, "message");
        return new Job(id, status, progress, error);
    }

    // The message from an {"error":{"code","message"}} answer, if it is one.
    public static string? ErrorMessage(string json)
    {
        try
        {
            using JsonDocument doc = JsonDocument.Parse(json);
            if (doc.RootElement.ValueKind == JsonValueKind.Object &&
                doc.RootElement.TryGetProperty("error", out JsonElement e))
                return e.ValueKind == JsonValueKind.Object ? Str(e, "message") ?? Str(e, "code") : e.ToString();
        }
        catch (JsonException) { }
        return null;
    }

    static string? Str(JsonElement o, string name) =>
        o.ValueKind == JsonValueKind.Object && o.TryGetProperty(name, out JsonElement v) && v.ValueKind == JsonValueKind.String ? v.GetString() : null;

    // Fetch one item into <to> (replacing it). Returns null on success, or why it failed.
    public static async Task<string?> DownloadAsync(HttpClient http, ulong itemId, string to,
        IProgress<string>? progress = null, CancellationToken ct = default)
    {
        try
        {
            var create = new HttpRequestMessage(HttpMethod.Post, BaseUrl + "/jobs")
            {
                Content = new StringContent(JsonSerializer.Serialize(new { item = itemId.ToString() }), Encoding.UTF8, "application/json")
            };
            // Same item on the same day = the same job, without using another quota slot.
            create.Headers.Add("Idempotency-Key", $"uco2-{itemId}-{DateTime.UtcNow:yyyyMMdd}");
            using HttpResponseMessage created = await http.SendAsync(create, ct);
            string body = await created.Content.ReadAsStringAsync(ct);
            if (created.StatusCode == (HttpStatusCode)429)
                return "the site's daily limit for your IP is used up" + (created.Headers.RetryAfter?.Delta is TimeSpan d ? $" (resets in {d.TotalHours:0.#} h)" : "");
            if (!created.IsSuccessStatusCode)
                return $"{(int)created.StatusCode}: {ErrorMessage(body) ?? created.ReasonPhrase}";
            Job job = ParseJob(body);

            // Poll every 3 s (the docs ask for 2-5 s). Big items can take a while.
            DateTime giveUp = DateTime.UtcNow.AddMinutes(20);
            string lastShown = "";
            while (!IsFinished(job))
            {
                if (DateTime.UtcNow > giveUp) return $"still '{job.Status}' after 20 minutes";
                string shown = $"{job.Status} {job.Progress:0}%";
                if (shown != lastShown) { progress?.Report($"Workshop {itemId}: {Name} {shown}"); lastShown = shown; }
                await Task.Delay(3000, ct);
                using HttpResponseMessage polled = await http.GetAsync($"{BaseUrl}/jobs/{job.Id}", ct);
                string pb = await polled.Content.ReadAsStringAsync(ct);
                if (!polled.IsSuccessStatusCode) return $"{(int)polled.StatusCode}: {ErrorMessage(pb) ?? polled.ReasonPhrase}";
                job = ParseJob(pb);
            }
            if (job.Status == "error") return job.Error ?? "the site could not download it";

            string zip = Path.Combine(Path.GetTempPath(), $"uco2-workshop-{itemId}-{Guid.NewGuid():N}.zip");
            try
            {
                using (HttpResponseMessage dl = await http.GetAsync($"{BaseUrl}/jobs/{job.Id}/download", HttpCompletionOption.ResponseHeadersRead, ct))
                {
                    if (!dl.IsSuccessStatusCode) return $"download {(int)dl.StatusCode}: {ErrorMessage(await dl.Content.ReadAsStringAsync(ct)) ?? dl.ReasonPhrase}";
                    await using FileStream file = File.Create(zip);
                    await dl.Content.CopyToAsync(file, ct);
                }
                int files = await Task.Run(() => ExtractItem(zip, to, itemId), ct);
                return files == 0 ? "the ZIP was empty" : null;
            }
            finally { try { File.Delete(zip); } catch { } }
        }
        catch (OperationCanceledException) when (!ct.IsCancellationRequested) { return "timed out talking to the site"; }
        catch (HttpRequestException ex) { return "could not reach the site: " + ex.Message; }
        catch (Exception ex) when (ex is InvalidDataException or JsonException) { return "unexpected answer: " + ex.Message; }
    }

    // Unpack the site's ZIP into <to> (replacing it). If every entry sits under a
    // "<id>/" folder, that folder is dropped so the item's files land directly in
    // <to>, where SteamCMD's copy would put them. Entries that would
    // escape <to> (absolute paths, "..") are refused. Returns the file count.
    public static int ExtractItem(string zipPath, string to, ulong itemId)
    {
        using ZipArchive zip = ZipFile.OpenRead(zipPath);
        var entries = zip.Entries.Where(e => !string.IsNullOrEmpty(e.Name)).ToList();
        if (entries.Count == 0) return 0;

        static string Norm(string p) => p.Replace('\\', '/').TrimStart('/');
        // Only a folder named after the item: a mod whose own content is one folder
        // (everything under "Mods/", say) must keep it.
        string top = itemId + "/";
        string prefix = entries.All(e => Norm(e.FullName).StartsWith(top, StringComparison.Ordinal)) ? top : "";

        string staging = to + ".uco2-new";
        if (Directory.Exists(staging)) Directory.Delete(staging, recursive: true);
        string root = Path.GetFullPath(staging) + Path.DirectorySeparatorChar;
        int files = 0;
        foreach (ZipArchiveEntry entry in entries)
        {
            string rel = Norm(entry.FullName)[prefix.Length..];
            if (rel.Length == 0) continue;
            string dest = Path.GetFullPath(Path.Combine(staging, rel));
            if (!dest.StartsWith(root, StringComparison.OrdinalIgnoreCase))
                throw new InvalidDataException($"ZIP entry for item {itemId} points outside its folder: {entry.FullName}");
            Directory.CreateDirectory(Path.GetDirectoryName(dest)!);
            entry.ExtractToFile(dest, overwrite: true);
            files++;
        }
        if (Directory.Exists(to)) Directory.Delete(to, recursive: true);
        Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(to))!);
        Directory.Move(staging, to);
        return files;
    }
}
