// photon_local_server.h -- a local Photon Realtime server for [Realtime] LocalMode.
//
// PUN/Realtime games normally need a Photon Cloud app. This answers the Photon UDP protocol
// on 127.0.0.1 instead, playing all three server roles on their usual ports:
//   NameServer 5058 -> Master 5055 -> Game 5056.
// Protocol notes: plugins/photon_universal/LOCALMODE_PROTOCOL.md. M1 scope = one machine:
// auth, lobby, create/join room, events, properties, event cache. Cross-machine forwarding
// over Steam (M2) plugs in at Room delivery later.
//
// Self-contained (Win32 + Winsock + BCrypt), one worker thread owns all state.
// Byte order: the ENet layer is big-endian; Protocol18 values are little-endian.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <stdint.h>
#include <string.h>
#include <stdarg.h>
#include <stdio.h>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <memory>
#include <algorithm>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "bcrypt.lib")

namespace UcoPhotonLocal {

typedef void (*LogFn)(const char* line);
static LogFn g_Log = nullptr;
static bool  g_Verbose = false;

static void Logf(const char* fmt, ...)
{
    if (!g_Log) return;
    char buf[1024];
    va_list ap; va_start(ap, fmt);
    _vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    g_Log(buf);
}
#define PLV(...) do { if (g_Verbose) Logf(__VA_ARGS__); } while (0)

typedef std::vector<uint8_t> Bytes;

// ---------------------------------------------------------------------------------------
// Protocol18 values. A value is kept as its raw encoding (type byte + body), so payloads
// the server only relays (event data, custom types) pass through untouched.
// ---------------------------------------------------------------------------------------
namespace P18 {

enum : uint8_t {
    Boolean = 2, Byte = 3, Short = 4, Float = 5, Double = 6, String = 7, Null = 8,
    CompressedInt = 9, CompressedLong = 10, Int1 = 11, Int1_ = 12, Int2 = 13, Int2_ = 14,
    L1 = 15, L1_ = 16, L2 = 17, L2_ = 18, Custom = 19, Dictionary = 20, Hashtable = 21,
    ObjectArray = 23, OperationRequest = 24, OperationResponse = 25, EventData = 26,
    BooleanFalse = 27, BooleanTrue = 28, ShortZero = 29, IntZero = 30, LongZero = 31,
    FloatZero = 32, DoubleZero = 33, ByteZero = 34, Array = 64, BooleanArray = 66,
    ByteArray = 67, ShortArray = 68, FloatArray = 69, DoubleArray = 70, StringArray = 71,
    CompressedIntArray = 73, CompressedLongArray = 74, CustomTypeArray = 83,
    DictionaryArray = 84, HashtableArray = 85
};

struct Reader {
    const uint8_t* p; size_t n; size_t pos = 0; bool bad = false;
    Reader(const uint8_t* d, size_t len) : p(d), n(len) {}
    bool need(size_t k) { if (pos + k > n) { bad = true; return false; } return true; }
    uint8_t u8() { return need(1) ? p[pos++] : 0; }
    void skip(size_t k) { if (need(k)) pos += k; }
    uint64_t varint() {
        uint64_t v = 0; int shift = 0;
        while (shift < 70) {
            if (!need(1)) return 0;
            uint8_t b = p[pos++];
            v |= (uint64_t)(b & 0x7F) << shift;
            shift += 7;
            if (!(b & 0x80)) break;
        }
        return v;
    }
};

static void SkipValue(Reader& r, uint8_t type);
static void SkipTyped(Reader& r) { uint8_t t = r.u8(); if (!r.bad) SkipValue(r, t); }

static void SkipParamTable(Reader& r)
{
    uint8_t count = r.u8();
    for (uint8_t i = 0; i < count && !r.bad; i++) { r.u8(); SkipTyped(r); }
}

// The nested header ReadDictionaryType(stream) consumes for a Dictionary/Array value type.
static void SkipNestedDictHeader(Reader& r)
{
    r.u8();                                   // key type
    uint8_t v = r.u8();                       // value type
    if (v == Dictionary) SkipNestedDictHeader(r);
    else if (v == Array) { uint8_t t; do { t = r.u8(); } while (t == Array && !r.bad); }
}

// Dictionary header; returns key/value element types (0 = each element carries its type).
static void ReadDictHeader(Reader& r, uint8_t& kt, uint8_t& vt)
{
    kt = r.u8();
    vt = r.u8();
    if (vt == Dictionary) SkipNestedDictHeader(r);
    else if (vt == Array) { uint8_t t; do { t = r.u8(); } while (t == Array && !r.bad); vt = 0; }
}

static void SkipDictElements(Reader& r, uint8_t kt, uint8_t vt)
{
    uint64_t count = r.varint();
    for (uint64_t i = 0; i < count && !r.bad; i++) {
        if (kt == 0) SkipTyped(r); else SkipValue(r, kt);
        if (vt == 0) SkipTyped(r); else SkipValue(r, vt);
    }
}

static void SkipValue(Reader& r, uint8_t t)
{
    if (t >= 128 && t <= 228) { uint64_t sz = r.varint(); r.skip((size_t)sz); return; }   // slim custom
    switch (t) {
    case Null: case BooleanFalse: case BooleanTrue: case ShortZero: case IntZero: case LongZero:
    case FloatZero: case DoubleZero: case ByteZero: return;
    case Boolean: case Byte: case Int1: case Int1_: case L1: case L1_: r.skip(1); return;
    case Short: case Int2: case Int2_: case L2: case L2_: r.skip(2); return;
    case Float: r.skip(4); return;
    case Double: r.skip(8); return;
    case CompressedInt: case CompressedLong: r.varint(); return;
    case String: r.skip((size_t)r.varint()); return;
    case Custom: { r.u8(); uint64_t sz = r.varint(); r.skip((size_t)sz); return; }
    case Dictionary: { uint8_t kt, vt; ReadDictHeader(r, kt, vt); SkipDictElements(r, kt, vt); return; }
    case Hashtable: { uint64_t c = r.varint(); for (uint64_t i = 0; i < c && !r.bad; i++) { SkipTyped(r); SkipTyped(r); } return; }
    case ObjectArray: case Array: { uint64_t c = r.varint(); for (uint64_t i = 0; i < c && !r.bad; i++) SkipTyped(r); return; }
    case OperationRequest: r.u8(); SkipParamTable(r); return;
    case OperationResponse: r.u8(); r.skip(2); SkipTyped(r); SkipParamTable(r); return;
    case EventData: r.u8(); SkipParamTable(r); return;
    case BooleanArray: { uint64_t c = r.varint(); r.skip((size_t)((c + 7) / 8)); return; }
    case ByteArray: r.skip((size_t)r.varint()); return;
    case ShortArray: r.skip((size_t)r.varint() * 2); return;
    case FloatArray: r.skip((size_t)r.varint() * 4); return;
    case DoubleArray: r.skip((size_t)r.varint() * 8); return;
    case StringArray: { uint64_t c = r.varint(); for (uint64_t i = 0; i < c && !r.bad; i++) r.skip((size_t)r.varint()); return; }
    case CompressedIntArray: case CompressedLongArray: { uint64_t c = r.varint(); for (uint64_t i = 0; i < c && !r.bad; i++) r.varint(); return; }
    case CustomTypeArray: { uint64_t c = r.varint(); r.u8(); for (uint64_t i = 0; i < c && !r.bad; i++) r.skip((size_t)r.varint()); return; }
    case DictionaryArray: { uint8_t kt, vt; ReadDictHeader(r, kt, vt); uint64_t c = r.varint(); for (uint64_t i = 0; i < c && !r.bad; i++) SkipDictElements(r, kt, vt); return; }
    case HashtableArray: { uint64_t c = r.varint(); for (uint64_t i = 0; i < c && !r.bad; i++) SkipValue(r, Hashtable); return; }
    default: r.bad = true; return;
    }
}

// Raw typed value: [type][body].
typedef Bytes Value;

static Value ReadTypedRaw(Reader& r)
{
    size_t start = r.pos;
    SkipTyped(r);
    if (r.bad) return Value();
    return Value(r.p + start, r.p + r.pos);
}

static int32_t ZigZag32(uint32_t v) { return (int32_t)((v >> 1) ^ (0u - (v & 1))); }
static int64_t ZigZag64(uint64_t v) { return (int64_t)((v >> 1) ^ (0ull - (v & 1))); }

static bool AsInt(const Value& v, int64_t& out)
{
    if (v.empty()) return false;
    Reader r(v.data() + 1, v.size() - 1);
    switch (v[0]) {
    case Byte: out = r.u8(); break;
    case ByteZero: case ShortZero: case IntZero: case LongZero: out = 0; break;
    case Short: { uint8_t a = r.u8(), b = r.u8(); out = (int16_t)(a | (b << 8)); break; }
    case Int1: case L1: out = r.u8(); break;
    case Int1_: case L1_: out = -(int64_t)r.u8(); break;
    case Int2: case L2: { uint8_t a = r.u8(), b = r.u8(); out = (uint16_t)(a | (b << 8)); break; }
    case Int2_: case L2_: { uint8_t a = r.u8(), b = r.u8(); out = -(int64_t)(uint16_t)(a | (b << 8)); break; }
    case CompressedInt: out = ZigZag32((uint32_t)r.varint()); break;
    case CompressedLong: out = ZigZag64(r.varint()); break;
    default: return false;
    }
    return !r.bad;
}

static bool AsBool(const Value& v, bool& out)
{
    if (v.empty()) return false;
    if (v[0] == BooleanTrue) { out = true; return true; }
    if (v[0] == BooleanFalse) { out = false; return true; }
    if (v[0] == Boolean && v.size() >= 2) { out = v[1] != 0; return true; }
    return false;
}

static bool AsString(const Value& v, std::string& out)
{
    if (v.empty() || v[0] != String) return false;
    Reader r(v.data() + 1, v.size() - 1);
    size_t len = (size_t)r.varint();
    if (!r.need(len)) return false;
    out.assign((const char*)r.p + r.pos, len);
    return true;
}

static bool AsIntArray(const Value& v, std::vector<int>& out)
{
    out.clear();
    if (v.empty()) return false;
    Reader r(v.data() + 1, v.size() - 1);
    if (v[0] == CompressedIntArray) {
        uint64_t c = r.varint();
        for (uint64_t i = 0; i < c && !r.bad; i++) out.push_back(ZigZag32((uint32_t)r.varint()));
        return !r.bad;
    }
    if (v[0] == ObjectArray) {
        uint64_t c = r.varint();
        for (uint64_t i = 0; i < c && !r.bad; i++) {
            Value e = ReadTypedRaw(r);
            int64_t x; if (AsInt(e, x)) out.push_back((int)x);
        }
        return !r.bad;
    }
    return false;
}

// Writers ------------------------------------------------------------------------------
static void PutVarint(Bytes& b, uint64_t v)
{
    do { uint8_t x = v & 0x7F; v >>= 7; if (v) x |= 0x80; b.push_back(x); } while (v);
}
static uint32_t EncZigZag32(int32_t v) { return ((uint32_t)v << 1) ^ (uint32_t)(v >> 31); }

static Value VInt(int32_t x)
{
    Value v;
    if (x == 0) { v.push_back(IntZero); return v; }
    v.push_back(CompressedInt); PutVarint(v, EncZigZag32(x)); return v;
}
static Value VByte(uint8_t x) { Value v; if (x == 0) v.push_back(ByteZero); else { v.push_back(Byte); v.push_back(x); } return v; }
static Value VBool(bool x) { return Value(1, x ? BooleanTrue : BooleanFalse); }
static Value VNull() { return Value(1, Null); }
static Value VString(const std::string& s)
{
    Value v; v.push_back(String); PutVarint(v, s.size()); v.insert(v.end(), s.begin(), s.end()); return v;
}
static Value VStringArray(const std::vector<std::string>& a)
{
    Value v; v.push_back(StringArray); PutVarint(v, a.size());
    for (auto& s : a) { PutVarint(v, s.size()); v.insert(v.end(), s.begin(), s.end()); }
    return v;
}
static Value VIntArray(const std::vector<int>& a)
{
    Value v; v.push_back(CompressedIntArray); PutVarint(v, a.size());
    for (int x : a) PutVarint(v, EncZigZag32(x));
    return v;
}
static Value VBytes(const uint8_t* p, size_t n)
{
    Value v; v.push_back(ByteArray); PutVarint(v, n); v.insert(v.end(), p, p + n); return v;
}

// A Photon Hashtable as ordered raw key/value pairs. Keys compare by raw encoding, which is
// exact for the types property keys use (byte and string).
struct Table {
    std::vector<std::pair<Value, Value>> e;
    int Find(const Value& k) const { for (size_t i = 0; i < e.size(); i++) if (e[i].first == k) return (int)i; return -1; }
    void Set(const Value& k, const Value& v) { int i = Find(k); if (i >= 0) e[i].second = v; else e.push_back({ k, v }); }
    void Remove(const Value& k) { int i = Find(k); if (i >= 0) e.erase(e.begin() + i); }
    const Value* Get(const Value& k) const { int i = Find(k); return i >= 0 ? &e[i].second : nullptr; }
    // Photon semantics: setting a key to null deletes it.
    void Merge(const Table& t) { for (auto& kv : t.e) { if (kv.second.size() == 1 && kv.second[0] == Null) Remove(kv.first); else Set(kv.first, kv.second); } }
    Value Encode() const
    {
        Value v; v.push_back(Hashtable); PutVarint(v, e.size());
        for (auto& kv : e) { v.insert(v.end(), kv.first.begin(), kv.first.end()); v.insert(v.end(), kv.second.begin(), kv.second.end()); }
        return v;
    }
    static bool Decode(const Value& v, Table& out)
    {
        out.e.clear();
        if (v.empty()) return false;
        if (v[0] == Null) return true;
        if (v[0] != Hashtable) return false;
        Reader r(v.data() + 1, v.size() - 1);
        uint64_t c = r.varint();
        for (uint64_t i = 0; i < c && !r.bad; i++) { Value k = ReadTypedRaw(r); Value x = ReadTypedRaw(r); if (!r.bad) out.e.push_back({ k, x }); }
        return !r.bad;
    }
};

typedef std::map<uint8_t, Value> Params;

static bool ReadParams(Reader& r, Params& out)
{
    uint8_t count = r.u8();
    for (uint8_t i = 0; i < count && !r.bad; i++) { uint8_t key = r.u8(); out[key] = ReadTypedRaw(r); }
    return !r.bad;
}
static void WriteParams(Bytes& b, const Params& p)
{
    b.push_back((uint8_t)p.size());
    for (auto& kv : p) { b.push_back(kv.first); b.insert(b.end(), kv.second.begin(), kv.second.end()); }
}

} // namespace P18

// ---------------------------------------------------------------------------------------
// Key exchange + payload encryption (Diffie-Hellman 768-bit Oakley group 1, generator 22;
// AES-256-CBC, zero IV, PKCS7, key = SHA-256 of the shared secret).
// ---------------------------------------------------------------------------------------
namespace Crypto {

// RFC 2409 group 1, big-endian.
static const uint8_t kPrime768[96] = {
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xC9,0x0F,0xDA,0xA2,0x21,0x68,0xC2,0x34,
    0xC4,0xC6,0x62,0x8B,0x80,0xDC,0x1C,0xD1,0x29,0x02,0x4E,0x08,0x8A,0x67,0xCC,0x74,
    0x02,0x0B,0xBE,0xA6,0x3B,0x13,0x9B,0x22,0x51,0x4A,0x08,0x79,0x8E,0x34,0x04,0xDD,
    0xEF,0x95,0x19,0xB3,0xCD,0x3A,0x43,0x1B,0x30,0x2B,0x0A,0x6D,0xF2,0x5F,0x14,0x37,
    0x4F,0xE1,0x35,0x6D,0x6D,0x51,0xC2,0x45,0xE4,0x85,0xB5,0x76,0x62,0x5E,0x7E,0xC6,
    0xF4,0x4C,0x42,0xE9,0xA6,0x3A,0x36,0x20,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF
};

static void Generator(uint8_t out[96]) { memset(out, 0, 96); out[95] = 22; }

static Bytes StripLeadingZeros(const uint8_t* p, size_t n)
{
    size_t i = 0; while (i < n && p[i] == 0) i++;
    return Bytes(p + i, p + n);
}

// Given the client's public key, returns our public key and the derived AES key.
static bool Exchange(const Bytes& clientPub, Bytes& serverPub, uint8_t aesKey[32])
{
    if (clientPub.empty() || clientPub.size() > 96) return false;
    BCRYPT_ALG_HANDLE dh = nullptr;
    BCRYPT_KEY_HANDLE mine = nullptr, theirs = nullptr;
    BCRYPT_SECRET_HANDLE secret = nullptr;
    bool ok = false;
    do {
        if (BCryptOpenAlgorithmProvider(&dh, BCRYPT_DH_ALGORITHM, nullptr, 0) != 0) break;
        if (BCryptGenerateKeyPair(dh, &mine, 768, 0) != 0) break;
        uint8_t params[sizeof(BCRYPT_DH_PARAMETER_HEADER) + 192];
        BCRYPT_DH_PARAMETER_HEADER* h = (BCRYPT_DH_PARAMETER_HEADER*)params;
        h->cbLength = sizeof(params); h->dwMagic = BCRYPT_DH_PARAMETERS_MAGIC; h->cbKeyLength = 96;
        memcpy(params + sizeof(*h), kPrime768, 96);
        Generator(params + sizeof(*h) + 96);
        if (BCryptSetProperty(mine, BCRYPT_DH_PARAMETERS, params, sizeof(params), 0) != 0) break;
        if (BCryptFinalizeKeyPair(mine, 0) != 0) break;

        uint8_t blob[sizeof(BCRYPT_DH_KEY_BLOB) + 288]; ULONG got = 0;
        if (BCryptExportKey(mine, nullptr, BCRYPT_DH_PUBLIC_BLOB, blob, sizeof(blob), &got, 0) != 0) break;
        serverPub = StripLeadingZeros(blob + sizeof(BCRYPT_DH_KEY_BLOB) + 192, 96);

        BCRYPT_DH_KEY_BLOB* kb = (BCRYPT_DH_KEY_BLOB*)blob;
        kb->dwMagic = BCRYPT_DH_PUBLIC_MAGIC; kb->cbKey = 96;
        uint8_t* pub = blob + sizeof(BCRYPT_DH_KEY_BLOB) + 192;
        memset(pub, 0, 96);
        memcpy(pub + (96 - clientPub.size()), clientPub.data(), clientPub.size());
        if (BCryptImportKeyPair(dh, nullptr, BCRYPT_DH_PUBLIC_BLOB, &theirs, blob, sizeof(blob), 0) != 0) break;
        if (BCryptSecretAgreement(mine, theirs, &secret, 0) != 0) break;
        uint8_t raw[96]; ULONG rawLen = 0;
        if (BCryptDeriveKey(secret, BCRYPT_KDF_RAW_SECRET, nullptr, raw, sizeof(raw), &rawLen, 0) != 0 || rawLen != 96) break;
        std::reverse(raw, raw + 96);                             // raw secret comes little-endian
        Bytes shared = StripLeadingZeros(raw, 96);
        ULONG hashLen = 32;
        if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, shared.data(), (ULONG)shared.size(), aesKey, hashLen) != 0) break;
        ok = true;
    } while (0);
    if (secret) BCryptDestroySecret(secret);
    if (theirs) BCryptDestroyKey(theirs);
    if (mine) BCryptDestroyKey(mine);
    if (dh) BCryptCloseAlgorithmProvider(dh, 0);
    return ok;
}

