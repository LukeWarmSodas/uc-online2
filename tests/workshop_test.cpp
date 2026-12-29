// Standalone exercise of include/workshop_store.h ([Workshop] items from a folder).
// Not part of the build: run it after touching workshop_store.h.
//
// Build and run:  tests\build_workshop_test.bat
#include <windows.h>
#include <cstdio>
#include <cstdint>
#include <string>

#include "workshop_store.h"

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { ++g_fail; printf("  FAIL line %d: %s\n", __LINE__, #cond); } } while (0)

static void WriteFile(const std::string& path, const std::string& data)
{
    FILE* f = nullptr; fopen_s(&f, path.c_str(), "wb");
    if (f) { fwrite(data.data(), 1, data.size(), f); fclose(f); }
}

static void RemoveTree(const std::string& dir)
{
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((dir + "\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            const std::string p = dir + "\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) RemoveTree(p); else DeleteFileA(p.c_str());
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(dir.c_str());
}

int main()
{
    char tmp[MAX_PATH]; GetTempPathA(MAX_PATH, tmp);
    const std::string base = std::string(tmp) + "uco_workshop_test";
    RemoveTree(base);
    CreateDirectoryA(base.c_str(), nullptr);
    const std::string ini = base + "\\union-crax.ini";

    // --- defaults: relative "uco_workshop", comments, junk keys, duplicates ---
    WriteFile(ini,
        "[Settings]\r\nAppId=480\r\n"
        "[Workshop]\r\n"
        "3861680154=Cartoon cursor ; inline comment\r\n"
        "3860381491=\r\n"
        "notanid=skip me\r\n"
        "12abc=skip me too\r\n"
        "3861680154=listed twice\r\n"
        "3859836045=Missing on disk\r\n");
    const std::string root = base + "\\uco_workshop";
    CreateDirectoryA(root.c_str(), nullptr);
    CreateDirectoryA((root + "\\3861680154").c_str(), nullptr);
    CreateDirectoryA((root + "\\3861680154\\sub").c_str(), nullptr);
    WriteFile(root + "\\3861680154\\project.json", std::string(100, 'a'));
    WriteFile(root + "\\3861680154\\sub\\cursor.png", std::string(250, 'b'));
    CreateDirectoryA((root + "\\3860381491").c_str(), nullptr);   // empty item folder

    UcoWorkshop::Load(ini.c_str());
    printf("relative folder, junk keys, duplicates\n");
    CHECK(UcoWorkshop::Active());
    CHECK(UcoWorkshop::Count() == 3);
    CHECK(UcoWorkshop::IdAt(0) == 3861680154ull);
    CHECK(UcoWorkshop::IdAt(1) == 3860381491ull);
    CHECK(UcoWorkshop::IdAt(2) == 3859836045ull);
    CHECK(UcoWorkshop::IdAt(3) == 0);
    CHECK(UcoWorkshop::RootFolder() == root);
    CHECK(!UcoWorkshop::Has(12));

    printf("state\n");
    CHECK(UcoWorkshop::State(3861680154ull) == (UcoWorkshop::kStateSubscribed | UcoWorkshop::kStateInstalled));
    CHECK(UcoWorkshop::State(3860381491ull) == (UcoWorkshop::kStateSubscribed | UcoWorkshop::kStateInstalled));
    CHECK(UcoWorkshop::State(3859836045ull) == UcoWorkshop::kStateSubscribed);   // listed, not on disk
    CHECK(UcoWorkshop::State(42) == 0);

    printf("subscribed list\n");
    uint64_t ids[8] = {};
    CHECK(UcoWorkshop::List(ids, 8) == 3);
    CHECK(ids[0] == 3861680154ull && ids[2] == 3859836045ull);
    uint64_t two[2] = {};
    CHECK(UcoWorkshop::List(two, 2) == 2);   // respects cMax
    CHECK(UcoWorkshop::List(nullptr, 8) == 0);

    printf("install info\n");
    uint64_t size = 0; uint32_t ts = 0; char folder[MAX_PATH] = {};
    CHECK(UcoWorkshop::InstallInfo(3861680154ull, &size, folder, sizeof(folder), &ts));
    CHECK(size == 350);                                     // nested files counted
    CHECK(std::string(folder) == root + "\\3861680154");
    CHECK(ts > 1700000000u);                                // a plausible Unix time
    char tiny[8] = {};
    CHECK(UcoWorkshop::InstallInfo(3861680154ull, nullptr, tiny, sizeof(tiny), nullptr));
    CHECK(strlen(tiny) == 7);                              // truncated, terminated
    CHECK(UcoWorkshop::InstallInfo(3860381491ull, &size, folder, sizeof(folder), &ts));
    CHECK(size == 0 && ts > 1700000000u);                   // empty folder: folder's own time
    CHECK(!UcoWorkshop::InstallInfo(3859836045ull, &size, folder, sizeof(folder), &ts));
    CHECK(!UcoWorkshop::InstallInfo(42, &size, folder, sizeof(folder), &ts));

    printf("download info\n");
    uint64_t done = 0, total = 0;
    CHECK(UcoWorkshop::DownloadInfo(3861680154ull, &done, &total) && done == 350 && total == 350);
    CHECK(!UcoWorkshop::DownloadInfo(3859836045ull, &done, &total));

    // Details for the local query answers.
    UcoWorkshop::Details det;
    CHECK(UcoWorkshop::DetailsOf(3861680154ull, det));
    CHECK(det.title == "Cartoon cursor" && det.installed);
    CHECK(det.totalSize == 350 && det.timestamp > 1700000000u);
    CHECK(det.primaryFile.empty() && det.primarySize == 350);   // a file AND a folder: no single file
    CHECK(UcoWorkshop::DetailsOf(3860381491ull, det));
    CHECK(det.title == "Workshop item 3860381491" && det.installed && det.totalSize == 0);
    CHECK(UcoWorkshop::DetailsOf(3859836045ull, det));
    CHECK(det.title == "Missing on disk" && !det.installed && det.totalSize == 0);
    CHECK(!UcoWorkshop::DetailsOf(42, det));

    // Steam metadata beside the folder (<root>\\<id>.ini + <id>.preview).
    WriteFile(root + "\\3861680154.ini",
        "[Item]\r\nTitle=From Steam\r\nDescription=Line one\\nLine two \\\\ ok\r\n"
        "Owner=76561199843706798\r\nTags=Pixel Art,Anime\r\nCreated=1797860776\r\nUpdated=1797860999\r\n"
        "VotesUp=13\r\nVotesDown=2\r\nPreviewUrl=https://example.invalid/p\r\nPreviewHandle=13131550288826557608\r\n");
    WriteFile(root + "\\3861680154.preview", std::string(40, 'p'));
    WriteFile(root + "\\3860381491.ini", "\xEF\xBB\xBF[Other]\r\nTitle=wrong\r\n[Item]\r\nTitle = Hollow \xC3\xA9\xE6\xBC\xA2\r\nPreviewHandle=99\r\n");   // BOM, UTF-8, no image on disk
    UcoWorkshop::Load(ini.c_str());   // metadata is cached per item; the DLL reads it once, after patching
    UcoWorkshop::Meta meta = UcoWorkshop::MetaOf(3861680154ull);
    CHECK(meta.title == "From Steam" && meta.owner == 76561199843706798ull);
    CHECK(meta.description == "Line one\nLine two \\ ok");
    CHECK(meta.tags == "Pixel Art,Anime" && meta.created == 1797860776u && meta.updated == 1797860999u);
    CHECK(meta.votesUp == 13 && meta.votesDown == 2 && meta.previewUrl == "https://example.invalid/p");
    CHECK(meta.previewHandle == 13131550288826557608ull && meta.previewSize == 40);
    CHECK(UcoWorkshop::MetaOf(3860381491ull).previewHandle == 0);      // image missing: no preview offered
    CHECK(UcoWorkshop::MetaOf(3859836045ull).owner == 0);              // no metadata file at all
    CHECK(UcoWorkshop::ItemForPreview(13131550288826557608ull) == 3861680154ull);
    CHECK(UcoWorkshop::ItemForPreview(99) == 0 && UcoWorkshop::ItemForPreview(0) == 0);
    CHECK(UcoWorkshop::DetailsOf(3861680154ull, det) && det.title == "Cartoon cursor");   // the ini name wins
    CHECK(UcoWorkshop::DetailsOf(3860381491ull, det) && det.title == "Hollow \xC3\xA9\xE6\xBC\xA2");   // else Steam's title, UTF-8 bytes intact

    // --- absolute folder ---
    const std::string abs = base + "\\elsewhere";
    CreateDirectoryA(abs.c_str(), nullptr);
    CreateDirectoryA((abs + "\\777").c_str(), nullptr);
    WriteFile(abs + "\\777\\skin.curskin", std::string(12, 'c'));
    WriteFile(ini, "[Workshop]\r\nFolder=" + abs + "\\\r\n777=\r\n");
    UcoWorkshop::Load(ini.c_str());
    {
        UcoWorkshop::Details one;
        CHECK(UcoWorkshop::DetailsOf(777, one));
        CHECK(one.primaryFile == "skin.curskin" && one.primarySize == 12 && one.totalSize == 12);   // single-file item
    }
    printf("absolute folder\n");
    CHECK(UcoWorkshop::RootFolder() == abs);                // trailing slash dropped
    CHECK(UcoWorkshop::Count() == 1 && UcoWorkshop::Installed(777));

    // --- relative custom folder with forward slashes ---
    CreateDirectoryA((base + "\\mods").c_str(), nullptr);
    CreateDirectoryA((base + "\\mods\\items").c_str(), nullptr);
    WriteFile(ini, "[Workshop]\r\nFolder=mods/items\r\n5=\r\n");
    UcoWorkshop::Load(ini.c_str());
    printf("relative custom folder\n");
    CHECK(UcoWorkshop::RootFolder() == base + "\\mods\\items");

    // --- no section / no ini: inactive ---
    WriteFile(ini, "[Settings]\r\nAppId=480\r\n");
    UcoWorkshop::Load(ini.c_str());
    printf("no [Workshop]\n");
    CHECK(!UcoWorkshop::Active() && UcoWorkshop::Count() == 0);
    UcoWorkshop::Load(nullptr);
    CHECK(!UcoWorkshop::Active());

    RemoveTree(base);
    if (g_fail) { printf("%d check(s) FAILED\n", g_fail); return 1; }
    printf("all checks passed\n");
    return 0;
}
