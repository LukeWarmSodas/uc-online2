# Photon LocalMode: protocol spec (recon)

Notes for the planned `[Realtime] LocalMode=1`: a Photon server inside the plugin, on
127.0.0.1, so PUN/Realtime games need no Photon account. Players' local servers talk to
each other over real Steam networking (design in the memory note
`plugins-as-local-emulators`).

Source: R.E.P.O. (Mono), decompiled `Photon3Unity3D.dll` 4.1.8.21 and `PhotonRealtime.dll`.
All values below are facts read from the client; the server side is inferred from what the
client sends and expects. Byte order: every multi-byte wire integer here is
**big-endian**.

## 1. UDP datagram (ENet-style, "EnetPeer")

Plain datagram header, 12 bytes:

| Off | Size | Field |
|---|---|---|
| 0 | 2 | peerID (int16). Client sends -1 until VerifyConnect assigns one |
| 2 | 1 | 0xCC (204) = CRC present, else 0. 1 = datagram-encrypted (not used by default) |
| 3 | 1 | command count in this datagram |
| 4 | 4 | sentTime (sender's ms clock) |
| 8 | 4 | challenge (random per client connection; server must echo it back) |
| 12 | 4 | CRC32, only if byte 2 = 0xCC (computed over the datagram with this field zeroed) |

Then `count` commands, each with a 12-byte header:

| Off | Size | Field |
|---|---|---|
| 0 | 1 | command type |
| 1 | 1 | channel (0xFF = control channel) |
| 2 | 1 | flags: bit0 reliable, bit1 unsequenced |
| 3 | 1 | reserved (4) |
| 4 | 4 | command size, header included |
| 8 | 4 | reliable sequence number |

Extra header by type: unreliable(7) +4 unreliable seq; unsequenced(11) +4 group;
fragment(8/15) +20 (startSeq, fragmentCount, fragmentNumber, totalLength, fragmentOffset).

Command types: 1 ACK, 2 CONNECT, 3 VERIFYCONNECT, 4 DISCONNECT, 5 PING, 6 SEND_RELIABLE,
7 SEND_UNRELIABLE, 8 SEND_FRAGMENT, 11 SEND_UNSEQUENCED, 12 SERVERTIME,
14 RELIABLE_UNSEQUENCED, 15 FRAGMENT_UNSEQUENCED, 16 ACK_UNSEQUENCED.

- **ACK** (size 20): body = acked reliable seq (4) + the sentTime of the datagram being
  acked (4). Every reliable command gets one.
- **CONNECT** (size 44, client -> server, channel 0xFF): 32-byte body, carries MTU at body+2
  and channel count at body+11.
- **VERIFYCONNECT** (size 44, server -> client): body starts with the assigned peerID
  (int16), then 30 bytes the client skips.
- Reliable commands are per-channel sequenced; the server must keep per-channel incoming
  and outgoing sequence numbers and deliver in order.

## 2. Handshake

1. Client -> CONNECT. Server -> VERIFYCONNECT (assign peerID) + ACK.
2. Client -> SEND_RELIABLE on channel 0 with the **init request** (41 bytes, InitV2):
   `F3 00 <protoVer 2 bytes: 01 08 = Protocol18> <sdkId> <client version 3 bytes> 00`
   then 32 bytes AppId (ASCII, zero padded; "LoadBalancing" if empty).
3. Server -> a message with type 1 (InitResponse): `F3 01 ...`. The client then reports
   StatusCode.Connect.

## 3. Messages inside SEND_* commands

First byte 0xF3 (or 0xFD), second byte = message type | 0x80 if the rest is encrypted.

Types: 0 Init, 1 InitResponse, 2 Operation, 3 OperationResponse, 4 Event,
5 DisconnectReason, 6 InternalOperationRequest, 7 InternalOperationResponse, 8 Message,
9 RawMessage.

Encrypted (0x80) payloads: AES-CBC, zero IV, PKCS7, key from the key exchange below.

## 4. Key exchange (InternalOperation 0 = InitEncryption)

Done on the NameServer connection, and on any connection with AuthMode=Auth.

- Client sends InternalOperationRequest op 0 with param 1 = client public key (byte[]).
- Server replies InternalOperationResponse op 0, ReturnCode 0, param 1 = server public key.
- Diffie-Hellman over the **768-bit Oakley group** (prime in
  `Photon.SocketServer.Security.OakleyGroups.OakleyPrime768`), generator **22**, 160-bit
  random secret. Keys on the wire are big-endian with no sign byte.
- AES key = SHA-256(shared secret, big-endian, no leading zero byte).
- Afterwards the Authenticate operation arrives with the 0x80 flag.

A local server can pick any secret; nothing here is authenticated.

## 5. Serialization

R.E.P.O. uses **Protocol18** (`GpBinaryV18`, the LoadBalancingClient default). Type codes
from `Protocol18.GpType`: 2 Boolean, 3 Byte, 4 Short, 5 Float, 6 Double, 7 String, 8 Null,
9 CompressedInt, 10 CompressedLong, 11-18 small int/long forms, 19 Custom, 20 Dictionary,
21 Hashtable, 23 ObjectArray, 24 OperationRequest, 25 OperationResponse, 26 EventData,
27/28 false/true, 29-34 zero values, 64 Array, 66-74 typed arrays, 83-85 custom/dict/hashtable
arrays, 128+ slim custom types. Reference implementation: `Protocol18.cs` (compressed ints
are zigzag varints).

The server mostly **passes event payloads through untouched**, so it only needs to fully
parse operation parameters it acts on (room names, properties, target actors).

## 6. Realtime layer: one local server plays all three roles

Client flow: NameServer (port 5058) -> MasterServer -> GameServer. Each hop is a new
connection; the address for the next hop comes from the previous server's response
(param 230). A local server can answer every role on one port and hand back
`127.0.0.1:<port>` each time.

| Server | Ops the client uses |
|---|---|
| NameServer | 220 GetRegions, 230 Authenticate / 231 AuthenticateOnce |
| Master | 230/231 Authenticate, 229 JoinLobby, 228 LeaveLobby, 227 CreateGame, 226 JoinGame, 225 JoinRandomGame, 217 GetGameList, 221 GetLobbyStats, 222 FindFriends |
| Game | 230/231 Authenticate, 227 CreateGame, 226 JoinGame, 253 RaiseEvent, 252 SetProperties, 251 GetProperties, 248 ChangeGroups, 254 Leave |

Authenticate response fields the client reads: 221 Token, 225 UserId, 202 NickName,
192 EncryptionData (only if encryption mode asks for it), 196 Cluster, 230 next server
address. Return code 0 = OK; 32767 InvalidAuthentication, 32755 CustomAuthFailed,
32756 InvalidRegion are what it handles specially.

Events the server must generate: 255 Join (to everyone, with actor list), 254 Leave,
253 PropertiesChanged, 230/229 GameList/GameListUpdate (lobby), 226 AppStats.

Other key codes: parameter 255 RoomName, 254 ActorNr, 253 TargetActorNr, 252 ActorList,
251 Properties, 249 PlayerProperties, 248 GameProperties, 246 ReceiverGroup, 247 Cache,
245 Data, 244 Code, 203 MasterClientId. Room property keys: 255 MaxPlayers, 254 IsVisible,
253 IsOpen, 252 PlayerCount, 248 MasterClientId, 250 PropsListedInLobby.

## 7. Plan

- **M1, solo:** redirect the NameServer to 127.0.0.1, implement sections 1-6 for one
  client. Success = R.E.P.O. creates a room and loads in with no Photon app.
- **M2, two players:** room owner = host's node; other nodes forward over Steam
  (ISteamNetworkingMessages). Room list and JoinRandom = Steam lobbies tagged with
  ogAppId (every UCO2 game runs as AppId 480, so always filter).
- **Then:** master-client handover, Photon Voice (same protocol, second app), Fusion host
  mode.

Open questions for M1: exact shape of the GetRegions reply (it feeds the region pinger;
a single region avoids pinging), and whether PUN's auth flow here is AuthenticateOnce
(231) with an encryption mode in param 193.

## M1 status (2027-01-01): solo hosting works in R.E.P.O.

Implemented in `photon_local_server.h`, enabled by `[Realtime] LocalMode=1`, standalone host
in `tests/photon_local_host.cpp`. Things the real game taught us that the spec above missed:

- **Alternative UDP ports.** A game can set `ServerPortOverrides` (R.E.P.O. does): NameServer
  27000, Master 27001, Game 27002. The override beats the AppSettings port and also rewrites
  the Master/Game ports the server hands back, so the server listens on BOTH sets
  (socket i plays role i % 3).
- **Region list.** Leave `FixedRegion` alone. R.E.P.O.'s host menu clears it to run
  GetRegions + ping and builds its region page from `RegionHandler.EnabledRegions`; forcing a
  region skips that and the page throws. GetRegions answers one region, `local`, with address
  `127.0.0.1:5055` (host:port -- the client swaps in its ping port). Region pings are raw
  13-byte UDP datagrams to the Master port, echoed back unchanged.
- **Rooms are per AppId.** PUN Voice joins `<room>_voice_` on its own AppId; rooms are keyed by
  the AppId each client sends in Init.
- **Mono field writes.** `mono_field_set_value` takes a reference-type value as the object
  pointer itself; IL2CPP's takes its address (see `MONO_SetFieldByName`).