static bool Aes(bool encrypt, const uint8_t key[32], const uint8_t* in, size_t n, Bytes& out)
{
    BCRYPT_KEY_HANDLE k = nullptr;
    if (BCryptGenerateSymmetricKey(BCRYPT_AES_CBC_ALG_HANDLE, &k, nullptr, 0, (PUCHAR)key, 32, 0) != 0) return false;
    uint8_t iv[16] = {};
    ULONG len = 0;
    NTSTATUS s = encrypt
        ? BCryptEncrypt(k, (PUCHAR)in, (ULONG)n, nullptr, iv, 16, nullptr, 0, &len, BCRYPT_BLOCK_PADDING)
        : BCryptDecrypt(k, (PUCHAR)in, (ULONG)n, nullptr, iv, 16, nullptr, 0, &len, BCRYPT_BLOCK_PADDING);
    if (s == 0) {
        out.resize(len);
        memset(iv, 0, 16);
        s = encrypt
            ? BCryptEncrypt(k, (PUCHAR)in, (ULONG)n, nullptr, iv, 16, out.data(), len, &len, BCRYPT_BLOCK_PADDING)
            : BCryptDecrypt(k, (PUCHAR)in, (ULONG)n, nullptr, iv, 16, out.data(), len, &len, BCRYPT_BLOCK_PADDING);
        out.resize(len);
    }
    BCryptDestroyKey(k);
    return s == 0;
}

} // namespace Crypto

// ---------------------------------------------------------------------------------------
// Realtime codes (PhotonRealtime OperationCode / ParameterCode / EventCode / ErrorCode).
// ---------------------------------------------------------------------------------------
enum : uint8_t {
    OpAuthenticateOnce = 231, OpAuthenticate = 230, OpJoinLobby = 229, OpLeaveLobby = 228,
    OpCreateGame = 227, OpJoinGame = 226, OpJoinRandomGame = 225, OpLeave = 254,
    OpRaiseEvent = 253, OpSetProperties = 252, OpGetProperties = 251, OpChangeGroups = 248,
    OpFindFriends = 222, OpGetLobbyStats = 221, OpGetRegions = 220, OpServerSettings = 218,
    OpGetGameList = 217,

    PmRoomName = 255, PmActorNr = 254, PmTargetActorNr = 253, PmActorList = 252,
    PmProperties = 251, PmBroadcast = 250, PmPlayerProperties = 249, PmGameProperties = 248,
    PmCache = 247, PmReceiverGroup = 246, PmData = 245, PmCode = 244, PmGroup = 240,
    PmRemove = 239, PmAdd = 238, PmSuppressRoomEvents = 237, PmAddress = 230, PmUserId = 225,
    PmGameList = 222, PmToken = 221, PmJoinMode = 215, PmRegion = 210, PmMasterClientId = 203,
    PmNickName = 202, PmCluster = 196, PmRoomOptionFlags = 191, PmIsInactive = 233,

    EvGameList = 230, EvGameListUpdate = 229, EvAppStats = 226, EvJoin = 255, EvLeave = 254,
    EvPropertiesChanged = 253,

    GpMaxPlayers = 255, GpIsVisible = 254, GpIsOpen = 253, GpPlayerCount = 252, GpRemoved = 251,
    GpPropsListedInLobby = 250, GpMasterClientId = 248, GpMaxPlayersInt = 243,
    ApPlayerName = 255, ApUserId = 253,
};
static const short kErrGameDoesNotExist = 32758, kErrNoRandomMatchFound = 32760, kErrGameFull = 32765,
                   kErrGameClosed = 32764, kErrGameIdAlreadyExists = 32766, kErrInvalidOperation = -2;

enum class Role { NameServer, Master, Game };
static const char* RoleName(Role r) { return r == Role::NameServer ? "NameServer" : r == Role::Master ? "Master" : "Game"; }

// ---------------------------------------------------------------------------------------
// ENet-style peer.
// ---------------------------------------------------------------------------------------
// ---------------------------------------------------------------------------------------
// Transport to the other players' servers (Steam networking in the plugin, an in-process
// loopback in tests). Players are addressed by a 64-bit id (their SteamID). Every call is
// made from the server thread.
//
// A room lives on ONE server: the one whose player created it. Another player's server
// relays that player's game connection to it -- see Server::StartRelay.
// ---------------------------------------------------------------------------------------
// A room as the directory shows it to other players.
struct RoomAd {
    std::string app;
    std::string name;            // a room the game keeps out of room lists is listed by HiddenName()
    bool visible = true, open = true;
    int players = 0, max = 0;    // max 0 = no limit
    Bytes lobbyProps;            // Hashtable of the properties the game lists in the lobby
    uint64_t host = 0;
};

