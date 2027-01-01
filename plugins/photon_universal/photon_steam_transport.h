// photon_steam_transport.h -- LocalMode's link between players' local Photon servers.
//
// Each player's game talks to its own local Photon server (photon_local_server.h). A room
// lives on the server of the player who created it; the other players' servers relay their
// game connection to it. This is the pipe between those servers:
//
//   * Messages go over ISteamNetworkingMessages (Steam's P2P with relay fallback), one
//     channel, addressed by SteamID.
//   * Who hosts which room -- two sources:
//       - the room directory: every player sits in one extra Steam lobby of type Invisible
//         (returned by lobby search, never shown to friends; Steam allows it next to a
//         normal lobby) whose data lists their rooms. Other servers find it with
//         RequestLobbyList filtered on the game's real AppId. This is what room lists,
//         JoinRandom and games without Steam lobbies use. The game never sees this lobby:
//         its callbacks are filtered out (RegisterCallbackFilter), because a game that
//         follows LobbyEnter (R.E.P.O. does) would abandon its real lobby for it.
//       - lobby MEMBER data in the Steam lobbies the game itself is in, readable at once
//         and writable by every member (so it survives the lobby owner leaving).
//
// Steam is called through raw vtable slots checked against steamclient64 by
// tools/steam_catalog (SteamNetworkingMessages002, SteamMatchMaking009, SteamUser023,
// SteamUtils010). MSVC x64 member functions return a CSteamID through a hidden pointer,
// hence the (self, uint64_t* ret, ...) shape of those getters.
#pragma once
#include "photon_local_server.h"
#include <deque>

namespace UcoPhotonSteam {

using UcoPhotonLocal::Logf;
using UcoPhotonLocal::RoomAd;

// SteamNetworkingIdentity (136 bytes; type @0, size @4, SteamID @8) and the fields of
// SteamNetworkingMessage_t we read -- offsets measured from the SDK header.
struct Identity { int32_t type; int32_t cbSize; union { uint64_t steamID64; uint8_t raw[128]; }; };
static_assert(sizeof(Identity) == 136, "SteamNetworkingIdentity layout");
static const int kIdentitySteamID = 16;
static const size_t kMsgData = 0, kMsgSize = 8, kMsgPeer = 16, kMsgRelease = 184;

static const int kChannel = 0x55C0;             // our channel; the game's own traffic uses others
static const int kSendReliable = 8 | 32;        // Reliable | AutoRestartBrokenSession
static const int kSendUnreliable = 1 | 32;      // UnreliableNoNagle | AutoRestartBrokenSession
static const char* kKeyMark = "uco_ph";         // directory lobby: "1"
static const char* kKeyGame = "uco_ph_game";    // directory lobby: the game's real AppId
static const char* kKeyCount = "uco_ph_n";      // directory lobby: rooms hosted
static const char* kKeyHost = "uco_ph_host";    // directory lobby: host SteamID
static const char* kKeyRooms = "uco_ph_rooms";  // directory lobby data / game lobby member data
static const size_t kMaxData = 8000;            // Steam caps a lobby data value at 8 KB

// One room per line: app \t name \t flags \t players \t max \t lobby props (hex).
static std::string EncodeRooms(const std::vector<RoomAd>& rooms)
{
    static const char* hex = "0123456789abcdef";
    std::string out;
    for (auto& r : rooms) {
        std::string name = r.name;
        if (name.find_first_of("\t\n") != std::string::npos) name = UcoPhotonLocal::HiddenName(r.app, r.name);
        char head[64]; sprintf_s(head, "\t%c%c\t%d\t%d\t", r.visible ? 'v' : '-', r.open ? 'o' : '-', r.players, r.max);
        std::string line = r.app + "\t" + name + head;
        std::string props;
        for (uint8_t b : r.lobbyProps) { props += hex[b >> 4]; props += hex[b & 15]; }
        if (out.size() + line.size() + props.size() + 1 > kMaxData) props.clear();       // too big: list it bare
        if (out.size() + line.size() + props.size() + 1 > kMaxData) break;
        if (!out.empty()) out += "\n";
        out += line + props;
    }
    return out;
}
static void DecodeRooms(const std::string& s, uint64_t host, std::vector<RoomAd>& out)
{
    size_t pos = 0;
    while (pos < s.size()) {
        size_t end = s.find('\n', pos); if (end == std::string::npos) end = s.size();
        std::string line = s.substr(pos, end - pos); pos = end + 1;
        std::vector<std::string> f; size_t a = 0;
        for (;;) { size_t t = line.find('\t', a); f.push_back(line.substr(a, t == std::string::npos ? std::string::npos : t - a)); if (t == std::string::npos) break; a = t + 1; }
        if (f.size() < 6 || f[2].size() < 2) continue;
        RoomAd r;
        r.app = f[0]; r.name = f[1]; r.visible = f[2][0] == 'v'; r.open = f[2][1] == 'o';
        r.players = atoi(f[3].c_str()); r.max = atoi(f[4].c_str()); r.host = host;
        for (size_t i = 0; i + 1 < f[5].size(); i += 2) r.lobbyProps.push_back((uint8_t)strtoul(f[5].substr(i, 2).c_str(), nullptr, 16));
        out.push_back(r);
    }
}

class SteamTransport : public UcoPhotonLocal::ITransport {
public:
    bool Init(void* steamUser, void* steamMatchmaking, void* steamUtils, uint32_t gameAppId)
    {
        InitializeCriticalSection(&m_cs);
        m_mm = steamMatchmaking; m_utils = steamUtils; m_game = gameAppId;
        HMODULE api = GetModuleHandleA("steam_api64.dll");
        typedef void* (*Fn_Accessor)();
        Fn_Accessor acc = api ? (Fn_Accessor)GetProcAddress(api, "SteamAPI_SteamNetworkingMessages_SteamAPI_v002") : nullptr;
        m_msgs = acc ? acc() : nullptr;
        if (steamUser) {
            typedef uint64_t* (__fastcall *Fn_GetSteamID)(void*, uint64_t*);
            uint64_t id = 0;
            Slot<Fn_GetSteamID>(steamUser, 2)(steamUser, &id);
            m_self = id;
        }
        if (!m_msgs || !m_mm || !m_self) {
            Logf("[PhotonLocal] Steam transport unavailable (messages=%p matchmaking=%p self=%llu) -- other players can't join",
                 m_msgs, m_mm, (unsigned long long)m_self);
            return false;
        }
        Logf("[PhotonLocal] Steam transport ready (you are %llu)", (unsigned long long)m_self);
        return true;
    }

