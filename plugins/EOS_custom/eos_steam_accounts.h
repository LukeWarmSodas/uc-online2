// [EOS] SteamAccounts -- for games that ask Epic which STEAM account a player has.
//
// A Device ID login has no linked platform account, so every lookup of an anonymous
// player comes back empty. Absolum needs at least one entry before it will read the
// player's Steam id from the lobby's own member metadata ("accountId"); without it
// the host logs "Missing StoreID for user <...>" every frame and drops the joiner.
//
// So: when Epic was asked about a player and knows of no linked account at all,
// report a single Steam one. Players with a genuine link keep Epic's answer.
//
// LIMIT: only the LOCAL player's SteamID is real. Epic does not hand out a Device ID
// user's display name either, so a remote player gets a stable made-up SteamID. Games
// that take the id from here (rather than from their own lobby data) need a transport
// for the real one, e.g. a lobby member attribute.
//
// Included by EOS_custom_plugin.cpp after eos_auth_fallback.h. x64 only.
#pragma once
#include <set>
#include <string>

typedef void* EOS_ProductUserId;

// Layouts checked against Epic's own C# bindings (com.Epic.OnlineServices).
struct EosExternalAccountInfo {      // EOS_Connect_ExternalAccountInfo
    int32_t           ApiVersion;
    EOS_ProductUserId ProductUserId;
    const char*       DisplayName;
    const char*       AccountId;
    int32_t           AccountIdType;
    int64_t           LastLoginTime;
};
static_assert(offsetof(EosExternalAccountInfo, LastLoginTime) == 40, "EOS ABI");

// Every per-user lookup starts { ApiVersion, TargetUserId, <selector> }.
struct EosUserLookup {
    int32_t           ApiVersion;
    EOS_ProductUserId TargetUserId;
    union { uint32_t Index; int32_t Type; const char* AccountId; };
};
struct EosIdMappingOptions {         // EOS_Connect_GetProductUserIdMappingOptions
    int32_t           ApiVersion;
    EOS_ProductUserId LocalUserId;
    int32_t           AccountIdType;
    EOS_ProductUserId TargetUserId;
};
struct EosQueryMappingsOptions {     // EOS_Connect_QueryProductUserIdMappingsOptions
    int32_t            ApiVersion;
    EOS_ProductUserId  LocalUserId;
    int32_t            AccountIdType_DEPRECATED;
    EOS_ProductUserId* ProductUserIds;
    uint32_t           Count;
};

static const int EOS_EAT_STEAM        = 1;
static const int EOS_RC_NotFound      = 18;
static const int EOS_RC_LimitExceeded = 20;

typedef uint32_t(__cdecl* Fn_AcctCount)(void*, const EosUserLookup*);
typedef int32_t (__cdecl* Fn_AcctCopy)(void*, const EosUserLookup*, EosExternalAccountInfo**);
typedef void    (__cdecl* Fn_AcctRelease)(EosExternalAccountInfo*);
typedef int32_t (__cdecl* Fn_IdMapping)(void*, const EosIdMappingOptions*, char*, int32_t*);
typedef int32_t (__cdecl* Fn_PuidToString)(EOS_ProductUserId, char*, int32_t*);
typedef EOS_ProductUserId (__cdecl* Fn_LoggedInUser)(void*, int32_t);

static Fn_AcctCount    g_o_AcctCount = nullptr;
static Fn_AcctCopy     g_o_AcctByIndex = nullptr;
static Fn_AcctCopy     g_o_AcctByType = nullptr;
static Fn_AcctCopy     g_o_AcctById = nullptr;
static Fn_AcctCopy     g_o_AcctUserInfo = nullptr;
static Fn_AcctRelease  g_o_AcctRelease = nullptr;
static Fn_IdMapping    g_o_IdMapping = nullptr;
static Fn_EosOp        g_o_QueryMappings = nullptr;
static Fn_PuidToString g_pfn_PuidToString = nullptr;
static Fn_LoggedInUser g_pfn_LoggedInUser = nullptr;

static CRITICAL_SECTION                  g_AcctCs;
static std::set<std::string>             g_AcctQueried;   // Epic has answered for these
static std::set<std::string>             g_AcctLogged;    // logged once each
static std::set<EosExternalAccountInfo*> g_AcctOurs;      // ours to free, not the SDK's

// One block, so a single delete frees the strings with it.
struct FakeAcct { EosExternalAccountInfo Info; char Id[24]; char Name[64]; };
static_assert(offsetof(FakeAcct, Info) == 0, "freed through the Info pointer");

static std::string PuidStr(EOS_ProductUserId id)
{
    char buf[64] = {}; int32_t len = sizeof(buf);
    return (id && g_pfn_PuidToString && g_pfn_PuidToString(id, buf, &len) == 0) ? buf : "";
}