// "#" + 32 hex of SHA-256(app \n name): findable by whoever knows the name, not listable.
static std::string HiddenName(const std::string& app, const std::string& name)
{
    std::string in = app + "\n" + name;
    uint8_t h[32] = {};
    BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, (PUCHAR)in.data(), (ULONG)in.size(), h, 32);
    static const char* hex = "0123456789abcdef";
    std::string out = "#";
    for (int i = 0; i < 16; i++) { out += hex[h[i] >> 4]; out += hex[h[i] & 15]; }
    return out;
}
static bool AdMatches(const RoomAd& ad, const std::string& app, const std::string& name)
{
    if (ad.app != app) return false;
    return ad.name == name || (!ad.name.empty() && ad.name[0] == '#' && ad.name == HiddenName(app, name));
}

struct ITransport {
    virtual ~ITransport() {}
    virtual uint64_t Self() = 0;
    virtual void Send(uint64_t to, const std::vector<uint8_t>& frame, bool reliable) = 0;
    virtual bool Receive(uint64_t& from, std::vector<uint8_t>& frame) = 0;
    // From what the transport already knows (no waiting). 0 = not known.
    virtual uint64_t FindRoomHost(const std::string& app, const std::string& room) = 0;
    // Other players' listable rooms of `app`, as last seen.
    virtual void ListRooms(const std::string& app, std::vector<RoomAd>& out) = 0;
    // Ask for a fresh directory; DirectoryVersion() moves on once it has arrived.
    virtual void RefreshDirectory() = 0;
    virtual uint32_t DirectoryVersion() = 0;
    // The rooms this server hosts, for the transport to publish.
    virtual void RoomsChanged(const std::vector<RoomAd>& rooms) = 0;
    virtual void Pump() {}
};

// Frames on the transport: [type u8][link u32 LE][payload]
//   OPEN   guest -> host  a player's game connection to a room on the host
//   MSG    both ways      a Photon message on that connection
//   CLOSE  both ways      that connection is over
//   PING   both ways      keepalive (link 0)
//   STATE  host -> guest  snapshot of a room, kept so the room survives its host (link 0)
//   ADOPT  guest -> host  re-attach a player to a room that moved to this host
//   BYE    both ways      this server is shutting down (link 0)
enum : uint8_t { FrOpen = 1, FrMsg = 2, FrClose = 3, FrPing = 4, FrState = 5, FrAdopt = 6, FrBye = 7 };

struct SentReliable { uint8_t channel; int seq; Bytes cmd; ULONGLONG lastSent; int tries; };
struct Fragment { int total = 0, count = 0, received = 0; Bytes data; std::set<int> got; };
struct Room;

struct Peer {
    Role role;
    SOCKET sock;
    sockaddr_in addr;
    uint32_t key;                       // addr+port, for lookup
    int16_t peerId = 0;
    int32_t challenge = 0;
    int mtu = 1200;
    ULONGLONG lastRecv = 0;
    std::map<uint8_t, int> outReliable, outUnreliable, inReliable;
    std::map<uint8_t, std::map<int, std::pair<uint8_t, Bytes>>> pendingIn;   // channel -> seq -> (cmdType, payload)
    std::map<int, Fragment> fragments;
    std::vector<SentReliable> sent;
    std::vector<Bytes> outQueue;        // commands waiting for the next datagram
    int outUnseqGroup = 0;
    bool encrypted = false;
    uint8_t aesKey[32] = {};
    std::string userId, nickName, appId;
    // Game role
    std::string roomName;
    int actorNr = 0;
    std::set<uint8_t> groups;
    bool gone = false;
    // Host side: a player on another machine, reached through the transport.
    bool isVirtual = false;
    uint64_t remote = 0;
    uint32_t link = 0;
    // Guest side: this game connection is forwarded to the room's host.
    uint64_t relayHost = 0;
    uint32_t relayLink = 0;
    // Master role: in a lobby, and the room list it was last sent.
    bool inLobby = false;
    std::map<std::string, Bytes> listSent;
};

// peer is null for a player who is still re-attaching after the room changed hosts.
struct Actor {
    int nr = 0; Peer* peer = nullptr; P18::Table props; std::string userId;
    uint64_t owner = 0;          // whose server the player's game is on
    uint32_t link = 0;           // that server's connection id, for a remote player
    ULONGLONG adoptBy = 0;       // placeholder deadline
};

struct CachedEvent { int sender; uint8_t code; P18::Value data; bool global; };

struct Room {
    std::string name;
    std::string app;                    // rooms are per AppId, as on Photon Cloud (Voice != game)
    P18::Table props;                   // includes GpMaxPlayers/IsOpen/IsVisible
    std::map<int, Actor> actors;
    int nextActor = 1;
    int masterClient = 0;
    bool suppressRoomEvents = false;
    bool hasFlags = false; int flags = 0;
    std::vector<CachedEvent> cache;
    bool dirty = false; ULONGLONG lastState = 0;      // snapshot owed to the other servers
    bool IsVisible() const { const P18::Value* v = props.Get(P18::VByte(GpIsVisible)); bool b = true; if (v) P18::AsBool(*v, b); return b; }
    bool IsOpen() const { const P18::Value* v = props.Get(P18::VByte(GpIsOpen)); bool b = true; if (v) P18::AsBool(*v, b); return b; }
    int MaxPlayers() const
    {
        int64_t m = 0; const P18::Value* v = props.Get(P18::VByte(GpMaxPlayersInt));
        if (!v) v = props.Get(P18::VByte(GpMaxPlayers));
        if (v) P18::AsInt(*v, m);
        return (int)m;
    }
};

// ---------------------------------------------------------------------------------------
// Server
// ---------------------------------------------------------------------------------------
class Server {
public:
    // Two port sets: Photon's defaults (5058/5055/5056) and its "alternative UDP ports"
    // (27000/27001/27002), which a game can force through ServerPortOverrides -- R.E.P.O.
    // does. Socket i plays role i % 3, so either set reaches the right role.
    void SetTransport(ITransport* t) { m_tx = t; }
    void SetTag(const char* tag) { m_tag = tag ? tag : ""; }

    bool Start(uint16_t nsPort = 5058, uint16_t masterPort = 5055, uint16_t gamePort = 5056, bool alternativePorts = true)
    {
        WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa);
        m_ports[0] = nsPort; m_ports[1] = masterPort; m_ports[2] = gamePort;
        m_ports[3] = 27000; m_ports[4] = 27001; m_ports[5] = 27002;
        for (int i = 0; i < kSocks; i++) {
            if (i >= 3 && !alternativePorts) { m_socks[i] = INVALID_SOCKET; continue; }
            m_socks[i] = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (m_socks[i] == INVALID_SOCKET) { Logf("[PhotonLocal] socket() failed: %d", WSAGetLastError()); return false; }
            // Without this an ICMP "port unreachable" from a vanished client makes recvfrom fail.
            BOOL off = FALSE; DWORD ret = 0;
            WSAIoctl(m_socks[i], _WSAIOW(IOC_VENDOR, 12), &off, sizeof(off), nullptr, 0, &ret, nullptr, nullptr);
            sockaddr_in a = {}; a.sin_family = AF_INET; a.sin_port = htons(m_ports[i]);
            inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
            if (bind(m_socks[i], (sockaddr*)&a, sizeof(a)) != 0) {
                Logf("[PhotonLocal] could not bind 127.0.0.1:%u (%d) -- is another Photon server or game using it?", m_ports[i], WSAGetLastError());
                closesocket(m_socks[i]); m_socks[i] = INVALID_SOCKET;
                if (i < 3) return false;                 // the alternative set is best-effort
            }
        }
        m_run = true;
        m_thread = CreateThread(nullptr, 0, &Server::ThreadMain, this, 0, nullptr);
        Logf("[PhotonLocal] listening on 127.0.0.1 -- NameServer %u/%u, Master %u/%u, Game %u/%u",
             m_ports[0], m_ports[3], m_ports[1], m_ports[4], m_ports[2], m_ports[5]);
        return m_thread != nullptr;
    }

    void Stop()
    {
        m_run = false;
        if (m_thread) { WaitForSingleObject(m_thread, 2000); CloseHandle(m_thread); m_thread = nullptr; }
        for (SOCKET& s : m_socks) if (s != INVALID_SOCKET) { closesocket(s); s = INVALID_SOCKET; }
    }

    std::string Address(Role r) const
    {
        char b[32]; sprintf_s(b, "127.0.0.1:%u", m_ports[r == Role::NameServer ? 0 : r == Role::Master ? 1 : 2]);
        return b;
    }

