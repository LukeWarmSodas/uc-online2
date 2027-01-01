# photon_universal plugin

**One DLL that handles every Photon multiplayer path UCOnline2 supports.**

This is the consolidated "mega" plugin. It replaces the old per-flavor plugins (`photon_realtime`, `photon_realtime_mono`, `photon_fusion`) with a single DLL that **auto-detects** the game's setup at launch and installs only the relevant hooks. You no longer pick a plugin per game — drop this one in and it figures out the rest.

It covers:

- **Photon Realtime / PUN** — IL2CPP *and* Mono scripting backends, with **local mode** (no Photon app at all, the default since v1.20.31) or your own Photon app
- **Photon Fusion 2** — IL2CPP, own Photon app only
- **Photon Voice** — paired with a Realtime/PUN connection (served by local mode too)
- **Photon Bolt (legacy)** — **local mode** (experimental, v1.20.32+); Photon no longer issues Bolt apps, so there is no own-app mode

It runs in one of three modes, picked in `union-crax.ini`:

| Mode | ini | Photon account needed | Covers |
|---|---|---|---|
| **Local mode** (default) | `[Realtime] LocalMode=1` | No | Realtime/PUN + Voice |
| **Your own Photon app** | `PhotonAppIdRealtime=` / `PhotonAppIdFusion=` + Custom Auth | Yes (free) | Realtime/PUN, Voice, Fusion |
| **Game's own app** | `KeepGameApp=1` | No | Only if that app allows anonymous players |

At init the plugin detects the Unity backend (Mono vs IL2CPP) by which runtime DLL is loaded and the Photon flavor (Realtime/PUN vs Fusion) by metadata/assembly scan. Modules that don't apply are simply never installed.

## Quick terminology

- **Photon Realtime SDK** is Photon's low-level networking library. On the [Photon dashboard](https://dashboard.photonengine.com/) you create apps of type **`Realtime`**.
- **PUN (Photon Unity Networking)** is a higher-level Unity wrapper *built on top of* Realtime. A PUN game ships `PhotonUnityNetworking.dll` + `PhotonRealtime.dll`; its dashboard app is still a **Realtime-type** app.
- **Photon Fusion 2** is a separate, newer middleware. A Fusion game ships `Fusion.Realtime.dll` etc., and its dashboard app is type **`Fusion`**.
- **Photon Voice** (`PhotonVoice.PUN.dll`) is voice chat. It needs a **second, separate** Photon app of type **`Voice`** with its own AppId GUID.

## Confirmed working

| Game | Steam AppId | Backend / flavor | Notes |
|---|---|---|---|
| **R.E.P.O.** | 3241660 | Mono · Realtime/PUN + Voice | **Local mode** confirmed two-player (v1.20.31): Steam invite, friends-list join, voice, host leaving. With your own apps it needs **two** (one Realtime + one Voice); the Voice slot is mandatory — Photon's NameServer rejects the connection if the Voice AppId still holds the dev's GUID. |
| **PEAK** | 3527290 | Mono · Realtime/PUN + Voice | Same shape as R.E.P.O. — PUN + proximity-chat Voice. Confirmed with own Realtime + Voice apps; local mode not tested yet. Steam-friends-invite co-op. |
| **Outbound** | 2681030 | IL2CPP · Fusion 2 | First Fusion target; works asset-patch-free at runtime. |
| **DEVOUR** | 1274570 | IL2CPP · Bolt | **Local mode** (v1.20.32): hosting and a friend joining through Steam tested; a full round not yet. The lobby popup "Failed to connect. Please exit the game and restart Steam." is harmless: the game shows it when its item shop can't load prices under UCO2. Press OK. |

## Local mode (default for Realtime/PUN and Bolt)

```ini
[Realtime]
LocalMode=1
```

No Photon account, no AppIds, no Custom Auth. **Every player needs it on** — a local-mode player and a Photon-Cloud player can't see each other.

How it works:

- The plugin runs a small Photon server **inside the game**, on `127.0.0.1` (NameServer 5058, Master 5055, Game 5056, plus the alternative ports some games use), and points the game's `ConnectUsingSettings` at it. The game keeps its own AppIds and connects with auth `None`; the local server accepts anyone.
- **A room lives on the machine of the player who created it.** When a friend joins — by Steam invite or the friends list — their local server finds the host through the game's Steam lobby and relays their game connection to the host's server over **Steam networking** (`ISteamNetworkingMessages`). Steam handles NAT and relays, so nobody opens ports.
- **Room lists and random matchmaking** across machines: each player also sits in a hidden (Invisible-type) Steam lobby that lists the rooms they host. Rooms the game keeps out of lists are published only as a hash of their name. The game never sees this lobby — the plugin hides its callbacks through the host's `RegisterCallbackFilter`, so it needs **UCOnline2 v1.20.31+** (on an older host, room lists only show rooms of players in your Steam lobby).
- **Host leaving:** the host keeps every relaying player's server up to date with a copy of the room (properties, players, cached events). When the host quits or times out (20 s), the player who becomes master takes the room over on their machine and the rest reconnect to them. The game just sees the host leave and the master switch, as on real Photon.
- **Voice** rooms are served by the same server — no Voice app needed.

- **Bolt** games use the same `[Realtime] LocalMode=1` line. Bolt sends its game traffic as Photon room events, so it rides the same relay; the plugin also turns off Bolt's direct-connection (punch-through) attempt, which can't work against a local server.

Status: confirmed two-player in R.E.P.O. (invite, friends-list join, voice, host leaving). Host leaving with 3+ players and public room lists across machines are tested locally only. Bolt (DEVOUR): hosting and joining tested, a full round not yet. Not for Fusion yet.

Log lines to look for (`%TEMP%\uc_online2.log`):

- `[Universal] LocalMode: local Photon server started (no Photon app needed)`
- `[PhotonLocal] listening on 127.0.0.1 -- NameServer …` and `Steam transport ready (you are …)`
- `[PhotonLocal] room directory ready (hidden Steam lobby …)` — the room directory is up
- `[PhotonLocal] published N room(s) to the room directory and your Steam lobby` — on the host
- `[PhotonLocal] room "…" is hosted by … -- relaying this player's game connection there` — on a joiner
- `room "…" lost its host (…) -- this player hosts it now` / `-- moving to …` — host migration
- `LocalMode: Steam asks the game to join lobby …` — Steam delivered a friends-list/invite join

The wire protocol the local server speaks is written up in [`LOCALMODE_PROTOCOL.md`](LOCALMODE_PROTOCOL.md).

## Own Photon app: how multiplayer auth is bypassed

Photon-backed games normally authenticate with a Steam ticket validated against the *developer's* publisher key — which you don't have. The fix has two parts:

1. **Redirect the game to a Photon app you control** by rewriting the Photon AppId GUID on the wire at runtime (no asset patching needed — see below).
2. **Point that Photon app at a permissive Custom Authentication URL** — use the shared **`https://photon.lukewarmsodas.workers.dev`** (a hosted endpoint that always replies success; nothing to deploy), and force the wire-time auth type to `Custom`.

Both Photon's master/NameServer then accept the client without a real publisher key.

## Setup

