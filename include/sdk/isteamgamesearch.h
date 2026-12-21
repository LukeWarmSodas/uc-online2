//====== Copyright Valve Corporation, All rights reserved. ====================
//
// Purpose: Steam Game Search interface (SteamMatchGameSearch001).
//
// Layout follows Valve's ISteamGameSearch exactly: 14 methods, no virtual
// destructor, in this order. Steam's own adapter (CAdapterSteamGameSearch001)
// has the same 14 slots -- tools/steam_catalog checks it. Valve dropped the
// interface from the public headers in SDK 1.63; games built earlier still use it.
//
//=============================================================================

#ifndef ISTEAMGAMESEARCH_H
#define ISTEAMGAMESEARCH_H
#ifdef _WIN32
#pragma once
#endif

#include "steam_api_common.h"

#ifndef UCO_EGAMESEARCHERRORCODE_DEFINED
#define UCO_EGAMESEARCHERRORCODE_DEFINED
enum EGameSearchErrorCode_t
{
	k_EGameSearchErrorCode_OK = 1,
	k_EGameSearchErrorCode_Failed_Search_Already_In_Progress = 2,
	k_EGameSearchErrorCode_Failed_No_Search_In_Progress = 3,
	k_EGameSearchErrorCode_Failed_Not_Lobby_Leader = 4,
	k_EGameSearchErrorCode_Failed_No_Host_Available = 5,
	k_EGameSearchErrorCode_Failed_Search_Params_Invalid = 6,
	k_EGameSearchErrorCode_Failed_Offline = 7,
	k_EGameSearchErrorCode_Failed_NotAuthorized = 8,
	k_EGameSearchErrorCode_Failed_Unknown_Error = 9,
};

enum EPlayerResult_t
{
	k_EPlayerResultFailedToConnect = 1,
	k_EPlayerResultAbandoned = 2,
	k_EPlayerResultKicked = 3,
	k_EPlayerResultIncomplete = 4,
	k_EPlayerResultCompleted = 5,
};
#endif

class ISteamGameSearch
{
public:
	// Game player APIs
	virtual EGameSearchErrorCode_t AddGameSearchParams( const char *pchKeyToFind, const char *pchValuesToFind ) = 0;
	virtual EGameSearchErrorCode_t SearchForGameWithLobby( CSteamID steamIDLobby, int nPlayerMin, int nPlayerMax ) = 0;
	virtual EGameSearchErrorCode_t SearchForGameSolo( int nPlayerMin, int nPlayerMax ) = 0;
	virtual EGameSearchErrorCode_t AcceptGame() = 0;
	virtual EGameSearchErrorCode_t DeclineGame() = 0;
	virtual EGameSearchErrorCode_t RetrieveConnectionDetails( CSteamID steamIDHost, char *pchConnectionDetails, int cubConnectionDetails ) = 0;
	virtual EGameSearchErrorCode_t EndGameSearch() = 0;

	// Game host APIs
	virtual EGameSearchErrorCode_t SetGameHostParams( const char *pchKey, const char *pchValue ) = 0;
	virtual EGameSearchErrorCode_t SetConnectionDetails( const char *pchConnectionDetails, int cubConnectionDetails ) = 0;
	virtual EGameSearchErrorCode_t RequestPlayersForGame( int nPlayerMin, int nPlayerMax, int nMaxTeamSize ) = 0;
	virtual EGameSearchErrorCode_t HostConfirmGameStart( uint64 ullUniqueGameID ) = 0;
	virtual EGameSearchErrorCode_t CancelRequestPlayersForGame() = 0;
	virtual EGameSearchErrorCode_t SubmitPlayerResult( uint64 ullUniqueGameID, CSteamID steamIDPlayer, EPlayerResult_t EPlayerResult ) = 0;
	virtual EGameSearchErrorCode_t EndGame( uint64 ullUniqueGameID ) = 0;
};

#define STEAMGAMESEARCH_INTERFACE_VERSION "SteamMatchGameSearch001"

#endif // ISTEAMGAMESEARCH_H
