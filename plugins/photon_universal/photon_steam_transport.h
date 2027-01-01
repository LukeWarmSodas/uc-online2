// photon_steam_transport.h -- LocalMode's link between players' local Photon servers.
//
// Each player's game talks to its own local Photon server (photon_local_server.h). A room
// lives on the server of the player who created it; the other players' servers relay their
// game connection to it. This is the pipe between those servers:
//
//   * Messages go over ISteamNetworkingMessages (Steam's P2P with relay fallback), one
//     channel, addressed by SteamID. Incoming sessions are accepted from players who share a
//     Steam lobby with us (the session-request callback, 1251).
//   * Which player hosts a room comes from the Steam lobby the GAME already uses: the host
//     writes "uco_ph_host" (its SteamID) and "uco_ph_rooms" (its rooms) into lobby data on
//     lobbies it owns; a guest reads them from the lobbies it has entered (LobbyEnter, 504).
//     No lobby of our own: a game that follows LobbyEnter (R.E.P.O. does) would abandon
//     its real lobby for ours.
//
// Steam is called through raw vtable slots checked against steamclient64 by
// tools/steam_catalog (SteamNetworkingMessages002, SteamMatchMaking009, SteamUser023).
// MSVC x64 member functions return a CSteamID through a hidden pointer, hence the
// (self, uint64_t* ret, ...) shape of the getters below.
#pragma once
#include "photon_local_server.h"
#include <deque>

namespace UcoPhotonSteam {

using UcoPhotonLocal::Logf;

// SteamNetworkingIdentity (136 bytes; type @0, size @4, SteamID @8) and the fields of
// SteamNetworkingMessage_t we read -- offsets measured from the SDK header.
struct Identity { int32_t type; int32_t cbSize; union { uint64_t steamID64; uint8_t raw[128]; }; };
static_assert(sizeof(Identity) == 136, "SteamNetworkingIdentity layout");
static const int kIdentitySteamID = 16;
static const size_t kMsgData = 0, kMsgSize = 8, kMsgPeer = 16, kMsgRelease = 184;

static const int kChannel = 0x55C0;             // our channel; the game's own traffic uses others
static const int kSendReliable = 8 | 32;        // Reliable | AutoRestartBrokenSession
static const int kSendUnreliable = 1 | 32;      // UnreliableNoNagle | AutoRestartBrokenSession
static const char* kKeyHost = "uco_ph_host";
static const char* kKeyRooms = "uco_ph_rooms";

class SteamTransport : public UcoPhotonLocal::ITransport {
public:
    bool Init(void* steamUser, void* steamMatchmaking)
    {
        InitializeCriticalSection(&m_cs);
        m_mm = steamMatchmaking;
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

    // --- Callbacks, on the game's thread --------------------------------------------------
    void OnLobbyEnter(const uint8_t* buf, uint32_t cb)
    {
        if (cb < 20) return;
        uint64_t lobby; memcpy(&lobby, buf, 8);
        uint32_t response; memcpy(&response, buf + 16, 4);
        if (response != 1) return;                  // k_EChatRoomEnterResponseSuccess
        EnterCriticalSection(&m_cs);
        if (std::find(m_lobbies.begin(), m_lobbies.end(), lobby) == m_lobbies.end()) m_lobbies.push_back(lobby);
        m_dirty = true;
        LeaveCriticalSection(&m_cs);
        Logf("[PhotonLocal] tracking Steam lobby %llu", (unsigned long long)lobby);
    }

    void OnSessionRequest(const uint8_t* buf, uint32_t cb)
    {
        if (cb < sizeof(Identity)) return;
        const Identity* who = (const Identity*)buf;
        if (who->type != kIdentitySteamID) return;
        uint64_t id = who->steamID64;
        if (!SharesLobbyWith(id)) {
            Logf("[PhotonLocal] ignoring a Steam connection from %llu (not in a lobby with you)", (unsigned long long)id);
            return;
        }
        typedef bool (__fastcall *Fn_Accept)(void*, const Identity*);
        bool ok = Slot<Fn_Accept>(m_msgs, 2)(m_msgs, who);
        Logf("[PhotonLocal] accepted Steam connection from %llu%s", (unsigned long long)id, ok ? "" : " (Steam said no)");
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
        std::string want = app + "\t" + room;
        for (uint64_t lobby : Lobbies()) {
            std::string rooms = LobbyData(lobby, kKeyRooms);
            size_t pos = 0;
            while (pos <= rooms.size()) {
                size_t end = rooms.find('\n', pos);
                if (end == std::string::npos) end = rooms.size();
                if (rooms.compare(pos, end - pos, want) == 0) {
                    uint64_t host = _strtoui64(LobbyData(lobby, kKeyHost).c_str(), nullptr, 10);
                    if (host) return host;
                }
                pos = end + 1;
            }
        }
        return 0;
    }

    void RoomsChanged(const std::vector<std::pair<std::string, std::string>>& rooms) override
    {
        std::string v;
        for (auto& r : rooms) { if (!v.empty()) v += "\n"; v += r.first + "\t" + r.second; }
        EnterCriticalSection(&m_cs);
        m_rooms = v; m_dirty = true;
        LeaveCriticalSection(&m_cs);
    }

    // Writes our rooms into every lobby we own, whenever rooms or lobbies change.
    void Pump() override
    {
        EnterCriticalSection(&m_cs);
        bool dirty = m_dirty; m_dirty = false;
        std::string rooms = m_rooms;
        LeaveCriticalSection(&m_cs);
        if (!dirty) return;
        char self[24]; sprintf_s(self, "%llu", (unsigned long long)m_self);
        for (uint64_t lobby : Lobbies()) {
            if (LobbyOwner(lobby) != m_self) continue;
            typedef bool (__fastcall *Fn_SetData)(void*, uint64_t, const char*, const char*);
            Slot<Fn_SetData>(m_mm, 20)(m_mm, lobby, kKeyHost, self);
            Slot<Fn_SetData>(m_mm, 20)(m_mm, lobby, kKeyRooms, rooms.c_str());
            Logf("[PhotonLocal] advertised %s in Steam lobby %llu", rooms.empty() ? "no rooms" : "your rooms",
                 (unsigned long long)lobby);
        }
    }

private:
    void* m_msgs = nullptr;
    void* m_mm = nullptr;
    uint64_t m_self = 0;
    CRITICAL_SECTION m_cs;
    std::vector<uint64_t> m_lobbies;
    std::string m_rooms;
    bool m_dirty = false;
    std::deque<std::pair<uint64_t, std::vector<uint8_t>>> m_in;
    ULONGLONG m_lastSendErr = 0;

    template <typename F> static F Slot(void* iface, int i) { return (F)(*(void***)iface)[i]; }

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
    // Lobbies we have entered and are still in (Steam forgets a lobby once it is left, so
    // its owner reads as 0).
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
    bool SharesLobbyWith(uint64_t id)
    {
        typedef int (__fastcall *Fn_NumMembers)(void*, uint64_t);
        typedef uint64_t* (__fastcall *Fn_Member)(void*, uint64_t*, uint64_t, int);
        for (uint64_t lobby : Lobbies()) {
            int n = Slot<Fn_NumMembers>(m_mm, 17)(m_mm, lobby);
            for (int i = 0; i < n; i++) {
                uint64_t m = 0;
                Slot<Fn_Member>(m_mm, 18)(m_mm, &m, lobby, i);
                if (m == id) return true;
            }
        }
        return false;
    }
};

} // namespace UcoPhotonSteam
