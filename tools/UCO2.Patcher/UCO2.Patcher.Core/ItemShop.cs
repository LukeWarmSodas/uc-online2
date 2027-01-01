using System.Globalization;
using System.Net;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace UCO2.Patcher.Core;

// [Settings] ItemShop: fill a game's Steam Inventory shop.
//
// Steam answers ISteamInventory::RequestPrices with AccessDenied for the spoofed
// AppId, so a game's item shop comes up empty, and some games read an empty shop
// as Steam being broken (DEVOUR shows "Failed to connect. Please exit the game and
// restart Steam."). The patcher saves the game's item ids and prices from Steam's
// public item store, no API key needed, to uco_itemshop_<appid>.txt beside the
// ini; the DLL answers the price calls from it (include/api/inventory_emu.h).
//
// Prices are always fetched in US dollars (cc=us), so every player's file agrees.
public static partial class ItemShop
{
    public const string Currency = "USD";
    const int PageSize = 100;

    public sealed record Item(int DefId, string Name, ulong CurrentCents, ulong BaseCents);

    public static string FileName(uint appId) => $"uco_itemshop_{appId}.txt";
    public static string FilePath(string configDirectory, uint appId) => Path.Combine(configDirectory, FileName(appId));

    public static string PageUrl(uint appId, int start) =>
        $"https://store.steampowered.com/itemstore/{appId}/ajaxgetitemdefs/?start={start}&count={PageSize}&filter=all&cc=us&l=english";

    // Every item the store lists, following the store's paging. An empty list
    // means the game sells nothing through Steam Inventory.
    public static async Task<IReadOnlyList<Item>> FetchAsync(HttpClient http, uint appId, CancellationToken ct = default)
    {
        if (appId == 0) throw new ArgumentException("The game's AppId is needed.", nameof(appId));
        var items = new List<Item>();
        var seen = new HashSet<int>();
        for (int start = 0, guard = 0; guard < 50; guard++)
        {
            string json = await http.GetStringAsync(PageUrl(appId, start), ct);
            (IReadOnlyList<Item> page, int total) = ParsePage(json);
            foreach (Item item in page)
                if (seen.Add(item.DefId)) items.Add(item);
            start += PageSize;
            if (page.Count == 0 || start >= total) break;
        }
        return items;
    }

    // One page of the store's ajaxgetitemdefs answer: {"success":true,
    // "total_count":59,"results_html":"..."}; each item is an item_def_grid_item
    // block linking to .../detail/<defid>/ with its name and an item_def_price.
    public static (IReadOnlyList<Item> Items, int Total) ParsePage(string json)
    {
        using JsonDocument doc = JsonDocument.Parse(json);
        JsonElement root = doc.RootElement;
        if (root.TryGetProperty("success", out JsonElement ok) && ok.ValueKind == JsonValueKind.False)
            return ([], 0);
        int total = 0;
        if (root.TryGetProperty("total_count", out JsonElement t))
            total = t.ValueKind == JsonValueKind.Number ? t.GetInt32() : int.TryParse(t.GetString(), out int n) ? n : 0;
        string html = root.TryGetProperty("results_html", out JsonElement h) ? h.GetString() ?? "" : "";

        var items = new List<Item>();
        foreach (string block in html.Split("item_def_grid_item").Skip(1))
        {
            Match id = DetailRegex().Match(block);
            Match price = PriceBlockRegex().Match(block);
            if (!id.Success || !price.Success) continue;
            var cents = DollarRegex().Matches(price.Groups[1].Value)
                .Select(m => ToCents(m.Groups[1].Value)).Where(c => c > 0).ToList();
            if (cents.Count == 0) continue;
            Match name = NameRegex().Match(block);
            // A sale shows the original price struck out beside the sale price.
            items.Add(new Item(int.Parse(id.Groups[1].Value, CultureInfo.InvariantCulture),
                name.Success ? WebUtility.HtmlDecode(name.Groups[1].Value.Trim()) : "",
                cents.Min(), cents.Max()));
        }
        return (items, total);
    }

    static ulong ToCents(string dollars) =>
        decimal.TryParse(dollars.Replace(",", ""), NumberStyles.Number, CultureInfo.InvariantCulture, out decimal d)
            ? (ulong)Math.Round(d * 100m) : 0;

    public static string Format(uint appId, IReadOnlyList<Item> items)
    {
        var sb = new StringBuilder();
        sb.Append("; UCO2 item shop for AppId ").Append(appId).Append(", saved ")
          .Append(DateTime.UtcNow.ToString("yyyy-MM-dd", CultureInfo.InvariantCulture))
          .Append(" from Steam's item store. Prices in cents.\n");
        sb.Append("; <defid> <current price> <base price>  ; name\n");
        sb.Append("currency=").Append(Currency).Append('\n');
        foreach (Item i in items)
        {
            sb.Append(i.DefId).Append(' ').Append(i.CurrentCents).Append(' ').Append(i.BaseCents);
            if (i.Name.Length > 0) sb.Append("  ; ").Append(i.Name.Replace('\n', ' ').Replace('\r', ' '));
            sb.Append('\n');
        }
        return sb.ToString();
    }

    public static async Task<int> SaveAsync(HttpClient http, string configDirectory, uint appId, CancellationToken ct = default)
    {
        IReadOnlyList<Item> items = await FetchAsync(http, appId, ct);
        if (items.Count > 0)
            await File.WriteAllTextAsync(FilePath(configDirectory, appId), Format(appId, items), new UTF8Encoding(false), ct);
        return items.Count;
    }

    [GeneratedRegex(@"/detail/(\d+)/")] private static partial Regex DetailRegex();
    [GeneratedRegex(@"item_def_name[^>]*>\s*<a[^>]*>([^<]*)</a>")] private static partial Regex NameRegex();
    [GeneratedRegex(@"item_def_price[^>]*>(.*?)</div>", RegexOptions.Singleline)] private static partial Regex PriceBlockRegex();
    [GeneratedRegex(@"\$\s*([0-9][0-9,]*(?:\.[0-9]{1,2})?)")] private static partial Regex DollarRegex();
}
