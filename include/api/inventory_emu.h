// ============================================================
// UCOnline2 -- local ISteamInventory emulation (auto-grant + persist)
//
// UCO2 normally proxies ISteamInventory to real Steam, which under the spoofed
// AppId owns none of the game's items -- so purchases fail and nothing persists.
// With [Settings] InventoryAutoGrant=1, the flat ISteamInventory calls for
// PURCHASES, GRANTS and OWNED-ITEM reads are served from a per-game local file;
// everything else (RequestPrices / GetItemsWithPrices / item definitions) still
// passes through to real Steam, so a game's shop stays populated.
//
// Included into dllmain.cpp AFTER globals.h + callback_dispatcher.h + the SDK
// headers (relies on that include order, like api_flat.h). No SDK includes here.
// ============================================================
#pragma once
#include <cstdio>
#include <cstdint>
#include <ctime>
#include <map>
#include <vector>
#include <string>
#include <mutex>

namespace UcoInvEmu {

    static std::recursive_mutex s_lock;
    static bool s_enabled = false;
    static std::string s_file;
    static std::map<SteamItemDef_t, uint32_t> s_items;   // defid -> total quantity
    static std::map<SteamInventoryResult_t, std::vector<SteamItemDetails_t>> s_results;
    static SteamInventoryResult_t s_nextResult = 1;
    // hCall -> { iCallback, serialized result }. High range so it never collides
    // with a real Steam SteamAPICall_t.
    static std::map<SteamAPICall_t, std::pair<int, std::vector<uint8_t>>> s_calls;
    static SteamAPICall_t s_nextCall = 0x5000000000000000ULL;

    inline bool Enabled() { return s_enabled; }

    inline bool IsOurResult(SteamInventoryResult_t h) {
        std::lock_guard<std::recursive_mutex> g(s_lock);
        return s_results.find(h) != s_results.end();
    }
    inline bool IsOurCall(SteamAPICall_t h) {
        std::lock_guard<std::recursive_mutex> g(s_lock);
        return s_calls.find(h) != s_calls.end();
    }

    inline void Save() {
        FILE* f = nullptr; fopen_s(&f, s_file.c_str(), "wb");
        if (!f) return;
        for (auto& kv : s_items)
            if (kv.second) fprintf(f, "%d %u\n", (int)kv.first, kv.second);
        fclose(f);
    }
    inline void Load() {
        s_items.clear();
        FILE* f = nullptr; fopen_s(&f, s_file.c_str(), "rb");
        if (!f) return;
        int def; unsigned qty;
        while (fscanf_s(f, "%d %u", &def, &qty) == 2)
            if (qty) s_items[(SteamItemDef_t)def] = qty;
        fclose(f);
    }

    // iniPath is <game>\union-crax.ini; store the inventory beside it, keyed by
    // AppId so different games don't share an inventory.
    inline void Init(const char* iniPath, uint32_t appId) {
        if (!iniPath || !iniPath[0]) return;
        std::string dir(iniPath);
        size_t slash = dir.find_last_of("\\/");
        dir = (slash == std::string::npos) ? std::string(".") : dir.substr(0, slash);
        char name[64]; _snprintf_s(name, sizeof(name), _TRUNCATE, "\\uco_inventory_%u.txt", appId);
        s_file = dir + name;
        std::lock_guard<std::recursive_mutex> g(s_lock);
        Load();
        s_enabled = true;
        UCOLOG("[UCOnline2] Inventory emu active: %zu item stack(s) from %s",
            s_items.size(), s_file.c_str());
    }

    // Snapshot the local store into a fresh result handle.
    inline SteamInventoryResult_t MakeResult() {
        std::vector<SteamItemDetails_t> items;
        for (auto& kv : s_items) {
            SteamItemDetails_t d{};
            d.m_itemId = 0x100000000ULL | (uint64)(uint32)kv.first; // synthetic instance id
            d.m_iDefinition = kv.first;
            d.m_unQuantity = (uint16)(kv.second > 0xFFFFu ? 0xFFFFu : kv.second);
            d.m_unFlags = k_ESteamItemNoTrade;
            items.push_back(d);
        }
        SteamInventoryResult_t h = s_nextResult++;
        s_results[h] = std::move(items);
        return h;
    }

