// Stand-in for EOSSDK-Win64-Shipping.dll: just enough of the login API to drive
// EOS_custom.dll. Results come from MOCK_* environment variables; completions are
// queued and delivered from EOS_Platform_Tick, like the real SDK.
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string>
#include <functional>
#include <vector>
#define X extern "C" __declspec(dllexport) __declspec(noinline)
#pragma optimize("", off)
typedef void (*Cb)(const void*);
static std::vector<std::function<void()>> q;
static int env(const char* n, int d) { char b[32]; return GetEnvironmentVariableA(n, b, 32) ? atoi(b) : d; }
static bool g_real = false; static char g_realId[] = "real"; static char g_puid[] = "puid"; static bool g_dev = false;
static std::string g_ids[4]; static int g_n = 0;
static void* g_statusCd; static Cb g_statusCb;
extern "C" { __declspec(dllexport) int g_LastConnectType = -1; __declspec(dllexport) int g_BadRelease = 0; }
X void* EOS_Platform_Create(const void*) { return (void*)1; }
X void EOS_Platform_Tick() { auto c = q; q.clear(); for (auto& f : c) f(); }
X void* EOS_EpicAccountId_FromString(const char* s) { for (int i = 0; i < g_n; ++i) if (g_ids[i] == s) return &g_ids[i]; g_ids[g_n] = s; return &g_ids[g_n++]; }
X int EOS_EResult_IsOperationComplete(int rc) { return rc != 1020; }
struct AI { int rc; void* cd; void* id; void* pin; void* ct; void* fr; void* sel; };
X void EOS_Auth_Login(void*, const void*, void* cd, void* cb) {
    int rc = env("MOCK_AUTH", 0); g_real = rc == 0;
    if (env("MOCK_PIN", 0)) q.push_back([=] { AI p = { 1020, cd }; ((Cb)cb)(&p); });
    q.push_back([=] { AI i = { rc, cd, rc ? nullptr : g_realId, nullptr, nullptr, nullptr, rc ? nullptr : g_realId }; ((Cb)cb)(&i); });
}
X void EOS_Auth_Logout(void*, const void*, void* cd, void* cb) { g_real = false; struct { int rc; void* cd; void* id; } i = { 0, cd, g_realId }; ((Cb)cb)(&i); }
X int EOS_Auth_GetLoginStatus(void*, void* id) { return (g_real && id == g_realId) ? 2 : 0; }
X int EOS_Auth_GetLoggedInAccountsCount(void*) { return g_real ? 1 : 0; }
X void* EOS_Auth_GetLoggedInAccountByIndex(void*, int i) { return (g_real && !i) ? g_realId : nullptr; }
static int g_tok;
X int EOS_Auth_CopyUserAuthToken(void*, const void*, void* id, void** out) { if (id != g_realId) return 3; *out = &g_tok; return 0; }
X int EOS_Auth_CopyIdToken(void*, const void* o, void** out) { if (*(void**)((char*)o + 8) != g_realId) return 3; *out = &g_tok; return 0; }
X void EOS_Auth_Token_Release(void* p) { if (p != &g_tok) ++g_BadRelease; }
X void EOS_Auth_IdToken_Release(void* p) { if (p != &g_tok) ++g_BadRelease; }
X int EOS_Auth_GetSelectedAccountId(void*, void* id, void** out) { if (id != g_realId) return 3; *out = id; return 0; }
X unsigned EOS_Auth_GetMergedAccountsCount(void*, void* id) { return id == g_realId ? 1 : 0; }
X uint64_t EOS_Auth_AddNotifyLoginStatusChanged(void*, const void*, void* cd, void* cb) { g_statusCd = cd; g_statusCb = (Cb)cb; return 7; }
X void EOS_Auth_RemoveNotifyLoginStatusChanged(void*, uint64_t) { g_statusCb = nullptr; }
X void EOS_Connect_CreateDeviceId(void*, const void*, void* cd, void* cb) {
    int rc = env("MOCK_DEVICE", 0); if (!rc || rc == 24) g_dev = true;
    q.push_back([=] { struct { int rc; void* cd; } i = { rc, cd }; ((Cb)cb)(&i); });
}
X void EOS_Connect_Login(void*, const void* o, void* cd, void* cb) {
    const char* cr = *(const char* const*)((const char*)o + 8); g_LastConnectType = *(const int*)(cr + 16);
    bool ok = g_LastConnectType == 10 ? g_dev : (g_LastConnectType == 0 && g_real);
    q.push_back([=] { struct { int rc; void* cd; void* id; void* ct; } i = { ok ? 0 : 13, cd, ok ? g_puid : nullptr, nullptr }; ((Cb)cb)(&i); });
}

// --- Account lookups ([EOS] SteamAccounts). "puid" is the local player, "anon" has no
// linked account, "steamy" has a genuine Steam link.
struct Acct { int v; void* id; const char* name; const char* acc; int type; int64_t last; };
static char g_anon[] = "anon", g_steamy[] = "steamy"; static Acct g_acct = { 1, g_steamy, "Real", "76561190000000042", 1, 5 };
static void* Target(const void* o) { return *(void* const*)((const char*)o + 8); }
X void* MockUser(int i) { return i == 0 ? g_puid : i == 1 ? g_anon : g_steamy; }
X int EOS_ProductUserId_ToString(void* id, char* b, int* n) { strcpy_s(b, *n, (char*)id); *n = (int)strlen(b) + 1; return 0; }
X void* EOS_Connect_GetLoggedInUserByIndex(void*, int i) { return (g_dev && !i) ? g_puid : nullptr; }
X void EOS_Connect_QueryProductUserIdMappings(void*, const void*, void* cd, void* cb) {
    q.push_back([=] { struct { int rc; void* cd; void* id; } i = { 0, cd, g_puid }; ((Cb)cb)(&i); });
}
X unsigned EOS_Connect_GetProductUserExternalAccountCount(void*, const void* o) { return Target(o) == g_steamy ? 1 : 0; }
static int Copy(const void* o, Acct** out, bool match) { *out = nullptr; if (Target(o) != g_steamy || !match) return 18; *out = &g_acct; return 0; }
static int Sel(const void* o) { return *(const int*)((const char*)o + 16); }
X int EOS_Connect_CopyProductUserExternalAccountByIndex(void*, const void* o, Acct** out) { return Copy(o, out, Sel(o) == 0); }
X int EOS_Connect_CopyProductUserExternalAccountByAccountType(void*, const void* o, Acct** out) { return Copy(o, out, Sel(o) == 1); }
X int EOS_Connect_CopyProductUserExternalAccountByAccountId(void*, const void* o, Acct** out) { return Copy(o, out, !strcmp(*(const char* const*)((const char*)o + 16), g_acct.acc)); }
X int EOS_Connect_CopyProductUserInfo(void*, const void* o, Acct** out) { return Copy(o, out, true); }
X void EOS_Connect_ExternalAccountInfo_Release(void* p) { if (p != &g_acct) ++g_BadRelease; }
X int EOS_Connect_GetProductUserIdMapping(void*, const void*, char*, int*) { return 18; }