    // The directory lobby. Made at init -- before the game makes or joins any lobby of its
    // own -- so the filter can't mistake the game's lobby for it.
    void MakeDirectoryLobby()
    {
        if (!m_utils || !m_game) { Logf("[PhotonLocal] no room directory (no ISteamUtils / ogAppId) -- room lists only show rooms of players in your Steam lobby"); return; }
        typedef uint64_t (__fastcall *Fn_Create)(void*, int, int);
        uint64_t call = Slot<Fn_Create>(m_mm, 13)(m_mm, 3 /*Invisible*/, 250);
        EnterCriticalSection(&m_cs); m_createCall = call; LeaveCriticalSection(&m_cs);
    }

    void Shutdown()
    {
        uint64_t lobby = OurLobby();
        if (lobby) { typedef void (__fastcall *Fn_Leave)(void*, uint64_t); Slot<Fn_Leave>(m_mm, 15)(m_mm, lobby); }
    }

    // --- Callbacks, on the game's thread --------------------------------------------------
    // Filter (504/505/506/507/509/512/513): hide everything about our directory lobby.
    bool IsOurLobbyCallback(int iCallback, const uint8_t* buf, uint32_t cb)
    {
        size_t off = iCallback == 513 ? 8 : 0;
        if (cb < off + 8) return false;
        uint64_t lobby; memcpy(&lobby, buf + off, 8);
        uint64_t ours = OurLobby();
        if (!ours && Creating() && (iCallback == 504 || iCallback == 513))
            Logf("[PhotonLocal] warning: lobby %llu showed up while the room directory was still being made -- treating it as the game's",
                 (unsigned long long)lobby);
        return ours && lobby == ours;
    }

    void OnLobbyEnter(const uint8_t* buf, uint32_t cb)
    {
        if (cb < 20) return;
        uint64_t lobby; memcpy(&lobby, buf, 8);
        uint32_t response; memcpy(&response, buf + 16, 4);
        if (response != 1 || lobby == OurLobby()) return;      // 1 = k_EChatRoomEnterResponseSuccess
        EnterCriticalSection(&m_cs);
        if (std::find(m_lobbies.begin(), m_lobbies.end(), lobby) == m_lobbies.end()) m_lobbies.push_back(lobby);
        m_dirty = true;
        LeaveCriticalSection(&m_cs);
        Logf("[PhotonLocal] tracking Steam lobby %llu", (unsigned long long)lobby);
    }

