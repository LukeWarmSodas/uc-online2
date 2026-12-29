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

    // --- absolute folder ---
    const std::string abs = base + "\\elsewhere";
    CreateDirectoryA(abs.c_str(), nullptr);
    CreateDirectoryA((abs + "\\777").c_str(), nullptr);
    WriteFile(ini, "[Workshop]\r\nFolder=" + abs + "\\\r\n777=\r\n");
    UcoWorkshop::Load(ini.c_str());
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