static FARPROC SteamFlat(const char* name)
{
    HMODULE h = GetModuleHandleA("steam_api64.dll");
    return h ? GetProcAddress(h, name) : nullptr;
}

static uint64_t SteamIdFor(const std::string& puid, bool local)
{
    if (local && g_pSteamUser) {
        auto f = (uint64_t(*)(void*))SteamFlat("SteamAPI_ISteamUser_GetSteamID");
        if (uint64_t id = f ? f(g_pSteamUser) : 0) return id;
    }
    uint32_t h = 2166136261u;                                     // FNV-1a
    for (char c : puid) h = (h ^ (uint8_t)c) * 16777619u;
    // Public, individual. The high bit keeps it clear of accounts Steam has handed out,
    // so a game that fetches an avatar for it does not show some stranger's.
    return 0x0110000100000000ull | 0x80000000u | h;
}

// Should we answer for this player? Only once Epic has, and has no account for them.
static bool NeedsSteamAccount(void* H, EOS_ProductUserId id, std::string& puid, bool& local)
{
    if (!InterlockedCompareExchange(&g_bDoDeviceIdLogin, 0, 0) || !g_o_AcctCount) return false;
    puid = PuidStr(id);
    if (puid.empty()) return false;
    EosUserLookup q = {}; q.ApiVersion = 1; q.TargetUserId = id;
    if (g_o_AcctCount(H, &q) != 0) return false;
    local = g_pfn_LoggedInUser && PuidStr(g_pfn_LoggedInUser(H, 0)) == puid;

    EnterCriticalSection(&g_AcctCs);
    const bool yes = local || g_AcctQueried.count(puid) != 0;
    const bool first = yes && g_AcctLogged.insert(puid).second;
    LeaveCriticalSection(&g_AcctCs);
    if (first)
        LOG("[EOSAuth] SteamAccounts: %s player %s has no linked account -- reporting a Steam one.",
            local ? "local" : "remote", puid.c_str());
    return yes;
}

static int32_t GiveSteamAccount(EOS_ProductUserId id, const std::string& puid, bool local,
                                EosExternalAccountInfo** out)
{
    FakeAcct* a = new FakeAcct{};
    sprintf_s(a->Id, "%llu", (unsigned long long)SteamIdFor(puid, local));
    const char* name = nullptr;
    if (local && g_pSteamFriends) {
        auto f = (const char*(*)(void*))SteamFlat("SteamAPI_ISteamFriends_GetPersonaName");
        name = f ? f(g_pSteamFriends) : nullptr;
    }
    strncpy_s(a->Name, (name && *name) ? name : "Player", _TRUNCATE);
    a->Info = { 1, id, a->Name, a->Id, EOS_EAT_STEAM, -1 /* EOS_CONNECT_TIME_UNDEFINED */ };
    EnterCriticalSection(&g_AcctCs);
    g_AcctOurs.insert(&a->Info);
    LeaveCriticalSection(&g_AcctCs);
    *out = &a->Info;
    return EOS_RC_Success;
}

static uint32_t __cdecl Hooked_AcctCount(void* H, const EosUserLookup* o)
{
    uint32_t n = g_o_AcctCount(H, o);
    std::string p; bool local = false;
    return (!n && o && NeedsSteamAccount(H, o->TargetUserId, p, local)) ? 1 : n;
}

// The four Copy calls differ only in which account they select.
template <typename Match>
static int32_t AcctCopy(Fn_AcctCopy orig, void* H, const EosUserLookup* o, EosExternalAccountInfo** out, Match match)
{
    int32_t rc = orig(H, o, out);
    if (rc != EOS_RC_NotFound || !o || !out) return rc;
    std::string p; bool local = false;
    if (!NeedsSteamAccount(H, o->TargetUserId, p, local) || !match(p, local)) return rc;
    return GiveSteamAccount(o->TargetUserId, p, local, out);
}
static int32_t __cdecl Hooked_AcctByIndex(void* H, const EosUserLookup* o, EosExternalAccountInfo** out)
{ return AcctCopy(g_o_AcctByIndex, H, o, out, [&](const std::string&, bool) { return o->Index == 0; }); }
static int32_t __cdecl Hooked_AcctByType(void* H, const EosUserLookup* o, EosExternalAccountInfo** out)
{ return AcctCopy(g_o_AcctByType, H, o, out, [&](const std::string&, bool) { return o->Type == EOS_EAT_STEAM; }); }
static int32_t __cdecl Hooked_AcctById(void* H, const EosUserLookup* o, EosExternalAccountInfo** out)
{
    return AcctCopy(g_o_AcctById, H, o, out, [&](const std::string& p, bool local) {
        return o->AccountId && std::to_string(SteamIdFor(p, local)) == o->AccountId; });
}
static int32_t __cdecl Hooked_AcctUserInfo(void* H, const EosUserLookup* o, EosExternalAccountInfo** out)
{ return AcctCopy(g_o_AcctUserInfo, H, o, out, [](const std::string&, bool) { return true; }); }

