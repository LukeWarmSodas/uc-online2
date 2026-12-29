// ============================================================
// workshop_store.h -- [Workshop]: Steam Workshop items served from a local folder.
//
// WHY THIS EXISTS
// Steam keeps Workshop subscriptions per RUNNING app. Under UCO2 that is the
// spoofed AppId (480), so ISteamUGC reports Spacewar's subscriptions -- none --
// and a game's Workshop screen comes up empty, or its subscribed-items query
// fails outright (Wallpaper Engine: "QuerySubscribedItems: API call failed").
//
// So, like [DLC], the items are listed in the ini, and UCO2 answers the calls a
// game uses to find and load them:
//
//   [Workshop]
//   3861680154=Cartoon cursor    ; <published file id>=<optional name>
//   3860381491=
//   Folder=uco_workshop          ; optional; relative to the ini, or absolute
//
// Each item's files go in <Folder>\<id>\, exactly as Steam lays out
// steamapps\workshop\content\<appid>\<id>\ -- so a SteamCMD download can be
// copied (or pointed at) as-is.
//
// WHAT IS ANSWERED
//   GetNumSubscribedItems / GetSubscribedItems  -> the listed ids
//   GetItemState        -> Subscribed, plus Installed when the folder exists
//   GetItemInstallInfo  -> the folder, its size on disk and newest timestamp
//   GetItemDownloadInfo -> complete
//   DownloadItem        -> true, then DownloadItemResult_t (handled by the caller)
// Everything else (queries, titles, previews, votes) still goes to real Steam.
//
// GETTING THE FILES
// Workshop items for a paid game sit in an encrypted depot: SteamCMD downloads
// them only for an account that OWNS the game ("Missing decryption key"
// otherwise), subscribed or not. The patcher's SteamCMD button runs it with the
// user's own login; UCO2 itself never touches Steam credentials.
//
// Standalone: only <windows.h> and the STL, so tests/workshop_test.cpp can
// exercise it without the rest of UCO2.
// ============================================================
#pragma once

#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include <map>
#include <mutex>

class UcoWorkshop
{
public:
    struct Item
    {
        uint64_t    id = 0;
        std::string name;       // from the ini; informational only
    };

    // Steam's EItemState bits (isteamugc.h).
    enum : uint32_t
    {
        kStateSubscribed      = 1,
        kStateInstalled       = 4,
    };

    static void Load(const char* iniPath)
    {
        std::lock_guard<std::recursive_mutex> g(Lock());
        Items().clear();
        Cache().clear();
        Root().clear();
        if (!iniPath || !iniPath[0]) return;

        // Folder, relative to the ini's own directory unless absolute.
        char folder[MAX_PATH] = {};
        GetPrivateProfileStringA("Workshop", "Folder", "uco_workshop", folder, sizeof(folder), iniPath);
        Trim(folder);
        if (!folder[0]) strcpy_s(folder, "uco_workshop");
        std::string root;
        const bool absolute = (folder[0] && folder[1] == ':') ||
                              (folder[0] == '\\' && folder[1] == '\\');
        if (absolute) {
            root = folder;
        } else {
            std::string dir(iniPath);
            const size_t slash = dir.find_last_of("\\/");
            dir = (slash == std::string::npos) ? std::string(".") : dir.substr(0, slash);
            root = dir + "\\" + folder;
        }
        for (char& c : root) if (c == '/') c = '\\';
        while (root.size() > 3 && root.back() == '\\') root.pop_back();
        Root() = root;

        // Every key except Folder is "<published file id>=<name>". A null key
        // name yields the section's key names, double-null terminated.
        std::vector<char> keys(32768);
        const DWORD n = GetPrivateProfileStringA("Workshop", nullptr, "", keys.data(),
                                                 (DWORD)keys.size(), iniPath);
        if (!n) return;
        for (const char* k = keys.data(); *k; k += strlen(k) + 1) {
            if (_stricmp(k, "Folder") == 0) continue;
            char* end = nullptr;
            const uint64_t id = _strtoui64(k, &end, 10);
            if (!id || (end && *end)) continue;              // not a numeric id
            if (Find(id)) continue;                          // listed twice
            char name[256] = {};
            GetPrivateProfileStringA("Workshop", k, "", name, sizeof(name), iniPath);
            Trim(name);
            Item it; it.id = id; it.name = name;
            Items().push_back(it);
        }
    }

    static bool        Active() { std::lock_guard<std::recursive_mutex> g(Lock()); return !Items().empty(); }
    static uint32_t    Count()  { std::lock_guard<std::recursive_mutex> g(Lock()); return (uint32_t)Items().size(); }
    static std::string RootFolder() { std::lock_guard<std::recursive_mutex> g(Lock()); return Root(); }
    static bool        Has(uint64_t id) { std::lock_guard<std::recursive_mutex> g(Lock()); return Find(id) != nullptr; }