    inline void PostReady(SteamInventoryResult_t h) {
        SteamInventoryResultReady_t r{}; r.m_handle = h; r.m_result = k_EResultOK;
        GetDispatcher()->PostCallback(SteamInventoryResultReady_t::k_iCallback, &r, sizeof(r), g_ClientUser, false, 10);
        SteamInventoryFullUpdate_t u{}; u.m_handle = h;
        GetDispatcher()->PostCallback(SteamInventoryFullUpdate_t::k_iCallback, &u, sizeof(u), g_ClientUser, false, 12);
    }

    inline void GrantInternal(const SteamItemDef_t* defs, const uint32* qtys, uint32 n) {
        for (uint32 i = 0; i < n; ++i) {
            uint32 q = qtys ? qtys[i] : 1; if (!q) q = 1;
            s_items[defs[i]] += q;
        }
        Save();
    }

    // --- intercepted ISteamInventory operations -------------------------------

    inline bool GetAllItems(SteamInventoryResult_t* pResult) {
        std::lock_guard<std::recursive_mutex> g(s_lock);
        SteamInventoryResult_t h = MakeResult();
        if (pResult) *pResult = h;
        PostReady(h);
        return true;
    }

    inline bool GrantItems(const SteamItemDef_t* defs, const uint32* qtys, uint32 n, SteamInventoryResult_t* pResult) {
        std::lock_guard<std::recursive_mutex> g(s_lock);
        GrantInternal(defs, qtys, n);
        SteamInventoryResult_t h = MakeResult();
        if (pResult) *pResult = h;
        UCOLOG("[UCOnline2] Inventory: granted %u def(s), now %zu stack(s)", n, s_items.size());
        PostReady(h);
        return true;
    }

    inline bool AddPromoItem(SteamItemDef_t def, SteamInventoryResult_t* pResult) {
        uint32 one = 1; return GrantItems(&def, &one, 1, pResult);
    }

    inline bool ConsumeItem(SteamItemInstanceID_t itemId, uint32 qty, SteamInventoryResult_t* pResult) {
        std::lock_guard<std::recursive_mutex> g(s_lock);
        SteamItemDef_t def = (SteamItemDef_t)(uint32)(itemId & 0xFFFFFFFFULL);
        auto it = s_items.find(def);
        if (it != s_items.end()) {
            if (!qty || qty >= it->second) s_items.erase(it);
            else it->second -= qty;
            Save();
        }
        SteamInventoryResult_t h = MakeResult();
        if (pResult) *pResult = h;
        PostReady(h);
        return true;
    }

    // StartPurchase: auto-succeed, grant locally, and deliver the async
    // SteamInventoryStartPurchaseResult_t call result (see GetAPICallResult).
    inline SteamAPICall_t StartPurchase(const SteamItemDef_t* defs, const uint32* qtys, uint32 n) {
        std::lock_guard<std::recursive_mutex> g(s_lock);
        GrantInternal(defs, qtys, n);
        SteamAPICall_t hCall = s_nextCall++;
        SteamInventoryStartPurchaseResult_t res{};
        res.m_result = k_EResultOK;
        res.m_ulOrderID = (uint64)hCall;
        res.m_ulTransID = (uint64)hCall;
        std::vector<uint8_t> data(sizeof(res));
        memcpy(data.data(), &res, sizeof(res));
        s_calls[hCall] = { (int)SteamInventoryStartPurchaseResult_t::k_iCallback, std::move(data) };

        SteamAPICallCompleted_t done{};
        done.m_hAsyncCall = hCall;
        done.m_iCallback = SteamInventoryStartPurchaseResult_t::k_iCallback;
        done.m_cubParam = sizeof(SteamInventoryStartPurchaseResult_t);
        GetDispatcher()->PostCallback(SteamAPICallCompleted_t::k_iCallback, &done, sizeof(done), g_ClientUser, false, 10);
        UCOLOG("[UCOnline2] Inventory: auto-approved StartPurchase of %u def(s) -> call %llu", n, (unsigned long long)hCall);
        return hCall;
    }