static void __cdecl Hooked_AcctRelease(EosExternalAccountInfo* p)
{
    EnterCriticalSection(&g_AcctCs);
    const bool ours = g_AcctOurs.erase(p) != 0;
    LeaveCriticalSection(&g_AcctCs);
    if (ours) delete (FakeAcct*)p;
    else      g_o_AcctRelease(p);
}

static int32_t __cdecl Hooked_IdMapping(void* H, const EosIdMappingOptions* o, char* buf, int32_t* len)
{
    int32_t rc = g_o_IdMapping(H, o, buf, len);
    if (rc != EOS_RC_NotFound || !o || !len || o->AccountIdType != EOS_EAT_STEAM) return rc;
    std::string p; bool local = false;
    if (!NeedsSteamAccount(H, o->TargetUserId, p, local)) return rc;
    const std::string id = std::to_string(SteamIdFor(p, local));
    const int32_t need = (int32_t)id.size() + 1, have = *len;
    *len = need;
    if (!buf || have < need) return EOS_RC_LimitExceeded;
    memcpy(buf, id.c_str(), need);
    return EOS_RC_Success;
}

struct QueryCtx { void* cd; Fn_EosCb cb; std::vector<std::string> puids; };
static void __cdecl OnQueryMappings(const void* d)      // { ResultCode, ClientData, LocalUserId }
{
    struct Info { int32_t rc; void* cd; EOS_ProductUserId local; } i = *(const Info*)d;
    QueryCtx* c = (QueryCtx*)i.cd;
    if (i.rc == EOS_RC_Success) {
        EnterCriticalSection(&g_AcctCs);
        g_AcctQueried.insert(c->puids.begin(), c->puids.end());
        LeaveCriticalSection(&g_AcctCs);
    }
    i.cd = c->cd;
    if (c->cb) c->cb(&i);
    delete c;
}
static void __cdecl Hooked_QueryMappings(void* H, const void* O, void* CD, void* CB)
{
    const EosQueryMappingsOptions* o = (const EosQueryMappingsOptions*)O;
    QueryCtx* c = new QueryCtx{ CD, (Fn_EosCb)CB, {} };
    if (o && o->ProductUserIds)
        for (uint32_t i = 0; i < o->Count; ++i) c->puids.push_back(PuidStr(o->ProductUserIds[i]));
    g_o_QueryMappings(H, O, c, (void*)&OnQueryMappings);
}

// --- EOS_Connect_VerifyIdToken --------------------------------------------
//
// Some games (7 Days to Die) verify their OWN id token right after login and
// refuse to finish unless the callback reports a linked external account:
//
//     else if (!_callbackData.IsAccountInfoPresent)
//         Log.Error("[EOS] VerifyIdToken failed: No account info");   // login dies
//
// A Device ID user has no linked account, so EOS verifies the token (Success)
// but with IsAccountInfoPresent=false. We fill in a Steam account -- the local
// player's real SteamID -- so the game accepts its own identity and logs in.
//
// This is the login-identity counterpart of the account-lookup hooks above:
// same fiction (anonymous user has a Steam account), a different EOS call.
//
// Callback-info layout from Epic's C# bindings (Connect.VerifyIdTokenCallbackInfo):
//   +0 ResultCode(i32) +8 ClientData +16 ProductUserId +24 IsAccountInfoPresent(i32)
//   +28 AccountIdType(i32) +32 AccountId +40 Platform +48 DeviceType ...
static Fn_EosOp g_o_VerifyIdToken = nullptr;
static void*    g_VerifyHandle = nullptr;   // Connect handle, for GetLoggedInUserByIndex

struct VerifyCtx { void* cd; Fn_EosCb cb; std::string id; };