This is the setup for the **own Photon app** mode (Fusion games, or a Realtime game where local mode doesn't work). For local mode, the ini line above is all there is. Setup is asset-patch-free — the plugin reads everything from `union-crax.ini` and rewrites AppIds on the wire at runtime, so you never modify the game's `resources.assets`.

> **Shortcut:** **`UCO2.Patcher.exe`** (the release GUI) automates the DLL + ini steps — point it at a game folder and it detects whether the game uses Photon (Realtime/PUN or Fusion, Mono or IL2CPP, and whether it ships Voice). For Realtime/PUN it picks **local mode** by default (turning it off asks first); otherwise it prompts for the real Steam AppId and your Photon GUID(s), writes `union-crax.ini` with the right section, and copies `photon_universal.dll` into `<game>\plugins\`. Non-Photon games are detected and skipped. (The repo-root `patch.bat` CLI does the same from source.) You still create the Photon app(s) and point their Custom Auth at `https://photon.lukewarmsodas.workers.dev` (steps 1–2 below), and drop in UCOnline2's `steam_api64.dll` yourself.

### 1. Create your Photon app(s)

At <https://dashboard.photonengine.com/> (free, no card):

- **Realtime/PUN game:** create one app of type **`Realtime`**. If the game has voice chat, also create one of type **`Voice`**.
- **Fusion 2 game:** create one app of type **`Fusion`**.

Copy each app's **AppId** GUID (e.g. `4ff936cd-afb9-486b-b8e3-6ab23d915af0`).

### 2. Point each app at the shared Custom Auth URL

On each Photon app you created (Realtime, Voice, Fusion — whichever apply):
**Manage → Authentication → Add Provider → Custom**, set the URL to

```
https://photon.lukewarmsodas.workers.dev
```

leave the mandatory key/value pairs empty, and **uncheck "Reject Clients on Authentication Failure"**. Save. Make sure it's the **only** Custom provider on the app — if an older URL is still listed, Photon may keep calling that one.

That's it — **you don't need to host anything.** `photon.lukewarmsodas.workers.dev` is a shared, permissive endpoint that approves every request and echoes the player's Steam name back as the `Nickname` (see "Player display name" below). It knows nothing about which Photon app points at it, so it works for anyone's app.

> **Set up before v1.20.17 with `https://photon.iforgor.cc`?** Change it to the URL above. That host sits behind Cloudflare Bot Fight Mode, which challenges Photon's server-to-server auth calls, so **every** login through it failed — in-game it looks like the connection hangs or times out, and the log shows `CustomAuthenticationFailed ... (403) Forbidden` (see step 5).

<details>
<summary>Prefer to self-host the auth endpoint?</summary>

Deploy this to <https://workers.cloudflare.com>, then use your own `https://….workers.dev` URL in place of `photon.lukewarmsodas.workers.dev`.

**Keep it on `workers.dev`** — don't route it through a custom domain on a zone with Cloudflare bot protection. Photon calls the URL from Azure datacenter IPs with an empty User-Agent, which is exactly what **Bot Fight Mode** challenges, and a challenge reaches Photon as a `403`. On the Free plan Bot Fight Mode can't be skipped per hostname, so a custom domain means turning it off for the whole zone.

```js
export default {
  async fetch(request) {
    // The plugin sends the player's Steam name as ?name=... (see "Player
    // display name" below). Echo it back as the Nickname; fall back to a
    // constant if it's absent.
    const name = new URL(request.url).searchParams.get("name") || "Player";
    return new Response(JSON.stringify({
      ResultCode: 1,
      UserId: "anon-" + crypto.randomUUID(),
      Nickname: name
    }), { headers: { "Content-Type": "application/json" } });
  }
};
```
</details>

### 3. Deploy the DLL

Build (see [Build](#build)) and copy `photon_universal.dll` into the game's plugins folder:

```powershell
Copy-Item plugins\photon_universal\relbuild\x64\photon_universal.dll `
  C:\path\to\TheGame\plugins\ -Force
```

Create that `plugins\` folder if it doesn't exist. Also drop UCOnline2's `steam_api64.dll` into the game's Steam-loading location (back up the original first).

### 4. Configure `union-crax.ini`

Place `union-crax.ini` next to the game exe. Fill in **only** the section(s) matching the game's Photon flavor — the plugin reads both and ignores the inactive one.

```ini
[Settings]
AppId=480
ogAppId=<the game's real Steam AppId>
PluginsFolder=plugins
GetStubbedLol=false

; --- Realtime / PUN games: either local mode (no app) ---
[Realtime]
LocalMode=1
; --- ...or your own app(s) ---
[Realtime]
PhotonAppIdRealtime=<your Realtime-type app's GUID>
PhotonAppIdVoice=<your Voice-type app's GUID>   ; optional, voice-chat games only
ForcedAuthType=0

; --- Fill this for Fusion 2 games ---
[Fusion]
PhotonAppIdFusion=<your Fusion-type app's GUID>
ForcedAuthType=0
```

- `LocalMode=1` — local mode (see above). Wins over the AppIds and `KeepGameApp`.
- `PhotonAppIdRealtime` — your Realtime app's GUID. Applied to the Realtime peer in `OpAuthenticate` and the `SendOperation` params dict.
- `PhotonAppIdVoice` — optional. The plugin classifies peer instances at runtime (first peer = Realtime, second distinct peer = Voice) and routes the Voice peer's `params[224]` to this GUID. Required for any PUN game that ships `PhotonVoice` (like R.E.P.O.).
- `PhotonAppIdFusion` — your Fusion app's GUID.
- `ForcedAuthType=0` — `Custom` (matches the Custom Auth provider). Use `255` for `None` if you want pure anonymous instead.
- `VerboseLog=1` — optional. Log **every** Photon operation response and connection-state change, not just the failures. Failed connects/logins and dropped connections are logged either way (see step 5). The patcher's **Verbose Photon logging** toggle sets it.

The `[Realtime]` section is also accepted under the legacy name `[PUN]`, so inis written by older tooling keep working.

### Staying on the game's own Photon app (`KeepGameApp`)

```ini
[Realtime]        ; or [Fusion], or [Bolt] for Bolt pass-through
KeepGameApp=1
```

This keeps the game's own AppIds (Realtime, Voice, Fusion), forces auth type `None` (255) and sends none of the worker's login params. You get the game's real rooms and players without your own apps or their CCU quota. It overrides any AppIds in the section, the same rule as `[EOS]`/`[PlayFab]` KeepGame*. The patcher's **Use the game's own Photon app** toggle sets it.

It only gets in when the game's Photon app accepts **anonymous** clients, meaning no auth provider is configured or the dashboard's "allow anonymous clients" option is on. If the publisher's app requires Steam or custom auth, the server rejects the login. That's a server-side setting nothing on the client can override; the failed `Authenticate` shows in the log regardless of `VerboseLog`. Use your own AppIds plus the worker in that case.

For Bolt, `[Bolt] KeepGameApp=1` leaves the game's Bolt AppId alone and asks the shared Photon hooks to use anonymous auth where they apply. Prefer local mode for Bolt games.

### Player display name (Steam username)

Games that read their nickname from the Custom Auth response (e.g. Phasmophobia) otherwise show the Worker's constant `Nickname` for *every* player. The plugin fixes this by sending the player's name to the Worker as a custom-auth parameter:

- On `OpAuthenticate` it sets `params[216]` (`ClientAuthenticationParams`) to `name=<url-encoded name>`. Photon forwards that to the Custom Auth URL as `?name=...`, and the Worker echoes it back as the `Nickname` (see the Worker code above).
- The name defaults to the **real Steam persona** — UCOnline2 proxies `ISteamFriends` straight through to real Steam, so each player gets their own Steam username automatically. No config needed.
- Override with `[Realtime] Nickname=<text>` if you want a fixed name instead.
- Requires the name-echoing Worker above. With the old constant-`Nickname` Worker the injected param is simply ignored (safe no-op).

Log line proving it fired: `[Universal] Photon Nickname from Steam persona '…' -> params[216]=name=…`.

### 5. Launch and verify

Run the game, trigger multiplayer, and tail the log:

```powershell
Get-Content "$env:TEMP\uc_online2.log" -Wait -Tail 40
```

The lines that prove each module fired:

- `[Realtime] OpAuthenticate hook @ …` / `[Realtime/Mono] module active` — Realtime/PUN hooks in place.
- `[Realtime] SendOp op=220 (Realtime peer): params[224] AppId -> …` — wire-time AppId rewrite fired (critical: PUN's `OpGetRegions` op 220 sends an *empty* ApplicationId that Photon would otherwise reject).
- `[Fusion] OpAuthenticate: authType X -> 0` — Fusion auth-type override fired.
- `[Realtime/Mono] response logging: OnOperationResponse=hooked OnStatusChanged=hooked` — the plugin can see what Photon sends **back** (below).

Photon dashboard CCU going 0 → 1 confirms the connection reached your app.

#### When it doesn't connect

The plugin logs Photon's own answer whenever a connect, login or join fails, or the connection drops — no flag needed. The line to look for:

```
response (Realtime peer, NameServer): op=230 Authenticate FAILED -> ReturnCode 32755 CustomAuthenticationFailed: "The remote server returned an error: (403) Forbidden."
```

| What the log says | What it means |
|---|---|
| `CustomAuthenticationFailed` … `(403) Forbidden` | Photon called your app's Custom Auth URL and was **refused**. The app points at an old/dead worker, or the URL sits behind Cloudflare bot protection (see step 2). Re-point it at `https://photon.lukewarmsodas.workers.dev`. |
| `CustomAuthenticationFailed` with another HTTP error | Same idea — the Custom Auth URL answered with an error. Open it in a browser; it should show `{"ResultCode":1,...}`. |
| `InvalidAuthentication` | The AppId was rejected — usually a Realtime GUID in the Voice slot or vice versa (see "Why two Photon apps" below). |
| `MaxCcuReached` | Your Photon app is at its free-tier CCU limit. |
| `status … TimeoutDisconnect` / `DisconnectByServer…` | The connection itself dropped — network or firewall, not configuration. |

With `[Realtime] VerboseLog=1` you also get every successful step (`GetRegions -> Ok`, `Authenticate -> Ok`, …), which shows how far a connection got.

## Why two Photon apps for PUN+Voice games?

Games like R.E.P.O. open **two** Photon connections — one Realtime, one Voice — each with its own AppId, each validated server-side by product type. Put a Realtime AppId where Voice is expected → `InvalidAuthentication`. Leave Voice pointing at the dev's GUID → same rejection. You must create both apps and set `PhotonAppIdVoice`; the plugin routes the second peer to it automatically.

## Trying it on a new game

The plugin auto-detects, so the practical question is just *which Photon middleware* the game uses:

- **`Fusion.Realtime.dll` present anywhere under `<Game>_Data\`** → Fusion 2. Fill `[Fusion]` with your own app.
- **`PhotonUnityNetworking.dll` + `PhotonRealtime.dll` in `<Game>_Data\Managed\`** → Mono PUN. Try `[Realtime] LocalMode=1` first; fall back to your own apps (plus a Voice app if `PhotonVoice.PUN.dll` is there).
- **No `Managed\` folder, C# in `GameAssembly.dll`** → IL2CPP. Scan `<Game>_Data\il2cpp_data\Metadata\global-metadata.dat`: `PhotonNetwork` + `LoadBalancingClient` present (and no `NetworkRunner`) = PUN → `[Realtime]` as above (local mode has the IL2CPP hook but is only confirmed on Mono so far); `NetworkRunner` present = Fusion → fill `[Fusion]`.

If the game is pure Steam P2P with no Photon at all, you don't need this plugin — test bare first.

## Build

```powershell
msbuild plugins\photon_universal\photon_universal_plugin.vcxproj `
  -p:Configuration=Release -p:Platform=x64 -m
```

Output: `plugins\photon_universal\relbuild\x64\photon_universal.dll`. MinHook is statically linked.

## What the plugin does at runtime (per module)

- **Realtime/PUN (IL2CPP & Mono):** hooks `LoadBalancingPeer.OpAuthenticate` / `OpAuthenticateOnce` (rewrite `appId`, force `authType=0`), every 3-arg `PhotonPeer.SendOperation` overload (Dictionary and ParameterDictionary; rewrite `params[224]` ApplicationId + `params[217]` auth type for ops 220/226/230/231), and `AuthenticationValues.set_AuthType`. A per-peer classifier routes the first peer to the Realtime AppId and the second distinct peer to the Voice AppId.
- **Local mode (IL2CPP & Mono):** hooks `ConnectUsingSettings` and points the game's `AppSettings` at `127.0.0.1:5058` (UDP, no region fixed, so the game's region picker still works). Starts the in-process server (`photon_local_server.h`: ENet-style reliable UDP, DH key exchange + AES, Protocol16/18, the NameServer/Master/Game operations the Realtime SDK uses) and the Steam transport (`photon_steam_transport.h`: finds room hosts through lobby data, relays over `ISteamNetworkingMessages`, keeps the room directory lobby).
- **Fusion 2:** hooks `PhotonAppSettings.get_Global` (rewrite `AppIdFusion`), `AuthenticationValues.set_AuthType`, and `LoadBalancingPeer.OpAuthenticate`/`OpAuthenticateOnce` (force `authType` at offset 0x10 on the wire).

## Limitations

- Local mode: every player must have it on; Realtime/PUN only (no Fusion/Bolt yet); the room directory returns at most 50 hosts; games that put their own Steam lobby searches in flight at the same moment could in theory mix filters with ours.
- Own-app mode: players must share the same Photon AppId(s).
- The Cloudflare Worker accepts every auth request — don't reuse that Photon app for anything real.
- Photon free tier caps CCU (~20) — fine for friend groups, not public servers. Local mode has no CCU cap.
- Anti-cheat blocks this — don't try it on EAC/BattlEye titles.
