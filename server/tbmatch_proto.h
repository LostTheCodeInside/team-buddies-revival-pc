// tbmatch_proto.h - wire format between the game and tbmatch, the matchmaking, introducer and
// relay server for Team Buddies online play (2-6 players, peer-to-peer lockstep mesh).
// Shared by server/tbmatch.cpp and runtime/netplay.cpp. Header-only, no OS includes.
//
// ENCODING
//   Packed structs, integers little-endian, EXCEPT Addr4 (ip + port) which is in network byte
//   order, exactly as in sockaddr_in. One UDP datagram = one message. Every message starts with
//   Header {magic "TBMS", version, type}. Sizes are exact; anything else is dropped silently.
//
// ONE SOCKET
//   The game must use ONE UDP socket for the server and for all peers: the public address the
//   server reflects back is the NAT mapping of that socket, which is what peers punch to.
//
// MESSAGES (c = game, s = server; size in bytes)
//   PING       c->s 14   token. Answered with PONG (14, same token). No cookie needed. Health/RTT.
//   COOKIE     s->c 22   Reply to any request whose cookie is missing/expired: store it, resend.
//   FIND       c->s 50   mode QUICK / CREATE / JOIN(code), build + disc fingerprint, LAN addr.
//   JOINED     s->c 64   room id, your slot (0 = host), room code, your member key, room nonce.
//   ROOM       s->c 113  room state: rev, LOBBY/STARTED, your slot, code, 6 x {flags, pub, lan}.
//   ERROR      s->c 15   ticket + ErrorCode.
//   HEARTBEAT  c->s 41   member, every 1 s in the lobby; carries LAN addr; answered with ROOM.
//   START      c->s 35   host only: closes the room to joins; everyone gets ROOM state=STARTED.
//   LEAVE      c->s 35   member leaves (send 2-3 times, best effort; no reply).
//   RELAY_BIND c->s 35   member binds its current address to the relay; answered with RELAY_OK.
//   RELAY_OK   s->c 27
//   RELAY_DATA c<->s 24 + payload (0..1200): room, from slot, to slot, seq, MAC, payload.
//   LIST       c->s 38   build + disc: the listed rooms this game could join. Answered with ROOMS.
//   ROOMS      s->c 97   up to 12 listed rooms (code, players), the fullest first, and how many there are.
//   OTHERS     s->c 17   right after ROOMS: players in open public rooms of another build and/or disc, which this
//                        game can't join (so it can say why Quick Match finds nobody). Older games ignore it.
//   LIST/ROOMS and FIND mode PUBLIC came later at the same VERSION: an older server drops them (no reply).
//   OTHERS came later still: an older server never sends it.
//
// TICKET, COOKIE, MEMBER KEY
//   ticket: random nonzero u64 the game picks per search. Every server reply echoes it; ignore
//     replies with a different ticket (stops off-path spoofing of server replies).
//   cookie: stateless address check (anti-amplification, RFC 9000 s8.1). Send 0 the first time;
//     the server answers COOKIE (never larger than the request), resend with it. JOINED, ROOM and
//     RELAY_OK always carry a fresh cookie; use the latest one. Valid 30-60 s.
//   key: 16 random bytes per member from JOINED. HEARTBEAT/START/LEAVE/RELAY_BIND/RELAY_DATA
//     carry mac = SipHash-2-4(key, whole packet with the mac field set to 0) (see packet_mac()).
//
// FLOW
//   1. FIND every 500 ms (same ticket) until JOINED; then ROOM follows. JOIN by code accepts lower
//      case. QUICK joins the fullest open public room (QUICK_SLOTS members at most) with the same build+disc, else creates one
//      (you are host). CREATE makes a private room; share JOINED.code. Errors: see ErrorCode.
//      PUBLIC is CREATE, but LIST shows the room (QUICK rooms show too).
//   2. Lobby: HEARTBEAT every 1 s. ROOM is pushed on every change and answers each heartbeat; keep
//      the highest rev. Members are slot-indexed; flags & MEMBER_PRESENT marks used slots. Punch every
//      present peer at pub and (if nonzero) lan, using JOINED.nonce in the game's own PUNCH packet.
//      Member silent 10 s = removed (ERROR NOT_MEMBER to it). Host gone before START = ERROR
//      ROOM_CLOSED to everyone. Lobby lives at most 30 min.
//   3. Host sends START (retry 500 ms until ROOM state=STARTED; needs >= 2 members). Everyone starts
//      on ROOM state=STARTED. After START the server only relays; heartbeats still get ROOM.
//   4. Relay (fallback per pair, same server port): RELAY_BIND (retry until RELAY_OK), then re-bind
//      every 15 s as keepalive / after a NAT change. Recommended: every member binds at START, so
//      any pair can fall back. RELAY_DATA {room, from = your slot, to, seq, mac(your key)}: server
//      forwards only if both slots are bound members of the room, the sender's address is its bound
//      address, the MAC is valid and seq is new; it rewrites mac with the RECIPIENT's key, so the
//      receiver verifies with its own key and reads `from`. seq: per member, start anywhere, +1 per
//      RELAY_DATA sent, never reset (64-packet replay window). Room is dropped 60 s after the last
//      relay/bind/heartbeat once started.
//   5. ERROR NOT_MEMBER or ROOM_CLOSED at any time: the room is gone, back to the menu.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace tbm {