private:
    static const int kSocks = 6;
    SOCKET m_socks[kSocks] = { INVALID_SOCKET, INVALID_SOCKET, INVALID_SOCKET, INVALID_SOCKET, INVALID_SOCKET, INVALID_SOCKET };
    uint16_t m_ports[kSocks] = {};
    volatile bool m_run = false;
    HANDLE m_thread = nullptr;
    std::map<uint64_t, std::unique_ptr<Peer>> m_peers;   // (socket index << 32) | key
    std::map<std::string, std::unique_ptr<Room>> m_rooms;
    int16_t m_nextPeerId = 1;
    ITransport* m_tx = nullptr;
    std::string m_tag;
    uint32_t m_nextLink = 1;
    std::map<std::pair<uint64_t, uint32_t>, std::unique_ptr<Peer>> m_virtual;   // host side
    std::map<uint32_t, Peer*> m_relays;                                          // guest side
    std::map<uint64_t, ULONGLONG> m_lastHeard, m_lastPinged;
    // Relay traffic, logged every 5 s while a Steam link carries game messages -- says which
    // hop loses packets when a game's own connection times out over the relay.
    struct Traffic { uint32_t txU = 0, txR = 0, rxU = 0, rxR = 0; uint64_t txB = 0, rxB = 0; };
    std::map<uint64_t, Traffic> m_traffic;
    uint32_t m_gameIn = 0, m_gameOut = 0;          // messages from / to this machine's game client
    ULONGLONG m_lastTraffic = 0;
    void CountTx(uint64_t to, bool rel, size_t n) { Traffic& t = m_traffic[to]; (rel ? t.txR : t.txU)++; t.txB += n; }
    void CountRx(uint64_t from, bool rel, size_t n) { Traffic& t = m_traffic[from]; (rel ? t.rxR : t.rxU)++; t.rxB += n; }
    void LogTraffic(ULONGLONG now)
    {
        if (!g_Verbose) { m_traffic.clear(); m_gameIn = m_gameOut = 0; return; }   // VerboseLog=1 only
        if (now - m_lastTraffic < 5000) return;
        m_lastTraffic = now;
        if (m_traffic.empty()) { m_gameIn = m_gameOut = 0; return; }
        for (auto& kv : m_traffic) {
            const Traffic& t = kv.second;
            Logf("[PhotonLocal]%s traffic 5s with %llu: sent %u unreliable + %u reliable (%llu KB), got %u + %u (%llu KB); game client %u in / %u out",
                 m_tag.c_str(), (unsigned long long)kv.first, t.txU, t.txR, (unsigned long long)(t.txB / 1024),
                 t.rxU, t.rxR, (unsigned long long)(t.rxB / 1024), m_gameIn, m_gameOut);
        }
        m_traffic.clear(); m_gameIn = m_gameOut = 0;
    }
    std::map<std::pair<uint64_t, std::string>, std::unique_ptr<Room>> m_snaps;   // (host, room key)
    struct Pending { Peer* p; uint8_t type; Bytes body; uint8_t channel; bool reliable; uint32_t want; ULONGLONG deadline; };
    std::vector<Pending> m_pending;              // operations waiting for the room directory
    bool m_resolving = false;
    std::map<std::string, ULONGLONG> m_absent;   // room key -> when the directory last said nobody hosts it
    ULONGLONG m_lastListPush = 0, m_lastListRefresh = 0;
    uint64_t Self() const { return m_tx ? m_tx->Self() : 0; }
    int m_nextUser = 1;
    ULONGLONG m_start = GetTickCount64();

    int32_t Now() const { return (int32_t)(GetTickCount64() - m_start); }

    static DWORD WINAPI ThreadMain(LPVOID self) { ((Server*)self)->Loop(); return 0; }

    void Loop()
    {
        uint8_t buf[2048];
        while (m_run) {
            fd_set rd; FD_ZERO(&rd);
            for (SOCKET s : m_socks) if (s != INVALID_SOCKET) FD_SET(s, &rd);
            timeval tv = { 0, 10000 };
            if (select(0, &rd, nullptr, nullptr, &tv) > 0) {
                for (int i = 0; i < kSocks; i++) {
                    if (m_socks[i] == INVALID_SOCKET || !FD_ISSET(m_socks[i], &rd)) continue;
                    sockaddr_in from = {}; int fl = sizeof(from);
                    int n = recvfrom(m_socks[i], (char*)buf, sizeof(buf), 0, (sockaddr*)&from, &fl);
                    if (n > 0) OnDatagram(i, from, buf, n);
                }
            }
            Tick();
        }
        // Shutting down: tell the other servers now rather than letting them time out.
        if (m_tx) for (uint64_t id : Linked()) m_tx->Send(id, Frame(FrBye, 0), true);
    }

    // --- ENet layer -----------------------------------------------------------------------
    static void Put16(Bytes& b, int16_t v) { b.push_back((uint8_t)(v >> 8)); b.push_back((uint8_t)v); }
    static void Put32(Bytes& b, int32_t v) { for (int s = 24; s >= 0; s -= 8) b.push_back((uint8_t)(v >> s)); }
    static int32_t Get32(const uint8_t* p) { return (int32_t)((p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]); }
    static int16_t Get16(const uint8_t* p) { return (int16_t)((p[0] << 8) | p[1]); }

    void OnDatagram(int sockIdx, const sockaddr_in& from, const uint8_t* d, int n)
    {
        // Region ping: 13 raw bytes to the master port, echoed back unchanged.
        if (n == 13 && sockIdx % 3 == 1) {
            sendto(m_socks[sockIdx], (const char*)d, n, 0, (const sockaddr*)&from, sizeof(from));
            return;
        }
        if (n < 12) return;
        uint64_t key = ((uint64_t)sockIdx << 32) | ((uint64_t)from.sin_addr.s_addr ^ ((uint64_t)from.sin_port << 16));
        uint8_t flag = d[2];
        uint8_t count = d[3];
        int32_t sentTime = Get32(d + 4);
        int32_t challenge = Get32(d + 8);
        if (flag == 1) { Logf("[PhotonLocal] datagram encryption requested -- not supported; ignoring packet"); return; }
        int off = 12;
        if (flag == 0xCC) off += 4;                              // CRC; loopback, not checked

        auto it = m_peers.find(key);
        Peer* p = it != m_peers.end() ? it->second.get() : nullptr;

        for (int c = 0; c < count; c++) {
            if (off + 12 > n) break;
            const uint8_t* h = d + off;
            uint8_t type = h[0], channel = h[1], flags = h[2];
            int32_t size = Get32(h + 4);
            int32_t seq = Get32(h + 8);
            if (size < 12 || off + size > n) break;

            if (type == 2) {                                     // CONNECT
                if (!p || p->challenge != challenge) {
                    auto np = std::make_unique<Peer>();
                    np->role = (Role)(sockIdx % 3); np->sock = m_socks[sockIdx]; np->addr = from;
                    np->key = (uint32_t)key; np->challenge = challenge;
                    np->peerId = m_nextPeerId++;
                    if (m_nextPeerId <= 0) m_nextPeerId = 1;
                    if (size >= 44) { int mtu = Get16(h + 12 + 2); if (mtu >= 400 && mtu <= 1500) np->mtu = mtu; }
                    if (p) DropPeer(p, "reconnected");
                    p = np.get();
                    m_peers[key] = std::move(np);
                    PLV("[PhotonLocal] %s: peer %d connecting (challenge %08X)", RoleName(p->role), p->peerId, (uint32_t)challenge);
                    // VERIFYCONNECT on the control channel.
                    Bytes vc; vc.push_back(3); vc.push_back(0xFF); vc.push_back(1); vc.push_back(4);
                    Put32(vc, 44); Put32(vc, NextReliable(p, 0xFF));
                    Put16(vc, p->peerId); vc.resize(44, 0);
                    QueueReliable(p, 0xFF, vc);
                }
            }
            if (!p) { off += size; continue; }
            p->lastRecv = GetTickCount64();
            if (flags & 1) QueueAck(p, type, channel, seq, sentTime);

            switch (type) {
            case 1: case 16: {                                   // ACK
                int32_t acked = Get32(h + 12);
                p->sent.erase(std::remove_if(p->sent.begin(), p->sent.end(),
                    [&](const SentReliable& s) { return s.channel == channel && s.seq == acked; }), p->sent.end());
                break;
            }
            case 4:                                              // DISCONNECT
                PLV("[PhotonLocal] %s: peer %d disconnected", RoleName(p->role), p->peerId);
                Flush(p);
                DropPeer(p, "client disconnected");
                return;
            case 6:                                              // SEND_RELIABLE (in order)
            case 8:                                              // SEND_FRAGMENT (reliable, in order)
                ReceiveOrdered(p, type, channel, seq, Bytes(h + (type == 8 ? 12 : 12), h + size), true);
                break;
            case 14:                                             // RELIABLE_UNSEQUENCED
                OnMessage(p, Bytes(h + 12, h + size), channel, true);
                break;
            case 15:                                             // FRAGMENT_UNSEQUENCED
                OnFragment(p, Bytes(h + 12, h + size), channel, true);
                break;
            case 7:                                              // SEND_UNRELIABLE
                OnMessage(p, Bytes(h + 16, h + size), channel, false);
                break;
            case 11:                                             // SEND_UNSEQUENCED
                OnMessage(p, Bytes(h + 16, h + size), channel, false);
                break;
            default: break;                                      // PING, SERVERTIME, etc.: ack is enough
            }
            if (m_peers.find(key) == m_peers.end()) return;      // dropped while handling
            off += size;
        }
        Flush(p);
    }

    int NextReliable(Peer* p, uint8_t channel) { return ++p->outReliable[channel]; }

    void ReceiveOrdered(Peer* p, uint8_t type, uint8_t channel, int seq, Bytes body, bool reliable)
    {
        int& expected = p->inReliable[channel];
        if (seq <= expected) return;                             // duplicate
        p->pendingIn[channel][seq] = { type, std::move(body) };
        auto& pend = p->pendingIn[channel];
        while (!pend.empty() && pend.begin()->first == expected + 1) {
            auto item = std::move(pend.begin()->second);
            pend.erase(pend.begin());
            expected++;
            if (item.first == 8) OnFragment(p, item.second, channel, reliable);
            else OnMessage(p, item.second, channel, reliable);
            if (p->gone) return;
        }
    }

    // Fragment command body: startSeq, fragmentCount, fragmentNumber, totalLength, offset, data.
    void OnFragment(Peer* p, const Bytes& body, uint8_t channel, bool reliable)
    {
        if (body.size() < 20) return;
        int start = Get32(&body[0]), count = Get32(&body[4]), number = Get32(&body[8]);
        int total = Get32(&body[12]), offset = Get32(&body[16]);
        if (total <= 0 || total > (1 << 24) || offset < 0 || offset + (int)body.size() - 20 > total) return;
        Fragment& f = p->fragments[start];
        if (f.data.empty()) { f.total = total; f.count = count; f.data.resize(total); }
        if (!f.got.insert(number).second) return;
        memcpy(f.data.data() + offset, body.data() + 20, body.size() - 20);
        if ((int)f.got.size() == f.count) {
            Bytes whole = std::move(f.data);
            p->fragments.erase(start);
            OnMessage(p, whole, channel, reliable);
        }
    }

    void QueueAck(Peer* p, uint8_t cmdType, uint8_t channel, int seq, int32_t sentTime)
    {
        Bytes a;
        bool unseq = cmdType == 14 || cmdType == 15 || cmdType == 11;
        a.push_back(unseq ? 16 : 1); a.push_back(channel); a.push_back(0); a.push_back(4);
        Put32(a, 20); Put32(a, 0); Put32(a, seq); Put32(a, sentTime);
        p->outQueue.push_back(a);
    }

    void QueueReliable(Peer* p, uint8_t channel, const Bytes& cmd)
    {
        p->outQueue.push_back(cmd);
        int seq = Get32(&cmd[8]);
        p->sent.push_back({ channel, seq, cmd, GetTickCount64(), 1 });
    }

    // Wrap a Photon message (F3 ...) into reliable or unreliable commands, fragmenting if large.
    void SendMessage(Peer* p, const Bytes& msg, uint8_t channel, bool reliable)
    {
        if (p->isVirtual) {
            if (!m_tx || p->gone) return;
            Bytes f = Frame(FrMsg, p->link);
            f.push_back(reliable ? 1 : 0); f.push_back(channel);
            f.insert(f.end(), msg.begin(), msg.end());
            m_tx->Send(p->remote, f, reliable);
            CountTx(p->remote, reliable, f.size());
            return;
        }
        m_gameOut++;
        const int maxBody = p->mtu - 12 - 36;
        if ((int)msg.size() <= maxBody) {
            Bytes c;
            if (reliable) {
                c.push_back(6); c.push_back(channel); c.push_back(1); c.push_back(4);
                Put32(c, 12 + (int)msg.size()); Put32(c, NextReliable(p, channel));
                c.insert(c.end(), msg.begin(), msg.end());
                QueueReliable(p, channel, c);
            } else {
                c.push_back(7); c.push_back(channel); c.push_back(0); c.push_back(4);
                Put32(c, 16 + (int)msg.size()); Put32(c, p->outReliable[channel]); Put32(c, ++p->outUnreliable[channel]);
                c.insert(c.end(), msg.begin(), msg.end());
                p->outQueue.push_back(c);
            }
            return;
        }
        // Large: reliable fragments (the client reassembles them in sequence).
        int count = ((int)msg.size() + maxBody - 1) / maxBody;
        int start = p->outReliable[channel] + 1;
        for (int i = 0; i < count; i++) {
            int offset = i * maxBody;
            int len = std::min(maxBody, (int)msg.size() - offset);
            Bytes c; c.push_back(8); c.push_back(channel); c.push_back(1); c.push_back(4);
            Put32(c, 32 + len); Put32(c, NextReliable(p, channel));
            Put32(c, start); Put32(c, count); Put32(c, i); Put32(c, (int)msg.size()); Put32(c, offset);
            c.insert(c.end(), msg.begin() + offset, msg.begin() + offset + len);
            QueueReliable(p, channel, c);
        }
    }

    void Flush(Peer* p)
    {
        if (!p || p->gone || p->outQueue.empty()) return;
        size_t i = 0;
        while (i < p->outQueue.size()) {
            Bytes dg; Put16(dg, p->peerId); dg.push_back(0); dg.push_back(0);
            Put32(dg, Now()); Put32(dg, p->challenge);
            uint8_t cnt = 0;
            while (i < p->outQueue.size() && cnt < 255 && (dg.size() + p->outQueue[i].size() <= (size_t)p->mtu || cnt == 0)) {
                dg.insert(dg.end(), p->outQueue[i].begin(), p->outQueue[i].end());
                cnt++; i++;
            }
            dg[3] = cnt;
            sendto(p->sock, (const char*)dg.data(), (int)dg.size(), 0, (const sockaddr*)&p->addr, sizeof(p->addr));
        }
        p->outQueue.clear();
    }

    void Tick()
    {
        PollTransport();
        ULONGLONG now = GetTickCount64();
        std::vector<Peer*> dead;
        for (auto& kv : m_peers) {
            Peer* p = kv.second.get();
            if (p->lastRecv && now - p->lastRecv > 15000) { dead.push_back(p); continue; }
            for (auto& s : p->sent) {
                if (now - s.lastSent >= 250) {
                    if (s.tries >= 40) { dead.push_back(p); break; }
                    s.lastSent = now; s.tries++;
                    p->outQueue.push_back(s.cmd);
                }
            }
            Flush(p);
        }
        for (Peer* p : dead) if (!p->gone) DropPeer(p, "timed out");
        if (m_tx) { TickPending(now); TickStates(now); TickAdoptions(now); TickLobbies(now); LogTraffic(now); }
    }

    void DropPeer(Peer* p, const char* why)
    {
        if (p->gone) return;
        p->gone = true;
        m_pending.erase(std::remove_if(m_pending.begin(), m_pending.end(), [&](const Pending& q) { return q.p == p; }), m_pending.end());
        if (p->role == Role::Game && !p->roomName.empty()) LeaveRoom(p, why);
        if (p->relayHost) {
            m_snaps.erase({ p->relayHost, RoomKey(p->appId, p->roomName) });
            if (m_tx) m_tx->Send(p->relayHost, Frame(FrClose, p->relayLink), true);
            m_relays.erase(p->relayLink);
            p->relayHost = 0;
        }
        if (p->isVirtual) {
            auto it = m_virtual.find({ p->remote, p->link });
            if (it != m_virtual.end()) {
                m_graveyard.push_back(std::move(it->second));
                m_virtual.erase(it);
                if (m_graveyard.size() > 64) m_graveyard.erase(m_graveyard.begin());
            }
            return;
        }
        uint64_t key = 0; bool found = false;
        for (auto& kv : m_peers) if (kv.second.get() == p) { key = kv.first; found = true; break; }
        if (found) {
            std::unique_ptr<Peer> hold = std::move(m_peers[key]);
            m_peers.erase(key);
            m_graveyard.push_back(std::move(hold));              // freed next Tick-safe point
            if (m_graveyard.size() > 64) m_graveyard.erase(m_graveyard.begin());
        }
    }
    std::vector<std::unique_ptr<Peer>> m_graveyard;

    // --- Photon messages ------------------------------------------------------------------
    void OnMessage(Peer* p, const Bytes& msg, uint8_t channel, bool reliable)
    {
        if (msg.size() < 2 || (msg[0] != 0xF3 && msg[0] != 0xFD)) return;
        if (!p->isVirtual) m_gameIn++;
        uint8_t type = msg[1] & 0x7F;
        bool enc = (msg[1] & 0x80) != 0;
        if (type == 0) {                                         // Init
            if (msg.size() >= 41) {
                char app[33] = {}; memcpy(app, &msg[9], 32);
                p->appId = app;
            }
            PLV("[PhotonLocal] %s: peer %d init (app %s)", RoleName(p->role), p->peerId, p->appId.c_str());
            Bytes r = { 0xF3, 0x01 };
            SendMessage(p, r, 0, true);
            return;
        }
        Bytes body(msg.begin() + 2, msg.end());
        if (enc) {
            if (!p->encrypted) { Logf("[PhotonLocal] encrypted message before key exchange -- dropped"); return; }
            Bytes plain;
            if (!Crypto::Aes(false, p->aesKey, body.data(), body.size(), plain)) { Logf("[PhotonLocal] decrypt failed -- dropped"); return; }
            body.swap(plain);
        }
        // Relayed connection: everything but the key exchange goes to the room's host, in the
        // clear (the host has no key for this client; the transport is already encrypted).
        if (p->relayHost && type != 6) { Forward(p, type, body, channel, reliable); return; }
        HandleBody(p, type, body, channel, reliable, enc);
    }

    void HandleBody(Peer* p, uint8_t type, const Bytes& body, uint8_t channel, bool reliable, bool enc)
    {
        P18::Reader r(body.data(), body.size());
        uint8_t op = r.u8();
        P18::Params params;
        if (!P18::ReadParams(r, params)) { Logf("[PhotonLocal] %s: could not parse message type %u op %u", RoleName(p->role), type, op); return; }

        if (type == 6) {                                         // InternalOperationRequest
            if (op == 0) {                                       // InitEncryption
                Bytes clientPub;
                auto it = params.find(1);
                if (it != params.end() && it->second.size() > 1 && it->second[0] == P18::ByteArray) {
                    P18::Reader vr(it->second.data() + 1, it->second.size() - 1);
                    size_t len = (size_t)vr.varint();
                    if (vr.need(len)) clientPub.assign(vr.p + vr.pos, vr.p + vr.pos + len);
                }
                Bytes serverPub;
                P18::Params out;
                short rc = 0;
                if (Crypto::Exchange(clientPub, serverPub, p->aesKey)) {
                    p->encrypted = true;
                    out[1] = P18::VBytes(serverPub.data(), serverPub.size());
                } else {
                    rc = -1;
                    Logf("[PhotonLocal] key exchange failed");
                }
                SendResponse(p, 7, 0, rc, out, 0, true);
            }
            return;
        }
        if (type != 2) return;                                   // only operations from here
        // A room that may be on another player's machine: wait for a fresh directory first.
        if (m_tx && !m_resolving && NeedsDirectory(p, op, params)) {
            m_pending.push_back({ p, type, body, channel, reliable, m_tx->DirectoryVersion() + 1, GetTickCount64() + 3000 });
            m_tx->RefreshDirectory();
            PLV("[PhotonLocal]%s %s: op %u waits for the room directory", m_tag.c_str(), RoleName(p->role), op);
            return;
        }
        // A fresh "nobody hosts it" stands for 5 s: JoinOrCreate asks on Master, then on Game.
        if (m_resolving && op == OpJoinGame) {
            std::string name = ParamString(params, PmRoomName);
            if (!name.empty() && !FindRoom(p, name) && !m_tx->FindRoomHost(p->appId, name)) m_absent[RoomKey(p->appId, name)] = GetTickCount64();
        }
        // Joining a room this server doesn't have: relay to its host from here on.
        if (p->role == Role::Game && m_tx && op == OpJoinGame) {
            std::string name = ParamString(params, PmRoomName);
            if (!name.empty() && !FindRoom(p, name)) {
                uint64_t host = m_tx->FindRoomHost(p->appId, name);
                if (host && host != Self()) {
                    StartRelay(p, host, name);
                    Forward(p, type, body, channel, reliable);
                    return;
                }
            }
        }
        PLV("[PhotonLocal] %s: peer %d op %u (%zu params%s)", RoleName(p->role), p->peerId, op, params.size(), enc ? ", encrypted" : "");
        switch (p->role) {
        case Role::NameServer: OnNameServerOp(p, op, params); break;
        case Role::Master:     OnMasterOp(p, op, params); break;
        case Role::Game:       OnGameOp(p, op, params, channel, reliable); break;
        }
    }

    void SendResponse(Peer* p, uint8_t msgType, uint8_t op, short rc, const P18::Params& params, uint8_t channel = 0, bool reliable = true, const char* debug = nullptr)
    {
        Bytes m = { 0xF3, msgType };
        m.push_back(op);
        m.push_back((uint8_t)rc); m.push_back((uint8_t)(rc >> 8));          // Protocol18 int16 is little-endian
        if (debug && *debug) { P18::Value s = P18::VString(debug); m.insert(m.end(), s.begin(), s.end()); }
        else m.push_back(P18::Null);
        P18::WriteParams(m, params);
        SendMessage(p, m, channel, reliable);
    }

    void SendEvent(Peer* p, uint8_t code, const P18::Params& params, uint8_t channel = 0, bool reliable = true)
    {
        Bytes m = { 0xF3, 4 };
        m.push_back(code);
        P18::WriteParams(m, params);
        SendMessage(p, m, channel, reliable);
    }

    static std::string ParamString(const P18::Params& ps, uint8_t k)
    {
        auto it = ps.find(k); std::string s;
        if (it != ps.end()) P18::AsString(it->second, s);
        return s;
    }
    static int64_t ParamInt(const P18::Params& ps, uint8_t k, int64_t def = 0)
    {
        auto it = ps.find(k); int64_t v = def;
        if (it != ps.end()) P18::AsInt(it->second, v);
        return v;
    }
    static bool ParamBool(const P18::Params& ps, uint8_t k, bool def = false)
    {
        auto it = ps.find(k); bool v = def;
        if (it != ps.end()) P18::AsBool(it->second, v);
        return v;
    }

    // Any login is accepted: there is nothing to protect on a loopback server.
    void Authenticate(Peer* p, uint8_t op, const P18::Params& ps, bool withAddress)
    {
        // Master and Game logins carry only the token, so the token carries the UserId.
        static const std::string kTok = "uco-local|";
        std::string token = ParamString(ps, PmToken);
        p->userId = ParamString(ps, PmUserId);
        if (p->userId.empty() && token.compare(0, kTok.size(), kTok) == 0) p->userId = token.substr(kTok.size());
        if (p->userId.empty()) { char b[32]; sprintf_s(b, "uco-local-%d", m_nextUser++); p->userId = b; }
        P18::Params out;
        out[PmUserId] = P18::VString(p->userId);
        if (withAddress) {
            out[PmAddress] = P18::VString(Address(Role::Master));
            out[PmToken] = P18::VString("uco-local|" + p->userId);
            out[PmCluster] = P18::VString("default");
        }
        std::string nick = ParamString(ps, PmNickName);
        if (!nick.empty()) { p->nickName = nick; out[PmNickName] = P18::VString(nick); }
        Logf("[PhotonLocal] %s: authenticated %s", RoleName(p->role), p->userId.c_str());
        SendResponse(p, 3, op, 0, out);
    }

    void OnNameServerOp(Peer* p, uint8_t op, const P18::Params& ps)
    {
        switch (op) {
        case OpGetRegions: {
            P18::Params out;
            out[PmRegion] = P18::VStringArray({ "local" });
            // host:port -- the client swaps the port for its ping port (5055, or 27001 under
            // the alternative-ports override), and the Master sockets echo pings on both.
            out[PmAddress] = P18::VStringArray({ Address(Role::Master) });
            SendResponse(p, 3, op, 0, out);
            break;
        }
        case OpAuthenticate: case OpAuthenticateOnce:
            Authenticate(p, op, ps, true);
            break;
        default:
            SendResponse(p, 3, op, 0, P18::Params());
            break;
        }
    }

    // Rooms are keyed by AppId + name: PUN Voice joins a room of the SAME name on its own
    // AppId, and must not land in the game's room as an extra player.
    static std::string RoomKey(const std::string& app, const std::string& name) { return app + "\n" + name; }
    Room* FindRoom(const Peer* p, const std::string& n) { auto it = m_rooms.find(RoomKey(p->appId, n)); return it != m_rooms.end() ? it->second.get() : nullptr; }

    std::string NewRoomName()
    {
        char b[40]; sprintf_s(b, "uco-%08X", (unsigned)(GetTickCount64() ^ (m_nextUser * 2654435761u))); return b;
    }

    void OnMasterOp(Peer* p, uint8_t op, const P18::Params& ps)
    {
        switch (op) {
        case OpAuthenticate: case OpAuthenticateOnce: {
            Authenticate(p, op, ps, false);
            P18::Params st;
            st[229] = P18::VInt(0); st[228] = P18::VInt((int)m_rooms.size()); st[227] = P18::VInt(1);
            SendEvent(p, EvAppStats, st);
            break;
        }
        case OpJoinLobby: {
            SendResponse(p, 3, op, 0, P18::Params());
            p->inLobby = true;
            p->listSent = ListEntries(p->appId);
            P18::Table list;
            for (auto& kv : p->listSent) list.Set(P18::VString(kv.first), kv.second);
            P18::Params ev; ev[PmGameList] = list.Encode();
            SendEvent(p, EvGameList, ev);
            if (m_tx) m_tx->RefreshDirectory();
            break;
        }
        case OpLeaveLobby:
            p->inLobby = false; p->listSent.clear();
            SendResponse(p, 3, op, 0, P18::Params());
            break;
        case OpCreateGame: {
            std::string name = ParamString(ps, PmRoomName);
            if (name.empty()) name = NewRoomName();
            if (FindRoom(p, name)) { SendResponse(p, 3, op, kErrGameIdAlreadyExists, P18::Params(), 0, true, "Game already exists"); break; }
            P18::Params out; out[PmRoomName] = P18::VString(name); out[PmAddress] = P18::VString(Address(Role::Game));
            SendResponse(p, 3, op, 0, out);
            break;
        }
        case OpJoinGame: {
            std::string name = ParamString(ps, PmRoomName);
            int joinMode = (int)ParamInt(ps, PmJoinMode, 0);    // 1 = create if not exists
            Room* room = FindRoom(p, name);
            bool remote = !room && m_tx && !name.empty() && m_tx->FindRoomHost(p->appId, name) != 0;
            if (!room && !remote && joinMode != 1) { SendResponse(p, 3, op, kErrGameDoesNotExist, P18::Params(), 0, true, "Game does not exist"); break; }
            if (room && !room->IsOpen()) { SendResponse(p, 3, op, kErrGameClosed, P18::Params(), 0, true, "Game closed"); break; }
            P18::Params out; out[PmRoomName] = P18::VString(name); out[PmAddress] = P18::VString(Address(Role::Game));
            SendResponse(p, 3, op, 0, out);
            break;
        }
        case OpJoinRandomGame: {
            Room* pick = nullptr;
            for (auto& kv : m_rooms) {
                Room* r = kv.second.get();
                if (r->app != p->appId || !r->IsVisible()) continue;
                int max = r->MaxPlayers();
                if (r->IsOpen() && (max == 0 || (int)r->actors.size() < max)) { pick = r; break; }
            }
            std::string pickName = pick ? pick->name : "";
            if (!pick && m_tx) {                                 // another player's room
                std::vector<RoomAd> ads; m_tx->ListRooms(p->appId, ads);
                for (auto& ad : ads)
                    if (ad.host != Self() && ad.visible && ad.open && (ad.max == 0 || ad.players < ad.max)) { pickName = ad.name; break; }
            }
            if (pickName.empty()) { SendResponse(p, 3, op, kErrNoRandomMatchFound, P18::Params(), 0, true, "No match found"); break; }
            P18::Params out; out[PmRoomName] = P18::VString(pickName); out[PmAddress] = P18::VString(Address(Role::Game));
            SendResponse(p, 3, op, 0, out);
            break;
        }
        default:
            SendResponse(p, 3, op, 0, P18::Params());
            break;
        }
    }

    // The room properties the game lists in the lobby (GpPropsListedInLobby names them).
    static P18::Table LobbyProps(const Room* r)
    {
        P18::Table out;
        const P18::Value* names = r->props.Get(P18::VByte(GpPropsListedInLobby));
        if (!names || names->empty() || (*names)[0] != P18::StringArray) return out;
        P18::Reader rd(names->data() + 1, names->size() - 1);
        uint64_t n = rd.varint();
        for (uint64_t i = 0; i < n && !rd.bad; i++) {
            size_t len = (size_t)rd.varint();
            if (!rd.need(len)) break;
            std::string k((const char*)rd.p + rd.pos, len); rd.pos += len;
            P18::Value key = P18::VString(k);
            if (const P18::Value* v = r->props.Get(key)) out.Set(key, *v);
        }
        return out;
    }
    static Bytes ListInfo(int max, bool open, int players, const P18::Table& lobbyProps)
    {
        P18::Table info = lobbyProps;
        info.Set(P18::VByte(GpMaxPlayers), P18::VByte((uint8_t)std::min(max, 255)));
        info.Set(P18::VByte(GpIsOpen), P18::VBool(open));
        info.Set(P18::VByte(GpPlayerCount), P18::VByte((uint8_t)std::min(players, 255)));
        return info.Encode();
    }
    // name -> room info, for every listable room of `app`: ours, then other players'.
    std::map<std::string, Bytes> ListEntries(const std::string& app)
    {
        std::map<std::string, Bytes> out;
        for (auto& kv : m_rooms) {
            Room* r = kv.second.get();
            if (r->app != app || !r->IsVisible()) continue;
            out[r->name] = ListInfo(r->MaxPlayers(), r->IsOpen(), (int)r->actors.size(), LobbyProps(r));
        }
        if (m_tx) {
            std::vector<RoomAd> ads; m_tx->ListRooms(app, ads);
            for (auto& ad : ads) {
                if (ad.host == Self() || !ad.visible || out.count(ad.name)) continue;
                P18::Table lp; P18::Table::Decode(ad.lobbyProps, lp);
                out[ad.name] = ListInfo(ad.max, ad.open, ad.players, lp);
            }
        }
        return out;
    }
    bool NeedsDirectory(Peer* p, uint8_t op, const P18::Params& ps)
    {
        if (p->role == Role::Master && op == OpJoinRandomGame) return true;
        if (op != OpJoinGame || (p->role != Role::Master && p->role != Role::Game)) return false;
        std::string name = ParamString(ps, PmRoomName);
        if (name.empty() || FindRoom(p, name) || m_tx->FindRoomHost(p->appId, name)) return false;
        auto a = m_absent.find(RoomKey(p->appId, name));
        return a == m_absent.end() || GetTickCount64() - a->second > 5000;
    }

    // --- Game server ----------------------------------------------------------------------
    std::vector<int> ActorList(const Room* r) { std::vector<int> a; for (auto& kv : r->actors) a.push_back(kv.first); return a; }

    void OnGameOp(Peer* p, uint8_t op, const P18::Params& ps, uint8_t channel, bool reliable)
    {
        switch (op) {
        case OpAuthenticate: case OpAuthenticateOnce:
            Authenticate(p, op, ps, false);
            break;
        case OpCreateGame: case OpJoinGame:
            EnterRoom(p, op, ps);
            break;
        case OpRaiseEvent:
            RaiseEvent(p, ps, channel, reliable);
            break;
        case OpSetProperties:
            SetProperties(p, ps);
            break;
        case OpGetProperties: {
            Room* r = FindRoom(p, p->roomName);
            P18::Params out;
            if (r) {
                out[PmGameProperties] = RoomPropsWithMaster(r).Encode();
                P18::Table actors;
                for (auto& kv : r->actors) actors.Set(P18::VInt(kv.first), kv.second.props.Encode());
                out[PmPlayerProperties] = actors.Encode();
            }
            SendResponse(p, 3, op, 0, out);
            break;
        }
        case OpChangeGroups: {
            auto rm = ps.find(PmRemove); auto ad = ps.find(PmAdd);
            std::vector<int> g;
            if (rm != ps.end()) { if (rm->second.size() == 1 && rm->second[0] == P18::Null) p->groups.clear(); else if (P18::AsIntArray(rm->second, g) || true) { for (int x : g) p->groups.erase((uint8_t)x); } }
            if (ad != ps.end()) { if (P18::AsIntArray(ad->second, g)) for (int x : g) p->groups.insert((uint8_t)x); }
            SendResponse(p, 3, op, 0, P18::Params());
            break;
        }
        case OpLeave:
            SendResponse(p, 3, op, 0, P18::Params());
            LeaveRoom(p, "left");
            break;
        default:
            SendResponse(p, 3, op, 0, P18::Params());
            break;
        }
    }

    P18::Table RoomPropsWithMaster(const Room* r)
    {
        P18::Table t = r->props;
        t.Set(P18::VByte(GpMasterClientId), P18::VInt(r->masterClient));
        return t;
    }

    void EnterRoom(Peer* p, uint8_t op, const P18::Params& ps)
    {
        std::string name = ParamString(ps, PmRoomName);
        int joinMode = (int)ParamInt(ps, PmJoinMode, 0);
        Room* room = FindRoom(p, name);
        if (op == OpCreateGame && room) { SendResponse(p, 3, op, kErrGameIdAlreadyExists, P18::Params(), 0, true, "Game already exists"); return; }
        if (!room && op == OpJoinGame && joinMode != 1) { SendResponse(p, 3, op, kErrGameDoesNotExist, P18::Params(), 0, true, "Game does not exist"); return; }
        if (!room) {
            if (name.empty()) name = NewRoomName();
            auto nr = std::make_unique<Room>();
            nr->name = name;
            nr->app = p->appId;
            auto gp = ps.find(PmGameProperties);
            if (gp != ps.end()) P18::Table::Decode(gp->second, nr->props);
            if (!nr->props.Get(P18::VByte(GpIsOpen))) nr->props.Set(P18::VByte(GpIsOpen), P18::VBool(true));
            if (!nr->props.Get(P18::VByte(GpIsVisible))) nr->props.Set(P18::VByte(GpIsVisible), P18::VBool(true));
            nr->suppressRoomEvents = ParamBool(ps, PmSuppressRoomEvents);
            auto fl = ps.find(PmRoomOptionFlags);
            if (fl != ps.end()) { int64_t f = 0; if (P18::AsInt(fl->second, f)) { nr->hasFlags = true; nr->flags = (int)f; } }
            room = nr.get();
            m_rooms[RoomKey(p->appId, name)] = std::move(nr);
            Logf("[PhotonLocal]%s room \"%s\" created (max %d players)", m_tag.c_str(), name.c_str(), room->MaxPlayers());
            Advertise();
        } else {
            if (!room->IsOpen()) { SendResponse(p, 3, op, kErrGameClosed, P18::Params(), 0, true, "Game closed"); return; }
            int max = room->MaxPlayers();
            if (max > 0 && (int)room->actors.size() >= max) { SendResponse(p, 3, op, kErrGameFull, P18::Params(), 0, true, "Game full"); return; }
        }

        Actor a; a.nr = room->nextActor++; a.peer = p; a.userId = p->userId;
        a.owner = p->isVirtual ? p->remote : Self(); a.link = p->isVirtual ? p->link : 0;
        auto pp = ps.find(PmPlayerProperties);
        if (pp != ps.end()) P18::Table::Decode(pp->second, a.props);
        if (!p->userId.empty()) a.props.Set(P18::VByte(ApUserId), P18::VString(p->userId));
        room->actors[a.nr] = a;
        if (!room->masterClient) room->masterClient = a.nr;
        p->roomName = room->name; p->actorNr = a.nr;
        Logf("[PhotonLocal] actor %d (%s) joined \"%s\" -- %zu player(s)", a.nr, p->userId.c_str(), room->name.c_str(), room->actors.size());

        P18::Params out;
        out[PmActorNr] = P18::VInt(a.nr);
        out[PmActorList] = P18::VIntArray(ActorList(room));
        out[PmGameProperties] = RoomPropsWithMaster(room).Encode();
        P18::Table actors;
        for (auto& kv : room->actors) actors.Set(P18::VInt(kv.first), kv.second.props.Encode());
        out[PmPlayerProperties] = actors.Encode();
        if (room->hasFlags) out[PmRoomOptionFlags] = P18::VInt(room->flags);
        SendResponse(p, 3, op, 0, out);

        if (!room->suppressRoomEvents) {
            P18::Params ev;
            ev[PmActorNr] = P18::VInt(a.nr);
            ev[PmPlayerProperties] = a.props.Encode();
            ev[PmActorList] = P18::VIntArray(ActorList(room));
            for (auto& kv : room->actors) if (kv.second.peer) SendEvent(kv.second.peer, EvJoin, ev);
        }
        // Replay the room's event cache to the newcomer (PUN instantiation lives here).
        for (auto& ce : room->cache) {
            P18::Params ev;
            if (!ce.data.empty()) ev[PmData] = ce.data;
            ev[PmActorNr] = P18::VInt(ce.sender);
            SendEvent(p, ce.code, ev);
        }
        for (auto& kv : room->actors) if (kv.second.peer) Flush(kv.second.peer);
        room->dirty = true;
        Advertise();
    }

    void RaiseEvent(Peer* p, const P18::Params& ps, uint8_t channel, bool reliable)
    {
        Room* room = FindRoom(p, p->roomName);
        if (!room) return;
        uint8_t code = (uint8_t)ParamInt(ps, PmCode, 0);
        int receivers = (int)ParamInt(ps, PmReceiverGroup, 0);   // 0 others, 1 all, 2 master client
        int cache = (int)ParamInt(ps, PmCache, 0);
        uint8_t group = (uint8_t)ParamInt(ps, PmGroup, 0);
        auto dataIt = ps.find(PmData);
        P18::Value data = dataIt != ps.end() ? dataIt->second : P18::Value();

        // EventCaching: 4 AddToRoomCache, 5 AddToRoomCacheGlobal, 6 RemoveFromRoomCache,
        // 7 RemoveFromRoomCacheForActorsLeft.
        if (cache >= 4 && cache <= 7) room->dirty = true;
        if (cache == 4 || cache == 5) room->cache.push_back({ p->actorNr, code, data, cache == 5 });
        else if (cache == 6) {
            room->cache.erase(std::remove_if(room->cache.begin(), room->cache.end(), [&](const CachedEvent& ce) {
                if (code != 0 && ce.code != code) return false;
                if (!data.empty() && !(data.size() == 1 && data[0] == P18::Null) && ce.data != data) return false;
                return ce.sender == p->actorNr || code != 0;
            }), room->cache.end());
            return;                                             // removal is not delivered
        } else if (cache == 7) {
            room->cache.erase(std::remove_if(room->cache.begin(), room->cache.end(), [&](const CachedEvent& ce) {
                return !ce.global && room->actors.find(ce.sender) == room->actors.end();
            }), room->cache.end());
            return;
        }

        P18::Params ev;
        if (!data.empty()) ev[PmData] = data;
        ev[PmActorNr] = P18::VInt(p->actorNr);

        std::vector<int> targets;
        auto tIt = ps.find(PmActorList);
        bool explicitTargets = tIt != ps.end() && P18::AsIntArray(tIt->second, targets);
        for (auto& kv : room->actors) {
            const Actor& a = kv.second;
            if (!a.peer) continue;
            bool to;
            if (explicitTargets) to = std::find(targets.begin(), targets.end(), a.nr) != targets.end();
            else if (receivers == 1) to = true;
            else if (receivers == 2) to = a.nr == room->masterClient;
            else to = a.nr != p->actorNr;
            if (to && group != 0 && !explicitTargets && !a.peer->groups.count(group)) to = false;
            if (to) { SendEvent(a.peer, code, ev, channel, reliable); Flush(a.peer); }
        }
    }

    void SetProperties(Peer* p, const P18::Params& ps)
    {
        Room* room = FindRoom(p, p->roomName);
        if (!room) { SendResponse(p, 3, OpSetProperties, kErrInvalidOperation, P18::Params()); return; }
        P18::Table changes;
        auto pr = ps.find(PmProperties);
        if (pr != ps.end()) P18::Table::Decode(pr->second, changes);
        int target = (int)ParamInt(ps, PmActorNr, 0);
        if (target == 0) {
            room->props.Merge(changes);
            const P18::Value* m = changes.Get(P18::VByte(GpMasterClientId));
            int64_t nm = 0;
            if (m && P18::AsInt(*m, nm) && room->actors.count((int)nm)) room->masterClient = (int)nm;
        } else {
            auto it = room->actors.find(target);
            if (it == room->actors.end()) { SendResponse(p, 3, OpSetProperties, kErrInvalidOperation, P18::Params()); return; }
            it->second.props.Merge(changes);
        }
        SendResponse(p, 3, OpSetProperties, 0, P18::Params());
        P18::Params ev;
        ev[PmTargetActorNr] = P18::VInt(target);
        ev[PmProperties] = changes.Encode();
        ev[PmActorNr] = P18::VInt(p->actorNr);
        for (auto& kv : room->actors) if (kv.second.peer) { SendEvent(kv.second.peer, EvPropertiesChanged, ev); Flush(kv.second.peer); }
        room->dirty = true;
        if (target == 0) Advertise();
    }

    // --- Transport (players on other machines) -------------------------------------------
    static Bytes Frame(uint8_t type, uint32_t link)
    {
        Bytes f; f.push_back(type);
        for (int i = 0; i < 4; i++) f.push_back((uint8_t)(link >> (8 * i)));
        return f;
    }
    static void PutStr16(Bytes& b, const std::string& s)
    {
        size_t n = std::min<size_t>(s.size(), 0xFFFF);
        b.push_back((uint8_t)n); b.push_back((uint8_t)(n >> 8));
        b.insert(b.end(), s.begin(), s.begin() + n);
    }
    static bool GetStr16(const Bytes& b, size_t& pos, std::string& out)
    {
        if (pos + 2 > b.size()) return false;
        size_t n = b[pos] | (b[pos + 1] << 8); pos += 2;
        if (pos + n > b.size()) return false;
        out.assign((const char*)b.data() + pos, n); pos += n;
        return true;
    }

    void Advertise()
    {
        if (!m_tx) return;
        std::vector<RoomAd> rooms;
        for (auto& kv : m_rooms) {
            Room* r = kv.second.get();
            RoomAd ad;
            ad.app = r->app; ad.visible = r->IsVisible(); ad.open = r->IsOpen();
            ad.name = ad.visible ? r->name : HiddenName(r->app, r->name);
            ad.players = (int)r->actors.size(); ad.max = r->MaxPlayers();
            ad.lobbyProps = LobbyProps(r).Encode(); ad.host = Self();
            rooms.push_back(ad);
        }
        m_tx->RoomsChanged(rooms);
    }

    void StartRelay(Peer* p, uint64_t host, const std::string& room)
    {
        p->relayHost = host;
        p->relayLink = m_nextLink++;
        p->roomName = room;
        m_relays[p->relayLink] = p;
        m_lastHeard[host] = GetTickCount64();
        Bytes f = Frame(FrOpen, p->relayLink);
        PutStr16(f, p->appId); PutStr16(f, p->userId); PutStr16(f, p->nickName);
        m_tx->Send(host, f, true);
        Logf("[PhotonLocal]%s room \"%s\" is hosted by %llu -- relaying this player's game connection there",
             m_tag.c_str(), room.c_str(), (unsigned long long)host);
    }

    void Forward(Peer* p, uint8_t type, const Bytes& body, uint8_t channel, bool reliable)
    {
        Bytes f = Frame(FrMsg, p->relayLink);
        f.push_back(reliable ? 1 : 0); f.push_back(channel);
        f.push_back(0xF3); f.push_back(type);
        f.insert(f.end(), body.begin(), body.end());
        m_tx->Send(p->relayHost, f, reliable);
        CountTx(p->relayHost, reliable, f.size());
    }

    // Tell a local game client its connection is over (ENet DISCONNECT), then forget it.
    void DisconnectLocal(Peer* p, const char* why)
    {
        Bytes c; c.push_back(4); c.push_back(0xFF); c.push_back(0); c.push_back(4);
        Put32(c, 12); Put32(c, 0);
        p->outQueue.push_back(c);
        Flush(p);
        DropPeer(p, why);
    }

    void DropRemote(uint64_t id, const char* why)
    {
        Migrate(id, why);                                        // rooms we have a snapshot of live on
        std::vector<Peer*> victims;
        for (auto& kv : m_virtual) if (kv.first.first == id) victims.push_back(kv.second.get());
        for (auto& kv : m_relays) if (kv.second->relayHost == id) victims.push_back(kv.second);
        for (Peer* v : victims) {
            if (v->isVirtual) DropPeer(v, why);
            else { v->relayHost = 0; m_relays.erase(v->relayLink); DisconnectLocal(v, why); }
        }
        m_lastHeard.erase(id); m_lastPinged.erase(id);
        if (!victims.empty()) Logf("[PhotonLocal]%s lost contact with %llu (%s)", m_tag.c_str(), (unsigned long long)id, why);
    }

    void PollTransport()
    {
        if (!m_tx) return;
        m_tx->Pump();
        ULONGLONG now = GetTickCount64();
        uint64_t from; Bytes f;
        for (int budget = 0; budget < 512 && m_tx->Receive(from, f); budget++) {
            if (f.size() < 5) continue;
            m_lastHeard[from] = now;
            uint8_t type = f[0];
            uint32_t link = f[1] | (f[2] << 8) | (f[3] << 16) | ((uint32_t)f[4] << 24);
            switch (type) {
            case FrOpen: {
                size_t pos = 5; std::string app, uid, nick;
                if (!GetStr16(f, pos, app) || !GetStr16(f, pos, uid) || !GetStr16(f, pos, nick)) break;
                auto key = std::make_pair(from, link);
                auto old = m_virtual.find(key);
                if (old != m_virtual.end()) DropPeer(old->second.get(), "reopened");
                auto vp = std::make_unique<Peer>();
                vp->role = Role::Game; vp->isVirtual = true; vp->remote = from; vp->link = link;
                vp->sock = INVALID_SOCKET; vp->appId = app; vp->userId = uid; vp->nickName = nick;
                vp->lastRecv = now;
                Logf("[PhotonLocal]%s remote player %s (%llu) connected", m_tag.c_str(), uid.c_str(), (unsigned long long)from);
                m_virtual[key] = std::move(vp);
                break;
            }
            case FrMsg: {
                if (f.size() < 7) break;
                bool reliable = f[5] != 0; uint8_t channel = f[6];
                CountRx(from, reliable, f.size());
                Bytes msg(f.begin() + 7, f.end());
                auto v = m_virtual.find({ from, link });
                if (v != m_virtual.end()) { v->second->lastRecv = now; OnMessage(v->second.get(), msg, channel, reliable); break; }
                auto r = m_relays.find(link);
                if (r != m_relays.end() && r->second->relayHost == from) { SendMessage(r->second, msg, channel, reliable); Flush(r->second); }
                break;
            }
            case FrClose: {
                auto v = m_virtual.find({ from, link });
                if (v != m_virtual.end()) { DropPeer(v->second.get(), "remote player left"); break; }
                auto r = m_relays.find(link);
                if (r != m_relays.end() && r->second->relayHost == from) {
                    Peer* p = r->second; p->relayHost = 0; m_relays.erase(r);
                    DisconnectLocal(p, "room host closed the connection");
                }
                break;
            }
            case FrState: OnState(from, f); break;
            case FrAdopt: OnAdopt(from, link, f); break;
            case FrBye: DropRemote(from, "their game closed"); break;
            default: break;                                      // FrPing: being heard is enough
            }
        }
        // Keepalive: everyone we have a link with hears from us every 2 s; silence for 20 s
        // means they are gone (game closed, network down).
        for (uint64_t id : Linked()) {
            if (now - m_lastPinged[id] >= 2000) { m_lastPinged[id] = now; m_tx->Send(id, Frame(FrPing, 0), false); }
            auto h = m_lastHeard.find(id);
            if (h == m_lastHeard.end()) m_lastHeard[id] = now;
            else if (now - h->second > 20000) DropRemote(id, "no reply for 20 s");
        }
    }

    std::set<uint64_t> Linked()
    {
        std::set<uint64_t> linked;
        for (auto& kv : m_virtual) linked.insert(kv.first.first);
        for (auto& kv : m_relays) if (kv.second->relayHost) linked.insert(kv.second->relayHost);
        for (auto& kv : m_rooms) for (auto& a : kv.second->actors) if (a.second.owner && a.second.owner != Self()) linked.insert(a.second.owner);
        return linked;
    }

    // --- Deferred operations, room lists ----------------------------------------------------
    void TickPending(ULONGLONG now)
    {
        if (m_pending.empty()) return;
        uint32_t v = m_tx->DirectoryVersion();
        std::vector<Pending> ready;
        for (auto it = m_pending.begin(); it != m_pending.end();) {
            if ((int32_t)(v - it->want) >= 0 || now >= it->deadline) { ready.push_back(std::move(*it)); it = m_pending.erase(it); }
            else ++it;
        }
        for (auto& q : ready) {
            if (q.p->gone) continue;
            m_resolving = true;
            HandleBody(q.p, q.type, q.body, q.channel, q.reliable, false);
            m_resolving = false;
            Flush(q.p);
        }
    }

    // Players in a lobby get room-list updates (EvGameListUpdate) as rooms come and go.
    void TickLobbies(ULONGLONG now)
    {
        bool any = false;
        for (auto& kv : m_peers) if (kv.second->inLobby) { any = true; break; }
        if (!any) return;
        if (now - m_lastListRefresh >= 4000) { m_lastListRefresh = now; m_tx->RefreshDirectory(); }
        if (now - m_lastListPush < 1000) return;
        m_lastListPush = now;
        for (auto& kv : m_peers) {
            Peer* p = kv.second.get();
            if (!p->inLobby) continue;
            std::map<std::string, Bytes> cur = ListEntries(p->appId);
            P18::Table upd;
            for (auto& e : cur) { auto o = p->listSent.find(e.first); if (o == p->listSent.end() || o->second != e.second) upd.Set(P18::VString(e.first), e.second); }
            for (auto& o : p->listSent) if (!cur.count(o.first)) {
                P18::Table gone; gone.Set(P18::VByte(GpRemoved), P18::VBool(true));
                upd.Set(P18::VString(o.first), gone.Encode());
            }
            if (upd.e.empty()) continue;
            p->listSent.swap(cur);
            P18::Params ev; ev[PmGameList] = upd.Encode();
            SendEvent(p, EvGameListUpdate, ev);
            Flush(p);
        }
    }

    // --- Room snapshots and host migration ------------------------------------------------
    static void Put32LE(Bytes& b, uint32_t v) { for (int i = 0; i < 4; i++) b.push_back((uint8_t)(v >> (8 * i))); }
    static void Put64LE(Bytes& b, uint64_t v) { for (int i = 0; i < 8; i++) b.push_back((uint8_t)(v >> (8 * i))); }
    static void PutBlob(Bytes& b, const Bytes& v) { Put32LE(b, (uint32_t)v.size()); b.insert(b.end(), v.begin(), v.end()); }
    struct Cursor {
        const Bytes& b; size_t pos; bool bad = false;
        Cursor(const Bytes& d, size_t p) : b(d), pos(p) {}
        bool need(size_t n) { if (pos + n > b.size()) bad = true; return !bad; }
        uint8_t u8() { return need(1) ? b[pos++] : 0; }
        uint32_t u32() { uint32_t v = 0; if (need(4)) { for (int i = 0; i < 4; i++) v |= (uint32_t)b[pos + i] << (8 * i); pos += 4; } return v; }
        uint64_t u64() { uint64_t v = 0; if (need(8)) { for (int i = 0; i < 8; i++) v |= (uint64_t)b[pos + i] << (8 * i); pos += 8; } return v; }
        std::string str() { std::string s; if (!bad && !GetStr16(b, pos, s)) bad = true; return s; }
        Bytes blob() { uint32_t n = u32(); Bytes v; if (need(n)) { v.assign(b.begin() + pos, b.begin() + pos + n); pos += n; } return v; }
    };

    // The host sends each other server in a room a snapshot whenever it changes (at most
    // every 250 ms). If the host goes away, the players left rebuild the room from it.
    void TickStates(ULONGLONG now)
    {
        for (auto& kv : m_rooms) {
            Room* r = kv.second.get();
            if (!r->dirty || now - r->lastState < 250) continue;
            r->dirty = false; r->lastState = now;
            std::set<uint64_t> to;
            for (auto& a : r->actors) if (a.second.owner && a.second.owner != Self()) to.insert(a.second.owner);
            if (to.empty()) continue;
            Bytes f = Frame(FrState, 0);
            PutStr16(f, r->app); PutStr16(f, r->name); PutBlob(f, r->props.Encode());
            Put32LE(f, (uint32_t)r->masterClient); Put32LE(f, (uint32_t)r->nextActor);
            f.push_back(r->hasFlags ? 1 : 0); Put32LE(f, (uint32_t)r->flags); f.push_back(r->suppressRoomEvents ? 1 : 0);
            Put32LE(f, (uint32_t)r->actors.size());
            for (auto& a : r->actors) {
                Put32LE(f, (uint32_t)a.first); Put64LE(f, a.second.owner); Put32LE(f, a.second.link);
                PutStr16(f, a.second.userId); PutBlob(f, a.second.props.Encode());
            }
            Put32LE(f, (uint32_t)r->cache.size());
            for (auto& c : r->cache) { Put32LE(f, (uint32_t)c.sender); f.push_back(c.code); f.push_back(c.global ? 1 : 0); PutBlob(f, c.data); }
            for (uint64_t id : to) m_tx->Send(id, f, true);
        }
    }

    void OnState(uint64_t from, const Bytes& f)
    {
        Cursor c(f, 5);
        auto r = std::make_unique<Room>();
        r->app = c.str(); r->name = c.str();
        P18::Table::Decode(c.blob(), r->props);
        r->masterClient = (int)c.u32(); r->nextActor = (int)c.u32();
        r->hasFlags = c.u8() != 0; r->flags = (int)c.u32(); r->suppressRoomEvents = c.u8() != 0;
        uint32_t na = c.u32();
        for (uint32_t i = 0; i < na && !c.bad; i++) {
            Actor a; a.nr = (int)c.u32(); a.owner = c.u64(); a.link = c.u32(); a.userId = c.str();
            P18::Table::Decode(c.blob(), a.props);
            r->actors[a.nr] = a;
        }
        uint32_t nc = c.u32();
        for (uint32_t i = 0; i < nc && !c.bad; i++) {
            CachedEvent e; e.sender = (int)c.u32(); e.code = c.u8(); e.global = c.u8() != 0; e.data = c.blob();
            r->cache.push_back(e);
        }
        if (c.bad) { Logf("[PhotonLocal]%s bad room snapshot from %llu", m_tag.c_str(), (unsigned long long)from); return; }
        std::string key = RoomKey(r->app, r->name);
        bool inIt = false;
        for (auto& kv : m_relays) if (kv.second->relayHost == from && RoomKey(kv.second->appId, kv.second->roomName) == key) inIt = true;
        if (inIt) m_snaps[{ from, key }] = std::move(r);
    }

    // Host `lost` is gone. Every remaining server picks the same new master from the same
    // snapshot; that player's server takes the room, the rest re-attach to it (ADOPT).
    void Migrate(uint64_t lost, const char* why)
    {
        std::vector<std::string> keys;
        for (auto& kv : m_snaps) if (kv.first.first == lost) keys.push_back(kv.first.second);
        for (auto& key : keys) {
            auto sit = m_snaps.find({ lost, key });
            std::unique_ptr<Room> s = std::move(sit->second);
            m_snaps.erase(sit);
            std::vector<Peer*> mine;
            for (auto& kv : m_relays) {
                Peer* p = kv.second;
                if (p->relayHost == lost && RoomKey(p->appId, p->roomName) == key) mine.push_back(p);
            }
            if (mine.empty()) continue;
            std::vector<int> gone;
            for (auto& a : s->actors) if (a.second.owner == lost) gone.push_back(a.first);
            for (int nr : gone) s->actors.erase(nr);
            if (s->actors.empty()) continue;
            s->cache.erase(std::remove_if(s->cache.begin(), s->cache.end(), [&](const CachedEvent& ce) {
                return !ce.global && std::find(gone.begin(), gone.end(), ce.sender) != gone.end();
            }), s->cache.end());
            int oldMaster = s->masterClient;
            int master = s->actors.count(oldMaster) ? oldMaster : s->actors.begin()->first;
            s->masterClient = master;
            uint64_t newHost = s->actors[master].owner;
            for (Peer* p : mine)
                for (auto& a : s->actors) if (a.second.owner == Self() && a.second.link == p->relayLink) p->actorNr = a.first;
            ULONGLONG now = GetTickCount64();
            std::string name = s->name;
            if (newHost == Self()) {
                for (auto& a : s->actors) {
                    a.second.peer = nullptr;
                    if (a.second.owner == Self()) {
                        for (Peer* p : mine) if (p->actorNr == a.first) a.second.peer = p;
                        a.second.link = 0;
                        if (!a.second.peer) a.second.adoptBy = now;      // not ours any more: drop it
                    } else a.second.adoptBy = now + 15000;
                }
                for (Peer* p : mine) { m_relays.erase(p->relayLink); p->relayHost = 0; p->relayLink = 0; }
                s->dirty = true;
                m_rooms[key] = std::move(s);
                Logf("[PhotonLocal]%s room \"%s\" lost its host (%s) -- this player hosts it now", m_tag.c_str(), name.c_str(), why);
                Advertise();
            } else {
                for (Peer* p : mine) {
                    p->relayHost = newHost;
                    Bytes f = Frame(FrAdopt, p->relayLink);
                    PutStr16(f, p->appId); PutStr16(f, p->roomName); Put32LE(f, (uint32_t)p->actorNr);
                    PutStr16(f, p->userId); PutStr16(f, p->nickName);
                    m_tx->Send(newHost, f, true);
                }
                m_lastHeard[newHost] = now;
                Logf("[PhotonLocal]%s room \"%s\" lost its host (%s) -- moving to %llu", m_tag.c_str(), name.c_str(), why, (unsigned long long)newHost);
            }
            // Our own players see the old host's players leave and the master switch, as on Photon.
            for (size_t i = 0; i < gone.size(); i++) {
                P18::Params ev; ev[PmActorNr] = P18::VInt(gone[i]);
                if (master != oldMaster) ev[PmMasterClientId] = P18::VInt(master);
                for (Peer* p : mine) SendEvent(p, EvLeave, ev);
            }
            for (Peer* p : mine) Flush(p);
        }
    }

    void OnAdopt(uint64_t from, uint32_t link, const Bytes& f)
    {
        Cursor c(f, 5);
        std::string app = c.str(), room = c.str(); int nr = (int)c.u32();
        std::string uid = c.str(), nick = c.str();
        if (c.bad) return;
        std::string key = RoomKey(app, room);
        if (!m_rooms.count(key)) {                               // they noticed the host was gone first
            std::vector<uint64_t> hosts;
            for (auto& kv : m_snaps) if (kv.first.second == key) hosts.push_back(kv.first.first);
            for (uint64_t h : hosts) Migrate(h, "another player lost contact with it");
        }
        auto rit = m_rooms.find(key);
        Actor* a = nullptr;
        if (rit != m_rooms.end()) { auto ait = rit->second->actors.find(nr); if (ait != rit->second->actors.end()) a = &ait->second; }
        if (!a || a->peer || a->owner != from) { m_tx->Send(from, Frame(FrClose, link), true); return; }
        auto vp = std::make_unique<Peer>();
        vp->role = Role::Game; vp->isVirtual = true; vp->remote = from; vp->link = link;
        vp->sock = INVALID_SOCKET; vp->appId = app; vp->userId = uid; vp->nickName = nick;
        vp->roomName = room; vp->actorNr = nr; vp->lastRecv = GetTickCount64();
        a->peer = vp.get(); a->link = link; a->adoptBy = 0;
        rit->second->dirty = true;
        m_virtual[{ from, link }] = std::move(vp);
        Logf("[PhotonLocal]%s actor %d (%s) re-attached to \"%s\"", m_tag.c_str(), nr, uid.c_str(), room.c_str());
    }

    // Players who never re-attached after a host change are dropped from the room.
    void TickAdoptions(ULONGLONG now)
    {
        std::vector<std::pair<std::string, int>> late;
        for (auto& kv : m_rooms)
            for (auto& a : kv.second->actors)
                if (!a.second.peer && a.second.adoptBy && now > a.second.adoptBy) late.push_back({ kv.first, a.first });
        for (auto& l : late) {
            auto it = m_rooms.find(l.first);
            if (it != m_rooms.end()) RemoveActor(it->second.get(), l.second, "did not come back after the host left");
        }
    }

    void LeaveRoom(Peer* p, const char* why)
    {
        Room* room = FindRoom(p, p->roomName);
        int nr = p->actorNr;
        p->roomName.clear(); p->actorNr = 0;
        if (!room) return;
        auto it = room->actors.find(nr);
        if (it == room->actors.end() || it->second.peer != p) return;
        RemoveActor(room, nr, why);
    }

    void RemoveActor(Room* room, int nr, const char* why)
    {
        room->actors.erase(nr);
        Logf("[PhotonLocal] actor %d left \"%s\" (%s) -- %zu player(s) left", nr, room->name.c_str(), why, room->actors.size());
        if (room->actors.empty()) {
            Logf("[PhotonLocal]%s room \"%s\" closed", m_tag.c_str(), room->name.c_str());
            m_rooms.erase(RoomKey(room->app, room->name));
            Advertise();
            return;
        }
        room->dirty = true;
        room->cache.erase(std::remove_if(room->cache.begin(), room->cache.end(), [&](const CachedEvent& ce) {
            return ce.sender == nr && !ce.global;
        }), room->cache.end());
        bool masterChanged = false;
        if (room->masterClient == nr) { room->masterClient = room->actors.begin()->first; masterChanged = true; }
        P18::Params ev;
        ev[PmActorNr] = P18::VInt(nr);
        if (masterChanged) ev[PmMasterClientId] = P18::VInt(room->masterClient);
        for (auto& kv : room->actors) if (kv.second.peer) { SendEvent(kv.second.peer, EvLeave, ev); Flush(kv.second.peer); }
        Advertise();
    }
};

} // namespace UcoPhotonLocal
