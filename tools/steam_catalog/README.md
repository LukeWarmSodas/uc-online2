# Steam interface catalog

`catalog.md` (committed) and `catalog.json` (generated locally, not committed: 1.3 MB) list every Steam interface version we know of (220 as of
2026-12): each method in vtable order, checked against the adapter tables inside the
installed `steamclient64.dll` and `steamclient.dll`.

    python -I tools/steam_catalog/build_catalog.py           # regenerate
    python -I tools/steam_catalog/build_catalog.py --check   # also fail on unsafe hook slots

Sources, highest priority first: a newer Steamworks SDK's `public/steam` (`--newsdk`, default
`~/Downloads/sdk/public/steam`; 1.65 as of 2026-12), our `include/sdk` headers, then gbe_fork's
`sdk/steam/isteam*NNN.h` for older ones (path: `--gbe`, default `../gbe_fork/sdk/steam`).
Nothing is copied from either into UCO2 -- the headers are only read.

Rules it applies:
- Only lines active on Windows (`#ifdef _WIN32` etc.) count.
- MSVC puts overloaded virtuals together at the first one's position, in reverse
  declaration order (ISteamUserStats `GetStat`, ISteamUGC `GetQueryUGCKeyValueTag`...).
- gbe's `STEAMWORKS_STRUCT_RETURN_N(type, Name, ...)` is a vtable entry.

Reading the results:
- `(+N in Steam)`: Steam's table has N extra slots at the end that no SDK declares. Harmless.
- `header has N more`: the header declares methods Steam's table doesn't have, so the header is
  wrong for that version. Don't trust slot numbers from it.
- `shared`: that slot's code body is also used by a different interface. An inline hook
  there fires for both. See `UcoIsForwardingThunk` in dllmain.cpp.
- The "Slots UCO2 hooks" table checks every method dllmain.cpp hooks (`UCO2_HOOKS` in the
  script; keep it in step). `--check` fails if one is missing or shares code that is not a
  plain forwarder, because dllmain.cpp's automatic vtable patch only kicks in for forwarders.

Rerun after a Steam client update: function addresses move, and sharing can change.
