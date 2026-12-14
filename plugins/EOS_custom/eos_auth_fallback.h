// [EOS] AnonAuth -- for games that log in to an EPIC ACCOUNT first.
//
// Older EOS games hand a Steam ticket straight to EOS_Connect_Login, which the
// plugin swaps for an anonymous Device ID login. Newer ones (Risk of Rain 2) go
//     EOS_Auth_Login (Steam ticket -> Epic account) -> EOS_Connect_Login (type EPIC)
// and never reach the second call when the first fails -- which it always does with
// a ticket issued for the spoofed AppId (EOS_Auth_ExternalAuthInvalid). No Connect
// login means no ProductUserId, and lobbies fail with EOS_InvalidUser.
//
// Device ID is a Connect-only credential, so it cannot be swapped into Auth_Login.
// Instead: let the real Auth login run, and only if it FAILS report success with a
// placeholder Epic account. The game carries on to EOS_Connect_Login, where the
// existing Device ID swap takes over. The placeholder is purely local: Epic never
// issued it, so friends, presence and overlay invites do not work on it.
//
// Included by EOS_custom_plugin.cpp after the logger and IsReadable are defined.
// x64 only, like the plugin.
#pragma once
#include <stddef.h>
#include <vector>

typedef void* EOS_HAuth;
typedef void* EOS_EpicAccountId;

// Layouts checked against Epic's own C# bindings (com.Epic.OnlineServices).
struct EosAuthLoginInfo {            // EOS_Auth_LoginCallbackInfo
    int32_t           ResultCode;
    void*             ClientData;
    EOS_EpicAccountId LocalUserId;
    const void*       PinGrantInfo;
    void*             ContinuanceToken;
    const void*       FeatureRestricted;
    EOS_EpicAccountId SelectedAccountId;
};
static_assert(offsetof(EosAuthLoginInfo, SelectedAccountId) == 48, "EOS ABI");

struct EosAuthToken {                // EOS_Auth_Token
    int32_t           ApiVersion;
    const char*       App;
    const char*       ClientId;
    EOS_EpicAccountId AccountId;
    const char*       AccessToken;
    double            ExpiresIn;
    const char*       ExpiresAt;
    int32_t           AuthType;
    const char*       RefreshToken;
    double            RefreshExpiresIn;
    const char*       RefreshExpiresAt;
};
static_assert(offsetof(EosAuthToken, RefreshExpiresAt) == 80, "EOS ABI");

struct EosIdToken {                  // EOS_Auth_IdToken
    int32_t           ApiVersion;
    EOS_EpicAccountId AccountId;
    const char*       JsonWebToken;
};

struct EosLoginStatusChanged {       // EOS_Auth_LoginStatusChangedCallbackInfo
    void*             ClientData;
    EOS_EpicAccountId LocalUserId;
    int32_t           PrevStatus;
    int32_t           CurrentStatus;
};

static const int EOS_RC_Success        = 0;
static const int EOS_RC_NoConnection   = 1;
static const int EOS_RC_AlreadyPending = 9;
static const int EOS_LS_LoggedIn       = 2;

typedef void    (__cdecl* Fn_EosCb)(const void* Data);
typedef void    (__cdecl* Fn_EosOp)(void* H, const void* O, void* CD, void* CB);
typedef int32_t (__cdecl* Fn_AuthStatus)(EOS_HAuth, EOS_EpicAccountId);
typedef int32_t (__cdecl* Fn_AuthCount)(EOS_HAuth);
typedef EOS_EpicAccountId (__cdecl* Fn_AuthByIndex)(EOS_HAuth, int32_t);
typedef int32_t (__cdecl* Fn_AuthCopyToken)(EOS_HAuth, const void*, EOS_EpicAccountId, EosAuthToken**);
typedef int32_t (__cdecl* Fn_AuthCopyIdToken)(EOS_HAuth, const void*, EosIdToken**);
typedef void    (__cdecl* Fn_AuthRelease)(void*);
typedef int32_t (__cdecl* Fn_AuthSelected)(EOS_HAuth, EOS_EpicAccountId, EOS_EpicAccountId*);
typedef uint32_t(__cdecl* Fn_AuthMergedCount)(EOS_HAuth, EOS_EpicAccountId);
typedef EOS_EpicAccountId (__cdecl* Fn_AuthMergedByIndex)(EOS_HAuth, EOS_EpicAccountId, uint32_t);
typedef uint64_t(__cdecl* Fn_AuthAddNotify)(EOS_HAuth, const void*, void*, void*);
typedef void    (__cdecl* Fn_AuthRemoveNotify)(EOS_HAuth, uint64_t);
typedef EOS_EpicAccountId (__cdecl* Fn_EpicIdFromString)(const char*);
typedef int32_t (__cdecl* Fn_IsComplete)(int32_t);