    // Anyone may connect: a room found in the directory can be joined by a stranger, as on
    // Photon. All they can do is take part in rooms.
    void OnSessionRequest(const uint8_t* buf, uint32_t cb)
    {
        if (cb < sizeof(Identity)) return;
        const Identity* who = (const Identity*)buf;
        if (who->type != kIdentitySteamID) return;
        typedef bool (__fastcall *Fn_Accept)(void*, const Identity*);
        bool ok = Slot<Fn_Accept>(m_msgs, 2)(m_msgs, who);
        Logf("[PhotonLocal] accepted Steam connection from %llu%s", (unsigned long long)who->steamID64, ok ? "" : " (Steam said no)");
    }

    // --- ITransport, on the server thread -------------------------------------------------
    uint64_t Self() override { return m_self; }

    void Send(uint64_t to, const std::vector<uint8_t>& f, bool reliable) override
    {
        Identity id = {}; id.type = kIdentitySteamID; id.cbSize = 8; id.steamID64 = to;
        typedef int (__fastcall *Fn_Send)(void*, const Identity*, const void*, uint32_t, int, int);
        int r = Slot<Fn_Send>(m_msgs, 0)(m_msgs, &id, f.data(), (uint32_t)f.size(),
                                          reliable ? kSendReliable : kSendUnreliable, kChannel);
        if (r != 1 && GetTickCount64() - m_lastSendErr > 5000) {    // 1 = k_EResultOK
            m_lastSendErr = GetTickCount64();
            Logf("[PhotonLocal] Steam send to %llu failed (EResult %d)", (unsigned long long)to, r);
        }
    }

    bool Receive(uint64_t& from, std::vector<uint8_t>& f) override
    {
        if (m_in.empty()) {
            void* msgs[32];
            typedef int (__fastcall *Fn_Recv)(void*, int, void**, int);
            int n = Slot<Fn_Recv>(m_msgs, 1)(m_msgs, kChannel, msgs, 32);
            for (int i = 0; i < n; i++) {
                uint8_t* m = (uint8_t*)msgs[i];
                const uint8_t* data = *(const uint8_t**)(m + kMsgData);
                int size = *(const int*)(m + kMsgSize);
                const Identity* peer = (const Identity*)(m + kMsgPeer);
                if (data && size > 0 && peer->type == kIdentitySteamID)
                    m_in.push_back({ peer->steamID64, std::vector<uint8_t>(data, data + size) });
                typedef void (*Fn_Release)(void*);
                Fn_Release rel = *(Fn_Release*)(m + kMsgRelease);
                if (rel) rel(m);
            }
        }
        if (m_in.empty()) return false;
        from = m_in.front().first; f = std::move(m_in.front().second); m_in.pop_front();
        return true;
    }

    uint64_t FindRoomHost(const std::string& app, const std::string& room) override
    {
        std::vector<RoomAd> all; Known(all);
        for (auto& ad : all) if (ad.host != m_self && UcoPhotonLocal::AdMatches(ad, app, room)) return ad.host;
        return 0;
    }

    void ListRooms(const std::string& app, std::vector<RoomAd>& out) override
    {
        std::vector<RoomAd> all; Known(all);
        std::set<std::string> seen;
        for (auto& ad : all) if (ad.app == app && ad.host != m_self && seen.insert(ad.name).second) out.push_back(ad);
    }

    void RefreshDirectory() override { m_wantRefresh = true; }
    uint32_t DirectoryVersion() override { return m_version; }

    void RoomsChanged(const std::vector<RoomAd>& rooms) override
    {
        std::string v = EncodeRooms(rooms);
        EnterCriticalSection(&m_cs);
        if (v != m_rooms || (int)rooms.size() != m_roomCount) { m_rooms = v; m_roomCount = (int)rooms.size(); m_dirty = true; }
        LeaveCriticalSection(&m_cs);
    }

