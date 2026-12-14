// Flat methods added by Steamworks SDK 1.64 - 1.65, on interface versions newer
// than the ones our headers pin.
//
// The pinned versions are NOT bumped: newer ones also DELETE methods (Utils011
// dropped GetCSERIPPort and IsSteamRunningOnSteamDeck), and older games still call
// those through our flat exports. Instead each method here asks real Steam for the
// version that introduced it and calls it by vtable slot. Slots were read from the
// CAdapterSteam*NNN vtables in Valve's steamclient64.dll / steamclient.dll, not
// taken from a third-party header.
//
// A Steam client too old to know the version returns null; every method then
// degrades to a harmless default.
#pragma once
#include "../sdk/steamnetworkingfakeip.h"

// Call slot `slot` of a C++ interface (__thiscall on x86, see UCO_THISCALL).
template <class R, class... A>
inline R UcoVCall(void* obj, int slot, A... args)
{
	typedef R(UCO_THISCALL* Fn)(void* UCO_EDX, A...);
	return reinterpret_cast<Fn>((*reinterpret_cast<void***>(obj))[slot])(obj UCO_EDX_ARG, args...);
}

// Real Steam's object for an exact version, or null. Goes straight to ISteamClient:
// the exported FindOrCreate* would log and hand back a stub for an unknown version.
inline void* UcoExactInterface(bool bServer, const char* ver)
{
	if (bServer)
		return (g_ServerClient && g_ServerPipe) ? g_ServerClient->GetISteamGenericInterface(g_ServerUser, g_ServerPipe, ver) : nullptr;
	return (g_pSteamClient && g_ClientPipe) ? g_pSteamClient->GetISteamGenericInterface(g_ClientUser, g_ClientPipe, ver) : nullptr;
}

// Two flat methods gained a trailing parameter under an unchanged name. Reading it
// from an older caller would read garbage, so the caller's SDK has to be known:
// either it took the versioned accessor (these flags) or it passes the real
// new-version object as instancePtr.
static bool g_bFlatSockets013 = false;   // SendMessages(..., bDeleteFailedMessages)
static bool g_bFlatApps009 = false;      // GetBetaInfo(..., punLastUpdated)

inline bool UcoIsExactInstance(intptr_t instancePtr, const char* ver)
{
	if (!instancePtr)
		return false;
	return instancePtr == (intptr_t)UcoExactInterface(false, ver)
	    || (g_bServerReady && instancePtr == (intptr_t)UcoExactInterface(true, ver));
}

// ---- ISteamUtils (SteamUtils011) ----
S_API int S_CALLTYPE SteamAPI_ISteamUtils_IsRunningOnSteamHardware(intptr_t instancePtr)
{
	if (void* p = UcoExactInterface(!g_bClientReady, "SteamUtils011"))
		return UcoVCall<int>(p, 37);
	// ESteamHardwareType: 0 = none, 1 = Steam Deck.
	ISteamUtils* pOld = g_bClientReady ? g_ClientCtx.SteamUtils() : nullptr;
	return (pOld && pOld->IsSteamRunningOnSteamDeck()) ? 1 : 0;
}
S_API int S_CALLTYPE SteamAPI_ISteamUtils_GetSteamHardwareDefaultConfig(intptr_t instancePtr)
{
	void* p = UcoExactInterface(!g_bClientReady, "SteamUtils011");
	return p ? UcoVCall<int>(p, 38) : 0;
}
S_API bool S_CALLTYPE SteamAPI_ISteamUtils_IsRunningUnderProton(intptr_t instancePtr)
{
	void* p = UcoExactInterface(!g_bClientReady, "SteamUtils011");
	return p ? UcoVCall<bool>(p, 39) : false;
}
// Early name of ShowFloatingGamepadTextInput, before it took the text field's rect.
S_API bool S_CALLTYPE SteamAPI_ISteamUtils_ShowModalGamepadTextInput(intptr_t instancePtr, int eLineInputMode)
{
	ISteamUtils* p = g_bClientReady ? g_ClientCtx.SteamUtils() : nullptr;
	return p ? p->ShowFloatingGamepadTextInput((EFloatingGamepadTextInputMode)eLineInputMode, 0, 0, 0, 0) : false;
}

// ---- ISteamApps (STEAMAPPS_INTERFACE_VERSION009) ----
S_API void S_CALLTYPE SteamAPI_ISteamApps_SetGamePerformanceSetting(intptr_t instancePtr, int setting)
{
	if (void* p = UcoExactInterface(!g_bClientReady, "STEAMAPPS_INTERFACE_VERSION009"))
		UcoVCall<void>(p, 33, setting);
}
S_API void S_CALLTYPE SteamAPI_ISteamApps_SetGameRenderResolution(intptr_t instancePtr, uint32 unWidth, uint32 unHeight)
{
	if (void* p = UcoExactInterface(!g_bClientReady, "STEAMAPPS_INTERFACE_VERSION009"))
		UcoVCall<void>(p, 34, unWidth, unHeight);
}