static Fn_EosOp             g_o_AuthLogin = nullptr;
static Fn_EosOp             g_o_AuthLogout = nullptr;
static Fn_AuthStatus        g_o_AuthStatus = nullptr;
static Fn_AuthCount         g_o_AuthCount = nullptr;
static Fn_AuthByIndex       g_o_AuthByIndex = nullptr;
static Fn_AuthCopyToken     g_o_AuthCopyToken = nullptr;
static Fn_AuthCopyIdToken   g_o_AuthCopyIdToken = nullptr;
static Fn_AuthRelease       g_o_AuthTokenRelease = nullptr;
static Fn_AuthRelease       g_o_AuthIdTokenRelease = nullptr;
static Fn_AuthSelected      g_o_AuthSelected = nullptr;
static Fn_AuthMergedCount   g_o_AuthMergedCount = nullptr;
static Fn_AuthMergedByIndex g_o_AuthMergedByIndex = nullptr;
static Fn_AuthAddNotify     g_o_AuthAddNotify = nullptr;
static Fn_AuthRemoveNotify  g_o_AuthRemoveNotify = nullptr;
static Fn_EpicIdFromString  g_pfn_EpicIdFromString = nullptr;
static Fn_IsComplete        g_pfn_IsComplete = nullptr;

static EOS_EpicAccountId g_PlaceholderId = nullptr;   // non-null while it is the login
static volatile LONG     g_bRealEpicLogin = 0;        // a genuine Epic login succeeded
static EosAuthToken      g_FakeToken = {};
static EosIdToken        g_FakeIdToken = {};
static const char        kFakeToken[] = "uco2-placeholder-token";

struct EosStatusListener { uint64_t id; void* clientData; Fn_EosCb cb; };
static CRITICAL_SECTION               g_AuthCs;
static std::vector<EosStatusListener> g_StatusListeners;

static bool IsPlaceholder(EOS_EpicAccountId id)
{
    return id && id == g_PlaceholderId;
}

// Stable per Windows user and different between players: games put this id in
// lobby attributes. One-way hash of the random per-install MachineGuid.
static EOS_EpicAccountId MakePlaceholderId()
{
    if (!g_pfn_EpicIdFromString) return nullptr;
    char seed[256] = {}, user[64] = {};
    DWORD cb = 128, cu = sizeof(user);
    RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Cryptography", "MachineGuid",
                 RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, seed, &cb);
    GetEnvironmentVariableA("USERNAME", user, cu);
    strncat_s(seed, user, _TRUNCATE);
    uint64_t a = 14695981039346656037ull, b = 0x9E3779B97F4A7C15ull;
    for (const char* p = seed; *p; ++p) {
        a = (a ^ (uint8_t)*p) * 1099511628211ull;
        b = (b ^ a) * 1099511628211ull;
    }
    char hex[33];
    sprintf_s(hex, "%016llx%016llx", (unsigned long long)a, (unsigned long long)b);
    return g_pfn_EpicIdFromString(hex);
}

static const char* AuthCredTypeName(int t)
{
    static const char* n[] = { "Password", "ExchangeCode", "PersistentAuth", "DeviceCode",
                               "Developer", "RefreshToken", "AccountPortal", "ExternalAuth" };
    return (t >= 0 && t < 8) ? n[t] : "unknown";
}

// Our completion delegate in front of the game's. ClientData carries this context.
struct EosCbCtx { void* clientData; Fn_EosCb cb; };