    void Pump() override
    {
        ULONGLONG now = GetTickCount64();
        PumpDirectorySearch(now);
        // Publish our rooms, at most once a second (Steam rate-limits lobby data).
        uint64_t dir = OurLobby();
        EnterCriticalSection(&m_cs);
        bool publish = m_dirty && now - m_lastPublish >= 1000 && !(m_createCall && !dir);   // wait for the directory
        if (publish) { m_dirty = false; m_lastPublish = now; }
        std::string rooms = m_rooms; int count = m_roomCount;
        LeaveCriticalSection(&m_cs);
        if (!publish) return;
        typedef bool (__fastcall *Fn_SetData)(void*, uint64_t, const char*, const char*);
        typedef void (__fastcall *Fn_SetMember)(void*, uint64_t, const char*, const char*);
        if (dir) {
            char v[24];
            if (!m_dirTagged) {
                m_dirTagged = true;
                Slot<Fn_SetData>(m_mm, 20)(m_mm, dir, kKeyMark, "1");
                sprintf_s(v, "%u", m_game); Slot<Fn_SetData>(m_mm, 20)(m_mm, dir, kKeyGame, v);
                sprintf_s(v, "%llu", (unsigned long long)m_self); Slot<Fn_SetData>(m_mm, 20)(m_mm, dir, kKeyHost, v);
            }
            sprintf_s(v, "%d", count); Slot<Fn_SetData>(m_mm, 20)(m_mm, dir, kKeyCount, v);
            Slot<Fn_SetData>(m_mm, 20)(m_mm, dir, kKeyRooms, rooms.c_str());
        }
        std::vector<uint64_t> lobbies = Lobbies();
        for (uint64_t lobby : lobbies) Slot<Fn_SetMember>(m_mm, 25)(m_mm, lobby, kKeyRooms, rooms.c_str());
        Logf("[PhotonLocal] published %d room(s)%s%s", count, dir ? " to the room directory" : "",
             lobbies.empty() ? "" : " and your Steam lobby");
    }

private:
    void* m_msgs = nullptr;
    void* m_mm = nullptr;
    void* m_utils = nullptr;
    uint32_t m_game = 0;
    uint64_t m_self = 0;
    CRITICAL_SECTION m_cs;
    std::vector<uint64_t> m_lobbies;         // the game's lobbies
    std::string m_rooms; int m_roomCount = 0;
    bool m_dirty = false; ULONGLONG m_lastPublish = 0;
    std::deque<std::pair<uint64_t, std::vector<uint8_t>>> m_in;
    ULONGLONG m_lastSendErr = 0;
    // Directory
    uint64_t m_createCall = 0, m_ourLobby = 0;
    bool m_dirTagged = false;
    uint64_t m_searchCall = 0; ULONGLONG m_lastSearch = 0;
    volatile bool m_wantRefresh = false;
    volatile uint32_t m_version = 0;
    std::vector<RoomAd> m_dir;               // server thread only

    template <typename F> static F Slot(void* iface, int i) { return (F)(*(void***)iface)[i]; }

    bool Creating() { EnterCriticalSection(&m_cs); bool c = m_createCall != 0; LeaveCriticalSection(&m_cs); return c; }

    // Polls an async Steam call. 1 = done (result copied), 0 = pending, -1 = failed.
    int CallResult(uint64_t call, void* out, int size, int iCallback)
    {
        typedef bool (__fastcall *Fn_Done)(void*, uint64_t, bool*);
        typedef bool (__fastcall *Fn_Result)(void*, uint64_t, void*, int, int, bool*);
        bool failed = false;
        if (!Slot<Fn_Done>(m_utils, 11)(m_utils, call, &failed)) return 0;
        if (failed) return -1;
        return Slot<Fn_Result>(m_utils, 13)(m_utils, call, out, size, iCallback, &failed) && !failed ? 1 : -1;
    }

    uint64_t OurLobby()
    {
        EnterCriticalSection(&m_cs);
        if (!m_ourLobby && m_createCall) {
            uint8_t res[16] = {};
            int r = CallResult(m_createCall, res, sizeof(res), 513);
            if (r != 0) {
                uint32_t eresult; memcpy(&eresult, res, 4);
                if (r == 1 && eresult == 1) {
                    memcpy(&m_ourLobby, res + 8, 8);
                    Logf("[PhotonLocal] room directory ready (hidden Steam lobby %llu)", (unsigned long long)m_ourLobby);
                } else Logf("[PhotonLocal] could not make the room directory lobby (EResult %u) -- room lists only show rooms of players in your Steam lobby", eresult);
                m_createCall = 0;
                m_dirty = true;
            }
        }
        uint64_t l = m_ourLobby;
        LeaveCriticalSection(&m_cs);
        return l;
    }