    // --- item shop: prices served from a file the patcher saves ---------------
    //
    // [Settings] ItemShop=true. Steam answers RequestPrices with AccessDenied for
    // the spoofed AppId, so a game's shop comes up empty -- and some games take an
    // empty shop to mean Steam is broken (DEVOUR: "Failed to connect. Please exit
    // the game and restart Steam."). The patcher saves the game's item ids and
    // prices from Steam's public item store to uco_itemshop_<appid>.txt beside the
    // ini, and RequestPrices / GetItemsWithPrices / GetItemPrice are answered from
    // it. Independent of InventoryAutoGrant: that one owns purchases and owned items.
    //
    // File format (the patcher writes it; see ItemShop.cs):
    //   ; comment lines
    //   currency=USD
    //   <defid> <current price> <base price>      prices in cents
    struct ShopItem { SteamItemDef_t def; uint64 current; uint64 base; };
    static bool s_shopEnabled = false;
    static std::vector<ShopItem> s_shop;
    static char s_currency[4] = "USD";

    inline bool ShopEnabled() { return s_shopEnabled; }

    inline void InitShop(const char* iniPath, uint32_t appId) {
        if (!iniPath || !iniPath[0]) return;
        std::string dir(iniPath);
        size_t slash = dir.find_last_of("\\/");
        dir = (slash == std::string::npos) ? std::string(".") : dir.substr(0, slash);
        char name[64]; _snprintf_s(name, sizeof(name), _TRUNCATE, "\\uco_itemshop_%u.txt", appId);
        std::string path = dir + name;

        std::lock_guard<std::recursive_mutex> g(s_lock);
        s_shop.clear();
        FILE* f = nullptr; fopen_s(&f, path.c_str(), "rb");
        if (!f) {
            UCOLOG("[UCOnline2] ItemShop is on but %s is missing -- re-run the patcher with 'Fill item shop' on", path.c_str());
            return;
        }
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            if (line[0] == ';' || line[0] == '#') continue;
            char cur[8] = {};
            if (sscanf_s(line, "currency=%3s", cur, (unsigned)sizeof(cur)) == 1) {
                memcpy(s_currency, cur, 3); s_currency[3] = 0;
                continue;
            }
            int def; unsigned long long now, base;
            int n = sscanf_s(line, "%d %llu %llu", &def, &now, &base);
            if (n >= 2 && def > 0) s_shop.push_back({ (SteamItemDef_t)def, now, n == 3 ? base : now });
        }
        fclose(f);
        s_shopEnabled = true;
        UCOLOG("[UCOnline2] ItemShop: %zu priced item(s) in %s from %s", s_shop.size(), s_currency, path.c_str());
    }

    // Queue an async call result of our own and announce it (same path as
    // StartPurchase): GetAPICallResult / CCallResult pick it up by hCall.
    inline SteamAPICall_t QueueCall(int iCallback, const void* data, uint32 size) {
        SteamAPICall_t hCall = s_nextCall++;
        s_calls[hCall] = { iCallback, std::vector<uint8_t>((const uint8_t*)data, (const uint8_t*)data + size) };
        SteamAPICallCompleted_t done{};
        done.m_hAsyncCall = hCall;
        done.m_iCallback = iCallback;
        done.m_cubParam = size;
        GetDispatcher()->PostCallback(SteamAPICallCompleted_t::k_iCallback, &done, sizeof(done), g_ClientUser, false, 10);
        return hCall;
    }

    inline SteamAPICall_t RequestPrices() {
        std::lock_guard<std::recursive_mutex> g(s_lock);
        SteamInventoryRequestPricesResult_t res{};
        res.m_result = k_EResultOK;
        memcpy(res.m_rgchCurrency, s_currency, 4);
        SteamAPICall_t h = QueueCall(SteamInventoryRequestPricesResult_t::k_iCallback, &res, sizeof(res));
        UCOLOG("[UCOnline2] ItemShop: RequestPrices -> %zu item(s) in %s (call %llu)", s_shop.size(), s_currency, (unsigned long long)h);
        return h;
    }

    inline uint32 GetNumItemsWithPrices() {
        std::lock_guard<std::recursive_mutex> g(s_lock);
        return (uint32)s_shop.size();
    }

    inline bool GetItemsWithPrices(SteamItemDef_t* defs, uint64* current, uint64* base, uint32 len) {
        std::lock_guard<std::recursive_mutex> g(s_lock);
        if (!defs) return false;
        uint32 n = len < (uint32)s_shop.size() ? len : (uint32)s_shop.size();
        for (uint32 i = 0; i < n; ++i) {
            defs[i] = s_shop[i].def;
            if (current) current[i] = s_shop[i].current;
            if (base) base[i] = s_shop[i].base;
        }
        return true;
    }

    inline bool GetItemPrice(SteamItemDef_t def, uint64* current, uint64* base) {
        std::lock_guard<std::recursive_mutex> g(s_lock);
        for (auto& it : s_shop)
            if (it.def == def) {
                if (current) *current = it.current;
                if (base) *base = it.base;
                return true;
            }
        return false;
    }

    // --- result accessors (only ever called for our own handles) --------------

    inline EResult GetResultStatus(SteamInventoryResult_t) { return k_EResultOK; }

    inline bool GetResultItems(SteamInventoryResult_t h, SteamItemDetails_t* pOut, uint32* pCount) {
        std::lock_guard<std::recursive_mutex> g(s_lock);
        auto it = s_results.find(h);
        if (it == s_results.end() || !pCount) return false;
        uint32 avail = (uint32)it->second.size();
        if (!pOut) { *pCount = avail; return true; }
        uint32 copy = *pCount < avail ? *pCount : avail;
        for (uint32 i = 0; i < copy; ++i) pOut[i] = it->second[i];
        *pCount = copy;
        return true;
    }

    inline bool GetResultItemProperty(SteamInventoryResult_t, uint32, const char*, char* pchValue, uint32* punValueSize) {
        if (punValueSize) { if (pchValue && *punValueSize) pchValue[0] = '\0'; *punValueSize = 1; }
        return false; // no per-item properties in this first version
    }

    inline uint32 GetResultTimestamp(SteamInventoryResult_t) { return (uint32)time(nullptr); }
    inline bool CheckResultSteamID(SteamInventoryResult_t, class CSteamID) { return true; }

    inline void DestroyResult(SteamInventoryResult_t h) {
        std::lock_guard<std::recursive_mutex> g(s_lock);
        s_results.erase(h);
    }

    // --- async call-result delivery (only for our synthetic hCalls) -----------

    inline bool IsAPICallCompleted(SteamAPICall_t, bool* pbFailed) {
        if (pbFailed) *pbFailed = false;
        return true; // ours complete immediately
    }

    inline bool GetAPICallResult(SteamAPICall_t hCall, void* pBuf, int cubBuf, int /*iExpected*/, bool* pbFailed) {
        std::lock_guard<std::recursive_mutex> g(s_lock);
        auto it = s_calls.find(hCall);
        if (it == s_calls.end()) return false;
        if (pbFailed) *pbFailed = false;
        int n = (int)it->second.second.size();
        if (pBuf && cubBuf >= n) memcpy(pBuf, it->second.second.data(), n);
        return true;
    }
}