static void __cdecl OnAuthLoginDone(const void* Data)
{
    EosAuthLoginInfo* info = (EosAuthLoginInfo*)Data;
    EosCbCtx* ctx = (EosCbCtx*)info->ClientData;
    const int rc = info->ResultCode;
    // PIN-grant logins call back once with the code and again when finished.
    const bool done = !g_pfn_IsComplete || g_pfn_IsComplete(rc);

    LOG("[EOSAuth] EOS_Auth_Login completed: ResultCode=%d%s", rc, done ? "" : " (still in progress)");
    if (rc == EOS_RC_Success) {
        InterlockedExchange(&g_bRealEpicLogin, 1);
        g_PlaceholderId = nullptr;
    }

    // Offline or racing another login is not a rejected ticket: report it as it is.
    EOS_EpicAccountId fake = nullptr;
    if (g_Cfg.bAnonAuth && done && rc != EOS_RC_Success && rc != EOS_RC_NoConnection &&
        rc != EOS_RC_AlreadyPending && !InterlockedCompareExchange(&g_bRealEpicLogin, 0, 0))
        fake = MakePlaceholderId();

    if (fake) {
        LOG("[EOSAuth] AnonAuth: reporting a placeholder Epic account so the game continues to "
            "EOS_Connect_Login.");
        const bool first = g_PlaceholderId == nullptr;
        g_PlaceholderId = fake;

        if (first) {
            EnterCriticalSection(&g_AuthCs);
            std::vector<EosStatusListener> ls = g_StatusListeners;
            LeaveCriticalSection(&g_AuthCs);
            for (auto& l : ls) {
                EosLoginStatusChanged sc = { l.clientData, fake, 0, EOS_LS_LoggedIn };
                l.cb(&sc);
            }
        }
        EosAuthLoginInfo ok = {};
        ok.ResultCode        = EOS_RC_Success;
        ok.ClientData        = ctx->clientData;
        ok.LocalUserId       = fake;
        ok.SelectedAccountId = fake;
        if (ctx->cb) ctx->cb(&ok);
    } else {
        if (done && rc != EOS_RC_Success && !g_Cfg.bAnonAuth)
            LOG("[EOSAuth]   Epic account login failed. If the game then never calls "
                "EOS_Connect_Login, set [EOS] AnonAuth=1.");
        // Pass the SDK's own struct on, so fields we do not know about survive.
        info->ClientData = ctx->clientData;
        if (ctx->cb) ctx->cb(info);
        info->ClientData = ctx;
    }
    if (done) delete ctx;
}

static void __cdecl Hooked_AuthLogin(void* H, const void* O, void* CD, void* CB)
{
    int type = -1, ext = -1;
    if (O && IsReadable(O, 16)) {
        const uint8_t* cr = *(const uint8_t* const*)((const uint8_t*)O + 8);
        if (cr && IsReadable(cr, 48)) {
            type = *(const int32_t*)(cr + 24);
            if (*(const int32_t*)cr >= 3) ext = *(const int32_t*)(cr + 40);
        }
    }
    LOG("[EOSAuth] EOS_Auth_Login: Type=%d (%s) ExternalType=%d (%s)", type, AuthCredTypeName(type),
        ext, type == 7 ? ExternalCredTypeName(ext) : "n/a");
    EosCbCtx* ctx = new EosCbCtx{ CD, (Fn_EosCb)CB };
    g_o_AuthLogin(H, O, ctx, (void*)&OnAuthLoginDone);
}

static void __cdecl Hooked_AuthLogout(void* H, const void* O, void* CD, void* CB)
{
    EOS_EpicAccountId id = (O && IsReadable(O, 16)) ? *(EOS_EpicAccountId*)((uint8_t*)O + 8) : nullptr;
    if (!IsPlaceholder(id)) {
        InterlockedExchange(&g_bRealEpicLogin, 0);
        g_o_AuthLogout(H, O, CD, CB);
        return;
    }
    g_PlaceholderId = nullptr;
    struct { int32_t rc; void* cd; EOS_EpicAccountId id; } info = { EOS_RC_Success, CD, id };
    if (CB) ((Fn_EosCb)CB)(&info);
}