    static uint64_t IdAt(uint32_t i)
    {
        std::lock_guard<std::recursive_mutex> g(Lock());
        return i < Items().size() ? Items()[i].id : 0;
    }

    // GetSubscribedItems: copy up to cMax ids, return how many were written.
    static uint32_t List(uint64_t* out, uint32_t cMax)
    {
        std::lock_guard<std::recursive_mutex> g(Lock());
        uint32_t n = 0;
        for (const Item& it : Items()) {
            if (n >= cMax || !out) break;
            out[n++] = it.id;
        }
        return n;
    }

    static std::string FolderOf(uint64_t id)
    {
        std::lock_guard<std::recursive_mutex> g(Lock());
        char buf[32]; _ui64toa_s(id, buf, sizeof(buf), 10);
        return Root() + "\\" + buf;
    }

    static bool Installed(uint64_t id)
    {
        const DWORD a = GetFileAttributesA(FolderOf(id).c_str());
        return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
    }

    static uint32_t State(uint64_t id)
    {
        if (!Has(id)) return 0;
        return kStateSubscribed | (Installed(id) ? kStateInstalled : 0);
    }

    // GetItemInstallInfo. False (and nothing written) when the item is not
    // listed or its folder is missing -- Steam's answer for "not installed".
    static bool InstallInfo(uint64_t id, uint64_t* pSize, char* pFolder, uint32_t cchFolder,
                            uint32_t* pTimestamp)
    {
        if (!Has(id) || !Installed(id)) return false;
        const std::string folder = FolderOf(id);
        Stats s = StatsOf(id, folder);
        if (pSize) *pSize = s.size;
        if (pTimestamp) *pTimestamp = s.timestamp;
        if (pFolder && cchFolder) strncpy_s(pFolder, cchFolder, folder.c_str(), _TRUNCATE);
        return true;
    }

    // GetItemDownloadInfo: a local item is always fully "downloaded".
    static bool DownloadInfo(uint64_t id, uint64_t* pDone, uint64_t* pTotal)
    {
        if (!Has(id) || !Installed(id)) return false;
        const uint64_t size = StatsOf(id, FolderOf(id)).size;
        if (pDone) *pDone = size;
        if (pTotal) *pTotal = size;
        return true;
    }

private:
    struct Stats { uint64_t size = 0; uint32_t timestamp = 0; };

    static std::recursive_mutex&        Lock()  { static std::recursive_mutex m; return m; }
    static std::vector<Item>&           Items() { static std::vector<Item> v; return v; }
    static std::string&                 Root()  { static std::string s; return s; }
    static std::map<uint64_t, Stats>&   Cache() { static std::map<uint64_t, Stats> m; return m; }

    static const Item* Find(uint64_t id)
    {
        for (const Item& it : Items()) if (it.id == id) return &it;
        return nullptr;
    }

    static void Trim(char* s)
    {
        // Windows does not strip inline comments: cut at " ;" or " #".
        for (char* c = s; *c; ++c)
            if ((*c == ';' || *c == '#') && c > s && (c[-1] == ' ' || c[-1] == '\t')) { *c = 0; break; }
        char* p = s; while (*p == ' ' || *p == '\t') ++p;
        if (p != s) memmove(s, p, strlen(p) + 1);
        size_t n = strlen(s);
        while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = 0;
    }

    // Size on disk and newest write time (Unix seconds), walked once per item.
    static Stats StatsOf(uint64_t id, const std::string& folder)
    {
        {
            std::lock_guard<std::recursive_mutex> g(Lock());
            auto it = Cache().find(id);
            if (it != Cache().end()) return it->second;
        }
        Stats s;
        uint64_t newest = 0;
        Walk(folder, s.size, newest);
        if (!newest) {   // empty folder: use the folder's own time
            WIN32_FILE_ATTRIBUTE_DATA d = {};
            if (GetFileAttributesExA(folder.c_str(), GetFileExInfoStandard, &d))
                newest = ((uint64_t)d.ftLastWriteTime.dwHighDateTime << 32) | d.ftLastWriteTime.dwLowDateTime;
        }
        // FILETIME (100ns since 1601) -> Unix seconds.
        if (newest > 116444736000000000ull)
            s.timestamp = (uint32_t)((newest - 116444736000000000ull) / 10000000ull);
        std::lock_guard<std::recursive_mutex> g(Lock());
        Cache()[id] = s;
        return s;
    }

    static void Walk(const std::string& dir, uint64_t& size, uint64_t& newest)
    {
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA((dir + "\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            const uint64_t t = ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
            if (t > newest) newest = t;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                Walk(dir + "\\" + fd.cFileName, size, newest);
            else
                size += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
};