static void __cdecl OnVerifyIdToken(const void* d)
{
    uint8_t* p = (uint8_t*)d;                       // the SDK's own callback struct, writable
    VerifyCtx* c = *(VerifyCtx**)(p + 8);
    const int32_t rc = *(const int32_t*)p;
    int32_t* present = (int32_t*)(p + 24);

    // Only our own anonymous user, only when Epic really gave no account.
    if (rc == EOS_RC_Success && *present == 0 &&
        InterlockedCompareExchange(&g_bDoDeviceIdLogin, 0, 0)) {
        EOS_ProductUserId puid = *(EOS_ProductUserId*)(p + 16);
        std::string ps = PuidStr(puid);
        const bool local = g_pfn_LoggedInUser && !ps.empty() &&
                           PuidStr(g_pfn_LoggedInUser(g_VerifyHandle, 0)) == ps;
        if (!ps.empty()) {
            c->id = std::to_string(SteamIdFor(ps, local));
            *present                      = 1;                   // IsAccountInfoPresent
            *(int32_t*)(p + 28)           = EOS_EAT_STEAM;       // AccountIdType
            *(const char**)(p + 32)       = c->id.c_str();       // AccountId (real SteamID)
            *(const char**)(p + 40)       = "STEAM";             // Platform
            EnterCriticalSection(&g_AcctCs);
            const bool first = g_AcctLogged.insert("verify:" + ps).second;
            LeaveCriticalSection(&g_AcctCs);
            if (first)
                LOG("[EOSAuth] SteamAccounts: VerifyIdToken for %s player %s had no account "
                    "-- reporting Steam %s.", local ? "local" : "remote", ps.c_str(), c->id.c_str());
        }
    }
    *(void**)(p + 8) = c->cd;        // restore the game's ClientData
    if (c->cb) c->cb(p);
    delete c;                        // c->id outlives the game's synchronous marshal above
}

static void __cdecl Hooked_VerifyIdToken(void* H, const void* O, void* CD, void* CB)
{
    g_VerifyHandle = H;
    g_o_VerifyIdToken(H, O, new VerifyCtx{ CD, (Fn_EosCb)CB, {} }, (void*)&OnVerifyIdToken);
}

static void InstallSteamAccountHooks(HMODULE hEos)
{
    InitializeCriticalSection(&g_AcctCs);
    g_pfn_PuidToString = (Fn_PuidToString)GetProcAddress(hEos, "EOS_ProductUserId_ToString");
    g_pfn_LoggedInUser = (Fn_LoggedInUser)GetProcAddress(hEos, "EOS_Connect_GetLoggedInUserByIndex");

    struct { const char* name; void* hook; void** orig; } hooks[] = {
        // Release first: nothing of ours may ever reach the SDK's own one.
        { "EOS_Connect_ExternalAccountInfo_Release",                 (void*)&Hooked_AcctRelease,   (void**)&g_o_AcctRelease },
        { "EOS_Connect_QueryProductUserIdMappings",                  (void*)&Hooked_QueryMappings, (void**)&g_o_QueryMappings },
        { "EOS_Connect_GetProductUserExternalAccountCount",          (void*)&Hooked_AcctCount,     (void**)&g_o_AcctCount },
        { "EOS_Connect_CopyProductUserExternalAccountByIndex",       (void*)&Hooked_AcctByIndex,   (void**)&g_o_AcctByIndex },
        { "EOS_Connect_CopyProductUserExternalAccountByAccountType", (void*)&Hooked_AcctByType,    (void**)&g_o_AcctByType },
        { "EOS_Connect_CopyProductUserExternalAccountByAccountId",   (void*)&Hooked_AcctById,      (void**)&g_o_AcctById },
        { "EOS_Connect_CopyProductUserInfo",                         (void*)&Hooked_AcctUserInfo,  (void**)&g_o_AcctUserInfo },
        { "EOS_Connect_GetProductUserIdMapping",                     (void*)&Hooked_IdMapping,     (void**)&g_o_IdMapping },
    };
    int ok = 0;
    for (auto& k : hooks) {
        void* fn = (void*)GetProcAddress(hEos, k.name);
        if (fn && MH_CreateHook(fn, k.hook, k.orig) == MH_OK && MH_EnableHook(fn) == MH_OK) { ++ok; continue; }
        LOG("[EOSAuth] %s: %s", k.name, fn ? "hook failed" : "not exported");
        if (k.orig == (void**)&g_o_AcctRelease) { LOG("[EOSAuth] SteamAccounts disabled."); return; }
    }
    LOG("[EOSAuth] SteamAccounts: %d account lookup hooks installed.", ok);

    // VerifyIdToken is async (wraps the completion delegate), so it is not a
    // plain replacement like the lookups above -- install it on its own.
    void* fn = (void*)GetProcAddress(hEos, "EOS_Connect_VerifyIdToken");
    if (fn && MH_CreateHook(fn, (void*)&Hooked_VerifyIdToken, (void**)&g_o_VerifyIdToken) == MH_OK
           && MH_EnableHook(fn) == MH_OK)
        LOG("[EOSAuth] SteamAccounts: VerifyIdToken hook installed.");
    else
        LOG("[EOSAuth] EOS_Connect_VerifyIdToken: %s", fn ? "hook failed" : "not exported");
}