const uint32_t MAGIC = 0x534D4254; // "TBMS" as little-endian bytes
const uint8_t VERSION = 3;             // 3: rooms of 6 (ROOM grew); 2 lives on at port 7846
const int DEFAULT_PORT = 7847;
const int MAX_DATAGRAM = 1400;     // larger datagrams are dropped
const int MAX_RELAY_PAYLOAD = 1200;
const int ROOM_SLOTS = 6;          // members per room, slot 0 = host
const int QUICK_SLOTS = 6;         // a Quick Match (public) room stops at 6, like a room by code
const int CODE_LEN = 5;
// Room code alphabet: no 0/O, 1/I. 32 symbols, so 5 chars = 2^25 codes.
static const char CODE_ALPHABET[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";

enum Type : uint8_t {
    T_PING = 1,
    T_PONG,
    T_COOKIE,
    T_FIND,
    T_JOINED,
    T_ERROR,
    T_HEARTBEAT,
    T_ROOM,
    T_START,
    T_LEAVE,
    T_RELAY_BIND,
    T_RELAY_OK,
    T_RELAY_DATA,
    T_LIST,
    T_ROOMS,
    T_OTHERS,
};

enum Mode : uint8_t { MODE_QUICK = 1, MODE_CREATE, MODE_JOIN, MODE_PUBLIC };
const int LIST_ROOMS = 12;        // rooms in one ROOMS reply
enum RoomState : uint8_t { ROOM_LOBBY = 1, ROOM_STARTED };
enum MemberFlags : uint8_t { MEMBER_PRESENT = 1 };

enum ErrorCode : uint8_t {
    ERR_BAD_VERSION = 1, // protocol version differs: update the game
    ERR_NO_SUCH_ROOM,    // code unknown or expired
    ERR_ROOM_FULL,
    ERR_ROOM_STARTED,    // host already pressed start
    ERR_INCOMPATIBLE,    // build or disc fingerprint differs from the room's
    ERR_BUSY,            // server tables full, try later
    ERR_LIMIT,           // too many members from this IP, or too many wrong codes: wait a minute
    ERR_ROOM_CLOSED,     // host left / timed out, or lobby expired
    ERR_NOT_MEMBER,      // you are not (or no longer) in that room
    ERR_NOT_HOST,        // START from a non-host
    ERR_NEED_PLAYERS,    // START with fewer than 2 members
    ERR_LOBBY_EXPIRED,   // the lobby never started in time: sent just before ERR_ROOM_CLOSED (older games skip it)
};

#pragma pack(push, 1)
struct Header {
    uint32_t magic;
    uint8_t version;
    uint8_t type;
};
struct Addr4 {
    uint32_t ip;   // network byte order
    uint16_t port; // network byte order
};
struct Ping {      // PING and PONG
    Header h;
    uint64_t token;
};
struct Cookie {
    Header h;
    uint64_t ticket;
    uint64_t cookie;
};
struct Find {
    Header h;
    uint64_t ticket;
    uint64_t cookie;
    uint8_t mode;
    char code[CODE_LEN]; // MODE_JOIN only
    uint64_t build;      // game build fingerprint (must match the room's)
    uint64_t disc;       // disc fingerprint (must match the room's)
    Addr4 lan;           // the game's LAN address; only private ranges are passed on
};
struct Joined {
    Header h;
    uint64_t ticket;
    uint64_t cookie;
    uint32_t room;
    uint8_t slot;
    char code[CODE_LEN];
    uint8_t key[16];   // your member key (MACs)
    uint8_t nonce[16]; // per-room nonce for game-to-game punching
};
struct Error {
    Header h;
    uint64_t ticket;
    uint8_t code;      // ErrorCode
};
struct Heartbeat {
    Header h;
    uint64_t ticket;
    uint64_t cookie;
    uint32_t room;
    uint8_t slot;
    Addr4 lan;
    uint64_t mac;
};
struct MemberReq {     // START, LEAVE, RELAY_BIND
    Header h;
    uint64_t ticket;
    uint64_t cookie;
    uint32_t room;
    uint8_t slot;
    uint64_t mac;
};
struct MemberInfo {
    uint8_t flags;     // MemberFlags
    Addr4 pub;         // as seen by the server (reflected NAT mapping)
    Addr4 lan;         // as reported by the member (0 if none / not private)
};
struct Room {
    Header h;
    uint64_t ticket;
    uint64_t cookie;
    uint32_t room;
    uint16_t rev;      // bumps on every change; keep the highest (wraps, compare as int16)
    uint8_t state;     // RoomState
    uint8_t you;       // your slot
    char code[CODE_LEN];
    MemberInfo m[ROOM_SLOTS];
};
struct RelayOk {
    Header h;
    uint64_t ticket;
    uint64_t cookie;
    uint32_t room;
    uint8_t slot;
};
struct RelayData {
    Header h;
    uint32_t room;
    uint8_t from;
    uint8_t to;
    uint32_t seq;
    uint64_t mac;
    // payload follows (0..MAX_RELAY_PAYLOAD bytes)
};
struct List {
    Header h;
    uint64_t ticket;
    uint64_t cookie;
    uint64_t build;
    uint64_t disc;
};
struct ListedRoom {
    char code[CODE_LEN];
    uint8_t players;
};
struct Rooms {
    Header h;
    uint64_t ticket;
    uint64_t cookie;
    uint16_t total;    // listed rooms the game could join (more than count: not all fit)
    uint8_t count;     // entries used in r
    ListedRoom r[LIST_ROOMS];
};
struct Others {        // players waiting in open public rooms (as ROOMS counts them) this game can't join, 255 at most
    Header h;
    uint64_t ticket;
    uint8_t build;     // another game build, the same disc: another version of the game
    uint8_t disc;      // the same build, another disc: another disc image or other custom levels
    uint8_t both;      // build and disc differ: the other region's disc (USA / Europe), or another version
};

// ---------------------------------------------------------------- input referee
// A battle may ask the server to be its input referee. The messages below are the payload of RELAY_DATA sent to, or
// coming from, member REF_MEMBER (so the relay's MAC, replay window and limits apply; a server without a referee
// drops them and the game plays as before). The server owns the frame clock: every tick it takes one input per
// player (the oldest it holds), or repeats that player's last one (REF_REPEAT ticks, then "idle"), and sends the
// decided frames to every player. A game runs a frame only with its decided inputs. The server never looks inside
// an input. All numbers little-endian.
const uint8_t REF_MEMBER = 0xFE;
const int REF_PLAYERS = 6;
const int REF_INPUT = 6;         // bytes of one input
const int REF_IN_MAX = 8;        // inputs in one REF_IN (the newest and the ones before it)
const int REF_FRAMES_MAX = 12;   // decided frames in one REF_FRAME
// A game keeps the decided frames [need, need + REF_CLIENT_HOLD) it is sent and drops the rest (all versions so far).
// Not on the wire: a limit for the server, which sends at most REF_WIN (tbmatch.cpp) frames past a game's need.
const uint32_t REF_CLIENT_HOLD = 64;
const int REF_REPEAT = 15;       // ticks a missing input is replaced by the last one before the player is idle
const uint32_t REF_TICK_US = 16683;
enum RefType : uint8_t { REF_OPEN = 1, REF_OK, REF_IN, REF_FRAME, REF_BYE };
enum RefInFlags : uint8_t { REF_LOADING = 1 };            // the game is in a load: hold the clock
// OUT: you were dropped. VOTE: on a desync this server drops the players outside a strict majority (servers
// before it send 0: then a desync ends the match for everyone, as before)
enum RefFrameFlags : uint8_t { REF_RUNNING = 1, REF_HELD = 2, REF_OUT = 4, REF_FREE = 8, REF_VOTE = 16 };
enum RefOutWhy : uint8_t { // RefFrame.why with REF_OUT (servers before it send 0)
    REF_WHY_UNKNOWN = 0, REF_WHY_LEFT, REF_WHY_NEVER_CAME, REF_WHY_SILENT, REF_WHY_TOO_FAR, REF_WHY_BEHIND,
    REF_WHY_LOADING, REF_WHY_DESYNC
};
struct RefOpen {       // host -> server, before the battle starts; answered by REF_OK
    uint8_t type;
    uint8_t players;   // 2..6
};
struct RefOk {
    uint8_t type;
    uint8_t players;
    uint32_t tick_us;
};
struct RefIn {         // game -> server: once per frame run, and as a keep-alive while it waits or loads
    uint8_t type;
    uint8_t player;    // 0..players-1
    uint8_t count;     // inputs that follow, 0..REF_IN_MAX: counters seq-count+1 .. seq
    uint8_t flags;
    uint32_t seq;      // counter of the newest input (the first one is 1)
    uint32_t need;     // first decided frame this game does not have yet
    uint32_t clock;    // sender's clock in ms, echoed in REF_FRAME
    uint16_t rtt;      // its round trip to the server in ms (0xFFFF = not known)
    uint32_t hash_frame;
    uint64_t hash;     // its state fingerprint at hash_frame (0 = none)
    // count x REF_INPUT bytes follow
};
struct RefDecided {    // one decided frame
    uint8_t gone;      // bit p: player p is out from this frame on (its input bytes are 0)
    uint8_t idle;      // bit p: no input from player p for too long: neutral pad (its input bytes are 0)
    uint8_t in[REF_PLAYERS][REF_INPUT];
};
struct RefFrame {      // server -> game
    uint8_t type;
    uint8_t count;     // decided frames that follow, 0..REF_FRAMES_MAX: frames first .. first+count-1
    uint8_t players;
    uint8_t flags;
    uint8_t queue;     // inputs of the receiver the server still holds
    uint8_t why;       // RefOutWhy, with REF_OUT
    uint16_t hold;     // 0.1 ms between the server getting `echo` and sending this (0xFFFF = too long)
    uint32_t first;
    uint32_t next;     // the server's next frame to decide
    uint32_t echo;     // the newest RefIn.clock from the receiver
    uint16_t rtt[REF_PLAYERS];
    uint32_t hash_frame[REF_PLAYERS];
    uint64_t hash[REF_PLAYERS];
    // count x RefDecided follow
};
#pragma pack(pop)

static_assert(sizeof(Header) == 6, "wire size");
static_assert(sizeof(Ping) == 14, "wire size");
static_assert(sizeof(Cookie) == 22, "wire size");
static_assert(sizeof(Find) == 50, "wire size");
static_assert(sizeof(Joined) == 64, "wire size");
static_assert(sizeof(Error) == 15, "wire size");
static_assert(sizeof(Heartbeat) == 41, "wire size");
static_assert(sizeof(MemberReq) == 35, "wire size");
static_assert(sizeof(Room) == 113, "wire size");
static_assert(sizeof(RelayOk) == 27, "wire size");
static_assert(sizeof(RelayData) == 24, "wire size");
static_assert(sizeof(List) == 38, "wire size");
static_assert(sizeof(Rooms) == 97, "wire size");
static_assert(sizeof(Others) == 17, "wire size");
// ROOM answers HEARTBEAT and goes only to addresses that passed the cookie check
static_assert(sizeof(Joined) <= 3 * sizeof(Find) && sizeof(Room) <= 3 * sizeof(Heartbeat), "amplification");
static_assert(sizeof(Rooms) + sizeof(Others) <= 3 * sizeof(List), "amplification"); // both answer one LIST
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "tbmatch wire structs assume a little-endian host"
#endif

// SipHash-2-4 (64-bit output), written from the reference by Jean-Philippe Aumasson and
// Daniel J. Bernstein (https://github.com/veorq/SipHash, CC0 1.0 public domain dedication).
inline uint64_t sip_rotl(uint64_t x, int b) { return (x << b) | (x >> (64 - b)); }
inline uint64_t sip_load64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v |= (uint64_t)p[i] << (8 * i);
    return v;
}
inline void sip_round(uint64_t& v0, uint64_t& v1, uint64_t& v2, uint64_t& v3) {
    v0 += v1; v1 = sip_rotl(v1, 13); v1 ^= v0; v0 = sip_rotl(v0, 32);
    v2 += v3; v3 = sip_rotl(v3, 16); v3 ^= v2;
    v0 += v3; v3 = sip_rotl(v3, 21); v3 ^= v0;
    v2 += v1; v1 = sip_rotl(v1, 17); v1 ^= v2; v2 = sip_rotl(v2, 32);
}
inline uint64_t siphash24(const uint8_t key[16], const void* data, size_t len) {
    const uint8_t* in = (const uint8_t*)data;
    uint64_t k0 = sip_load64(key), k1 = sip_load64(key + 8);
    uint64_t v0 = 0x736f6d6570736575ULL ^ k0, v1 = 0x646f72616e646f6dULL ^ k1;
    uint64_t v2 = 0x6c7967656e657261ULL ^ k0, v3 = 0x7465646279746573ULL ^ k1;
    size_t end = len - (len % 8);
    for (size_t i = 0; i < end; i += 8) {
        uint64_t m = sip_load64(in + i);
        v3 ^= m;
        sip_round(v0, v1, v2, v3);
        sip_round(v0, v1, v2, v3);
        v0 ^= m;
    }
    uint64_t b = (uint64_t)len << 56;
    for (size_t i = 0; i < len % 8; i++) b |= (uint64_t)in[end + i] << (8 * i);
    v3 ^= b;
    sip_round(v0, v1, v2, v3);
    sip_round(v0, v1, v2, v3);
    v0 ^= b;
    v2 ^= 0xff;
    for (int i = 0; i < 4; i++) sip_round(v0, v1, v2, v3);
    return v0 ^ v1 ^ v2 ^ v3;
}

// MAC of a packet: zeroes the 8-byte mac field at mac_off IN PLACE, then hashes the whole packet.
// Sender: m = packet_mac(key, buf, n, off); memcpy(buf + off, &m, 8).
// Receiver: save the field, compute, compare with mac_equal().
inline uint64_t packet_mac(const uint8_t key[16], void* pkt, size_t n, size_t mac_off) {
    memset((uint8_t*)pkt + mac_off, 0, 8);
    return siphash24(key, pkt, n);
}
inline bool mac_equal(uint64_t a, uint64_t b) { // constant time
    uint64_t d = a ^ b;
    d |= d >> 32;
    d |= d >> 16;
    d |= d >> 8;
    return (d & 0xff) == 0;
}

} // namespace tbm
