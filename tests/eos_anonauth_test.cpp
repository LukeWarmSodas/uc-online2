// Plays a game that logs in to an Epic account first (Risk of Rain 2) against
// eos_mock_sdk.cpp, with the real EOS_custom.dll hooked in between.
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
static HMODULE sdk; static int fails = 0;
#define FN(r, n, ...) ((r(*)(__VA_ARGS__))GetProcAddress(sdk, #n))
#define CHECK(c) do { if (!(c)) { printf("   FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)
struct AI { int rc; void* cd; void* id; void* pin; void* ct; void* fr; void* sel; };
struct CI { int rc; void* cd; void* id; void* ct; };
static int authCalls, connCalls, statusCalls, pins; static AI a; static CI c; static int cookie;
static void OnAuth(const AI* i) { CHECK(i->cd == &cookie); if (i->rc == 1020) { ++pins; return; } ++authCalls; a = *i; }
static void OnConn(const CI* i) { CHECK(i->cd == &cookie); ++connCalls; c = *i; }
static void OnStatus(const void* p) { CHECK(*(void**)p == &cookie); ++statusCalls; }
static void Tick(int n = 4) { while (n--) FN(void, EOS_Platform_Tick, void)(); }

// [EOS] SteamAccounts: what Absolum asks about each player in its lobby.
struct Acct { int v; void* id; const char* name; const char* acc; int type; int64_t last; };
struct Look { int v; void* id; union { unsigned idx; int type; const char* acc; }; };
static int queries; static void OnQuery(const void* p) { CHECK(((void**)p)[1] == &cookie); ++queries; }
static int Accounts(bool on)
{
    auto user = FN(void*, MockUser, int); int* badRel = (int*)GetProcAddress(sdk, "g_BadRelease");
    struct { int v; const char* tok; int type; } cc = { 1, "t", 18 }; struct { int v; void* cr; void* ui; } co = { 2, &cc, 0 };
    FN(void, EOS_Connect_Login, void*, const void*, void*, void*)((void*)1, &co, &cookie, (void*)&OnConn); Tick(); CHECK(c.rc == 0);
    auto count = [&](void* u) { Look l = { 1, u }; return FN(unsigned, EOS_Connect_GetProductUserExternalAccountCount, void*, const void*)((void*)1, &l); };
    void* me = user(0); void* anon = user(1); void* steamy = user(2);
    CHECK(count(me) == (on ? 1u : 0u)); CHECK(count(steamy) == 1); CHECK(count(anon) == 0);   // anon: Epic not asked yet
    void* ids[] = { me, anon, steamy }; struct { int v; void* l; int t; void** ids; unsigned n; } q = { 2, me, 0, ids, 3 };
    FN(void, EOS_Connect_QueryProductUserIdMappings, void*, const void*, void*, void*)((void*)1, &q, &cookie, (void*)&OnQuery); Tick(); CHECK(queries == 1);
    CHECK(count(anon) == (on ? 1u : 0u));
    auto byIdx = FN(int, EOS_Connect_CopyProductUserExternalAccountByIndex, void*, const void*, Acct**); auto rel = FN(void, EOS_Connect_ExternalAccountInfo_Release, void*);
    Look l = { 1, anon }; Acct* x = 0; l.idx = 0; CHECK(byIdx((void*)1, &l, &x) == (on ? 0 : 18));
    if (on) {
        CHECK(x && x->id == anon && x->type == 1 && x->name && *x->name && x->acc && strlen(x->acc) == 17); std::string id = x->acc; rel(x);
        l.idx = 1; CHECK(byIdx((void*)1, &l, &x) == 18);
        auto copy = [&](const char* n) { return ((int(*)(void*, const void*, Acct**))GetProcAddress(sdk, n))((void*)1, &l, &x); };
        l.type = 1; CHECK(copy("EOS_Connect_CopyProductUserExternalAccountByAccountType") == 0 && id == x->acc); rel(x);
        l.type = 2; CHECK(copy("EOS_Connect_CopyProductUserExternalAccountByAccountType") == 18);
        l.acc = id.c_str(); CHECK(copy("EOS_Connect_CopyProductUserExternalAccountByAccountId") == 0); rel(x);
        CHECK(copy("EOS_Connect_CopyProductUserInfo") == 0); rel(x);
        struct { int v; void* l; int t; void* tgt; } m = { 1, me, 1, anon }; char b[32]; int n = 4; auto map = FN(int, EOS_Connect_GetProductUserIdMapping, void*, const void*, char*, int*);
        CHECK(map((void*)1, &m, b, &n) == 20 && n == 18); CHECK(map((void*)1, &m, b, &n) == 0 && id == b);
    }
    l.id = steamy; l.idx = 0; CHECK(byIdx((void*)1, &l, &x) == 0 && !strcmp(x->acc, "76561190000000042")); rel(x);   // a real link is untouched
    CHECK(*badRel == 0);
    return fails;
}