    // One directory search at a time, at most one a second.
    void PumpDirectorySearch(ULONGLONG now)
    {
        if (!m_utils || !m_game) { if (m_wantRefresh) { m_wantRefresh = false; m_version++; } return; }
        if (m_searchCall) {
            uint32_t count = 0;
            int r = CallResult(m_searchCall, &count, sizeof(count), 510);
            if (r == 0) return;
            m_searchCall = 0;
            std::vector<RoomAd> dir;
            typedef uint64_t* (__fastcall *Fn_ByIndex)(void*, uint64_t*, int);
            for (uint32_t i = 0; r == 1 && i < count; i++) {
                uint64_t lobby = 0;
                Slot<Fn_ByIndex>(m_mm, 12)(m_mm, &lobby, (int)i);
                uint64_t host = _strtoui64(LobbyData(lobby, kKeyHost).c_str(), nullptr, 10);
                if (host && host != m_self) DecodeRooms(LobbyData(lobby, kKeyRooms), host, dir);
            }
            if (UcoPhotonLocal::g_Verbose) Logf("[PhotonLocal] room directory: %u host(s), %zu room(s)", count, dir.size());
            m_dir.swap(dir);
            m_version++;
            return;
        }
        if (!m_wantRefresh || now - m_lastSearch < 1000) return;
        m_wantRefresh = false; m_lastSearch = now;
        // Filters apply to the next RequestLobbyList call. A game adding its own filters on
        // another thread at this very moment could mix with ours -- rare, and harmless
        // beyond one odd search result.
        typedef void (__fastcall *Fn_StrFilter)(void*, const char*, const char*, int);
        typedef void (__fastcall *Fn_NumFilter)(void*, const char*, int, int);
        typedef void (__fastcall *Fn_IntArg)(void*, int);
        typedef uint64_t (__fastcall *Fn_Request)(void*);
        char game[16]; sprintf_s(game, "%u", m_game);
        Slot<Fn_StrFilter>(m_mm, 5)(m_mm, kKeyGame, game, 0 /*Equal*/);
        Slot<Fn_NumFilter>(m_mm, 6)(m_mm, kKeyCount, 0, 1 /*GreaterThan*/);
        Slot<Fn_IntArg>(m_mm, 9)(m_mm, 3 /*Worldwide*/);
        Slot<Fn_IntArg>(m_mm, 10)(m_mm, 50);
        m_searchCall = Slot<Fn_Request>(m_mm, 4)(m_mm);
        if (!m_searchCall) m_version++;                          // nothing to wait for
    }

    // Everything known: the directory, plus member data in the game's lobbies.
    void Known(std::vector<RoomAd>& out)
    {
        out = m_dir;
        typedef int (__fastcall *Fn_NumMembers)(void*, uint64_t);
        typedef uint64_t* (__fastcall *Fn_Member)(void*, uint64_t*, uint64_t, int);
        typedef const char* (__fastcall *Fn_MemberData)(void*, uint64_t, uint64_t, const char*);
        for (uint64_t lobby : Lobbies()) {
            int n = Slot<Fn_NumMembers>(m_mm, 17)(m_mm, lobby);
            for (int i = 0; i < n; i++) {
                uint64_t m = 0;
                Slot<Fn_Member>(m_mm, 18)(m_mm, &m, lobby, i);
                if (!m || m == m_self) continue;
                const char* v = Slot<Fn_MemberData>(m_mm, 24)(m_mm, lobby, m, kKeyRooms);
                if (v && *v) DecodeRooms(v, m, out);
            }
        }
    }

    uint64_t LobbyOwner(uint64_t lobby)
    {
        typedef uint64_t* (__fastcall *Fn_Owner)(void*, uint64_t*, uint64_t);
        uint64_t owner = 0;
        Slot<Fn_Owner>(m_mm, 35)(m_mm, &owner, lobby);
        return owner;
    }
    std::string LobbyData(uint64_t lobby, const char* key)
    {
        typedef const char* (__fastcall *Fn_GetData)(void*, uint64_t, const char*);
        const char* v = Slot<Fn_GetData>(m_mm, 19)(m_mm, lobby, key);
        return v ? v : "";
    }
    // The game's lobbies we are still in (Steam forgets a lobby once it is left, so its
    // owner reads as 0).
    std::vector<uint64_t> Lobbies()
    {
        EnterCriticalSection(&m_cs);
        std::vector<uint64_t> all = m_lobbies;
        LeaveCriticalSection(&m_cs);
        std::vector<uint64_t> live;
        for (uint64_t l : all) if (LobbyOwner(l)) live.push_back(l);
        if (live.size() != all.size()) {
            EnterCriticalSection(&m_cs);
            m_lobbies.erase(std::remove_if(m_lobbies.begin(), m_lobbies.end(),
                [&](uint64_t l) { return std::find(live.begin(), live.end(), l) == live.end(); }), m_lobbies.end());
            LeaveCriticalSection(&m_cs);
        }
        return live;
    }
};

} // namespace UcoPhotonSteam
