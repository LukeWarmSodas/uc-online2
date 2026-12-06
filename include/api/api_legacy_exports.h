// Old-SDK exports that Valve's steam_api(64).dll still carries for games built
// against ~2013-2017 Steamworks, which we were missing (found by diffing our
// export table against gbe_fork's). A game that imports one of these statically
// won't even start without it ("entry point not found").
//
// Two of the public names clash with C++ inlines in our modern SDK headers
// (steam_gameserver.h has a 5-argument inline SteamGameServer_Init; isteamclient.h
// an inline SteamGameServerClient), so those are compiled under a UCO_ name and
// exported under the real one with a linker alias.

#if defined(_M_IX86)
	// __cdecl exports are decorated with a leading underscore on x86
	#define UCO_EXPORT_AS(pub, impl) __pragma(comment(linker, "/EXPORT:" pub "=_" impl))
#else
	#define UCO_EXPORT_AS(pub, impl) __pragma(comment(linker, "/EXPORT:" pub "=" impl))
#endif

// Pre-1.48 SteamGameServer_Init: same six arguments as SteamGameServer_InitSafe
// (usSteamPort is ignored by modern Steam, as it is there).
extern "C" bool S_CALLTYPE UCO_SteamGameServer_Init(uint32 unIP, uint16 usSteamPort, uint16 usGamePort,
	uint16 usQueryPort, EServerMode eMode, const char* pszVersion)
{
	UCOLOG("[UCOnline2] SteamGameServer_Init (old SDK)\r\n");
	return SteamGameServer_InitSafe(unIP, usSteamPort, usGamePort, usQueryPort, eMode, pszVersion);
}
UCO_EXPORT_AS("SteamGameServer_Init", "UCO_SteamGameServer_Init")

// Old name of the game server's ISteamClient accessor
extern "C" ISteamClient* S_CALLTYPE UCO_SteamGameServerClient()
{
	UCOLOG("[UCOnline2] SteamGameServerClient (old SDK)\r\n");
	return SteamGameServerSteamClient();
}
UCO_EXPORT_AS("SteamGameServerClient", "UCO_SteamGameServerClient")

S_API ISteamAppList* S_CALLTYPE SteamAppList()
{
	UCOLOG("[UCOnline2] SteamAppList\r\n");
	return g_bClientReady ? g_ClientCtx.SteamAppList() : nullptr;
}

// ISteamUnifiedMessages and ISteamMasterServerUpdater are gone from the SDK.
// Ask real Steam for them by name; if it no longer serves them the game gets
// null, which is what Valve's own DLL returns when the interface is unavailable.
S_API void* S_CALLTYPE SteamUnifiedMessages()
{
	UCOLOG("[UCOnline2] SteamUnifiedMessages (old SDK)\r\n");
	if (!g_bClientReady || !g_pSteamClient) return nullptr;
	return g_pSteamClient->GetISteamGenericInterface(g_ClientUser, g_ClientPipe, "STEAMUNIFIEDMESSAGES_INTERFACE_VERSION001");
}

S_API void* S_CALLTYPE SteamMasterServerUpdater()
{
	UCOLOG("[UCOnline2] SteamMasterServerUpdater (old SDK)\r\n");
	if (!g_bServerReady || !g_pServerClient) return nullptr;
	return g_pServerClient->GetISteamGenericInterface(g_ServerUser, g_ServerPipe, "SteamMasterServerUpdater001");
}

// Old name of SteamAPI_RestartAppIfNecessary
S_API bool S_CALLTYPE SteamAPI_RestartApp(uint32 appId)
{
	UCOLOG("[UCOnline2] SteamAPI_RestartApp (old SDK) -> RestartAppIfNecessary\r\n");
	return SteamAPI_RestartAppIfNecessary(appId);
}