static int Child(const std::string& sc)
{
    if (!LoadLibraryA("EOS_custom.dll")) { printf("   no plugin %lu\n", GetLastError()); return 1; }
    sdk = LoadLibraryW(L"EOSSDK-Win64-Shipping.dll");
    int* lastType = (int*)GetProcAddress(sdk, "g_LastConnectType"); int* badRel = (int*)GetProcAddress(sdk, "g_BadRelease");
    uint64_t opts[32] = { 15 }; FN(void*, EOS_Platform_Create, const void*)(opts);
    FN(uint64_t, EOS_Auth_AddNotifyLoginStatusChanged, void*, const void*, void*, void*)((void*)1, opts, &cookie, (void*)&OnStatus);
    if (sc == "accounts" || sc == "acct-off") return Accounts(sc == "accounts");
    struct { int v; const char* id; const char* tok; int type; void* sys; int ext; } cr = { 4, 0, "t", 7, 0, 18 };
    struct { int v; void* cr; int scope; } lo = { 2, &cr, 0 };
    FN(void, EOS_Auth_Login, void*, const void*, void*, void*)((void*)1, &lo, &cookie, (void*)&OnAuth); Tick();
    CHECK(authCalls == 1);

    if (sc == "off")     { CHECK(a.rc == 1067); CHECK(!a.id); return fails; }
    if (sc == "offline") { CHECK(a.rc == 1);    CHECK(!a.id); return fails; }
    if (sc == "pin")     { CHECK(pins == 1); }
    CHECK(a.rc == 0); CHECK(a.id); CHECK(a.sel == a.id);
    const bool fake = sc != "real" && sc != "realredirect";
    CHECK(statusCalls == (fake ? 1 : 0));
    CHECK(FN(int, EOS_Auth_GetLoginStatus, void*, void*)((void*)1, a.id) == 2);
    CHECK(FN(int, EOS_Auth_GetLoggedInAccountsCount, void*)((void*)1) == 1);
    CHECK(FN(void*, EOS_Auth_GetLoggedInAccountByIndex, void*, int)((void*)1, 0) == a.id);
    CHECK(FN(int, EOS_Auth_GetLoginStatus, void*, void*)((void*)1, &cookie) == 0);
    void* sel = 0; CHECK(FN(int, EOS_Auth_GetSelectedAccountId, void*, void*, void**)((void*)1, a.id, &sel) == 0 && sel == a.id);
    char* tok = 0; CHECK(FN(int, EOS_Auth_CopyUserAuthToken, void*, const void*, void*, char**)((void*)1, opts, a.id, &tok) == 0 && tok);
    if (fake) CHECK(*(void**)(tok + 24) == a.id && strlen(*(char**)(tok + 32)) > 0);
    FN(void, EOS_Auth_Token_Release, void*)(tok);
    struct { int v; void* id; } ido = { 1, a.id }; char* it = 0;
    CHECK(FN(int, EOS_Auth_CopyIdToken, void*, const void*, char**)((void*)1, &ido, &it) == 0 && it);
    FN(void, EOS_Auth_IdToken_Release, void*)(it);
    CHECK(*badRel == 0);

    struct { int v; const char* tok; int type; } cc = { 1, "t", 0 }; struct { int v; void* cr; void* ui; } co = { 2, &cc, 0 };
    auto conn = [&] { FN(void, EOS_Connect_Login, void*, const void*, void*, void*)((void*)1, &co, &cookie, (void*)&OnConn); Tick(); };
    conn(); CHECK(connCalls == 1);
    CHECK(*lastType == (sc == "real" ? 0 : 10));
    if (sc == "nodevice") {                         // the game still hears back, and a retry works
        CHECK(c.rc != 0); SetEnvironmentVariableA("MOCK_DEVICE", "0"); conn(); CHECK(connCalls == 2);
    }
    CHECK(c.rc == 0); CHECK(c.id);
    if (fake) {
        FN(void, EOS_Auth_Logout, void*, const void*, void*, void*)((void*)1, &ido, &cookie, (void*)+[](const void*) {});
        CHECK(FN(int, EOS_Auth_GetLoggedInAccountsCount, void*)((void*)1) == 0);
    }
    return fails;
}
int main(int n, char** v)
{
    if (n > 1) return Child(v[1]);
    char exe[MAX_PATH]; GetModuleFileNameA(0, exe, MAX_PATH); std::string ini = exe; ini = ini.substr(0, ini.find_last_of('\\')) + "\\union-crax.ini";
    struct { const char *name, *anon, *keep, *auth, *dev, *pin; } s[] = {
        { "rejected", "1", "1", "1067", "0", "0" }, { "nodevice", "1", "1", "1067", "7", "0" }, { "pin", "1", "1", "1067", "24", "1" },
        { "real", "1", "1", "0", "0", "0" }, { "offline", "1", "1", "1", "0", "0" }, { "off", "0", "1", "1067", "0", "0" },
        { "accounts", "1", "1", "0", "0", "0" }, { "acct-off", "1", "1", "0", "0", "0" } };
    int bad = 0;
    for (auto& t : s) {
        WritePrivateProfileStringA("EOS", "SteamAccounts", strcmp(t.name, "accounts") ? "0" : "1", ini.c_str());
        WritePrivateProfileStringA("EOS", "AnonAuth", t.anon, ini.c_str()); WritePrivateProfileStringA("EOS", "KeepGameApp", t.keep, ini.c_str());
        SetEnvironmentVariableA("MOCK_AUTH", t.auth); SetEnvironmentVariableA("MOCK_DEVICE", t.dev); SetEnvironmentVariableA("MOCK_PIN", t.pin);
        std::string cmd = std::string("\"") + exe + "\" " + t.name; STARTUPINFOA si = { sizeof si }; PROCESS_INFORMATION pi; DWORD rc = 99;
        CreateProcessA(0, &cmd[0], 0, 0, 1, 0, 0, 0, &si, &pi); if (WaitForSingleObject(pi.hProcess, 30000)) TerminateProcess(pi.hProcess, 98); GetExitCodeProcess(pi.hProcess, &rc);
        printf("%-9s %s\n", t.name, rc ? "FAILED" : "ok"); if (rc) { printf("   exit %lx\n", rc); ++bad; }
    }
    puts(bad ? "SOME CHECKS FAILED" : "all checks passed"); return bad;
}