static int32_t __cdecl Hooked_AuthStatus(EOS_HAuth H, EOS_EpicAccountId id)
{
    return IsPlaceholder(id) ? EOS_LS_LoggedIn : g_o_AuthStatus(H, id);
}
static int32_t __cdecl Hooked_AuthCount(EOS_HAuth H)
{
    const int32_t n = g_o_AuthCount(H);
    return (n <= 0 && g_PlaceholderId) ? 1 : n;
}
static EOS_EpicAccountId __cdecl Hooked_AuthByIndex(EOS_HAuth H, int32_t i)
{
    EOS_EpicAccountId id = g_o_AuthByIndex(H, i);
    return (!id && i == 0) ? g_PlaceholderId : id;
}
static int32_t __cdecl Hooked_AuthCopyToken(EOS_HAuth H, const void* O, EOS_EpicAccountId id, EosAuthToken** out)
{
    if (!IsPlaceholder(id) || !out) return g_o_AuthCopyToken(H, O, id, out);
    g_FakeToken.ApiVersion       = 2;
    g_FakeToken.App              = "uco2";
    g_FakeToken.ClientId         = "uco2";
    g_FakeToken.AccountId        = id;
    g_FakeToken.AccessToken      = kFakeToken;
    g_FakeToken.ExpiresIn        = 7200.0;
    g_FakeToken.ExpiresAt        = "2099-01-01T00:00:00.000Z";
    g_FakeToken.AuthType         = 1;   // EOS_ATT_User
    g_FakeToken.RefreshToken     = kFakeToken;
    g_FakeToken.RefreshExpiresIn = 28800.0;
    g_FakeToken.RefreshExpiresAt = "2099-01-01T00:00:00.000Z";
    *out = &g_FakeToken;
    return EOS_RC_Success;
}
static int32_t __cdecl Hooked_AuthCopyIdToken(EOS_HAuth H, const void* O, EosIdToken** out)
{
    EOS_EpicAccountId id = (O && IsReadable(O, 16)) ? *(EOS_EpicAccountId*)((uint8_t*)O + 8) : nullptr;
    if (!IsPlaceholder(id) || !out) return g_o_AuthCopyIdToken(H, O, out);
    g_FakeIdToken = { 1, id, kFakeToken };
    *out = &g_FakeIdToken;
    return EOS_RC_Success;
}
// Ours are static storage; the SDK must never try to free them.
static void __cdecl Hooked_AuthTokenRelease(void* p)   { if (p != &g_FakeToken)   g_o_AuthTokenRelease(p); }
static void __cdecl Hooked_AuthIdTokenRelease(void* p) { if (p != &g_FakeIdToken) g_o_AuthIdTokenRelease(p); }

static int32_t __cdecl Hooked_AuthSelected(EOS_HAuth H, EOS_EpicAccountId id, EOS_EpicAccountId* out)
{
    if (!IsPlaceholder(id) || !out) return g_o_AuthSelected(H, id, out);
    *out = id;
    return EOS_RC_Success;
}
static uint32_t __cdecl Hooked_AuthMergedCount(EOS_HAuth H, EOS_EpicAccountId id)
{
    return IsPlaceholder(id) ? 1 : g_o_AuthMergedCount(H, id);
}
static EOS_EpicAccountId __cdecl Hooked_AuthMergedByIndex(EOS_HAuth H, EOS_EpicAccountId id, uint32_t i)
{
    return IsPlaceholder(id) ? (i == 0 ? id : nullptr) : g_o_AuthMergedByIndex(H, id, i);
}
static uint64_t __cdecl Hooked_AuthAddNotify(EOS_HAuth H, const void* O, void* CD, void* CB)
{
    const uint64_t id = g_o_AuthAddNotify(H, O, CD, CB);
    if (id && CB) {
        EnterCriticalSection(&g_AuthCs);
        g_StatusListeners.push_back({ id, CD, (Fn_EosCb)CB });
        LeaveCriticalSection(&g_AuthCs);
    }
    return id;
}
static void __cdecl Hooked_AuthRemoveNotify(EOS_HAuth H, uint64_t id)
{
    EnterCriticalSection(&g_AuthCs);
    for (size_t i = 0; i < g_StatusListeners.size(); ++i)
        if (g_StatusListeners[i].id == id) { g_StatusListeners.erase(g_StatusListeners.begin() + i); break; }
    LeaveCriticalSection(&g_AuthCs);
    g_o_AuthRemoveNotify(H, id);
}

// Logs the outcome of EOS_Connect_Login (LocalUserId at +16, ContinuanceToken at +24).
static void __cdecl OnConnectLoginDone(const void* Data)
{
    uint8_t* p = (uint8_t*)Data;
    EosCbCtx* ctx = *(EosCbCtx**)(p + 8);
    LOG("[EOSAuth] EOS_Connect_Login completed: ResultCode=%d ProductUserId=%s ContinuanceToken=%s",
        *(const int32_t*)p, *(void**)(p + 16) ? "yes" : "no", *(void**)(p + 24) ? "yes" : "no");
    *(void**)(p + 8) = ctx->clientData;
    if (ctx->cb) ctx->cb(p);
    *(void**)(p + 8) = ctx;
    delete ctx;
}