// ---- ISteamMatchmakingServers (SteamMatchMakingServers003) ----
class ISteamMatchmakingServerFriendsResponse
{
public:
	virtual void AddFriendToList(CSteamID steamID, const char* pchName, bool bCurrentlyConnected) = 0;
	virtual void FriendsFailedToRespond() = 0;
	virtual void FriendsRefreshComplete() = 0;
};
S_API int S_CALLTYPE SteamAPI_ISteamMatchmakingServers_ServerFriends(intptr_t instancePtr, uint32 unIP, uint16 usPort, ISteamMatchmakingServerFriendsResponse* pRequestServersResponse)
{
	if (void* p = UcoExactInterface(false, "SteamMatchMakingServers003"))
		return UcoVCall<int>(p, 16, unIP, usPort, pRequestServersResponse);
	return -1;   // HSERVERQUERY_INVALID
}
S_API void S_CALLTYPE SteamAPI_ISteamMatchmakingServerFriendsResponse_AddFriendToList(ISteamMatchmakingServerFriendsResponse* self, uint64 steamID, const char* pchName, bool bCurrentlyConnected)
{
	self->AddFriendToList(CSteamID(steamID), pchName, bCurrentlyConnected);
}
S_API void S_CALLTYPE SteamAPI_ISteamMatchmakingServerFriendsResponse_FriendsFailedToRespond(ISteamMatchmakingServerFriendsResponse* self)
{
	self->FriendsFailedToRespond();
}
S_API void S_CALLTYPE SteamAPI_ISteamMatchmakingServerFriendsResponse_FriendsRefreshComplete(ISteamMatchmakingServerFriendsResponse* self)
{
	self->FriendsRefreshComplete();
}

// ---- ISteamRemotePlay (STEAMREMOTEPLAY_INTERFACE_VERSION004) ----
inline void* UcoRemotePlay004() { return UcoExactInterface(false, "STEAMREMOTEPLAY_INTERFACE_VERSION004"); }
S_API bool S_CALLTYPE SteamAPI_ISteamRemotePlay_BSessionRemotePlayTogether(intptr_t instancePtr, RemotePlaySessionID_t unSessionID)
{
	void* p = UcoRemotePlay004();
	return p ? UcoVCall<bool>(p, 2, unSessionID) : false;
}
S_API uint32 S_CALLTYPE SteamAPI_ISteamRemotePlay_GetSessionGuestID(intptr_t instancePtr, RemotePlaySessionID_t unSessionID)
{
	void* p = UcoRemotePlay004();
	return p ? UcoVCall<uint32>(p, 4, unSessionID) : 0;
}
S_API int S_CALLTYPE SteamAPI_ISteamRemotePlay_GetSmallSessionAvatar(intptr_t instancePtr, RemotePlaySessionID_t unSessionID)
{
	void* p = UcoRemotePlay004();
	return p ? UcoVCall<int>(p, 5, unSessionID) : 0;
}
S_API int S_CALLTYPE SteamAPI_ISteamRemotePlay_GetMediumSessionAvatar(intptr_t instancePtr, RemotePlaySessionID_t unSessionID)
{
	void* p = UcoRemotePlay004();
	return p ? UcoVCall<int>(p, 6, unSessionID) : 0;
}
S_API int S_CALLTYPE SteamAPI_ISteamRemotePlay_GetLargeSessionAvatar(intptr_t instancePtr, RemotePlaySessionID_t unSessionID)
{
	void* p = UcoRemotePlay004();
	return p ? UcoVCall<int>(p, 7, unSessionID) : 0;
}

// ---- ISteamUGC ---- Appended to version 021 WITHOUT a version bump, so the
// object alone cannot say whether the slots exist. Valve's own steam_api64.dll
// makes the same call unguarded.
inline void* UcoUgc021(intptr_t instancePtr)
{
	const bool bServer = g_bServerReady
		&& (!g_bClientReady || instancePtr == (intptr_t)g_ServerCtx.SteamUGC());
	return UcoExactInterface(bServer, "STEAMUGC_INTERFACE_VERSION021");
}
S_API bool S_CALLTYPE SteamAPI_ISteamUGC_MarkDownloadedItemAsUnused(intptr_t instancePtr, PublishedFileId_t nPublishedFileID)
{
	void* p = UcoUgc021(instancePtr);
	return p ? UcoVCall<bool>(p, 96, nPublishedFileID) : false;
}
S_API uint32 S_CALLTYPE SteamAPI_ISteamUGC_GetNumDownloadedItems(intptr_t instancePtr)
{
	void* p = UcoUgc021(instancePtr);
	return p ? UcoVCall<uint32>(p, 97) : 0;
}
S_API uint32 S_CALLTYPE SteamAPI_ISteamUGC_GetDownloadedItems(intptr_t instancePtr, PublishedFileId_t* pvecPublishedFileIDs, uint32 cMaxEntries)
{
	void* p = UcoUgc021(instancePtr);
	return p ? UcoVCall<uint32>(p, 98, pvecPublishedFileIDs, cMaxEntries) : 0;
}

// ---- ISteamNetworkingSockets ---- Removed after version 009; the replacement
// fills the same struct and adds optional per-lane output.
S_API EResult S_CALLTYPE SteamAPI_ISteamNetworkingSockets_GetConnectionRealTimeStatus(intptr_t instancePtr, HSteamNetConnection hConn, SteamNetConnectionRealTimeStatus_t* pStatus, int nLanes, SteamNetConnectionRealTimeLaneStatus_t* pLanes);
S_API bool S_CALLTYPE SteamAPI_ISteamNetworkingSockets_GetQuickConnectionStatus(intptr_t instancePtr, HSteamNetConnection hConn, SteamNetConnectionRealTimeStatus_t* pStats)
{
	return SteamAPI_ISteamNetworkingSockets_GetConnectionRealTimeStatus(instancePtr, hConn, pStats, 0, nullptr) == k_EResultOK;
}
