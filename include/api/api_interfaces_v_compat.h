// Versioned flat accessors (SteamAPI_Steam<Iface>_vNNN) for interface versions
// our SDK headers don't carry: older ones, and the newest SDK's (Utils011,
// Apps009, Input007, MatchMakingServers003, NetworkingSockets013, RemotePlay004).
// A game importing one we lacked failed to load ("The SteamAPI_SteamUtils_v011
// procedure entry point cannot be found"). List from diffing gbe_fork's exports.
//
// Each returns the object we already serve for that interface. Only flat-API
// callers use these, and they pass the pointer straight back into OUR
// SteamAPI_ISteam* wrappers, which are compiled against our layout -- so this
// stays consistent even where a newer version reordered its vtable (Utils011
// dropped GetCSERIPPort at slot 7). C++ callers request interfaces by version
// string instead, which goes to real Steam untouched.

S_API ISteamApps* S_CALLTYPE SteamAPI_SteamApps_v009() { g_bFlatApps009 = true; return SteamAPI_SteamApps_v008(); }
S_API ISteamController* S_CALLTYPE SteamAPI_SteamController_v007() { return SteamAPI_SteamController_v008(); }
S_API ISteamApps* S_CALLTYPE SteamAPI_SteamGameServerApps_v009() { g_bFlatApps009 = true; return SteamAPI_SteamGameServerApps_v008(); }
S_API void* S_CALLTYPE SteamAPI_SteamGameServerNetworkingMessages_v002() { return SteamAPI_SteamGameServerNetworkingMessages_SteamAPI_v002(); }
S_API void* S_CALLTYPE SteamAPI_SteamGameServerNetworkingSockets_SteamAPI_v009() { return SteamAPI_SteamGameServerNetworkingSockets_SteamAPI_v012(); }
S_API void* S_CALLTYPE SteamAPI_SteamGameServerNetworkingSockets_SteamAPI_v011() { return SteamAPI_SteamGameServerNetworkingSockets_SteamAPI_v012(); }
S_API void* S_CALLTYPE SteamAPI_SteamGameServerNetworkingSockets_SteamAPI_v013() { g_bFlatSockets013 = true; return SteamAPI_SteamGameServerNetworkingSockets_SteamAPI_v012(); }
S_API void* S_CALLTYPE SteamAPI_SteamGameServerNetworkingSockets_v009() { return SteamAPI_SteamGameServerNetworkingSockets_v008(); }
S_API ISteamUGC* S_CALLTYPE SteamAPI_SteamGameServerUGC_v014() { return SteamAPI_SteamGameServerUGC_v021(); }
S_API ISteamUGC* S_CALLTYPE SteamAPI_SteamGameServerUGC_v015() { return SteamAPI_SteamGameServerUGC_v021(); }
S_API ISteamUGC* S_CALLTYPE SteamAPI_SteamGameServerUGC_v018() { return SteamAPI_SteamGameServerUGC_v021(); }
S_API ISteamUtils* S_CALLTYPE SteamAPI_SteamGameServerUtils_v009() { return SteamAPI_SteamGameServerUtils_v010(); }
S_API ISteamUtils* S_CALLTYPE SteamAPI_SteamGameServerUtils_v011() { return SteamAPI_SteamGameServerUtils_v010(); }
S_API ISteamGameServer* S_CALLTYPE SteamAPI_SteamGameServer_v013() { return SteamAPI_SteamGameServer_v015(); }
S_API ISteamInput* S_CALLTYPE SteamAPI_SteamInput_v001() { return SteamAPI_SteamInput_v006(); }
S_API ISteamInput* S_CALLTYPE SteamAPI_SteamInput_v002() { return SteamAPI_SteamInput_v006(); }
S_API ISteamInput* S_CALLTYPE SteamAPI_SteamInput_v005() { return SteamAPI_SteamInput_v006(); }
S_API ISteamInput* S_CALLTYPE SteamAPI_SteamInput_v007() { return SteamAPI_SteamInput_v006(); }
S_API ISteamMatchmakingServers* S_CALLTYPE SteamAPI_SteamMatchmakingServers_v003() { return SteamAPI_SteamMatchmakingServers_v002(); }
S_API void* S_CALLTYPE SteamAPI_SteamNetworkingSockets_SteamAPI_v009() { return SteamAPI_SteamNetworkingSockets_SteamAPI_v012(); }
S_API void* S_CALLTYPE SteamAPI_SteamNetworkingSockets_SteamAPI_v011() { return SteamAPI_SteamNetworkingSockets_SteamAPI_v012(); }
S_API void* S_CALLTYPE SteamAPI_SteamNetworkingSockets_SteamAPI_v013() { g_bFlatSockets013 = true; return SteamAPI_SteamNetworkingSockets_SteamAPI_v012(); }
S_API ISteamRemotePlay* S_CALLTYPE SteamAPI_SteamRemotePlay_v004() { return SteamAPI_SteamRemotePlay_v003(); }
S_API ISteamRemoteStorage* S_CALLTYPE SteamAPI_SteamRemoteStorage_v014() { return SteamAPI_SteamRemoteStorage_v016(); }
S_API ISteamUGC* S_CALLTYPE SteamAPI_SteamUGC_v014() { return SteamAPI_SteamUGC_v021(); }
S_API ISteamUGC* S_CALLTYPE SteamAPI_SteamUGC_v015() { return SteamAPI_SteamUGC_v021(); }
S_API ISteamUGC* S_CALLTYPE SteamAPI_SteamUGC_v018() { return SteamAPI_SteamUGC_v021(); }
S_API ISteamUserStats* S_CALLTYPE SteamAPI_SteamUserStats_v011() { return SteamAPI_SteamUserStats_v012(); }
S_API ISteamUser* S_CALLTYPE SteamAPI_SteamUser_v020() { return SteamAPI_SteamUser_v023(); }
S_API ISteamUser* S_CALLTYPE SteamAPI_SteamUser_v022() { return SteamAPI_SteamUser_v023(); }
S_API ISteamUtils* S_CALLTYPE SteamAPI_SteamUtils_v009() { return SteamAPI_SteamUtils_v010(); }
S_API ISteamUtils* S_CALLTYPE SteamAPI_SteamUtils_v011() { return SteamAPI_SteamUtils_v010(); }
S_API ISteamVideo* S_CALLTYPE SteamAPI_SteamVideo_v001() { return SteamAPI_SteamVideo_v007(); }

// Newer than SDK 1.65 (present in the Steam client, not yet in gbe_fork's headers).
S_API ISteamUser* S_CALLTYPE SteamAPI_SteamUser_v024() { return SteamAPI_SteamUser_v023(); }
S_API ISteamGameServer* S_CALLTYPE SteamAPI_SteamGameServer_v016() { return SteamAPI_SteamGameServer_v015(); }