// True when a game's own Epic login should be left alone: it is genuine, and we
// are still on the game's app, which is the one that login belongs to.
static bool KeepRealEpicLogin(int connectCredType)
{
    return g_Cfg.bAnonAuth && g_Cfg.bKeepGameApp &&
           (connectCredType == 0 || connectCredType == 16) &&   // EPIC / EPIC_ID_TOKEN
           InterlockedCompareExchange(&g_bRealEpicLogin, 0, 0);
}

// Installed with AnonAuth (to act) or VerboseLog (login tracing only).
static void InstallAuthHooks(HMODULE hEos)
{
    InitializeCriticalSection(&g_AuthCs);
    g_pfn_EpicIdFromString = (Fn_EpicIdFromString)GetProcAddress(hEos, "EOS_EpicAccountId_FromString");
    g_pfn_IsComplete       = (Fn_IsComplete)GetProcAddress(hEos, "EOS_EResult_IsOperationComplete");

    struct { const char* name; void* hook; void** orig; } hooks[] = {
        // The helpers go first: Auth_Login must not hand out a placeholder that
        // the rest of the API does not recognise yet.
        { "EOS_Auth_GetLoginStatus",                (void*)&Hooked_AuthStatus,         (void**)&g_o_AuthStatus },
        { "EOS_Auth_GetLoggedInAccountsCount",      (void*)&Hooked_AuthCount,          (void**)&g_o_AuthCount },
        { "EOS_Auth_GetLoggedInAccountByIndex",     (void*)&Hooked_AuthByIndex,        (void**)&g_o_AuthByIndex },
        { "EOS_Auth_Token_Release",                 (void*)&Hooked_AuthTokenRelease,   (void**)&g_o_AuthTokenRelease },
        { "EOS_Auth_IdToken_Release",               (void*)&Hooked_AuthIdTokenRelease, (void**)&g_o_AuthIdTokenRelease },
        { "EOS_Auth_CopyUserAuthToken",             (void*)&Hooked_AuthCopyToken,      (void**)&g_o_AuthCopyToken },
        { "EOS_Auth_CopyIdToken",                   (void*)&Hooked_AuthCopyIdToken,    (void**)&g_o_AuthCopyIdToken },
        { "EOS_Auth_GetSelectedAccountId",          (void*)&Hooked_AuthSelected,       (void**)&g_o_AuthSelected },
        { "EOS_Auth_GetMergedAccountsCount",        (void*)&Hooked_AuthMergedCount,    (void**)&g_o_AuthMergedCount },
        { "EOS_Auth_GetMergedAccountByIndex",       (void*)&Hooked_AuthMergedByIndex,  (void**)&g_o_AuthMergedByIndex },
        { "EOS_Auth_AddNotifyLoginStatusChanged",   (void*)&Hooked_AuthAddNotify,      (void**)&g_o_AuthAddNotify },
        { "EOS_Auth_RemoveNotifyLoginStatusChanged",(void*)&Hooked_AuthRemoveNotify,   (void**)&g_o_AuthRemoveNotify },
        { "EOS_Auth_Logout",                        (void*)&Hooked_AuthLogout,         (void**)&g_o_AuthLogout },
        { "EOS_Auth_Login",                         (void*)&Hooked_AuthLogin,          (void**)&g_o_AuthLogin },
    };
    const int total = (int)(sizeof(hooks) / sizeof(hooks[0]));
    int ok = 0;
    for (int i = g_Cfg.bAnonAuth ? 0 : total - 1; i < total; ++i) {
        void* fn = (void*)GetProcAddress(hEos, hooks[i].name);
        if (fn && MH_CreateHook(fn, hooks[i].hook, hooks[i].orig) == MH_OK && MH_EnableHook(fn) == MH_OK)
            ++ok;
        else   // the deprecated ones are expected to go away in a future SDK
            LOG("[EOSAuth] %s: %s", hooks[i].name, fn ? "hook failed" : "not exported -- skipping");
    }
    LOG("[EOSAuth] %s: %d Epic account hooks installed.", g_Cfg.bAnonAuth ? "AnonAuth" : "login tracing", ok);
}
