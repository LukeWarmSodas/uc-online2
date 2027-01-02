using System.IO.Compression;
using System.Text;
using UCO2.Patcher.Core;

namespace UCO2.Patcher.Tests;

internal static class Program
{
    private static int passed;

    public static async Task<int> Main(string[] args)
    {
        if (args.Length == 2 && args[0].Equals("--scan", StringComparison.OrdinalIgnoreCase))
        {
            GameScanResult result = await new GameScanner().ScanAsync(args[1]);
            Console.WriteLine($"{result.EngineLabel}|{result.ExecutablePath}|{result.SteamApiPath}|{result.BackendLabel}|x64 copies={result.SteamApiPaths.Count}|x86 copies={result.X86SteamApiPaths.Count}");
            foreach (string p in result.SteamApiPaths.Concat(result.X86SteamApiPaths)) Console.WriteLine("  " + p);
            return 0;
        }

        // --itemshop <appid> <folder>: live fetch from Steam's item store, as the GUI does.
        if (args.Length == 3 && args[0].Equals("--itemshop", StringComparison.OrdinalIgnoreCase))
        {
            using var http = new HttpClient { Timeout = TimeSpan.FromSeconds(20) };
            http.DefaultRequestHeaders.UserAgent.ParseAdd("Mozilla/5.0 UCO2.Patcher");
            int count = await ItemShop.SaveAsync(http, args[2], uint.Parse(args[1]));
            Console.WriteLine($"{count} item(s) -> {ItemShop.FilePath(args[2], uint.Parse(args[1]))}");
            return 0;
        }

        string root = Path.Combine(Path.GetTempPath(), "UCO2.Patcher.Tests", Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        try
        {
            TestSteamVdfParsing();
            TestSteamStoreSearch();
            TestConfigFlags(root);
            TestBackendProfiles(root);
            TestBackendValidation(root);
            TestPlayFabPlanning(root);
            TestEosPlanning(root);
            TestCustomEngineProxy(root);
            TestChangelogSelection();
            TestSettingsFlagsAndManualDlc(root);
            TestEosNoPresenceConfig(root);
            TestEosAnonymousAccountConfig(root);
            TestPhotonKeepGameAppConfig(root);
            TestPhotonLocalModeConfig(root);
            TestPhotonVerboseConfig(root);
            TestBoltDetection(root);
            TestAdvancedAndProxyConfig(root);
            TestWorkshopItems(root);
            TestItemShop(root);
            TestWorkshopSite(root);
            await TestMixedArchitectureSteamApis(root);
            await TestSelfUpdateLayout(root);
            await TestBackupRestoreAndPackage(root);
            Console.WriteLine($"PASS: {passed} tests");
            return 0;
        }
        catch (Exception ex)
        {
            Console.Error.WriteLine("FAIL: " + ex);
            return 1;
        }
        finally
        {
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    }

    private static void TestWorkshopSite(string root)
    {
        // Job answers, in the shape the API docs show.
        WorkshopSite.Job queued = WorkshopSite.ParseJob(
            "{\"job\":{\"id\":\"e9a1\",\"item_id\":\"3846751353\",\"status\":\"queued\",\"progress\":0," +
            "\"links\":{\"self\":\"x\",\"download\":null}},\"idempotent_replay\":false}");
        Equal("e9a1", queued.Id, "job id");
        Equal("queued", queued.Status, "job status");
        True(!WorkshopSite.IsFinished(queued), "queued is not finished");
        WorkshopSite.Job failed = WorkshopSite.ParseJob("{\"job\":{\"id\":\"b\",\"status\":\"error\",\"error\":{\"code\":\"item_not_found\",\"message\":\"Item not found\"}}}");
        Equal("Item not found", failed.Error, "error object message");
        Equal("gone", WorkshopSite.ParseJob("{\"id\":\"c\",\"status\":\"error\",\"error\":\"gone\"}").Error, "bare job, string error");
        Equal("The daily download limit for this IP address has been reached.",
            WorkshopSite.ErrorMessage("{\"error\":{\"code\":\"daily_limit_reached\",\"message\":\"The daily download limit for this IP address has been reached.\"}}"),
            "API error message");

        static string MakeZip(string path, params string[] names)
        {
            using (var zip = System.IO.Compression.ZipFile.Open(path, System.IO.Compression.ZipArchiveMode.Create))
                foreach (string n in names)
                {
                    using var w = new StreamWriter(zip.CreateEntry(n).Open());
                    w.Write(n);
                }
            return path;
        }
        string to = Path.Combine(root, "ws", "42");
        // Files under "<id>/" land directly in the item folder, replacing what was there.
        Directory.CreateDirectory(to); File.WriteAllText(Path.Combine(to, "stale.txt"), "old");
        Equal(2, WorkshopSite.ExtractItem(MakeZip(Path.Combine(root, "a.zip"), "42/cursor.png", "42/sub/x.ini"), to, 42), "two files");
        True(File.Exists(Path.Combine(to, "cursor.png")) && File.Exists(Path.Combine(to, "sub", "x.ini")), "id folder dropped");
        True(!File.Exists(Path.Combine(to, "stale.txt")), "old copy replaced");
        // A mod whose content is one folder keeps it.
        WorkshopSite.ExtractItem(MakeZip(Path.Combine(root, "b.zip"), "Mods/a.dll", "Mods/b.txt"), to, 42);
        True(File.Exists(Path.Combine(to, "Mods", "a.dll")), "non-id top folder kept");
        // Nothing may land outside the item folder.
        bool refused = false;
        try { WorkshopSite.ExtractItem(MakeZip(Path.Combine(root, "c.zip"), "../evil.txt"), to, 42); }
        catch (InvalidDataException) { refused = true; }
        True(refused && !File.Exists(Path.Combine(root, "ws", "evil.txt")), "zip-slip entry refused");
        True(File.Exists(Path.Combine(to, "Mods", "a.dll")), "refused ZIP leaves the old copy alone");
        passed++;
    }

    private static void TestItemShop(string root)
    {
        // Real ajaxgetitemdefs markup (DEVOUR, trimmed) plus a sale item: the struck-out
        // original is the base price, the lower one the current price.
        const string block = "<div class=\"item_def_grid_item \">\n\t<div class=\"item_def_icon_container\"><a href=\"https://store.steampowered.com/itemstore/1274570/detail/74/\"><img class=\"item_def_icon\"></a></div>\n\t<div><div class=\"item_def_name ellipsis\"><a href=\"https://store.steampowered.com/itemstore/1274570/detail/74/\" style=\"color: #7d6d00;\">All Me &amp; You</a></div>\n\t<div class=\"item_def_price\">\n\t\t$0.75\t\t\t</div></div></div>";
        const string sale = "<div class=\"item_def_grid_item \"><a href=\"https://store.steampowered.com/itemstore/1274570/detail/129/\"></a><div class=\"item_def_name ellipsis\"><a href=\"x\">Bad Omen</a></div><div class=\"item_def_price\"><span class=\"discount_original_price\">$1,001.99</span> $1.00</div></div>";
        const string noPrice = "<div class=\"item_def_grid_item \"><a href=\"https://store.steampowered.com/itemstore/1274570/detail/5/\"></a><div class=\"item_def_price\">Free</div></div>";
        string json = "{\"success\":true,\"pagesize\":\"100\",\"total_count\":\"59\",\"start\":\"0\",\"results_html\":"
            + System.Text.Json.JsonSerializer.Serialize(block + sale + noPrice) + "}";
        var (items, total) = ItemShop.ParsePage(json);
        Equal(59, total, "store total_count, sent as a string or a number");
        Equal(2, items.Count, "items without a dollar price are skipped");
        Equal(74, items[0].DefId, "defid from the detail link");
        Equal("All Me & You", items[0].Name, "name html-decoded");
        Equal(75ul, items[0].CurrentCents, "price in cents");
        Equal(75ul, items[0].BaseCents, "no sale: base = current");
        Equal(100ul, items[1].CurrentCents, "sale price is current");
        Equal(100199ul, items[1].BaseCents, "original price is base (thousands separator)");
        Equal(0, ItemShop.ParsePage("{\"success\":false}").Items.Count, "failed answer");

        string file = ItemShop.Format(1274570, items);
        True(file.Contains("currency=USD\n"), "currency line");
        True(file.Contains("\n74 75 75  ; All Me & You\n"), "item line the DLL parses (defid current base)");
        True(file.Contains("\n129 100 100199  ; Bad Omen\n"), "sale item line");
        Equal("uco_itemshop_1274570.txt", ItemShop.FileName(1274570), "file name matches the DLL");

        GameScanResult game = FakeGame(root);
        True(ConfigBuilder.Build(game, new PatchOptions { OriginalAppId = 123, InstallOverlayProxy = false, ItemShop = true })
            .Contains("ItemShop=true"), "ItemShop written to [Settings]");
        True(ConfigBuilder.Build(game, new PatchOptions { OriginalAppId = 123, InstallOverlayProxy = false })
            .Contains("ItemShop=false"), "ItemShop off by default");
        passed++;
    }

    private static void TestSteamStoreSearch()
    {
        Equal("Phasmophobia", SteamStoreSearchService.BuildSearchTerm(@"C:\Games\Phasmophobia.Build.24434979"), "Release suffix cleanup");
        const string json = """
            {"total":2,"items":[
              {"type":"app","name":"Schedule I","id":3164500,"tiny_image":"https://example.invalid/one.jpg"},
              {"type":"app","name":"Schedule I: Free Sample","id":3205720}
            ]}
            """;
        using var stream = new MemoryStream(Encoding.UTF8.GetBytes(json));
        IReadOnlyList<SteamSearchResult> results = SteamStoreSearchService.ParseResults(stream);
        Equal(2, results.Count, "Steam result count");
        Equal((uint)3164500, results[0].AppId, "Steam result AppId");
        Equal((uint)3164500, SteamStoreSearchService.FindBestMatch(@"C:\Games\Schedule.I", results)!.AppId, "Exact Steam match");

        const string detailsJson = """
            {"3164500":{"success":true,"data":{"type":"game","name":"Schedule I","header_image":"https://example.invalid/header.jpg"}}}
            """;
        using var detailsStream = new MemoryStream(Encoding.UTF8.GetBytes(detailsJson));
        SteamSearchResult? details = SteamStoreSearchService.ParseAppDetails(detailsStream, 3164500);
        Equal("Schedule I", details!.Name, "Manual AppId name");
        Equal((uint)3164500, details.AppId, "Manual AppId result");
        passed++;
    }

    private static void TestSteamVdfParsing()
    {
        const string vdf = "\"libraryfolders\"\n{\n \"0\" { \"path\" \"C:\\\\Program Files (x86)\\\\Steam\" }\n \"1\" { \"path\" \"D:\\\\Steam Library\" }\n}";
        IReadOnlyList<string> paths = SteamLibraryService.ParseLibraryFolders(vdf);
        Equal(2, paths.Count, "VDF library count");
        True(paths.Contains(@"D:\Steam Library", StringComparer.OrdinalIgnoreCase), "VDF escaped path");

        Dictionary<string, string> app = SteamLibraryService.ParseFlatVdf("\"appid\" \"480\"\n\"name\" \"Spacewar\"\n\"installdir\" \"Spacewar\"");
        Equal("Spacewar", app["name"], "Manifest name");
        passed++;
    }

    private static void TestConfigFlags(string root)
    {
        GameScanResult game = FakeGame(root);
        var options = new PatchOptions
        {
            OriginalAppId = 123,
            InstallOverlayProxy = false,
            EnableSteamStub = true,
            LoadOverlay = false,
            PassthroughTicket = true,
            LegacyClientVersion = "017",
            VerboseLog = true
        };
        options.AdditionalSettings["CustomFlag"] = "yes";
        string config = ConfigBuilder.Build(game, options);
        True(config.Contains("GetStubbedLol=true"), "SteamStub flag");
        True(config.Contains("LoadOverlay=false"), "Overlay flag");
        True(config.Contains("PassthroughTicket=true"), "Passthrough flag");
        True(config.Contains("Client=017"), "Client flag");
        True(config.Contains("CustomFlag=yes"), "Custom flag");
        passed++;
    }

    // [Settings] RealAppIdEnv / LocalSaves + the manual [DLC] box: parsing,
    // and manual-wins-over-scanner.
    private static void TestSettingsFlagsAndManualDlc(string root)
    {
        GameScanResult game = FakeGame(root);

        // Written either way, so re-patching can turn it back off.
        True(ConfigBuilder.Build(game, new PatchOptions { OriginalAppId = 892970, InstallOverlayProxy = false, RealAppIdEnv = true })
            .Contains("RealAppIdEnv=true"), "RealAppIdEnv=true written");
        True(ConfigBuilder.Build(game, new PatchOptions { OriginalAppId = 892970, InstallOverlayProxy = false })
            .Contains("RealAppIdEnv=false"), "RealAppIdEnv off by default");
        True(ConfigBuilder.Build(game, new PatchOptions { OriginalAppId = 892970, InstallOverlayProxy = false, RealFriendGame = true })
            .Contains("RealFriendGame=true"), "RealFriendGame=true written");
        True(ConfigBuilder.Build(game, new PatchOptions { OriginalAppId = 892970, InstallOverlayProxy = false })
            .Contains("RealFriendGame=false"), "RealFriendGame off by default");

        // LocalSaves is the one [Settings] toggle that defaults ON, so the default-
        // constructed options must write it as true and an explicit false must stick.
        True(ConfigBuilder.Build(game, new PatchOptions { OriginalAppId = 1, InstallOverlayProxy = false })
            .Contains("LocalSaves=true"), "LocalSaves on by default");
        True(ConfigBuilder.Build(game, new PatchOptions { OriginalAppId = 1, InstallOverlayProxy = false, LocalSaves = false })
            .Contains("LocalSaves=false"), "LocalSaves can be turned off");

        // Manual entries: "id=name", a bare id, and junk/comments/zero dropped.
        string cfg = ConfigBuilder.Build(game, new PatchOptions
        {
            OriginalAppId = 123,
            InstallOverlayProxy = false,
            ManualDlc = "   \n; a comment\n# another\n2000 = Deluxe Pack \n2001\nnot-a-number=x\n0=zero\n",
        });
        True(cfg.Contains("2000=Deluxe Pack"), "manual DLC id=name (trimmed)");
        True(cfg.Contains("2001=DLC 2001"), "bare manual DLC id gets a placeholder name");
        True(!cfg.Contains("not-a-number") && !cfg.Contains("comment"), "junk and comments dropped");
        True(!cfg.Contains("0=zero"), "appId 0 dropped");

        // A manual entry overrides the same id discovered by the scanner.
        string dlcRoot = Path.Combine(root, "manual-dlc");
        Directory.CreateDirectory(dlcRoot);
        File.WriteAllText(Path.Combine(dlcRoot, "configs.app.ini"), "3000=Scanned Name\n3001=Kept Name\n");
        GameScanResult scanned = FakeGame(dlcRoot);
        string merged = ConfigBuilder.Build(scanned, new PatchOptions
        {
            OriginalAppId = 123,
            InstallOverlayProxy = false,
            ManualDlc = "3000=Manual Name",
        });
        True(merged.Contains("3000=Manual Name") && !merged.Contains("Scanned Name"), "manual DLC beats the scanner");
        True(merged.Contains("3001=Kept Name"), "scanner DLC kept when not overridden");
        passed++;
    }

    // [Workshop]: list parsing, the ini section, folder resolution (matches the DLL),
    // SteamCMD arguments, copying, and reading why SteamCMD failed.
    private static void TestWorkshopItems(string root)
    {
        // Parsing: id=name, bare id, a Workshop link, comments, junk, zero, duplicates.
        IReadOnlyList<(ulong Id, string Name)> items = WorkshopItems.Parse(
            "; comment\n3861680154 = Cartoon cursor \n3860381491\n" +
            "https://steamcommunity.com/sharedfiles/filedetails/?id=3859836045&searchtext=\n" +
            "nope=x\n0=zero\n3861680154=again\n");
        Equal(3, items.Count, "workshop item count");
        Equal(3861680154ul, items[0].Id, "first id");
        Equal("Cartoon cursor", items[0].Name, "name trimmed");
        Equal(3860381491ul, items[1].Id, "bare id");
        Equal(3859836045ul, items[2].Id, "id from a Workshop link");

        // The ini section: only written when items are listed; Folder only when set.
        GameScanResult game = FakeGame(root);
        string none = ConfigBuilder.Build(game, new PatchOptions { OriginalAppId = 4255580, InstallOverlayProxy = false });
        True(!none.Contains("[Workshop]"), "no [Workshop] without items");
        string cfg = ConfigBuilder.Build(game, new PatchOptions
        {
            OriginalAppId = 4255580, InstallOverlayProxy = false,
            WorkshopItems = "3861680154=Cartoon cursor\n3860381491",
        });
        True(cfg.Contains("[Workshop]") && cfg.Contains("3861680154=Cartoon cursor") && cfg.Contains("3860381491="),
            "[Workshop] items written");
        True(!cfg.Contains("\nFolder="), "default folder not written");
        True(ConfigBuilder.Build(game, new PatchOptions
            {
                OriginalAppId = 4255580, InstallOverlayProxy = false,
                WorkshopItems = "5", WorkshopFolder = "mods\\items",
            }).Contains("\nFolder=mods\\items"), "custom folder written");

        // Folder resolution, same rules as include/workshop_store.h.
        Equal(Path.Combine(game.ConfigDirectory, "uco_workshop", "42"),
            WorkshopItems.LocalFolder(game.ConfigDirectory, "", 42), "default local folder");
        Equal(Path.Combine(game.ConfigDirectory, "mods", "42"),
            WorkshopItems.LocalFolder(game.ConfigDirectory, "mods", 42), "relative local folder");
        Equal(@"D:\items\42", WorkshopItems.LocalFolder(game.ConfigDirectory, @"D:\items", 42), "absolute local folder");

        // SteamCMD command line; the account name is checked since it goes on it.
        Equal("+login me_1 +workshop_download_item 4255580 1 +workshop_download_item 4255580 2 +quit",
            WorkshopItems.SteamCmdArguments("me_1", 4255580, [1, 2]), "steamcmd arguments");
        True(!WorkshopItems.IsValidAccountName("me +quit") && !WorkshopItems.IsValidAccountName(""), "bad account names refused");
        bool threw = false;
        try { WorkshopItems.SteamCmdArguments("a b", 1, [1]); } catch (ArgumentException) { threw = true; }
        True(threw, "invalid account name throws");

        // Copy replaces the destination with the downloaded tree.
        string steamcmd = Path.Combine(root, "steamcmd");
        string from = WorkshopItems.DownloadedFolder(steamcmd, 4255580, 7);
        Directory.CreateDirectory(Path.Combine(from, "sub"));
        File.WriteAllText(Path.Combine(from, "a.txt"), "a");
        File.WriteAllText(Path.Combine(from, "sub", "b.txt"), "b");
        string to = WorkshopItems.LocalFolder(game.ConfigDirectory, "", 7);
        Directory.CreateDirectory(to);
        File.WriteAllText(Path.Combine(to, "stale.txt"), "old");
        Equal(2, WorkshopItems.CopyItem(from, to), "files copied");
        True(File.Exists(Path.Combine(to, "sub", "b.txt")) && !File.Exists(Path.Combine(to, "stale.txt")), "copy replaces destination");

        // Failure reasons from SteamCMD's workshop log (real line format).
        Directory.CreateDirectory(Path.Combine(steamcmd, "logs"));
        File.WriteAllText(Path.Combine(steamcmd, "logs", "workshop_log.txt"),
            "[2026-12-28 20:55:54] [AppID 4255580] Download item 3861680154 requested by app\n" +
            "[2026-12-28 20:55:55] [AppID 4255580] Update canceled: Failed to initialize depot 4255580, manifest 1 (Missing decryption key) (Missing decryption key)\n" +
            "[2026-12-28 20:55:55] [AppID 4255580] Download item 3861680154 result : Failure\n");
        True(WorkshopItems.ExplainFailure(steamcmd, 4255580, 3861680154).Contains("does not own the game"), "decryption-key failure explained");
        True(WorkshopItems.ExplainFailure(steamcmd, 4255580, 999).Contains("no log entry"), "unknown item explained");

        // Titles from Steam's GetPublishedFileDetails (real response shape: ids are strings).
        IReadOnlyDictionary<ulong, string> titles = WorkshopItems.ParseTitles(
            "{\"response\":{\"result\":1,\"resultcount\":2,\"publishedfiledetails\":[" +
            "{\"publishedfileid\":\"3860381491\",\"result\":1,\"title\":\"HOLLOW KNIGHT; cursor #1\"}," +
            "{\"publishedfileid\":\"5\",\"result\":9}]}}");
        Equal(1, titles.Count, "only items with a title");
        Equal("HOLLOW KNIGHT, cursor  1", titles[3860381491], "ini comment marks removed from title");
        Equal(0, WorkshopItems.ParseTitles("{\"response\":{}}").Count, "empty response");

        // Full details + the <id>.ini the DLL reads (real field names and types).
        IReadOnlyList<WorkshopItems.ItemDetails> full = WorkshopItems.ParseDetails(
            "{\"response\":{\"publishedfiledetails\":[{\"publishedfileid\":\"3860381491\",\"result\":1," +
            "\"creator\":\"76561199843706798\",\"title\":\"HOLLOW KNIGHT\",\"description\":\"one\\r\\ntwo \\\\ x\"," +
            "\"time_created\":1797860776,\"time_updated\":1797860999,\"preview_url\":\"https://images.steamusercontent.com/ugc/1/A/\"," +
            "\"hcontent_preview\":\"13131550288826557608\",\"tags\":[{\"tag\":\"Pixel Art\"},{\"tag\":\"Anime\"}]}," +
            "{\"publishedfileid\":\"7\",\"result\":9}]}}");
        Equal(1, full.Count, "removed items skipped");
        WorkshopItems.ItemDetails hk = full[0];
        Equal(76561199843706798ul, hk.Owner, "creator");
        Equal("Pixel Art,Anime", hk.Tags, "tags");
        Equal(13131550288826557608ul, hk.PreviewHandle, "preview handle");
        Equal(1797860999u, hk.Updated, "updated");
        string meta = WorkshopItems.MetaIni(hk);
        True(meta.Contains("\r\nDescription=one\\ntwo \\\\ x\r\n"), "description escaped onto one line");
        True(meta.Contains("\r\nOwner=76561199843706798\r\n") && meta.Contains("\r\nPreviewHandle=13131550288826557608\r\n"), "owner and preview written");
        string filled = WorkshopItems.FillNames(
            "3860381491\n3861680154=Mine\n; note\nhttps://steamcommunity.com/sharedfiles/filedetails/?id=3860381491\n",
            new Dictionary<ulong, string> { [3860381491] = "Hollow", [3861680154] = "Theirs" });
        Equal(string.Join(Environment.NewLine, "3860381491=Hollow", "3861680154=Mine", "; note", "3860381491=Hollow"),
            filled, "blank names filled, typed names and comments kept");
        passed++;
    }

    // [Realtime] VerboseLog: written into the Photon section only when asked for.
    private static void TestPhotonVerboseConfig(string root)
    {
        GameScanResult game = FakeGame(root);
        static string PhotonSection(string cfg)
        {
            int start = cfg.IndexOf("[Realtime]", StringComparison.Ordinal);
            if (start < 0) return "";
            int next = cfg.IndexOf("\n[", start + 1, StringComparison.Ordinal);
            return next < 0 ? cfg[start..] : cfg[start..next];
        }

        string on = ConfigBuilder.Build(game, new PatchOptions
        {
            OriginalAppId = 123, InstallOverlayProxy = false, InstallPhoton = true,
            PhotonRealtimeAppId = "rt", PhotonVerboseLog = true,
        });
        True(PhotonSection(on).Contains("VerboseLog=1"), "Photon VerboseLog written under [Realtime]");

        string off = ConfigBuilder.Build(game, new PatchOptions
        {
            OriginalAppId = 123, InstallOverlayProxy = false, InstallPhoton = true, PhotonRealtimeAppId = "rt",
        });
        True(PhotonSection(off).Length > 0 && !PhotonSection(off).Contains("VerboseLog"), "Photon VerboseLog absent by default");
        passed++;
    }

    private static void TestBoltDetection(string root)
    {
        static GameScanResult ScanUnityGame(string directory, bool useMetadata)
        {
            Directory.CreateDirectory(directory);
            string data = Path.Combine(directory, "Sample_Data");
            string managed = Path.Combine(data, "Managed");
            Directory.CreateDirectory(managed);
            File.WriteAllBytes(Path.Combine(directory, "Sample.exe"), []);
            File.WriteAllBytes(Path.Combine(directory, "steam_api64.dll"), []);
            if (useMetadata)
            {
                string metadata = Path.Combine(data, "il2cpp_data", "Metadata");
                Directory.CreateDirectory(metadata);
                File.WriteAllText(Path.Combine(metadata, "global-metadata.dat"), "Photon.Bolt.BoltRuntimeSettings LoadBalancingClient");
            }
            else
            {
                File.WriteAllBytes(Path.Combine(managed, "bolt.dll"), []);
            }
            return new GameScanner().Scan(directory);
        }

        string managedGame = Path.Combine(root, "bolt-managed");
        GameScanResult managed = ScanUnityGame(managedGame, useMetadata: false);
        True(managed.Backends.HasFlag(BackendKind.PhotonBolt), "Bolt managed assembly detected");
        True(managed.BackendLabel.Contains("Photon Bolt", StringComparison.Ordinal), "Bolt shown in detected services");
        True(managed.Warnings.Any(w => w.Contains("Bolt support is experimental", StringComparison.Ordinal)), "Bolt local mode warning shown");
        True(!managed.Backends.HasFlag(BackendKind.PhotonRealtime), "Bolt is not misclassified as Realtime");

        GameScanResult il2cpp = ScanUnityGame(Path.Combine(root, "bolt-il2cpp"), useMetadata: true);
        True(il2cpp.Backends.HasFlag(BackendKind.PhotonBolt), "Bolt IL2CPP metadata detected");
        True(il2cpp.Backends.HasFlag(BackendKind.PhotonRealtime), "Realtime co-detected in Bolt IL2CPP metadata");
        True(il2cpp.BackendLabel.Contains("Photon Realtime", StringComparison.Ordinal), "Realtime included in detected services label");
        True(il2cpp.Warnings.Any(w => w.Contains("Bolt support is experimental", StringComparison.Ordinal)), "IL2CPP Bolt local mode warning shown");
        True(il2cpp.Warnings.Any(w => w.Contains("shared across Photon hooks", StringComparison.Ordinal)), "Shared Photon setting explained");

        var boltOptions = new PatchOptions
        {
            OriginalAppId = 1274570,
            InstallOverlayProxy = false,
            InstallPhoton = true,
            PhotonKeepGameApp = true
        };
        string config = ConfigBuilder.Build(managed, boltOptions);
        True(config.Contains("[Bolt]") && config.Contains("KeepGameApp=1"), "Bolt KeepGameApp written under [Bolt]");
        True(!config.Contains("PhotonAppIdRealtime") && !config.Contains("PhotonAppIdFusion"), "Bolt KeepGameApp writes no replacement AppId");
        True(!BackendSettingsValidator.FindMissing(managed, boltOptions).Any(m => m.Backend == "Photon"), "Bolt KeepGameApp requires no replacement AppId");
        boltOptions.PhotonKeepGameApp = false;
        True(BackendSettingsValidator.FindMissing(managed, boltOptions).Any(m => m.Fields.Any(f => f.Contains("KeepGameApp", StringComparison.Ordinal))), "Bolt requires KeepGameApp without replacement AppId");

        managed = new GameScanResult
        {
            GameDirectory = managed.GameDirectory,
            Engine = managed.Engine,
            Architecture = managed.Architecture,
            SteamApiPath = managed.SteamApiPath,
            ExecutablePath = managed.ExecutablePath,
            ConfigDirectory = managed.ConfigDirectory,
            Backends = BackendKind.PhotonBolt | BackendKind.PhotonRealtime
        };
        boltOptions.PhotonKeepGameApp = true;
        string mixedConfig = ConfigBuilder.Build(managed, boltOptions);
        True(managed.BackendLabel.Contains("Photon Realtime", StringComparison.Ordinal)
            && managed.BackendLabel.Contains("Photon Bolt", StringComparison.Ordinal), "Bolt+Realtime detected services are both reported");
        True(mixedConfig.Contains("[Realtime]") && mixedConfig.Contains("[Bolt]"), "Bolt+Realtime KeepGameApp writes both backend sections");
        True(mixedConfig.Split("KeepGameApp=1", StringSplitOptions.None).Length == 3, "KeepGameApp written for both detected backends");
        True(!BackendSettingsValidator.FindMissing(managed, boltOptions).Any(m => m.Backend == "Photon"), "Bolt+Realtime does not demand a Realtime AppId in KeepGameApp mode");

        // Local mode covers Bolt: [Realtime] LocalMode=1, no KeepGameApp or AppId needed.
        var boltLocal = new PatchOptions { OriginalAppId = 1274570, InstallOverlayProxy = false, InstallPhoton = true, PhotonLocalMode = true };
        True(PatchOptions.PhotonLocalModeSupported(il2cpp), "Local mode supported for Bolt");
        string localConfig = ConfigBuilder.Build(il2cpp, boltLocal);
        True(localConfig.Contains("LocalMode=1") && !localConfig.Contains("KeepGameApp"), "Bolt local mode writes LocalMode only");
        True(!BackendSettingsValidator.FindMissing(il2cpp, boltLocal).Any(m => m.Backend == "Photon"), "Bolt local mode requires nothing else");
        passed++;
    }

    // [EOS] NoPresence: written under [EOS] when set (either login mode), absent otherwise.
    private static void TestEosNoPresenceConfig(string root)
    {
        GameScanResult game = FakeGame(root);

        var keep = new PatchOptions
        {
            OriginalAppId = 123,
            InstallOverlayProxy = false,
            InstallEos = true,
            EosKeepGameApp = true,
            EosNoPresence = true,
        };
        string keepCfg = ConfigBuilder.Build(game, keep);
        True(keepCfg.Contains("KeepGameApp=1") && keepCfg.Contains("NoPresence=1"),
            "NoPresence written alongside KeepGameApp");

        var off = new PatchOptions
        {
            OriginalAppId = 123,
            InstallOverlayProxy = false,
            InstallEos = true,
            EosKeepGameApp = true,
        };
        True(!ConfigBuilder.Build(game, off).Contains("NoPresence"),
            "NoPresence absent when the flag is off");
        passed++;
    }

    // [EOS] AnonAuth / SteamAccounts: each written only when its own flag is set.
    private static void TestEosAnonymousAccountConfig(string root)
    {
        GameScanResult game = FakeGame(root);
        string Build(bool anon, bool steam) => ConfigBuilder.Build(game, new PatchOptions
        {
            OriginalAppId = 123,
            InstallOverlayProxy = false,
            InstallEos = true,
            EosKeepGameApp = true,
            EosAnonAuth = anon,
            EosSteamAccounts = steam,
        });
        string anonOnly = Build(true, false), steamOnly = Build(false, true), off = Build(false, false);
        True(anonOnly.Contains("AnonAuth=1") && !anonOnly.Contains("SteamAccounts"), "AnonAuth written alone");
        True(steamOnly.Contains("SteamAccounts=1") && !steamOnly.Contains("AnonAuth"), "SteamAccounts written alone");
        True(!off.Contains("AnonAuth") && !off.Contains("SteamAccounts"), "both absent when off");
        passed++;
    }

    // [Realtime] KeepGameApp: game's own Photon app, anonymous -- no AppIds written or required.
    private static void TestPhotonKeepGameAppConfig(string root)
    {
        GameScanResult game = FakeGame(root);
        var keep = new PatchOptions
        {
            OriginalAppId = 123, InstallOverlayProxy = false, InstallPhoton = true,
            PhotonKeepGameApp = true, PhotonRealtimeAppId = "rt",
        };
        string cfg = ConfigBuilder.Build(game, keep);
        True(cfg.Contains("[Realtime]") && cfg.Contains("KeepGameApp=1"), "Photon KeepGameApp written under [Realtime]");
        True(!cfg.Contains("PhotonAppIdRealtime") && !cfg.Contains("ForcedAuthType"),
            "Photon KeepGameApp writes no AppId or forced Custom auth");
        keep.PhotonRealtimeAppId = "";
        True(!BackendSettingsValidator.FindMissing(game, keep).Any(m => m.Backend == "Photon"),
            "Photon KeepGameApp requires no AppIds");
        keep.PhotonKeepGameApp = false;
        True(BackendSettingsValidator.FindMissing(game, keep).Any(m => m.Backend == "Photon"),
            "Without KeepGameApp the Realtime AppId is still required");
        passed++;
    }

    // [Realtime] LocalMode: own Photon server, no AppIds; Fusion/Bolt games fall back.
    private static void TestPhotonLocalModeConfig(string root)
    {
        GameScanResult game = FakeGame(root);
        var local = new PatchOptions
        {
            OriginalAppId = 123, InstallOverlayProxy = false, InstallPhoton = true,
            PhotonLocalMode = true, PhotonRealtimeAppId = "rt", PhotonKeepGameApp = true,
        };
        string cfg = ConfigBuilder.Build(game, local);
        True(cfg.Contains("[Realtime]") && cfg.Contains("LocalMode=1"), "LocalMode written under [Realtime]");
        True(!cfg.Contains("PhotonAppIdRealtime") && !cfg.Contains("ForcedAuthType") && !cfg.Contains("KeepGameApp"),
            "LocalMode writes no AppId, auth or KeepGameApp");
        local.PhotonRealtimeAppId = ""; local.PhotonKeepGameApp = false;
        True(!BackendSettingsValidator.FindMissing(game, local).Any(m => m.Backend == "Photon"), "LocalMode requires no AppIds");

        var fusion = new GameScanResult
        {
            GameDirectory = game.GameDirectory, Engine = game.Engine, Architecture = game.Architecture,
            SteamApiPath = game.SteamApiPath, ExecutablePath = game.ExecutablePath,
            ConfigDirectory = game.ConfigDirectory, Backends = BackendKind.PhotonFusion
        };
        True(!ConfigBuilder.Build(fusion, local).Contains("LocalMode"), "Fusion game does not get LocalMode");
        True(BackendSettingsValidator.FindMissing(fusion, local).Any(m => m.Backend == "Photon"), "Fusion still needs its AppId");
        passed++;
    }

    // [VersionProxy] auto/override + the "Advanced ini" raw escape-hatch merge.
    private static void TestAdvancedAndProxyConfig(string root)
    {
        GameScanResult game = FakeGame(root);

        // LoadDLLsEarly auto-on when a plugin is deployed; forced off overrides it.
        var auto = new PatchOptions { OriginalAppId = 1, InstallOverlayProxy = false, InstallEos = true, EosKeepGameApp = true };
        True(ConfigBuilder.Build(game, auto).Contains("LoadDLLsEarly=true"), "LoadDLLsEarly auto-on with a plugin");
        var off = new PatchOptions { OriginalAppId = 1, InstallOverlayProxy = false, InstallEos = true, EosKeepGameApp = true, LoadDllsEarly = false };
        True(!ConfigBuilder.Build(game, off).Contains("LoadDLLsEarly=true"), "LoadDLLsEarly forced off");

        // RequireSteam only written when explicitly turned off.
        True(ConfigBuilder.Build(game, new PatchOptions { OriginalAppId = 1, InstallOverlayProxy = false, RequireSteam = false }).Contains("RequireSteam=false"),
            "RequireSteam=false written");
        True(!ConfigBuilder.Build(game, new PatchOptions { OriginalAppId = 1, InstallOverlayProxy = false }).Contains("RequireSteam"),
            "RequireSteam omitted by default");

        // Advanced ini: overrides an existing key in place, merges into an existing
        // generated section (one header), and appends a brand-new section.
        var adv = new PatchOptions
        {
            AppId = 480, OriginalAppId = 1, InstallOverlayProxy = false,
            InstallPlayFab = true, PlayFabTitleId = "ABCD",
            AdvancedIni = "AppId=999\n[PlayFab]\nRedirectNativeHttp=1\n[Custom]\nFoo=bar"
        };
        string advCfg = ConfigBuilder.Build(game, adv);
        True(advCfg.Contains("AppId=999") && !advCfg.Contains("AppId=480"), "Advanced overrides AppId in place");
        True(advCfg.Contains("RedirectNativeHttp=1") && advCfg.Contains("TitleId=ABCD"), "Advanced key merged into existing [PlayFab]");
        True(advCfg.Split("[PlayFab]").Length - 1 == 1, "single [PlayFab] header after merge");
        True(advCfg.Contains("[Custom]") && advCfg.Contains("Foo=bar"), "Advanced new section appended");
        passed++;
    }

    private static void TestBackendProfiles(string root)
    {
        string path = Path.Combine(root, "backend-profiles.dat");
        var store = new BackendProfileStore(path);
        var options = new PatchOptions
        {
            OriginalAppId = 123,
            InstallPhoton = true,
            PhotonRealtimeAppId = "photon-realtime",
            PhotonVoiceAppId = "photon-voice",
            InstallEos = true,
            EosProductId = "eos-product",
            EosSandboxId = "eos-sandbox",
            EosDeploymentId = "eos-deployment",
            EosClientId = "eos-client",
            EosClientSecret = "super-secret",
            DisplayName = "Player One",
            InstallPlayFab = true,
            PlayFabTitleId = "ABCDE"
        };

        IReadOnlyList<string> saved = store.SaveFrom(options);
        Equal(3, saved.Count, "Saved backend profile count");
        True(!Encoding.UTF8.GetString(File.ReadAllBytes(path)).Contains("super-secret", StringComparison.Ordinal), "Backend profile encrypted at rest");

        BackendProfiles profiles = store.Load(out string? warning);
        True(warning is null, "Backend profile decrypt warning");
        Equal("photon-realtime", profiles.Photon!.RealtimeAppId, "Remembered Photon AppId");
        Equal("super-secret", profiles.Eos!.ClientSecret, "Remembered EOS secret");
        Equal("ABCDE", profiles.PlayFab!.TitleId, "Remembered PlayFab TitleId");
        passed++;
    }

    private static void TestBackendValidation(string root)
    {
        GameScanResult game = FakeGame(root);
        var selected = new PatchOptions
        {
            InstallPhoton = true,
            InstallEos = true,
            InstallPlayFab = true
        };
        IReadOnlyList<MissingBackendSettings> missing = BackendSettingsValidator.FindMissing(game, selected);
        // EOS creds are optional now (blank -> baked-in default app), so only
        // Photon + PlayFab are missing here.
        Equal(2, missing.Count, "Photon+PlayFab require settings; EOS is optional");
        True(missing.Any(item => item.Backend == "Photon"), "Photon requirement");
        True(!missing.Any(item => item.Backend == "EOS"), "Blank EOS is not required (built-in default)");
        True(missing.Any(item => item.Backend == "PlayFab"), "PlayFab requirement");

        // A PARTIAL EOS own-app block IS flagged (plugin ignores it -> default).
        var partialEos = new PatchOptions { InstallEos = true, EosProductId = "abc" };
        True(BackendSettingsValidator.FindMissing(game, partialEos).Any(item => item.Backend == "EOS"),
            "Partial EOS block is flagged");

        var disabled = new PatchOptions();
        Equal(0, BackendSettingsValidator.FindMissing(game, disabled).Count, "Disabled backends require no settings");
        passed++;
    }

    private static void TestPlayFabPlanning(string root)
    {
        string artifactRoot = Path.Combine(root, "PlannerArtifacts");
        string gameRoot = Path.Combine(root, "PlannerGame");
        Directory.CreateDirectory(Path.Combine(artifactRoot, "x64"));
        Directory.CreateDirectory(Path.Combine(artifactRoot, "plugins"));
        Directory.CreateDirectory(gameRoot);
        File.WriteAllBytes(Path.Combine(artifactRoot, "x64", "steam_api64.dll"), [1]);
        File.WriteAllBytes(Path.Combine(artifactRoot, "plugins", "playfab_universal.dll"), [2]);

        var planner = new PatchPlanner(new ArtifactLocator(artifactRoot));
        var options = new PatchOptions
        {
            OriginalAppId = 123,
            InstallOverlayProxy = false,
            InstallPlayFab = true
        };

        PatchPlan incomplete = planner.Create(FakeGame(gameRoot), options);
        True(incomplete.Warnings.Any(warning => warning.Contains("TitleId is empty", StringComparison.Ordinal)), "Empty PlayFab TitleId warning");
        True(!incomplete.Operations.Any(operation => operation.Description.Contains("playfab_universal", StringComparison.Ordinal)), "Empty PlayFab TitleId skips plugin");

        options.PlayFabTitleId = "ABCDE";
        PatchPlan complete = planner.Create(FakeGame(gameRoot), options);
        True(complete.Operations.Any(operation => operation.Description.Contains("playfab_universal", StringComparison.Ordinal)), "Configured PlayFab plugin planned");
        True(!complete.Warnings.Any(warning => warning.Contains("TitleId", StringComparison.Ordinal)), "Configured PlayFab has no TitleId warning");
        passed++;
    }

    // "What's new": every regular release after the installed one, up to the latest, newest first.
    private static void TestChangelogSelection()
    {
        ReleaseNote R(string tag, bool pre = false, bool draft = false) => new(tag, tag, null, "notes " + tag, pre, draft);
        var all = new[] { R("v1.20.15"), R("v1.20.16"), R("v1.20.17-beta", pre: true), R("v1.20.17"),
                          R("v1.20.18"), R("v1.20.19", draft: true), R("v1.20.20") };
        string[] got = UpdateService.SelectNewer(all, "v1.20.15", "v1.20.18").Select(n => n.TagName).ToArray();
        Equal("v1.20.18,v1.20.17,v1.20.16", string.Join(",", got), "Changelog: skipped versions, newest first, no pre/draft/beyond-latest");
        Equal(0, UpdateService.SelectNewer(all, "v1.20.18", "v1.20.18").Count, "Changelog: nothing when already current");
        passed++;
    }

    // Own-engine games (BO3...) used to get no overlay proxy at all, silently. Now the name comes from
    // the exe's imports: winmm.dll when imported, else version.dll with a warning.
    private static void TestCustomEngineProxy(string root)
    {
        string artifactRoot = Path.Combine(root, "ProxyArtifacts");
        string gameRoot = Path.Combine(root, "ProxyGame");
        Directory.CreateDirectory(Path.Combine(artifactRoot, "x64"));
        Directory.CreateDirectory(Path.Combine(gameRoot, "bin"));
        File.WriteAllBytes(Path.Combine(artifactRoot, "x64", "steam_api64.dll"), [1]);
        File.WriteAllBytes(Path.Combine(artifactRoot, "overlay_proxy.dll"), [3]);
        var planner = new PatchPlanner(new ArtifactLocator(artifactRoot));
        var options = new PatchOptions { OriginalAppId = 123, InstallOverlayProxy = true };

        // exe missing / imports unknown -> version.dll + a warning (never silently nothing)
        PatchPlan unknown = planner.Create(FakeGame(gameRoot), options);
        True(unknown.Operations.Any(o => o.TargetPath.EndsWith("version.dll", StringComparison.OrdinalIgnoreCase)), "Custom engine, unknown imports: proxy as version.dll");
        True(unknown.Warnings.Any(w => w.Contains("version.dll", StringComparison.Ordinal)), "Custom engine, unknown imports: warning");

        // exe that imports WINMM.dll -> winmm.dll, no warning
        File.WriteAllBytes(Path.Combine(gameRoot, "bin", "game.exe"), MinimalPeImporting("WINMM.dll"));
        True(PeImports.Imports(PeImports.Read(Path.Combine(gameRoot, "bin", "game.exe")), "winmm.dll"), "PeImports reads the import table");
        PatchPlan winmm = planner.Create(FakeGame(gameRoot), options);
        True(winmm.Operations.Any(o => o.TargetPath.EndsWith("winmm.dll", StringComparison.OrdinalIgnoreCase)), "Custom engine importing winmm: proxy as winmm.dll");
        True(!winmm.Warnings.Any(w => w.Contains("version.dll", StringComparison.Ordinal)), "Custom engine importing winmm: no warning");
        passed++;
    }

    /// <summary>A bare PE32+ with one section holding an import directory that names <paramref name="dll"/>.</summary>
    private static byte[] MinimalPeImporting(string dll)
    {
        var d = new byte[0x600];
        void U16(int o, int v) => BitConverter.GetBytes((ushort)v).CopyTo(d, o);
        void U32(int o, uint v) => BitConverter.GetBytes(v).CopyTo(d, o);
        d[0] = (byte)'M'; d[1] = (byte)'Z'; U32(0x3C, 0x40);
        U32(0x40, 0x00004550);                  // "PE" + two zero bytes signature
        U16(0x44, 0x8664); U16(0x46, 1);        // machine, 1 section
        U16(0x54, 240);                         // size of optional header
        int opt = 0x58; U16(opt, 0x20B);        // PE32+
        U32(opt + 112 + 8, 0x1000);             // data dir 1 (imports) RVA
        int sec = opt + 240;
        System.Text.Encoding.ASCII.GetBytes(".idata").CopyTo(d, sec);
        U32(sec + 8, 0x200); U32(sec + 12, 0x1000); U32(sec + 16, 0x200); U32(sec + 20, 0x400);
        U32(0x400 + 12, 0x1040);                // descriptor 0: name RVA (descriptor 1 is the zero terminator)
        System.Text.Encoding.ASCII.GetBytes(dll).CopyTo(d, 0x440);
        return d;
    }

    private static void TestEosPlanning(string root)
    {
        string artifactRoot = Path.Combine(root, "EosArtifacts");
        string gameRoot = Path.Combine(root, "EosGame");
        Directory.CreateDirectory(Path.Combine(artifactRoot, "x64"));
        Directory.CreateDirectory(Path.Combine(artifactRoot, "plugins"));
        Directory.CreateDirectory(gameRoot);
        File.WriteAllBytes(Path.Combine(artifactRoot, "x64", "steam_api64.dll"), [1]);
        File.WriteAllBytes(Path.Combine(artifactRoot, "plugins", "EOS_custom.dll"), [2]);

        var planner = new PatchPlanner(new ArtifactLocator(artifactRoot));

        // EOS selected, NO credentials -> plugin installs (uses the baked-in default
        // Epic app) with no warning.
        var bare = new PatchOptions { OriginalAppId = 123, InstallOverlayProxy = false, InstallEos = true };
        PatchPlan bareplan = planner.Create(FakeGame(gameRoot), bare);
        True(bareplan.Operations.Any(operation => operation.Description.Contains("EOS_custom", StringComparison.Ordinal)), "No-cred EOS installs the plugin (baked default)");
        True(!bareplan.Warnings.Any(warning => warning.Contains("incomplete", StringComparison.Ordinal)), "No-cred EOS raises no incomplete warning");

        // A PARTIAL own-app block -> plugin still installs, but warns it will be ignored.
        var partial = new PatchOptions { OriginalAppId = 123, InstallOverlayProxy = false, InstallEos = true, EosProductId = "p" };
        PatchPlan partialPlan = planner.Create(FakeGame(gameRoot), partial);
        True(partialPlan.Operations.Any(operation => operation.Description.Contains("EOS_custom", StringComparison.Ordinal)), "Partial EOS still installs the plugin");
        True(partialPlan.Warnings.Any(warning => warning.Contains("incomplete", StringComparison.Ordinal)), "Partial EOS warns it will use the default");

        // KeepGameApp anon-logs into the game's own Epic app, so the plugin must be
        // installed WITHOUT redirect credentials and without a warning. (regression
        // guard: PatchPlanner used to require all five ids and skipped this path.)
        var keep = new PatchOptions { OriginalAppId = 123, InstallOverlayProxy = false, InstallEos = true, EosKeepGameApp = true };
        PatchPlan kept = planner.Create(FakeGame(gameRoot), keep);
        True(kept.Operations.Any(operation => operation.Description.Contains("EOS_custom", StringComparison.Ordinal)), "KeepGameApp installs EOS_custom without credentials");
        True(!kept.Warnings.Any(warning => warning.Contains("credentials are incomplete", StringComparison.Ordinal)), "KeepGameApp raises no credentials warning");

        // Full redirect credentials -> plugin planned.
        var full = new PatchOptions
        {
            OriginalAppId = 123,
            InstallOverlayProxy = false,
            InstallEos = true,
            EosProductId = "p",
            EosSandboxId = "s",
            EosDeploymentId = "d",
            EosClientId = "c",
            EosClientSecret = "x"
        };
        PatchPlan complete = planner.Create(FakeGame(gameRoot), full);
        True(complete.Operations.Any(operation => operation.Description.Contains("EOS_custom", StringComparison.Ordinal)), "Configured EOS redirect plugin planned");
        passed++;
    }

    private static async Task TestSelfUpdateLayout(string root)
    {
        string sourceRoot = Path.Combine(root, "UpdateSource");
        string packageRoot = Path.Combine(sourceRoot, "uc-online2-v9.9.9-release");
        Directory.CreateDirectory(Path.Combine(packageRoot, "x64"));
        Directory.CreateDirectory(Path.Combine(packageRoot, "x86"));
        Directory.CreateDirectory(Path.Combine(packageRoot, "plugins"));
        File.WriteAllText(Path.Combine(packageRoot, "UCO2.Patcher.exe"), "new-patcher");
        File.WriteAllText(Path.Combine(packageRoot, "x64", "steam_api64.dll"), "new-x64");
        File.WriteAllText(Path.Combine(packageRoot, "x86", "steam_api.dll"), "new-x86");
        File.WriteAllText(Path.Combine(packageRoot, "plugins", "playfab_universal.dll"), "new-plugin");

        string archive = Path.Combine(root, "update package.zip");
        ZipFile.CreateFromDirectory(sourceRoot, archive);
        string executableDirectory = Path.Combine(root, "Nested Executable");
        string artifactDirectory = Path.Combine(root, "Artifact Root");
        Directory.CreateDirectory(executableDirectory);
        Directory.CreateDirectory(artifactDirectory);
        File.WriteAllText(Path.Combine(executableDirectory, "UCO2.Patcher.exe"), "old-patcher");

        string installedExecutable = await SelfUpdateService.InstallPackageAsync(
            archive, executableDirectory, artifactDirectory, "UCO2.Patcher.exe", "v9.9.9");

        Equal("new-patcher", File.ReadAllText(installedExecutable), "Updater replaces nested executable");
        Equal("new-x64", File.ReadAllText(Path.Combine(artifactDirectory, "x64", "steam_api64.dll")), "Updater replaces x64 Steam API");
        Equal("new-x86", File.ReadAllText(Path.Combine(artifactDirectory, "x86", "steam_api.dll")), "Updater replaces x86 Steam API");
        Equal("new-plugin", File.ReadAllText(Path.Combine(artifactDirectory, "plugins", "playfab_universal.dll")), "Updater replaces plugin DLLs");

        string gameWithSpaces = Path.Combine(root, "Game With Spaces");
        var startInfo = SelfUpdateService.CreateUpdaterStartInfo(
            archive, installedExecutable, artifactDirectory, 42, gameWithSpaces, "v9.9.9");
        Equal(8, startInfo.ArgumentList.Count, "Updater argument count");
        Equal(archive, startInfo.ArgumentList[1], "Updater archive path with spaces");
        Equal(artifactDirectory, startInfo.ArgumentList[3], "Updater artifact path with spaces");
        Equal(gameWithSpaces, startInfo.ArgumentList[6], "Updater game path with spaces");
        try { Directory.Delete(Path.GetDirectoryName(startInfo.FileName)!, recursive: true); } catch { }
        passed++;
    }

    private static async Task TestBackupRestoreAndPackage(string root)
    {
        string gameRoot = Path.Combine(root, "Game");
        string sourceRoot = Path.Combine(root, "Source");
        Directory.CreateDirectory(Path.Combine(gameRoot, "bin"));
        Directory.CreateDirectory(sourceRoot);
        string target = Path.Combine(gameRoot, "bin", "steam_api64.dll");
        string source = Path.Combine(sourceRoot, "steam_api64.dll");
        await File.WriteAllTextAsync(target, "original");
        await File.WriteAllTextAsync(source, "replacement");

        var plan = new PatchPlan
        {
            Game = FakeGame(gameRoot),
            Options = new PatchOptions { OriginalAppId = 123 },
            Operations =
            [
                new PatchOperation { Kind = PatchOperationKind.ReplaceFile, SourcePath = source, TargetPath = target, Description = "Replace Steam API" },
                new PatchOperation { Kind = PatchOperationKind.WriteText, TextContent = "[Settings]\nAppId=480\n", TargetPath = Path.Combine(gameRoot, "union-crax.ini"), Description = "Write config" }
            ]
        };

        string backupRoot = Path.Combine(root, "Backups");
        var backups = new BackupService(backupRoot);
        BackupManifest manifest = await backups.ApplyAsync(plan);
        Equal("replacement", await File.ReadAllTextAsync(target), "Replacement applied");
        True(File.Exists(Path.Combine(gameRoot, "union-crax.ini")), "Created file applied");

        BackupSnapshot snapshot = (await backups.ListAsync(gameRoot)).Single();
        var packager = new FixPackager();
        FixPackageResult package = await packager.CreateAsync(snapshot.ManifestPath);
        using (ZipArchive zip = ZipFile.OpenRead(package.ArchivePath))
        {
            True(zip.GetEntry("bin/steam_api64.dll") is not null, "Package preserves nested path");
            True(zip.GetEntry("union-crax.ini") is not null, "Package contains config");
            True(zip.GetEntry("uco2-fix-manifest.json") is not null, "Package manifest");
        }

        await backups.RestoreAsync(snapshot.ManifestPath);
        Equal("original", await File.ReadAllTextAsync(target), "Original restored");
        True(!File.Exists(Path.Combine(gameRoot, "union-crax.ini")), "Created file removed on restore");
        passed++;
    }

    // Wallpaper Engine layout: both Steam DLL pairs in two bin folders, no engine.
    private static async Task TestMixedArchitectureSteamApis(string root)
    {
        string game = Path.Combine(root, "mixedarch");
        string dist = Path.Combine(game, "distribution", "bin");
        string rootBin = Path.Combine(game, "bin");
        Directory.CreateDirectory(dist);
        Directory.CreateDirectory(rootBin);
        foreach (string dir in new[] { dist, rootBin })
        {
            await File.WriteAllTextAsync(Path.Combine(dir, "steam_api64.dll"), "x64");
            await File.WriteAllTextAsync(Path.Combine(dir, "steam_api.dll"), "x86");
        }
        await File.WriteAllTextAsync(Path.Combine(dist, "ui.exe"), "exe");

        GameScanResult scan = await new GameScanner().ScanAsync(game);
        Equal(GameArchitecture.X64, scan.Architecture, "Mixed folder is 64-bit");
        Equal(2, scan.SteamApiPaths.Count, "Both 64-bit copies found");
        Equal(2, scan.X86SteamApiPaths.Count, "Both 32-bit copies found");

        string artifacts = Path.Combine(root, "mixedarch-artifacts");
        Directory.CreateDirectory(Path.Combine(artifacts, "x64"));
        Directory.CreateDirectory(Path.Combine(artifacts, "x86"));
        await File.WriteAllTextAsync(Path.Combine(artifacts, "x64", "steam_api64.dll"), "uco64");
        await File.WriteAllTextAsync(Path.Combine(artifacts, "x86", "steam_api.dll"), "uco86");
        PatchPlan plan = new PatchPlanner(new ArtifactLocator(artifacts)).Create(scan, new PatchOptions { AppId = 480, OriginalAppId = 431960 });
        var replaced = plan.Operations.Where(o => o.Kind == PatchOperationKind.ReplaceFile && o.TargetPath.StartsWith(game, StringComparison.OrdinalIgnoreCase)).ToList();
        Equal(2, replaced.Count(o => Path.GetFileName(o.TargetPath) == "steam_api.dll" && o.SourcePath!.EndsWith(Path.Combine("x86", "steam_api.dll"))), "32-bit copies get the x86 build");
        Equal(2, replaced.Count(o => Path.GetFileName(o.TargetPath) == "steam_api64.dll" && o.SourcePath!.EndsWith(Path.Combine("x64", "steam_api64.dll"))), "64-bit copies get the x64 build");
        passed++;
    }

    private static GameScanResult FakeGame(string root) => new()
    {
        GameDirectory = root,
        Engine = EngineKind.Generic,
        Architecture = GameArchitecture.X64,
        SteamApiPath = Path.Combine(root, "bin", "steam_api64.dll"),
        ExecutablePath = Path.Combine(root, "bin", "game.exe"),
        ConfigDirectory = root,
        SteamStub = SteamStubStatus.NotDetected
    };

    private static void True(bool value, string name)
    {
        if (!value) throw new InvalidOperationException($"Assertion failed: {name}");
    }

    private static void Equal<T>(T expected, T actual, string name) where T : notnull
    {
        if (!EqualityComparer<T>.Default.Equals(expected, actual))
            throw new InvalidOperationException($"Assertion failed: {name}. Expected {expected}, got {actual}.");
    }
}
