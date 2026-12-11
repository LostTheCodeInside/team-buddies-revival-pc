// netplay.cpp - online play for 2-6 players: delay-based lockstep over UDP, peer to peer (every machine sends
// its input to every other one).
//
// The emulation is deterministic (same disc + same inputs = same RAM, see the status log's "ram"
// fingerprint), so every machine runs the whole game and only exchanges pad input. Every frame each
// one schedules its local pad state `delay` frames ahead, sends the recent ones (redundantly, so a
// lost packet costs nothing), and does not run frame N until it has every other player's input for N.
//
// Session: TeamBuddies.exe --host [port]   or   --join <address>[:port]   (optional --delay N)
//   1. client -> HELLO (protocol, build, disc fingerprint, its LAN address); the host checks it, gives it the
//      next free player number (2-6) and answers WELCOME with the settings that change emulation (CPU speed,
//      widescreen hack). The client measures the ping.
//   2. host -> its memory cards (a client uses them in memory only, its own cards stay untouched)
//   3. lobby: the host keeps sending every client the player list with addresses (as the host sees them, and
//      each one's LAN address); the clients punch holes to each other (PUNCH both ways at once). A client
//      sends READY with its pings and which players it reaches both ways.
//   4. the host presses Start (2-6 players): START with the input delay, the number of players, the multitap
//      (3-4 players: all pads in port 1, as the game wants for 4 humans; 5-6: g_six, six.cpp) and the pairs of clients that could not
//      reach each other: their input goes through the host, which forwards it. Everyone boots at frame 0.
//   Every 120 frames each machine adds a RAM fingerprint to its input; any mismatch, a player leaving or going
//   silent ends the session for everyone, and every game continues offline.
//   Every machine asks its router for a UDP port forward for its own port (UPnP, PCP or NAT-PMP, port_forward.cpp)
//   in the background, and renews it while it lasts.
// Matchmaking: --quick (Quick Match), --room [port] (host with a room code), --listed [port] (one the room list
// shows), --code CODE (join one) first ask the
// server in match_server (server/tbmatch, protocol in server/tbmatch_proto.h; --server overrides it) for a room. Its
// member 0 then hosts as above and the others join it; the server passes on the packets of players who cannot
// reach each other directly (see "matchmaking server" below).
// The waiting room: steps 1-3 run on a thread of their own while the game keeps running (the ONLINE screen of the
// main menu shows s_lobby, see online_menu.cpp); that thread owns the socket until it ends. When the host starts,
// every machine restarts the emulated console in place (soft reset, main.cpp) and netplay_machine_reset() puts the
// session's settings, cards and first inputs in, so every game begins at power-on. Leaving restarts it the same
// way with this machine's own cards and settings.
// Windows: Winsock; elsewhere POSIX sockets. The F9 dialog and message boxes:
// netplay_ui.cpp (Windows), sdl/netplay_ui_sdl.cpp (the SDL build).
// Test harness: TB_NET_START=n (host starts once n players are ready; hidden runs: 2), TB_NET_BLOCK=2-3[,2-4] (those clients
// never reach each other directly: relayed), TB_NET_LOSS=percent, TB_NET_DESYNC=frame, TB_NET_RELAY=1 (matchmaking:
// this client reaches the host only through the server's relay).
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#include <windows.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
typedef int SOCKET;
const SOCKET INVALID_SOCKET = -1;
#define closesocket close
#endif
#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstddef>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <deque>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include "psx.h"
#include "tbmap.h"
#include "region.h"
#include "platform_common.h"
#include "../server/tbmatch_proto.h"

extern bool g_gpu_widescreen_hack; // gte.cpp
extern u64 g_dbg_frames;           // sched.cpp
void np_message(const char* text, bool warning); // a message box (any thread)
void cards_open_own();                           // main.cpp: this machine's own memory cards
std::string port_forward(int port, bool add, const std::string& local_ip, int* renew_s, int owner,
                         const std::function<bool()>& wanted); // port_forward.cpp

namespace {

const u32 MAGIC = 0x504E4254; // "TBNP"
// 16: the match server as input referee (ref_sync)
// 17: Battle Hill's map variant redrawn, and with 3 or 4 players too (six.cpp: variant)
// 18: computer teams online: the host's SQUARE in TEAM SELECT, and a player who left (online_menu.cpp: Flow::cpu)
// 19: European disc: a session's games skip the language screen with English (rt_language; region_pal.inc: LNG), and
//     every battle, toy and option is open there too (online_menu.cpp: flow_open's words on that build)
// 20: the battle picked in the launcher comes with START (Start.battle) and BATTLE SELECT and TEAM SELECT go by
//     themselves (online_menu.cpp: the flow with netplay_battle)
// 21: every player's nickname: HELLO brings it to the host, LOBBY to everyone (the player list, netplay_players)
// 22: the host's rules for the match come with START (Start.rules: the radar, the others' health and buddies in the
//     player list; netplay_rules)
// 23: the disc's levels and the custom levels (.tbmap) are in the disc check (the online fingerprint), and the host
//     sends its custom level to the players that lack it (Lobby.pack, Ready.pack, P_PACKNEED / P_PACK)
// 24: the drive reads plain data sectors 8 times as fast, so loads end on other frames (cdrom.cpp)
// 25: the waiting room's Lobby carries the host's battle so far (Lobby.battle), for the other players' launchers
// 26: typed chat (P_CHAT) in the waiting room and the session, passed on by the host like the quick chat
// 27: no START reaches the game in a battle: its pause stopped everyone (online_pause.cpp)
// 28: a custom level's own crate zone settings ("zones", cdrom.cpp zones_levels) change when and how many crates fall
// 29: a pick in the build boxes travels in a player's input as all four directions and a command (build_hud.cpp)
const u16 PROTO = 29; // 4: the frames of a load take no input (netplay_sync);
                      // 5: views 3 and 4 take no time (online_view.cpp);
                      // 6: up to six players (six.cpp); 7: the teams' bases drawn for every battle (six.cpp: bases_online)
                      // 8: 5 or 6 players: more land on Chocks Wahay! (six.cpp: six_more_land)
                      // 9: 5 or 6 players: the emulated CPU gets more time per vblank (SIX_CPI)
                      // 10: 5 or 6 players: Death Match maps 1-6 as their map variants (six.cpp: variant)
                      // 11: the host's analog_stick for every player (Welcome: analog; sio.cpp)
                      // 12: 3 or 4 players: Battle Hill's Death Match, with bases for teams 3 and 4 (six.cpp: s_hill)
                      // 13: Four Fords' tunnels (level_gen.cpp: tunnels, PLD block 10 of the generated level)
                      // 14: Four Fords' new layout (fourfords.inc: a whole map, level_gen.cpp: read_design "map:")
                      // 15: a 48th map, Death Match with 2-6 players (cdrom.cpp: map48.inc, BATTLE SELECT file 47;
                      //     six.cpp MAPS: its bases 5 and 6)
                      // 22 (21 is the launcher's waiting room): main RAM 16 MB, the heap above 2 MB (rec.h, bios.cpp);
                      //     custom levels (cdrom.cpp: maps/*.tbmap); the disc's levels in its fingerprint (cd_dat_hash);
                      //     the host's custom level goes to every player before the start (Lobby / Ready / Start .pack,
                      //     P_PACKNEED, P_PACK), the session sees that one alone (cd_session_pack)
                      // 23: the game's loads read 8 times as fast (cdrom.cpp: FAST_READ): their frames are fewer
const double SIX_CPI = 1.0; // 5-6 players: the session's CPU, cycles per instruction (the console: 2; 1.5 can hang a load)
const int DEFAULT_PORT = 7845;
const int MAX_PLAYERS = 6;   // 5 and 6: g_six, a second multitap in port 2 (six.cpp, sio.cpp)
const int CARD_BYTES = 128 * 1024, CHUNK = 1024, CHUNKS = 2 * CARD_BYTES / CHUNK;
const int RING = 1024;          // input history per player (frames)
const int HASH_EVERY = 120;     // frames between RAM fingerprints
const u32 PEER_TIMEOUT = 10000;
const u32 DROP_STALL = 60000;   // a player is out: how long the others may take to agree on its last frame
const int IN_MAX = 32;          // inputs a packet carries (more than two players can ever be apart: 2 * delay + 2)
const int MAX_DELAY = (IN_MAX - 2) / 2; // so the input delay stays in what a packet carries
const u32 DIRECT_WAIT = 3000;   // after Start: how long the host waits for clients to reach each other
const u32 DEAF_WAIT = 500;      // the host: how long it gathers the players' word on whom they do not hear (deaf_decide;
                                // up to twice that on a tie; a session through the server does not wait: nobody is out)
const u32 RELAY_AFTER = 2500;   // matchmaking: how long a player tries the host directly before also trying the relay
const u32 FIND_WAIT = 8000;     // matchmaking: how long the server may take to put this machine in a room
const u16 NO_RTT = 0xFFFF;

enum : u8 { P_HELLO = 1, P_WELCOME, P_REJECT, P_CARD, P_NEED, P_READY, P_START, P_INPUT, P_BYE, P_LOBBY, P_PUNCH,
            P_EMOTE, P_PING, P_PACKNEED, P_PACK, P_CHAT };

#pragma pack(push, 1)
struct NetInput { u16 buttons; u8 lx, ly, rx, ry; };
struct NetAddr { u32 ip; u16 port; };   // network byte order
struct Hdr { u32 magic; u8 type; };
// name: the player's nickname (settings_nickname, zero-filled; empty = none chosen)
const int NAME_BYTES = NICKNAME_MAX + 1;
struct Hello { Hdr h; u16 proto; u64 build, disc; u32 t; u32 id; NetAddr lan; char name[NAME_BYTES]; };
struct Welcome { Hdr h; u16 proto; u8 widescreen; double cpi; u32 t_echo; u8 slot; u8 analog; };
struct Reject { Hdr h; char reason[120]; };
struct CardChunk { Hdr h; u16 index; u8 data[CHUNK]; };
struct Need { Hdr h; u8 bits[CHUNKS / 8]; };
// delay: the client's --delay (0 = automatic); direct: bit j = player j answered its punches;
// rtt: best round trips in ms to the host and to each player (NO_RTT = none). rev in all three: the room's revision
// (up by one whenever a player comes, goes or moves up): the host counts a READY, and a client takes START, only
// for the room as it is now
// pack: the host's custom level (Lobby) that this client has, 0 none
struct Ready { Hdr h; u8 delay, direct; u16 rtt_host; u16 rtt[MAX_PLAYERS]; u16 rev; u64 pack; };
struct LobbyEntry { u32 id; NetAddr pub, lan; };
// p[0] is the host; name[k]: player k's nickname, as in its HELLO
// battle: the battle the host has picked in the launcher so far (as Start.battle), for the others' launchers
// pack: the custom level the host starts with (its .tbmap's hash, cdrom.cpp), 0 none; pack_bytes: its file's size
struct Lobby { Hdr h; u8 you, count; LobbyEntry p[MAX_PLAYERS]; u16 rev; char name[MAX_PLAYERS][NAME_BYTES]; u64 pack; u32 pack_bytes;
             u8 battle[5]; };
// a client asks for the chunks of the host's custom level it lacks: first, and bit i = chunk first + i
struct PackNeed { Hdr h; u64 pack; u32 first; u8 bits[32]; };
struct PackChunk { Hdr h; u64 pack; u32 index; u16 len; u8 data[CHUNK]; };
// relay[a]: bit b = players a and b reach each other only through the host
// ref: the match server decides the inputs (ref_sync), the delay is not used
// battle: the battle the host picked in the launcher (BattleSetup: on, type, map, limit, toys)
// rules: the host's MatchRules (radar | stats << 2)
// pack: the custom level the battle is on (every machine has it by then), 0 none
struct Start { Hdr h; u8 delay, players, multitap, you; u8 relay[MAX_PLAYERS]; u16 rev; u8 ref; u8 battle[5]; u8 rules; u64 pack; };
// t: sender's clock (0 in an answer), t_echo: the t this answers; heard: the sender gets the receiver's punches
struct Punch { Hdr h; u32 id; u8 slot, heard; u32 t, t_echo; };
// kind: why the sender is gone (the waiting room's byes are a bare Hdr: read as BYE_LEFT)
enum : u8 { BYE_LEFT = 0, BYE_LOST, BYE_FATAL }; // it left / its connection is gone / the session cannot go on for anyone
// the session's end when player 1 left in a battle (with a referee) and the battle was played on to its end
const char* const HOST_PLAYED_OUT = "the host left: the battle was played to the end";
struct Bye { Hdr h; char reason[96]; u8 kind; };
// quick chat: player (0 = the host) says EMOTES[what - 1]; clients send theirs to the host, which passes it on
struct Emote { Hdr h; u8 player, what; };
// typed chat (the launcher's waiting room): player says text (printable ASCII, zero-filled); passed on as an Emote
const int CHAT_BYTES = 81;
struct Chat { Hdr h; u8 player; char text[CHAT_BYTES]; };
// the ping chip's echo, about once a second (display only; a build that does not know it skips it). from: who
// asks or answers, to: for whom (the host passes it on for a pair that only reaches each other through it);
// t: the asker's clock (0 in an answer), t_echo: the t this answers
struct Ping { Hdr h; u8 from, to; u32 t, t_echo; };
// A player that leaves or loses its connection is dropped and the others play on; the host decides. Bits are players.
//   the host:  drop = out of the session, left = of those: said goodbye (the rest lost the connection),
//              gone = of those: last frame settled, from[k] = the first frame player k has no input of its own
//              (neutral pads from there)
//   a client:  drop = the drops it knows of, from[k] = how far it has dropped player k's inputs,
//              deaf = players it reaches directly and has not heard for PEER_TIMEOUT
// slot is whose inputs these are: the sender's own, or a dropped player's passed on (client -> host until the last
// frame is settled, then host -> clients that lack some)
struct InputPkt {
    Hdr h;
    u8 slot, count;
    u32 first;              // frame of in[0]
    u32 hash_frame;         // latest RAM fingerprint (0 = none yet)
    u64 hash;
    u8 drop, gone, left, deaf;
    u32 from[MAX_PLAYERS];
    u8 hand[MAX_PLAYERS];   // frames of each player's input the sender has in hand (see s_hand)
    NetInput in[IN_MAX];
};
#pragma pack(pop)

SOCKET s_sock = INVALID_SOCKET;
#ifdef _WIN32
WSAEVENT s_evt = WSA_INVALID_EVENT;   // signalled when a datagram arrives
#endif
bool s_active = false;
int s_slot = 0, s_players = 2, s_delay = 3;
u8 s_relay[MAX_PLAYERS];             // row a, bit b: players a and b are relayed through the host
sockaddr_in s_to[MAX_PLAYERS];      // where each player's packets go (the host's for player 1)
bool s_has_to[MAX_PLAYERS];
sockaddr_in s_alt[MAX_PLAYERS][2];  // a client: another client's public and LAN address (it may send from either)
u32 s_frame = 0;
NetInput s_in[MAX_PLAYERS][RING];
u32 s_in_frame[MAX_PLAYERS][RING];
u32 s_local_upto = 0;          // highest frame with local input scheduled
u32 s_rx_upto[MAX_PLAYERS];    // the same of player j, as its newest packet said (whoever passed it on)
u32 s_sent_at = 0;             // when this machine's inputs last went out
const u32 LOAD_HOLD_MS = 500;  // referee: a load of a machine that is behind holds the clock only after this
const u32 LOAD_SEND_MS = 16;   // a load's frames go by unpaced: its packets at about the pace of normal play
u64 s_my_hash[64]; u32 s_my_hash_frame[64];
u32 s_peer_hash_frame[MAX_PLAYERS]; u64 s_peer_hash[MAX_PLAYERS];
u32 s_last_hash_frame = 0;
u32 s_last_rx[MAX_PLAYERS];
// the ping chip (display only, never the game's state): the last round trips to each player, when this machine
// last waited long for a player's input (the chip's stall mark), and what the chip reads (any thread)
const u32 PING_EVERY = 1000, STALL_SHOWN = 1500;
const u64 STALL_WAIT_US = 100000;
const int PING_KEPT = 5;
const u32 PING_SILENT = 5; // asked this often without one answer: a build without the ping, off the chip
u16 s_ping_hist[MAX_PLAYERS][PING_KEPT];
u32 s_ping_n[MAX_PLAYERS], s_ping_at = 0, s_stall_at[MAX_PLAYERS], s_ping_asked[MAX_PLAYERS];
std::mutex s_ping_mtx;
PingInfo s_ping_info;
// the player list (display only): the nicknames as the waiting room had them when the session began, and the
// players out of it (as ping_publish last saw them). Guarded by s_ping_mtx
char s_names[MAX_PLAYERS][NAME_BYTES];
u8 s_out_info = 0;
// log_level 2, since the last speed line: the time this machine waited for each player's input, the longest wait,
// and how many frames of each player's input were already here when a frame began (0 = this machine is ahead)
u64 s_stat_wait_us[MAX_PLAYERS], s_stat_wait_max_us;
u32 s_stat_ahead[MAX_PLAYERS], s_stat_frames;
// Keeping the machines level. The one that reaches a frame first has nothing in hand when a packet comes late, and
// waits; the one behind it never does. Each tells the others how many frames of their input it has in hand at the
// start of a frame (InputPkt::hand, a byte per player: eighths of a frame + 1, 0 = not told: an older build). A
// machine that has over a frame less of a player's input than that player has of its own is ahead of that player: it
// holds its frames back a little until they are level. Only the machine ahead moves, so two never slow each other.
const int LEVEL_GAP = 8;        // eighths of a frame it may be ahead by
const int LEVEL_STEP_US = 250;  // a frame held back is this much longer (1.5 %)
u32 s_hand[MAX_PLAYERS];        // frames of player j's input in hand: eighths x 256, smoothed over about half a second
u8 s_peer_hand[MAX_PLAYERS];    // frames of this machine's input player j has in hand, as in the packet (0 = not told)
bool s_hand_set = false;
u64 s_stat_held_us;
// log_level 2, the link line (log_link), since the last speed line: the packets that brought new frames of player j's
// input, as they were read here (last: when the newest came; gaps: the packets after one, the time from that one)
struct Arrivals { u64 last_us; u32 gaps, frames; u64 gap_sum, gap_sq, gap_max; };
Arrivals s_arr[MAX_PLAYERS];
u64 s_stat_t0_us;   // when the window began (0: not yet in this session)
u64 s_in_at[MAX_PLAYERS][RING];   // when each frame of each player's input was stored here (now_us)
// the spare: how long before a frame began here each player's input for it was here (us; below 0: it was waited for)
long long s_spare_sum[MAX_PLAYERS], s_spare_min[MAX_PLAYERS];
u32 s_spare_n[MAX_PLAYERS];
// dropped players (see InputPkt): bits as in the packet
u8 s_drop = 0, s_gone = 0, s_left = 0;
u8 s_deaf = 0;                 // a client: what it tells the host this frame
u8 s_deaf_told = 0;            // ... what its packets said so far (the log notes each change)
u8 s_gone_now = 0;             // players whose pads were neutral in the frame just stepped (the same on every machine)
u32 s_from[MAX_PLAYERS];
// the host: [c] bit k = client c knows player k is dropped; s_report[c][k] = how far c has k's inputs
u8 s_ack[MAX_PLAYERS];
u32 s_report[MAX_PLAYERS][MAX_PLAYERS];
u8 s_deaf_rep[MAX_PLAYERS];     // the host: what each client said about the players it does not hear (all of it since
u32 s_deaf_at = 0;              // ... the first of it came, at this time; 0: nothing to decide)
bool s_deaf_held = false;       // ... a tie keeps it gathering (logged once)
u32 s_drop_at[MAX_PLAYERS], s_bye_at[MAX_PLAYERS]; // when it was dropped; when it was last told so
double s_saved_cpi; bool s_saved_widescreen, s_saved_multitap, s_saved_analog;
std::atomic<bool> s_upnp_done{false};
std::mutex s_upnp_mx;          // s_upnp_info, s_upnp_gen and s_upnp_port: the UPnP thread writes, the main thread reads
std::condition_variable& s_upnp_cv = *new std::condition_variable; // wakes a waiting renewal (never destroyed: the
                               // thread may still wait in it when the game exits)
std::string s_upnp_info;
int s_upnp_gen = 0;            // one per upnp_start
int s_upnp_port = 0;           // the port this machine asked its router to forward (0 = none)

// the waiting room (see the top): the lobby thread writes s_lobby and s_title, the game thread reads copies
std::mutex s_lobby_mtx;
LobbyInfo s_lobby;             // guarded by s_lobby_mtx
std::string s_title;           // guarded: the window title the lobby wants (the game thread sets it)
std::string s_title_shown;     // game thread
std::thread s_worker;
std::atomic<bool> s_cancel{false}, s_start_req{false}, s_worker_done{false};
std::atomic<int> s_emote_req{0}; // quick chat this machine's player asked for (1..EMOTE_COUNT), not sent yet
std::mutex s_chat_mtx;
std::deque<std::string> s_chat_req;  // typed chat this machine's player asked for, not sent yet (s_chat_mtx)
std::deque<std::string> s_chat_feed; // what was said, for the launcher: "PLAYER KIND HEX" (s_chat_mtx; netplay_chat_take)
bool s_worker_ok = false;      // written by the lobby thread before s_worker_done
thread_local bool t_lobby = false; // this is the lobby thread
u64 s_disc = 0;                // the disc's executable, fingerprinted
bool s_listed = false;         // --listed: the room is one the server's room list shows (FIND mode PUBLIC)
// the host: what its players get, as it was when the lobby began (the game may write its cards meanwhile)
double s_snap_cpi = 2.0;
bool s_snap_widescreen = false;
bool s_snap_analog = true;
std::vector<u8> s_snap_card[2];
// the session's settings (the host's) and, on a client, the host's memory cards: put in by the soft reset
struct SessionSettings { double cpi; bool widescreen, multitap, analog; } s_session = {2.0, false, false, true};
std::vector<u8> s_rx_cards;
bool s_pending_start = false;   // the lobby is done: the next soft reset begins the session
// the session's first frames, power-on to BATTLE SELECT: every machine runs them by itself as fast as it can, unseen
// (the window keeps the waiting room's picture), with pads made up the same way everywhere; the lockstep begins there
bool s_warp = false;
const u32 WARP_CAP = 5400;      // frames; BATTLE SELECT not reached by then: the lockstep begins where the game is
bool s_pending_offline = false; // the player left: the next soft reset gives this machine its own cards and settings
bool s_party_over = false;      // the session ended in BATTLE SELECT or TEAM SELECT: leave at the next netplay_sync
// --exit-after-session (the launcher's ONLINE page starts the game so): leaving the waiting room or the session closes
// the game instead of restarting it offline, and the launcher shows again
static bool s_exit_after = false;
static BattleSetup s_battle_pick; // the host's choice from the launcher, for START (s_pick_mtx: game and lobby thread)
static BattleSetup s_room_battle; // a client: the host's choice as its Lobby said (s_pick_mtx)
static std::mutex s_pick_mtx;
static BattleSetup s_battle;      // the session's
static MatchRules s_rules_pick;   // the host's rules (the launcher's waiting room), for START
static bool s_rules_picked;       // the launcher sent them (else the referee is the ini's online_referee)
static MatchRules s_rules;        // the session's
static u64 s_session_pack;        // the session's custom level (Start.pack), 0 none
static std::vector<u8> s_rx_pack; // a client: that level's file as it came from the host (empty: it had it)
static u32 s_exit_at = 0; // a session that ended mid-game: the game closes at this now_ms() (0: not due)
int s_ghosts = 0;               // a session that ended in mid-match: the pads of players 2 to this stay plugged in (keep_ghosts)
bool s_settings_applied = false; // s_saved_* hold this machine's own settings
bool s_foreign_cards = false;   // the cards in use are not this machine's own (they are never written back)

template <class F> void publish(F f) { std::lock_guard<std::mutex> lk(s_lobby_mtx); f(s_lobby); }

// a nickname from a packet (anything a player sends is cleaned again here) or the settings, zero-filled
void name_put(char (&to)[NAME_BYTES], const char* from, size_t most) {
    const std::string n = settings_nickname(std::string(from, strnlen(from, most)));
    memset(to, 0, sizeof to);
    memcpy(to, n.data(), (std::min)(n.size(), sizeof to - 1)); // (std::min): windows.h defines a min macro
}
void name_put(char (&to)[NAME_BYTES], const std::string& from) { name_put(to, from.c_str(), from.size()); }
// the player list's nicknames: players 0..count-1 (the rest cleared; names = nullptr: all cleared)
void names_publish(const char (*names)[NAME_BYTES], int count) {
    std::lock_guard<std::mutex> lock(s_ping_mtx);
    memset(s_names, 0, sizeof s_names);
    for (int k = 0; names && k < count && k < MAX_PLAYERS; k++) memcpy(s_names[k], names[k], NAME_BYTES);
    publish([&](LobbyInfo& L) { for (int k = 0; k < MAX_PLAYERS; k++) L.name[k] = s_names[k]; });
}

// microseconds from a fixed moment (the link line's gaps)
u64 now_us() { return (u64)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// milliseconds, wrapping (differences of two readings are what count)
u32 now_ms() {
#ifdef _WIN32
    return (u32)(now_us() / 1000); // QueryPerformanceCounter (steady_clock): GetTickCount moves in 10-16 ms steps
#else
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (u32)((u64)t.tv_sec * 1000 + (u64)t.tv_nsec / 1000000);
#endif
}

u64 fnv(const void* p, size_t n, u64 h = 1469598103934665603ull) {
    const u8* b = (const u8*)p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}
u64 build_id() {
    u64 h = fnv(&PROTO, sizeof PROTO);
    for (int i = 0; i < g_rec_func_count; i += 7) h = fnv(&g_rec_funcs[i].addr, 4, h);
    return fnv(&g_rec_func_count, sizeof g_rec_func_count, h);
}
u64 ram_hash() {
    u64 h = 1469598103934665603ull;
    for (u32 i = 0; i < RAM_BYTES; i += 8) { u64 w; memcpy(&w, g_ram + i, 8); h = (h ^ w) * 1099511628211ull; }
    return h;
}

bool relayed(int a, int b) { return (s_relay[a] >> b) & 1; }

// TB_NET_BLOCK="2-3,2-4": these pairs of players (1-based) never reach each other directly (test harness)
bool blocked(int a, int b) {
    static u8 mask[MAX_PLAYERS];
    static bool read = false;
    if (!read) {
        read = true;
        const char hi = (char)('0' + MAX_PLAYERS);
        if (const char* e = getenv("TB_NET_BLOCK"))
            for (const char* p = e; *p; p++)
                if (p[0] >= '1' && p[0] <= hi && p[1] == '-' && p[2] >= '1' && p[2] <= hi) {
                    int x = p[0] - '1', y = p[2] - '1';
                    mask[x] |= (u8)(1 << y);
                    mask[y] |= (u8)(1 << x);
                    p += 2;
                }
    }
    return (mask[a] >> b) & 1;
}

template <class T> void init_hdr(T& p, u8 type) { memset(&p, 0, sizeof p); p.h.magic = MAGIC; p.h.type = type; }

// Quick chat: a few fixed messages, a chip on every machine of the room or the session. It is not part of the
// inputs and the game never sees it, so it cannot put anyone out of step; a copy without it ignores P_EMOTE.
const char* const EMOTES[] = {"GG", "WAIT", "GO", "THANKS"};
const int EMOTE_COUNT = 4;
const u32 EMOTE_GAP = 1000;     // ms: one of a player's a second, more are dropped
u32 s_emote_at[MAX_PLAYERS];    // when each player's last one was shown (the lobby's thread, then the game's)

// what was said, for the launcher's waiting room (kind 0 typed, 1 quick chat)
void chat_feed(int player, int kind, const char* text) {
    char line[16 + 2 * CHAT_BYTES];
    int n = snprintf(line, sizeof line, "%d %d ", player, kind);
    for (const char* c = text; *c && n + 3 < (int)sizeof line; c++) n += snprintf(line + n, sizeof line - n, "%02x", (u8)*c);
    std::lock_guard<std::mutex> lk(s_chat_mtx);
    s_chat_feed.push_back(line);
    while (s_chat_feed.size() > 32) s_chat_feed.pop_front();
}
// shows player's message; false: not one of ours, or that player's last one was too recent
bool emote_show(int player, int what) {
    if (player < 0 || player >= MAX_PLAYERS || what < 1 || what > EMOTE_COUNT) return false;
    const u32 now = now_ms();
    if (s_emote_at[player] && now - s_emote_at[player] < EMOTE_GAP) return false;
    s_emote_at[player] = now ? now : 1;
    char t[32];
    snprintf(t, sizeof t, "PLAYER %d: %s", player + 1, EMOTES[what - 1]);
    notice_show(t, 3);
    plog("netplay: quick chat %s\n", t);
    chat_feed(player, 1, EMOTES[what - 1]);
    return true;
}

// Typed chat: a line of up to CHAT_BYTES - 1 printable ASCII characters (the game's font), from the launcher's waiting
// room. Like the quick chat it is not part of the inputs. This machine sends its player's lines at least CHAT_GAP apart
// (more wait their turn, chat_next); the host passes a player's on if they are CHAT_RELAY_GAP apart as they arrive (a
// guard against floods that network jitter cannot trip); a line the host passed on is always shown.
const u32 CHAT_GAP = 400, CHAT_RELAY_GAP = 100;
u32 s_chat_at[MAX_PLAYERS];
std::string chat_clean(const char* from, size_t most) {
    std::string s;
    for (size_t i = 0; i < most && from[i] && s.size() < CHAT_BYTES - 1; i++)
        if (from[i] >= ' ' && from[i] <= '~') s += from[i];
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}
bool chat_show(int player, const std::string& text, u32 gap) {
    if (player < 0 || player >= MAX_PLAYERS || text.empty()) return false;
    const u32 now = now_ms();
    if (gap && s_chat_at[player] && now - s_chat_at[player] < gap) return false;
    s_chat_at[player] = now ? now : 1;
    std::string who;
    { std::lock_guard<std::mutex> lk(s_ping_mtx); who = s_names[player]; }
    if (who.empty()) who = "PLAYER " + std::to_string(player + 1);
    const std::string t = who + ": " + text;
    notice_show(t.c_str(), 6);
    plog("netplay: chat %s\n", t.c_str());
    chat_feed(player, 0, text.c_str());
    return true;
}
Chat chat_pkt(int player, const std::string& text) {
    Chat c;
    init_hdr(c, P_CHAT);
    c.player = (u8)player;
    memcpy(c.text, text.data(), (std::min)(text.size(), sizeof c.text - 1));
    return c;
}
// this machine's next typed line, once player me may speak again (CHAT_GAP); the rest wait in s_chat_req. false: none due
bool chat_next(int me, std::string& line) {
    if (me < 0 || me >= MAX_PLAYERS) return false;
    const u32 now = now_ms();
    if (s_chat_at[me] && now - s_chat_at[me] < CHAT_GAP) return false;
    std::lock_guard<std::mutex> lk(s_chat_mtx);
    if (s_chat_req.empty()) return false;
    line = s_chat_req.front();
    s_chat_req.pop_front();
    return true;
}
Emote emote_pkt(int player, int what) {
    Emote e;
    init_hdr(e, P_EMOTE);
    e.player = (u8)player;
    e.what = (u8)what;
    return e;
}
// TB_NET_LOSS=percent drops outgoing datagrams (test harness: packet loss)
int loss_percent() { static int v = getenv("TB_NET_LOSS") ? atoi(getenv("TB_NET_LOSS")) : 0; return v; }
bool same_addr(const sockaddr_in& a, const sockaddr_in& b) { return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port; }
NetAddr to_net(const sockaddr_in& a) { return {a.sin_addr.s_addr, a.sin_port}; }
sockaddr_in from_net(const NetAddr& a) {
    sockaddr_in s = {};
    s.sin_family = AF_INET;
    s.sin_addr.s_addr = a.ip;
    s.sin_port = a.port;
    return s;
}
sockaddr_in from_addr4(const tbm::Addr4& a) { return from_net({a.ip, a.port}); }

// ---------------------------------------------------------------- matchmaking server
// The server (tbmatch) only brings the players together; the session is the same as with --host / --join, over
// the same socket (the server sees this socket's public address, which is what the others must reach). A player
// whose packets do not get through directly is reached through the server's relay instead: it gets a stand-in
// address (0.0.0.1-6, port 0: its member slot in the room), send_raw wraps what goes there in RELAY_DATA and
// recv_one unwraps what comes back from it, so the rest of this file does not see a difference.
struct Match {
    bool on;               // this session goes through the server
    sockaddr_in server;
    u64 ticket, cookie;
    tbm::Addr4 lan;        // this machine's LAN address (players behind the same router)
    bool joined;           // in a room
    u32 room;
    u8 slot;               // member slot in the room (0 = its host); not the player number
    u8 key[16];            // this member's key for the server's MACs
    char code[tbm::CODE_LEN + 1];
    bool have_info;
    tbm::Room info;        // the room as the server described it last
    u8 error;              // the server's last ErrorCode (0 = none)
    u32 seq;               // RELAY_DATA sent (never reset)
    bool bound;            // the relay knows this socket
    bool relayed;          // in the game: someone is reached through the relay (keep the binding alive)
    bool start;            // the host asks the server to close the room
    bool quick;            // Quick Match (else a room with a code)
    u32 start_at, last_start, last_beat, last_bind;
};
Match s_mm;
std::string s_host_note; // --room without the server: why there is no code

sockaddr_in virt(int slot) {
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl((u32)(1 + slot));
    return a;
}
int virt_slot(const sockaddr_in& a) { // -1: a real address
    const u32 ip = ntohl(a.sin_addr.s_addr);
    if (a.sin_port == 0 && ip == 1u + tbm::REF_MEMBER) return tbm::REF_MEMBER; // the input referee
    return a.sin_port == 0 && ip >= 1 && ip <= (u32)tbm::ROOM_SLOTS ? (int)ip - 1 : -1;
}
bool member_present(int slot) {
    return s_mm.have_info && slot >= 0 && slot < tbm::ROOM_SLOTS && (s_mm.info.m[slot].flags & tbm::MEMBER_PRESENT);
}

std::string addr_str(const sockaddr_in& a) {
    if (virt_slot(a) >= 0) return "the server's relay";
    char b[32];
    inet_ntop(AF_INET, &a.sin_addr, b, sizeof b);
    return std::string(b) + ":" + std::to_string(ntohs(a.sin_port));
}

template <class T> void mm_hdr(T& p, u8 type) {
    memset(&p, 0, sizeof p);
    p.h.magic = tbm::MAGIC;
    p.h.version = tbm::VERSION;
    p.h.type = type;
}
template <class T> void mm_sign(T& p) {
    const u64 m = tbm::packet_mac(s_mm.key, &p, sizeof p, offsetof(T, mac));
    memcpy((u8*)&p + offsetof(T, mac), &m, 8);
}
void mm_raw(const void* p, int n) { sendto(s_sock, (const char*)p, n, 0, (const sockaddr*)&s_mm.server, sizeof s_mm.server); }

void mm_member(u8 type) { // START, LEAVE, RELAY_BIND
    tbm::MemberReq q;
    mm_hdr(q, type);
    q.ticket = s_mm.ticket;
    q.cookie = s_mm.cookie;
    q.room = s_mm.room;
    q.slot = s_mm.slot;
    mm_sign(q);
    mm_raw(&q, sizeof q);
}
void mm_heartbeat() {
    tbm::Heartbeat hb;
    mm_hdr(hb, tbm::T_HEARTBEAT);
    hb.ticket = s_mm.ticket;
    hb.cookie = s_mm.cookie;
    hb.room = s_mm.room;
    hb.slot = s_mm.slot;
    hb.lan = s_mm.lan;
    mm_sign(hb);
    mm_raw(&hb, sizeof hb);
}
void mm_leave() {
    if (s_mm.on && s_mm.joined)
        for (int i = 0; i < 3; i++) mm_member(tbm::T_LEAVE);
    s_mm.joined = false;
}

// to a player reached through the relay
void mm_relay(int to, const void* p, int n) {
    if (!s_mm.joined || n > tbm::MAX_RELAY_PAYLOAD) return;
    u8 b[sizeof(tbm::RelayData) + tbm::MAX_RELAY_PAYLOAD];
    tbm::RelayData d;
    mm_hdr(d, tbm::T_RELAY_DATA);
    d.room = s_mm.room;
    d.from = s_mm.slot;
    d.to = (u8)to;
    d.seq = s_mm.seq++;
    memcpy(b, &d, sizeof d);
    memcpy(b + sizeof d, p, (size_t)n);
    const size_t off = offsetof(tbm::RelayData, mac), len = sizeof d + (size_t)n;
    const u64 m = tbm::packet_mac(s_mm.key, b, len, off);
    memcpy(b + off, &m, 8);
    mm_raw(b, (int)len);
}

// a message from the server (every reply carries the ticket right after the header)
void mm_packet(const u8* buf, int n) {
    tbm::Header h;
    memcpy(&h, buf, sizeof h);
    u64 ticket = 0;
    if (n >= (int)(sizeof h + 8)) memcpy(&ticket, buf + sizeof h, 8);
    if (h.version != tbm::VERSION || ticket != s_mm.ticket) return;
    if (h.type == tbm::T_COOKIE && n == (int)sizeof(tbm::Cookie)) {
        tbm::Cookie c;
        memcpy(&c, buf, sizeof c);
        s_mm.cookie = c.cookie;
        s_mm.last_beat = s_mm.last_bind = s_mm.last_start = now_ms() - 60000; // resend what is due now
    } else if (h.type == tbm::T_JOINED && n == (int)sizeof(tbm::Joined)) {
        tbm::Joined j;
        memcpy(&j, buf, sizeof j);
        if (s_mm.joined && j.room != s_mm.room) return;
        s_mm.cookie = j.cookie;
        s_mm.room = j.room;
        s_mm.slot = j.slot;
        memcpy(s_mm.key, j.key, sizeof s_mm.key);
        memcpy(s_mm.code, j.code, tbm::CODE_LEN);
        s_mm.code[tbm::CODE_LEN] = 0;
        for (int i = 0; i < tbm::CODE_LEN; i++) if (!strchr(tbm::CODE_ALPHABET, s_mm.code[i])) s_mm.code[i] = '?';
        s_mm.joined = true;
    } else if (h.type == tbm::T_ROOM && n == (int)sizeof(tbm::Room)) {
        tbm::Room r;
        memcpy(&r, buf, sizeof r);
        if (!s_mm.joined || r.room != s_mm.room) return;
        if (s_mm.have_info && (s16)(u16)(r.rev - s_mm.info.rev) < 0) return; // older than what we know
        s_mm.cookie = r.cookie;
        s_mm.info = r;
        s_mm.have_info = true;
    } else if (h.type == tbm::T_RELAY_OK && n == (int)sizeof(tbm::RelayOk)) {
        tbm::RelayOk ok;
        memcpy(&ok, buf, sizeof ok);
        if (!s_mm.joined || ok.room != s_mm.room) return;
        s_mm.cookie = ok.cookie;
        s_mm.bound = true;
    } else if (h.type == tbm::T_ERROR && n == (int)sizeof(tbm::Error)) {
        tbm::Error e;
        memcpy(&e, buf, sizeof e);
        if (s_mm.error != tbm::ERR_LOBBY_EXPIRED) s_mm.error = e.code ? e.code : 0xFF; // ROOM_CLOSED follows
        plog("netplay: matchmaking server error %d\n", e.code);
    }
}

// ---------------------------------------------------------------- the server as input referee
// A room made through the match server: the server decides every frame's inputs (tbmatch_proto.h, "input referee").
// This machine sends its pad once per frame it runs and runs a frame only with the decided inputs for it, so a
// player whose packets are late no longer stops the others: the server repeats that player's last input instead.
// The frames of a load take no decided frame (their pads are neutral anyway); the server holds its clock for them.
const u32 REF_HOLD = 64;            // decided frames kept ahead of the one to run
const u32 REF_RTTS = 300;           // ping readings in one half of its window (5 s)
struct RefSession {
    bool on = false;                // this session's inputs come from the referee
    bool out = false, free_clock = false, was_load = false, rush = false, carrying = false;
    bool vote = false;              // the server drops the players outside a strict majority on a desync
    bool host_out = false;          // player 1 is out: the battle goes on to its end, the party menus end it
    bool host_bye = false;          // player 1's goodbye came in a battle (logged once)
    u32 desync_at = 0;              // a fingerprint mismatch seen at (ms): the server's vote is awaited
    u8 out_why = 0;                 // tbm::RefOutWhy the server gave with REF_OUT
    u32 need = 0;                   // the next decided frame to run
    u32 seq = 0;                    // this machine's input counter (the first input is 1)
    u32 held_at = 0, sent_at = 0, heard_at = 0, title_at = 0;
    u32 server_next = 0;            // the server's next frame to decide, as last heard
    u32 load_at = 0;                // when the load this machine is in began (ms)
    u32 hash_seen[MAX_PLAYERS] = {};
    u32 rtt = 0xFFFF;               // round trip to the server, ms: the least of the last 5 to 10 s
    u32 rtt_new = 0xFFFF, rtt_old = 0xFFFF;
    u32 rtt_n = 0;
    u16 rtts[MAX_PLAYERS] = {};     // every player's, as the server passes them on
    u8 queue = 0;                   // inputs of this machine the server still holds
    NetInput hist[tbm::REF_IN_MAX] = {}, carry = {};
    tbm::RefDecided ring[REF_HOLD] = {};
    u32 ring_frame[REF_HOLD] = {};
    u64 wait_us = 0, wait_max_us = 0;
    u32 held_n = 0, rushed = 0, rushed_hand = 0, rushed_due = 0; // rushed_*: which count started a catch-up frame
};
RefSession s_ref;
std::atomic<bool> s_ref_ok{false};  // REF_OK came (the host's question before the start)
bool s_ref_want = false;            // the start said: this session has a referee
static_assert(sizeof(NetInput) == tbm::REF_INPUT, "an input is REF_INPUT bytes");

void ref_reset(bool on) {
    s_ref = RefSession();
    s_ref.on = on;
    memset(s_ref.ring_frame, 0xFF, sizeof s_ref.ring_frame);
    for (u16& r : s_ref.rtts) r = 0xFFFF;
    s_ref.heard_at = now_ms();
}

// a message from the referee (its MAC was checked)
void ref_packet(const u8* p, int n) {
    if (n == (int)sizeof(tbm::RefOk) && p[0] == tbm::REF_OK) { s_ref_ok = true; return; }
    if (!s_ref.on || !s_active || n < (int)sizeof(tbm::RefFrame) || p[0] != tbm::REF_FRAME) return;
    tbm::RefFrame f;
    memcpy(&f, p, sizeof f);
    if (f.count > tbm::REF_FRAMES_MAX || n != (int)(sizeof f + f.count * sizeof(tbm::RefDecided)) ||
        f.players != s_players)
        return;
    const u32 now = now_ms();
    s_ref.heard_at = now;
    s_ref.queue = f.queue;
    s_ref.free_clock = (f.flags & tbm::REF_FREE) != 0;
    s_ref.vote = (f.flags & tbm::REF_VOTE) != 0;
    if (f.flags & tbm::REF_OUT) {
        s_ref.out = true;
        s_ref.out_why = f.why;
    }
    if (f.next - s_ref.server_next < 0x80000000u) s_ref.server_next = f.next;
    if (f.echo && f.hold != 0xFFFF) { // the round trip: without the time the server held the echo
        const u32 gross = now - f.echo, held = f.hold / 10u;
        const u32 rt = gross > held ? gross - held : 0;
        // Packets are read once a frame, so most readings are up to a frame too long, and by how much drifts
        // through a whole frame in about 10 s (this machine's frames against the server's ticks). The least
        // reading of the last 5 to 10 s is the nearest: two halves, the older one dropped in turn.
        if (rt < 5000) {
            if (s_ref.rtt_n++ % REF_RTTS == 0) {
                s_ref.rtt_old = s_ref.rtt_new;
                s_ref.rtt_new = 0xFFFF;
            }
            s_ref.rtt_new = std::min<u32>(s_ref.rtt_new, rt);
            s_ref.rtt = std::min<u32>(s_ref.rtt_new, s_ref.rtt_old);
        }
    }
    for (int j = 0; j < s_players; j++) {
        s_ref.rtts[j] = f.rtt[j];
        const u32 hf = f.hash_frame[j];
        if (j != s_slot && hf && f.hash[j] && hf != s_ref.hash_seen[j]) {
            s_ref.hash_seen[j] = hf;
            s_peer_hash_frame[j] = hf;
            s_peer_hash[j] = f.hash[j];
        }
    }
    for (u32 k = 0; k < f.count; k++) {
        const u32 fr = f.first + k;
        if (fr - s_ref.need >= REF_HOLD) continue; // run already, or too far ahead to keep
        memcpy(&s_ref.ring[fr % REF_HOLD], p + sizeof f + k * sizeof(tbm::RefDecided), sizeof(tbm::RefDecided));
        s_ref.ring_frame[fr % REF_HOLD] = fr;
    }
}

// this machine leaves: the referee marks it out at once (no 10 s of silence first)
void ref_bye() {
    const u8 b[2] = {tbm::REF_BYE, (u8)s_slot};
    for (int i = 0; i < 3; i++) mm_relay(tbm::REF_MEMBER, b, sizeof b);
}

// a datagram from the server: a relayed game packet is unwrapped into buf (from = the sender's stand-in address);
// returns its size, 0 for everything else (handled here)
int mm_unwrap(u8* buf, int n, sockaddr_in& from) {
    tbm::Header h;
    if (n < (int)sizeof h) return 0;
    memcpy(&h, buf, sizeof h);
    if (h.magic != tbm::MAGIC) return 0;
    if (h.type != tbm::T_RELAY_DATA) { mm_packet(buf, n); return 0; }
    if (h.version != tbm::VERSION || !s_mm.joined || n < (int)(sizeof(tbm::RelayData) + sizeof(Hdr))) return 0;
    tbm::RelayData d;
    memcpy(&d, buf, sizeof d);
    if (d.from == tbm::REF_MEMBER) { // the input referee: handled here
        const u64 rmac = d.mac;
        if (d.room == s_mm.room && d.to == s_mm.slot &&
            tbm::mac_equal(rmac, tbm::packet_mac(s_mm.key, buf, (size_t)n, offsetof(tbm::RelayData, mac))))
            ref_packet(buf + sizeof d, n - (int)sizeof d);
        return 0;
    }
    if (d.room != s_mm.room || d.to != s_mm.slot || d.from >= tbm::ROOM_SLOTS || d.from == s_mm.slot) return 0;
    const u64 mac = d.mac; // packed field: copy before the buffer's field is cleared
    if (!tbm::mac_equal(mac, tbm::packet_mac(s_mm.key, buf, (size_t)n, offsetof(tbm::RelayData, mac)))) return 0;
    n -= (int)sizeof d;
    memmove(buf, buf + sizeof d, (size_t)n);
    from = virt(d.from);
    return n;
}

// TB_NET_CUT="3-4@3000" (test harness): from that session frame on these two players (1-based) send each other
// nothing: a direct link that breaks mid-match (TB_NET_BLOCK only keeps one from forming). "3>4@3000": only 3 sends 4
// nothing (a link that fails one way). A list cuts several, "3-2@3000,3-4@3000": player 3 cut from players 2 and 4
// while the host still reaches everyone.
bool cut_to(const sockaddr_in& to) {
    struct Cut { int a, b; u32 at; bool one_way; };
    static Cut cuts[16];
    static int n = 0;
    static bool read = false;
    if (!read) {
        read = true;
        const char hi = (char)('0' + MAX_PLAYERS);
        for (const char* e = getenv("TB_NET_CUT"); e && n < 16;) {
            if (!(e[0] >= '1' && e[0] <= hi && (e[1] == '-' || e[1] == '>') && e[2] >= '1' && e[2] <= hi && e[0] != e[2] &&
                  e[3] == '@')) break;
            char* end = nullptr;
            cuts[n++] = {e[0] - '1', e[2] - '1', (u32)strtoul(e + 4, &end, 10), e[1] == '>'};
            e = *end == ',' ? end + 1 : nullptr;
        }
    }
    if (!s_active) return false;
    for (int i = 0; i < n; i++) {
        const Cut& c = cuts[i];
        if (s_frame < c.at || (s_slot != c.a && (c.one_way || s_slot != c.b))) continue;
        const int peer = s_slot == c.a ? c.b : c.a;
        if (same_addr(to, s_to[peer]) || same_addr(to, s_alt[peer][0]) || same_addr(to, s_alt[peer][1])) return true;
    }
    return false;
}

void send_now(const void* p, int n, const sockaddr_in& to) {
    const int vs = virt_slot(to);
    if (vs >= 0) { mm_relay(vs, p, n); return; }
    sendto(s_sock, (const char*)p, n, 0, (const sockaddr*)&to, sizeof to);
}
// TB_NET_LAG=ms (hidden test runs only): a session's packets leave this machine that much later
struct Lagged { u32 due; sockaddr_in to; std::vector<u8> data; };
std::deque<Lagged> s_lagged;
u32 lag_ms() {
    static const u32 v = hidden_run() && getenv("TB_NET_LAG") ? (u32)atoi(getenv("TB_NET_LAG")) : 0;
    return v;
}
void lag_flush() {
    const u32 now = now_ms();
    while (!s_lagged.empty() && (int)(now - s_lagged.front().due) >= 0) {
        const Lagged& l = s_lagged.front();
        send_now(l.data.data(), (int)l.data.size(), l.to);
        s_lagged.pop_front();
    }
}
void send_raw(const void* p, int n, const sockaddr_in& to) {
    static u32 rng = 12345;
    if (loss_percent() && (int)((rng = rng * 1103515245u + 12345u) >> 16) % 100 < loss_percent()) return;
    if (cut_to(to)) return;
    if (lag_ms() && s_active) {
        lag_flush();
        s_lagged.push_back({now_ms() + lag_ms(), to, std::vector<u8>((const u8*)p, (const u8*)p + n)});
        return;
    }
    send_now(p, n, to);
}
template <class T> void send_to(const T& p, const sockaddr_in& to) { send_raw(&p, sizeof p, to); }

// one game datagram, non-blocking; returns its size (0 = none). The server's own messages are handled on the way.
int recv_one(u8* buf, int cap, sockaddr_in& from) {
    for (int tries = 0; tries < 256; tries++) { // bounded: a flood of foreign datagrams cannot stall a frame
        socklen_t fl = sizeof from;
        int n = (int)recvfrom(s_sock, (char*)buf, cap, 0, (sockaddr*)&from, &fl);
        if (n < 0) return 0;
        if (s_mm.on && same_addr(from, s_mm.server) && !(n = mm_unwrap(buf, n, from))) continue;
        if (n < (int)sizeof(Hdr)) continue;
        Hdr h;
        memcpy(&h, buf, sizeof h);
        if (h.magic == MAGIC) return n;
    }
    return 0;
}
// a packet of type T from buf (shorter packets are zero-filled: older/newer versions stay readable)
template <class T> T read_pkt(const u8* buf, int n) {
    T p;
    memset(&p, 0, sizeof p);
    memcpy(&p, buf, n < (int)sizeof p ? n : sizeof p);
    return p;
}

// keeps the room on the server: heartbeats in the lobby, the relay binding, the host's START
void mm_tick(bool lobby) {
    if (!s_mm.on || !s_mm.joined) return;
    const u32 now = now_ms();
    if (lobby && now - s_mm.last_beat >= 1000) { mm_heartbeat(); s_mm.last_beat = now; }
    // everyone binds at once, so any pair can fall back to the relay; then every 15 s as a keep-alive
    if ((lobby || s_mm.relayed) && now - s_mm.last_bind >= (s_mm.bound ? 15000u : 500u)) {
        mm_member(tbm::T_RELAY_BIND);
        s_mm.last_bind = now;
    }
    const bool closed = s_mm.have_info && s_mm.info.state == tbm::ROOM_STARTED;
    if (s_mm.start && !closed && now - s_mm.start_at < 10000 && now - s_mm.last_start >= 500) {
        mm_member(tbm::T_START);
        s_mm.last_start = now;
    }
}

// errors that end a session still in the lobby (nullptr: none, or one that does not matter)
const char* mm_fatal() {
    switch (s_mm.error) {
    case 0: return nullptr;
    case tbm::ERR_BAD_VERSION: return "The matchmaking server runs another version: update the game.";
    case tbm::ERR_NO_SUCH_ROOM: return "There is no room with that code (wrong, or it expired).";
    case tbm::ERR_ROOM_FULL: return "That room is full.";
    case tbm::ERR_ROOM_STARTED: return "The game in that room has already started.";
    case tbm::ERR_INCOMPATIBLE: return "That room plays another version of the game or another disc image.";
    case tbm::ERR_BUSY: return "The matchmaking server is busy. Try again later.";
    case tbm::ERR_LIMIT: return "Too many tries from your connection. Wait a minute and try again.";
    case tbm::ERR_ROOM_CLOSED: return "The room was closed (the host left).";
    case tbm::ERR_LOBBY_EXPIRED: return "The room was closed: its match didn't start in time. Make a new room.";
    case tbm::ERR_NOT_MEMBER: return "The matchmaking server lost track of you (connection problem). Try again.";
    case tbm::ERR_NEED_PLAYERS: s_mm.start = false; break; // only players who joined by address: nothing to close
    default: break;
    }
    s_mm.error = 0;
    return nullptr;
}

bool open_socket(int bind_port) {
#ifdef _WIN32
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) return false;
    s_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s_sock == INVALID_SOCKET) return false;
    s_evt = WSACreateEvent();
    WSAEventSelect(s_sock, s_evt, FD_READ); // also makes the socket non-blocking
    // ignore ICMP "port unreachable" resets while a peer is not up yet
    BOOL off = FALSE;
    DWORD ret;
    WSAIoctl(s_sock, SIO_UDP_CONNRESET, &off, sizeof off, nullptr, 0, &ret, nullptr, nullptr);
#else
    s_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s_sock == INVALID_SOCKET) return false;
    fcntl(s_sock, F_SETFL, fcntl(s_sock, F_GETFL, 0) | O_NONBLOCK);
    fcntl(s_sock, F_SETFD, FD_CLOEXEC); // not inherited by the copy F9 starts
#endif
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons((u_short)bind_port);
    a.sin_addr.s_addr = INADDR_ANY;
    return bind(s_sock, (sockaddr*)&a, sizeof a) == 0;
}
void close_socket() {
    if (s_sock != INVALID_SOCKET) closesocket(s_sock);
    s_sock = INVALID_SOCKET;
#ifdef _WIN32
    if (s_evt != WSA_INVALID_EVENT) WSACloseEvent(s_evt);
    s_evt = WSA_INVALID_EVENT;
#endif
}
int bound_port() {
    sockaddr_in a = {};
    socklen_t l = sizeof a;
    getsockname(s_sock, (sockaddr*)&a, &l);
    return ntohs(a.sin_port);
}

// the game thread, waiting for input: sleeps until a datagram or a window message arrives (or ms pass); false = the
// user closed the window
bool idle(u32 ms) {
    platform_watchdog_alive(); // frames stand still on purpose here: not a hang
    if (!platform_pump_messages()) return false;
#ifdef _WIN32
    MsgWaitForMultipleObjects(1, &s_evt, FALSE, ms, QS_ALLINPUT);
    WSAResetEvent(s_evt); // recv_one drains the socket; FD_READ re-signals while data is left
#else
    pollfd p = {s_sock, POLLIN, 0};
    poll(&p, 1, (int)ms);
#endif
    return platform_pump_messages();
}
// the lobby thread: sleeps until a datagram arrives (or ms pass); false = the player left the waiting room. The
// window is the game thread's: never touched from here.
bool lobby_wait(u32 ms) {
    if (s_cancel) return false;
#ifdef _WIN32
    WaitForSingleObject(s_evt, ms);
    WSAResetEvent(s_evt);
#else
    pollfd p = {s_sock, POLLIN, 0};
    poll(&p, 1, (int)ms);
#endif
    return !s_cancel;
}

std::string local_ip() {
    // the interface the OS would route to the internet (connect() on UDP sends nothing)
    SOCKET t = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons(53);
    inet_pton(AF_INET, "8.8.8.8", &a.sin_addr);
    std::string ip = "0.0.0.0";
    if (connect(t, (sockaddr*)&a, sizeof a) == 0) {
        sockaddr_in me = {};
        socklen_t l = sizeof me;
        getsockname(t, (sockaddr*)&me, &l);
        char b[32];
        inet_ntop(AF_INET, &me.sin_addr, b, sizeof b);
        ip = b;
    }
    closesocket(t);
    return ip;
}

// router port forward through UPnP (best effort, background thread)
// the thread's answer; one that a later upnp_start has overtaken is dropped
void upnp_result(int gen, const std::string& info) {
    {
        std::lock_guard<std::mutex> l(s_upnp_mx);
        if (gen != s_upnp_gen) return;
        s_upnp_info = info;
        s_upnp_done = true;
    }
    plog("netplay: %s\n", info.c_str());
}
// the forward, then its renewals while this run uses that port (a later upnp_start, end_net or upnp_stop ends them)
void upnp_thread(int port, int gen) {
    std::string last;
    for (;;) {
        int renew = 0;
        // still wanted once its turn comes (an upnp_stop / end_net removal may have gone first)
        const std::string info = port_forward(port, true, local_ip(), &renew, gen, [&] {
            std::lock_guard<std::mutex> l(s_upnp_mx);
            return gen == s_upnp_gen && s_upnp_port == port;
        });
        if (info.empty()) return;
        if (info != last) upnp_result(gen, info); // a renewal logs only a change
        last = info;
        std::unique_lock<std::mutex> l(s_upnp_mx);
        if (renew <= 0 || s_upnp_cv.wait_for(l, std::chrono::seconds(renew), [&] { return gen != s_upnp_gen || s_upnp_port != port; }))
            return;
    }
}
// every machine forwards its own port; never in test runs (they must not touch the router), unless the test
// points it at a stand-in gateway (TB_UPNP_LOCATION, linux-port/netplay_linux.sh -u; TB_GATEWAY, port_forward.cpp)
void upnp_start(int port) {
    const bool stand_in = getenv("TB_UPNP_LOCATION") != nullptr || getenv("TB_GATEWAY") != nullptr;
    int gen;
    {
        std::lock_guard<std::mutex> l(s_upnp_mx);
        gen = ++s_upnp_gen;
        s_upnp_done = false; // a second host in one run asks again
        if (hidden_run() && !stand_in) { s_upnp_info = "not asked (test run)"; s_upnp_done = true; return; }
        s_upnp_port = port;
    }
    s_upnp_cv.notify_all(); // an older renewal ends
    std::thread([port, gen] { upnp_thread(port, gen); }).detach();
}
void upnp_stop() {
    int port, gen;
    {
        std::lock_guard<std::mutex> l(s_upnp_mx);
        port = s_upnp_port;
        gen = s_upnp_gen;
        s_upnp_port = 0;
    }
    s_upnp_cv.notify_all();
    if (port) port_forward(port, false, std::string(), nullptr, gen, nullptr);
}
// main thread only: its own copy, so the text stays valid while the UPnP thread writes a new one
const char* router() {
    static std::string shown;
    if (!s_upnp_done) return "checking";
    std::lock_guard<std::mutex> l(s_upnp_mx);
    shown = s_upnp_info;
    return shown.c_str();
}

void set_title(const char* fmt, ...) {
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (!t_lobby) { platform_set_title(b); return; }
    std::lock_guard<std::mutex> lk(s_lobby_mtx); // the game thread sets it (lobby_poll)
    s_title = b;
}

// the lobby failed: the waiting room shows why
void fail(const char* msg) {
    plog("netplay: %s\n", msg);
    publish([&](LobbyInfo& L) { L.error = msg; });
}

int delay_for_rtt(u32 rtt) {
    int d = (int)((rtt / 2.0) / 16.68 + 0.999) + 1; // one-way latency in frames + one frame of jitter margin
    return d < 2 ? 2 : d > 12 ? 12 : d;
}

// the session's settings in place of this machine's (saved once, however many sessions follow)
void apply_session_settings(double cpi, bool widescreen, bool multitap, bool analog) {
    if (!s_settings_applied) {
        s_saved_cpi = g_settings.cpu_cpi;
        s_saved_widescreen = g_settings.widescreen;
        s_saved_multitap = g_settings.multitap;
        s_saved_analog = g_settings.analog_stick;
        s_settings_applied = true;
    }
    g_settings.cpu_cpi = cpi;
    g_settings.widescreen = widescreen;
    g_gpu_widescreen_hack = widescreen;
    g_settings.multitap = multitap; // 2 players: one per port; 3-4: all in a multitap in port 1
    g_settings.analog_stick = analog; // every machine emulates the same pad (digital or analog)
}
void restore_settings() {
    if (!s_settings_applied) return;
    g_settings.cpu_cpi = s_saved_cpi;
    g_settings.widescreen = s_saved_widescreen;
    g_gpu_widescreen_hack = s_saved_widescreen;
    g_settings.multitap = s_saved_multitap;
    g_settings.analog_stick = s_saved_analog;
    s_settings_applied = false;
}

// ---------------------------------------------------------------- host
struct Client {
    bool used;
    u32 id;
    sockaddr_in addr;   // as the host sees it
    NetAddr lan;        // its own idea of its address
    bool ready;
    Ready r;
    u32 last_rx;
    char name[NAME_BYTES]; // its nickname, from its HELLO
};

void welcome(const sockaddr_in& to, u32 t_echo, int slot) {
    Welcome w;
    init_hdr(w, P_WELCOME);
    w.proto = PROTO;
    w.cpi = s_snap_cpi;
    w.widescreen = s_snap_widescreen;
    w.analog = s_snap_analog;
    w.t_echo = t_echo;
    w.slot = (u8)slot;
    send_to(w, to);
}
void reject(const sockaddr_in& to, const char* why) {
    Reject r;
    init_hdr(r, P_REJECT);
    snprintf(r.reason, sizeof r.reason, "The host refused: %s.", why);
    send_to(r, to);
    plog("netplay: refused a player from %s: %s\n", addr_str(to).c_str(), why);
}
void send_cards(const Need& nd, const sockaddr_in& to) {
    const std::vector<u8>* cards[2] = {&s_snap_card[0], &s_snap_card[1]};
    int sent = 0;
    for (int i = 0; i < CHUNKS && sent < 48; i++) {
        if (!(nd.bits[i / 8] & (1 << (i % 8)))) continue;
        CardChunk c;
        init_hdr(c, P_CARD);
        c.index = (u16)i;
        const std::vector<u8>& img = *cards[i / (CARD_BYTES / CHUNK)];
        size_t off = (size_t)(i % (CARD_BYTES / CHUNK)) * CHUNK;
        if (img.size() >= off + CHUNK) memcpy(c.data, &img[off], CHUNK);
        send_to(c, to);
        sent++;
    }
}
Start s_start_pkt; // the host's START, sent again to a client that still says READY

bool host_session(int port, int forced_delay, u64 disc) {
    // matchmaking: the socket the server knows is open already
    if (s_sock == INVALID_SOCKET && !open_socket(port)) { fail("Cannot open the UDP port for hosting (already in use?)."); return false; }
    port = bound_port();
    upnp_start(port);
    const std::string lan = local_ip();
    // TB_NET_START=n: start by itself once n players are ready (test runs, which cannot press Start: 2 by default)
    static int auto_start = getenv("TB_NET_START") ? atoi(getenv("TB_NET_START")) : hidden_run() ? 2 : 0;
    Client cl[MAX_PLAYERS] = {}; // [0] unused: the host
    u32 host_id = (u32)std::random_device{}() | 1, last_lobby = 0, start_at = 0, last_punch = 0;
    u16 rev = 1; // the room's revision (Ready, Lobby, Start): a change goes out in a LOBBY at once
    u8 buf[2048];
    sockaddr_in from;
    auto bye_all = [&] {
        Hdr bye = {MAGIC, P_BYE};
        for (int k = 1; k < MAX_PLAYERS; k++) if (cl[k].used) for (int i = 0; i < 3; i++) send_to(bye, cl[k].addr);
    };
    s_start_req = false;
    names_publish(nullptr, 0);
    char my_name[NAME_BYTES];
    name_put(my_name, g_settings.nickname);
    // the custom level the host's battle is on (from the launcher's battle line): announced in every LOBBY, sent to
    // the players that lack it (P_PACKNEED / P_PACK); Start waits until every player has it
    u64 pack = 0;
    std::vector<u8> pack_file;
    for (;;) {
        const u32 now = now_ms();
        int count = 1, ready = 1;
        bool can_start = false;
        if (const u64 want = s_battle_pick.on ? cd_pack_hash(s_battle_pick.map) : 0; want != pack) {
            pack = want;
            if (pack && !cd_pack_file(pack, pack_file)) {
                plog("netplay: the battle's custom level is gone or changed since the game started: not sent\n");
                pack = 0;
            }
            if (!pack) pack_file.clear();
            else plog("netplay: the battle is on a custom level: %zu bytes for the players that lack it\n", pack_file.size());
        }
        auto tally = [&] {
            count = 1;
            ready = 1;
            for (int k = 1; k < MAX_PLAYERS; k++) if (cl[k].used) { count++; ready += cl[k].ready; }
            can_start = count >= 2 && ready == count;
        };
        tally();
        publish([&](LobbyInfo& L) { // the players are 1..count (the loop's end keeps them so)
            L.stage = start_at ? LOBBY_STARTING : LOBBY_WAITING;
            L.host = true;
            L.slots = s_mm.on && s_mm.quick ? tbm::QUICK_SLOTS : MAX_PLAYERS;
            L.quick = s_mm.on && s_mm.quick;
            L.code = s_mm.on && !s_mm.quick ? s_mm.code : "";
            L.address = L.quick ? "" : lan + ":" + std::to_string(port);
            L.note = s_host_note;
            L.count = count;
            L.me = 0;
            L.can_start = can_start;
            for (int k = 0; k < MAX_PLAYERS; k++) {
                L.slot[k] = k == 0 ? LOBBY_SLOT_READY : k >= count ? LOBBY_SLOT_EMPTY : cl[k].ready ? LOBBY_SLOT_READY : LOBBY_SLOT_JOINING;
                L.ping[k] = k > 0 && k < count && cl[k].ready && cl[k].r.rtt_host != NO_RTT ? cl[k].r.rtt_host : -1;
            }
        });
        char where[160];
        if (s_mm.on && s_mm.quick) snprintf(where, sizeof where, "Quick Match");
        else if (s_mm.on) snprintf(where, sizeof where, "Room code %s (or join %s:%d)", s_mm.code, lan.c_str(), port);
        else snprintf(where, sizeof where, "Hosting on %s:%d (router: %s)%s%s", lan.c_str(), port, router(),
                      s_host_note.empty() ? "" : " - no room code: ", s_host_note.c_str());
        const int slots = s_mm.on && s_mm.quick ? tbm::QUICK_SLOTS : MAX_PLAYERS;
        if (start_at)
            set_title("Team Buddies - Starting with %d players...", count);
        else if (count < 2)
            set_title("Team Buddies - %s. Waiting for players (1/%d)...", where, slots);
        else
            set_title("Team Buddies - %s. Players: %d/%d%s", where, count, slots,
                      can_start ? ". Start when everyone is in." : ", joining...");
        // matchmaking: the server's room members get packets from here, so that this router lets their HELLO in
        mm_tick(true);
        if (const char* why = mm_fatal()) { fail(why); bye_all(); return false; }
        if (s_mm.on && !start_at && now - last_punch > 300) {
            last_punch = now;
            const Hdr punch = {MAGIC, P_PUNCH}; // it opens the way; a player also learns where it comes from
            for (int m = 1; m < tbm::ROOM_SLOTS; m++) {
                if (!member_present(m)) continue;
                const sockaddr_in pub = from_addr4(s_mm.info.m[m].pub), mlan = from_addr4(s_mm.info.m[m].lan);
                sockaddr_in own = pub; // its own port at its public address: open when its router forwards it
                own.sin_port = mlan.sin_port;
                send_to(punch, pub);
                if (mlan.sin_addr.s_addr && !same_addr(mlan, pub)) send_to(punch, mlan);
                if (own.sin_port && !same_addr(own, pub) && !same_addr(own, mlan)) send_to(punch, own);
            }
        }
        while (int n = recv_one(buf, sizeof buf, from)) {
            int k = 0;
            for (int j = 1; j < MAX_PLAYERS && !k; j++) if (cl[j].used && same_addr(cl[j].addr, from)) k = j;
            const u8 type = buf[4];
            if (type == P_HELLO && n >= (int)offsetof(Hello, build)) {
                Hello hi = read_pkt<Hello>(buf, n);
                // matchmaking: a player tries all of this host's addresses (LAN, public, relay) and keeps the one
                // that answers first; the address its HELLOs come from last is the one it uses
                if (!k && s_mm.on)
                    for (int j = 1; j < MAX_PLAYERS && !k; j++) if (cl[j].used && cl[j].id == hi.id) { k = j; cl[k].addr = from; }
                if (k && cl[k].id == hi.id) { // our WELCOME was lost / ping
                    welcome(from, hi.t, k);
                    cl[k].last_rx = now;
                    name_put(cl[k].name, hi.name, sizeof hi.name);
                    continue;
                }
                const char* why = hi.proto != PROTO ? "different online protocol version (update both copies)"
                                : hi.build != build_id() ? "different game build (update both copies)"
                                : hi.disc != disc ? "different disc image"
                                : start_at ? "the game is starting" : nullptr;
                if (!why && !k) {
                    const int cap = s_mm.on && s_mm.quick ? tbm::QUICK_SLOTS : MAX_PLAYERS; // a Quick Match stops at QUICK_SLOTS
                    for (int j = 1; j < cap && !k; j++) if (!cl[j].used) k = j;
                    if (!k) why = "the game is full";
                }
                if (why) { reject(from, why); continue; }
                cl[k] = {};
                cl[k].used = true;
                cl[k].id = hi.id;
                cl[k].addr = from;
                cl[k].lan = hi.lan;
                cl[k].last_rx = now;
                name_put(cl[k].name, hi.name, sizeof hi.name);
                welcome(from, hi.t, k);
                plog("netplay: player %d joined from %s\n", k + 1, addr_str(from).c_str());
                rev++; last_lobby = 0;
                continue;
            }
            if (!k) continue;
            cl[k].last_rx = now;
            if (type == P_NEED && n >= (int)sizeof(Need)) {
                send_cards(read_pkt<Need>(buf, n), from);
            } else if (type == P_PACKNEED && n >= (int)sizeof(PackNeed)) {
                const PackNeed pn = read_pkt<PackNeed>(buf, n);
                if (!pack || pn.pack != pack) continue;
                int sent = 0;
                for (u32 i = 0; i < 256 && sent < 64; i++) {
                    if (!(pn.bits[i / 8] & (1 << (i % 8)))) continue;
                    const size_t at = (size_t)(pn.first + i) * CHUNK;
                    if (at >= pack_file.size()) break;
                    PackChunk c;
                    init_hdr(c, P_PACK);
                    c.pack = pack;
                    c.index = pn.first + i;
                    c.len = (u16)std::min<size_t>(CHUNK, pack_file.size() - at);
                    memcpy(c.data, &pack_file[at], c.len);
                    send_to(c, from);
                    sent++;
                }
            } else if (type == P_READY) {
                const Ready r = read_pkt<Ready>(buf, n);
                if (r.rev != rev) continue; // about the room as it was: the client gets the new LOBBY in a moment
                cl[k].r = r;
                if (!cl[k].ready) plog("netplay: player %d is ready (ping %u ms)\n", k + 1, cl[k].r.rtt_host);
                cl[k].ready = true;
            } else if (type == P_EMOTE) {
                const Emote e = read_pkt<Emote>(buf, n);
                if (emote_show(k, e.what))
                    for (int j = 1; j < MAX_PLAYERS; j++)
                        if (j != k && cl[j].used) send_to(emote_pkt(k, e.what), cl[j].addr);
            } else if (type == P_CHAT) {
                const Chat c = read_pkt<Chat>(buf, n);
                const std::string t = chat_clean(c.text, sizeof c.text);
                if (chat_show(k, t, CHAT_RELAY_GAP))
                    for (int j = 1; j < MAX_PLAYERS; j++)
                        if (j != k && cl[j].used) send_to(chat_pkt(k, t), cl[j].addr);
            } else if (type == P_BYE) {
                plog("netplay: player %d left\n", k + 1);
                cl[k].used = false;
                rev++; last_lobby = 0;
            }
        }
        if (const int w = s_emote_req.exchange(0)) // this machine's quick chat, to everyone in
            if (emote_show(0, w))
                for (int k = 1; k < MAX_PLAYERS; k++) if (cl[k].used) send_to(emote_pkt(0, w), cl[k].addr);
        std::string t;
        if (chat_next(0, t)) // its typed chat
            if (chat_show(0, t, 0))
                for (int k = 1; k < MAX_PLAYERS; k++) if (cl[k].used) send_to(chat_pkt(0, t), cl[k].addr);
        // a client that went silent has gone; the others move up so the players stay 1..n
        for (int k = 1; k < MAX_PLAYERS; k++)
            if (cl[k].used && now - cl[k].last_rx > PEER_TIMEOUT) {
                plog("netplay: player %d stopped responding\n", k + 1);
                cl[k].used = false;
                rev++; last_lobby = 0;
            }
        for (int k = 1; k < MAX_PLAYERS - 1; k++)
            if (!cl[k].used && cl[k + 1].used) {
                cl[k] = cl[k + 1];
                cl[k].ready = false; // its punch report is about the old numbers
                cl[k + 1].used = false;
                k = 0;
                start_at = 0;
            }
        tally(); // players who joined, got ready or left just now (Start must not leave a newcomer out)
        // the lobby: every client learns who is in and where to reach them
        if (now - last_lobby > 200) {
            last_lobby = now;
            Lobby lb;
            init_hdr(lb, P_LOBBY);
            lb.count = (u8)count;
            lb.rev = rev;
            lb.p[0].id = host_id;
            memcpy(lb.name[0], my_name, NAME_BYTES);
            lb.pack = pack;
            lb.pack_bytes = (u32)pack_file.size();
            for (int k = 1; k < count; k++) {
                lb.p[k].id = cl[k].id;
                lb.p[k].pub = to_net(cl[k].addr);
                lb.p[k].lan = cl[k].lan;
                memcpy(lb.name[k], cl[k].name, NAME_BYTES);
            }
            const BattleSetup b = netplay_battle_pick();
            const u8 bp[5] = {b.on, b.type, b.map, b.limit, b.toys};
            memcpy(lb.battle, bp, sizeof bp);
            for (int k = 1; k < count; k++) { lb.you = (u8)k; send_to(lb, cl[k].addr); }
            names_publish(lb.name, count);
        }
        // Start (the waiting room, F9, or TB_NET_START): then a few seconds for the clients to reach each other
        const bool pressed = s_start_req.exchange(false) || (auto_start && count >= auto_start);
        if (pressed && can_start && !start_at) { start_at = now; plog("netplay: starting with %d players\n", count); }
        if (start_at && !can_start) start_at = 0;
        if (start_at) {
            bool all_direct = true, current = true; // current: every READY is about the room as it is now
            for (int a = 1; a < count; a++) {
                if (cl[a].r.rev != rev || cl[a].r.pack != pack) current = false;   // ... and has the custom level
                for (int b = a + 1; b < count; b++)
                    if (!((cl[a].r.direct >> b) & 1) || !((cl[b].r.direct >> a) & 1)) all_direct = false;
            }
            if (current && (all_direct || now - start_at > DIRECT_WAIT)) {
                s_players = count;
                break;
            }
        }
        if (!lobby_wait(10)) { bye_all(); return false; }
    }
    // a room made through the server: if the host chose it (MatchRules.referee, online_referee in the ini; on by
    // default; with it every frame waits for the server, and a player about 300 ms from it is dropped) the server is asked to
    // be the input referee (3 questions over 600 ms; a server without one does not answer: the lockstep as before).
    // TB_NET_REF=1 / 0 (tests): always / never asked
    const char* ref_env = getenv("TB_NET_REF");
    bool ref_on;
    { std::lock_guard<std::mutex> lk(s_pick_mtx); ref_on = s_rules_picked ? s_rules_pick.referee != 0 : g_settings.online_referee; }
    if (ref_env) ref_on = atoi(ref_env) != 0;
    s_ref_want = false;
    if (s_mm.on && s_mm.joined && s_mm.bound && ref_on) {
        s_ref_ok = false;
        const tbm::RefOpen open = {tbm::REF_OPEN, (u8)s_players};
        for (int i = 0; i < 60 && !s_ref_ok; i++) {
            if (i % 20 == 0) mm_relay(tbm::REF_MEMBER, &open, sizeof open);
            u8 rb[2048];
            sockaddr_in rf;
            while (recv_one(rb, sizeof rb, rf)) {} // the answer is taken on the way in (ref_packet)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        s_ref_want = s_ref_ok;
        plog("netplay: input referee: %s\n", s_ref_want ? "the match server" : "none (no answer): lockstep");
    } else if (s_mm.on) plog("netplay: input referee: off (the host's choice): lockstep\n");
    // matchmaking: the server closes the room (nobody else can join) and keeps relaying
    s_mm.start = s_mm.on;
    s_mm.start_at = now_ms();
    s_mm.last_start = s_mm.start_at - 1000;
    for (int k = 1; k < s_players; k++) if (virt_slot(cl[k].addr) >= 0) s_mm.relayed = true;
    // pairs that cannot reach each other go through the host; the delay covers the slowest pair
    memset(s_relay, 0, sizeof s_relay);
    u32 worst = 0;
    int client_delay = 0;
    for (int a = 1; a < s_players; a++) {
        u32 ra = cl[a].r.rtt_host == NO_RTT ? 200 : cl[a].r.rtt_host;
        if (ra > worst) worst = ra;
        if (cl[a].r.delay > client_delay) client_delay = cl[a].r.delay;
        for (int b = a + 1; b < s_players; b++) {
            u32 rb = cl[b].r.rtt_host == NO_RTT ? 200 : cl[b].r.rtt_host, rtt;
            if (((cl[a].r.direct >> b) & 1) && ((cl[b].r.direct >> a) & 1)) {
                u32 x = cl[a].r.rtt[b], y = cl[b].r.rtt[a];
                rtt = x == NO_RTT ? y : y == NO_RTT ? x : x > y ? x : y;
                if (rtt == NO_RTT) rtt = ra + rb;
                plog("netplay: players %d and %d: direct (ping %u ms)\n", a + 1, b + 1, rtt);
            } else {
                s_relay[a] |= (u8)(1 << b);
                s_relay[b] |= (u8)(1 << a);
                rtt = ra + rb + 33; // plus up to two frames until the host forwards
                plog("netplay: players %d and %d: relayed through the host (ping about %u ms)\n", a + 1, b + 1, rtt);
            }
            if (rtt > worst) worst = rtt;
        }
    }
    s_delay = std::min<int>(forced_delay > 0 ? forced_delay : client_delay > 0 ? client_delay : delay_for_rtt(worst), MAX_DELAY);
    if (s_delay < std::min<int>(delay_for_rtt(worst), MAX_DELAY))
        plog("netplay: input delay %d (set by hand) is below the %d this ping needs: expect waits\n", s_delay,
             std::min<int>(delay_for_rtt(worst), MAX_DELAY));
    s_slot = 0;
    s_session = {s_snap_cpi, s_snap_widescreen, s_players >= 3, s_snap_analog}; // the host's own, as its players got them
    init_hdr(s_start_pkt, P_START);
    s_start_pkt.delay = (u8)s_delay;
    s_start_pkt.players = (u8)s_players;
    s_start_pkt.multitap = s_players >= 3;
    s_start_pkt.rev = rev;
    s_start_pkt.ref = s_ref_want;
    s_battle = netplay_battle_pick();
    if (s_battle.on && !launcher_battle_fits(s_battle, s_players)) { // someone came in after the launcher's choice
        plog("netplay: the battle from the launcher (type %d, map %d) is not for %d players: they pick it in the game\n",
             s_battle.type, s_battle.map, s_players);
        s_battle = BattleSetup{};
    }
    s_session_pack = pack;
    s_start_pkt.pack = pack;
    if (pack) s_battle.map = (u8)cd_session_pack_file(); // the session's BATTLE SELECT has that level alone, there
    const u8 bp[5] = {s_battle.on, s_battle.type, s_battle.map, s_battle.limit, s_battle.toys};
    memcpy(s_start_pkt.battle, bp, sizeof bp);
    if (s_battle.on) plog("netplay: the battle from the launcher: type %d, map %d, limit %d, toys %d\n", s_battle.type, s_battle.map, s_battle.limit, s_battle.toys);
    { std::lock_guard<std::mutex> lk(s_pick_mtx); s_rules = s_rules_pick; }
    s_start_pkt.rules = (u8)(s_rules.radar | s_rules.stats << 2);
    plog("netplay: the match's rules: radar %d, others' stats %d\n", s_rules.radar, s_rules.stats);
    memcpy(s_start_pkt.relay, s_relay, sizeof s_relay);
    for (int k = 1; k < s_players; k++) {
        s_to[k] = cl[k].addr;
        s_has_to[k] = true;
        s_start_pkt.you = (u8)k;
        send_to(s_start_pkt, cl[k].addr); // repeated when READY comes again, until its first input arrives
    }
    return true;
}

// ---------------------------------------------------------------- client
struct Remote {     // another client, as this one sees it in the lobby
    u32 id;
    sockaddr_in pub, lan;
    bool heard;     // its punches arrive
    bool direct;    // ... and it says ours arrive too
    bool has_addr;
    sockaddr_in addr; // where its punches came from
    u16 rtt;
};

bool join_session(const std::string& target, int forced_delay, u64 disc) {
    std::string hostname = target;
    int port = DEFAULT_PORT;
    sockaddr_in host = {};
    // matchmaking: the host is not known yet, only its addresses in the server's room: LAN, public, its own port at
    // the public address (open when its router forwards it), the address its punches come from (its NAT may give
    // each destination a port of its own), and after RELAY_AFTER its relay. HELLO goes to all of them; the first
    // that answers is the host.
    bool have_host = !s_mm.on;
    sockaddr_in seen = {}; // where the host's punches come from (0: none yet)
    static const bool relay_only = getenv("TB_NET_RELAY") && atoi(getenv("TB_NET_RELAY")) != 0;
    u32 info_at = 0;
    if (s_mm.on) {
        hostname = s_mm.quick ? "the Quick Match host" : std::string("room ") + s_mm.code;
    } else {
        size_t c = target.rfind(':');
        if (c != std::string::npos) { hostname = target.substr(0, c); port = atoi(target.c_str() + c + 1); }
        if (!open_socket(0)) { fail("Cannot open a UDP socket."); return false; }
        addrinfo hints = {}, *res = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        if (getaddrinfo(hostname.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) {
            fail(("Cannot find host \"" + hostname + "\".").c_str());
            return false;
        }
        memcpy(&host, res->ai_addr, sizeof host);
        freeaddrinfo(res);
    }
    auto candidates = [&](sockaddr_in* out) {
        int n = 0;
        if (!member_present(0)) return 0;
        const u32 now = now_ms();
        if (!info_at) info_at = now;
        const sockaddr_in pub = from_addr4(s_mm.info.m[0].pub), lan = from_addr4(s_mm.info.m[0].lan);
        if (!relay_only) {
            if (lan.sin_addr.s_addr && !same_addr(lan, pub)) out[n++] = lan;
            out[n++] = pub;
            sockaddr_in own = pub;
            own.sin_port = lan.sin_port;
            if (lan.sin_port && !same_addr(own, pub) && !same_addr(own, lan)) out[n++] = own;
            if (seen.sin_addr.s_addr) {
                bool known = false;
                for (int i = 0; i < n; i++) known = known || same_addr(seen, out[i]);
                if (!known) out[n++] = seen;
            }
        }
        if (relay_only || now - info_at >= RELAY_AFTER) out[n++] = virt(0);
        return n;
    };
    const int my_port = bound_port();
    upnp_start(my_port);
    NetAddr my_lan = {0, htons((u_short)my_port)};
    inet_pton(AF_INET, local_ip().c_str(), &my_lan.ip);
    const u32 my_id = (u32)std::random_device{}() | 1;
    Remote rm[MAX_PLAYERS] = {};
    names_publish(nullptr, 0);
    char my_name[NAME_BYTES];
    name_put(my_name, g_settings.nickname);
    int me = 0, count = 0;  // my player index and the lobby's size (0 = no lobby yet)
    u16 lobby_rev = 0;      // the room's revision that LOBBY came with (0: none yet)
    u8 buf[2048];
    sockaddr_in from;
    // phases: 0 hello until 5 welcomes (the ping), 1 memory cards, 2 ready until start
    int phase = 0, welcomes = 0, missing = CHUNKS;
    u32 best = 0xFFFFFFFF, t0 = now_ms(), last_send = 0, last_punch = 0, last_rx = now_ms(), last_hello = 0;
    double cpi = 2.0;
    bool widescreen = false, analog = true, started = false;
    static std::vector<u8> img(2 * CARD_BYTES);
    static bool have[CHUNKS];
    // the host's custom level (Lobby.pack): had here already, or coming in chunks
    u64 pack = 0, pack_have = 0;
    std::vector<u8> pack_buf;
    std::vector<bool> pack_got;
    size_t pack_missing = 0;
    u32 pack_last = 0;
    s_rx_pack.clear();
    memset(have, 0, sizeof have);
    Start st = {};
    auto send_punch = [&](int j, const sockaddr_in& to, u32 t, u32 t_echo) {
        Punch p;
        init_hdr(p, P_PUNCH);
        p.id = my_id;
        p.slot = (u8)me;
        p.heard = rm[j].heard;
        p.t = t;
        p.t_echo = t_echo;
        send_to(p, to);
    };
    while (!started) {
        const u32 now = now_ms();
        if (phase == 0 && s_mm.on) set_title("Team Buddies - Connecting to %s...", hostname.c_str());
        else if (phase == 0) set_title("Team Buddies - Connecting to %s:%d...", hostname.c_str(), port);
        else if (phase == 1) set_title("Team Buddies - You are player %d. Receiving memory cards (%d%%)...", me + 1, (CHUNKS - missing) * 100 / CHUNKS);
        else set_title("Team Buddies - You are player %d. Waiting for the host to start (%d/%d players)...", me + 1, count ? count : 2,
                       s_mm.on && s_mm.quick ? tbm::QUICK_SLOTS : MAX_PLAYERS);
        publish([&](LobbyInfo& L) { // what this client knows: its own ping to the host, who else is in
            const bool getting = phase == 2 && pack && pack_have != pack && !pack_buf.empty();
            L.stage = phase == 0 ? LOBBY_CONNECTING : phase == 1 ? LOBBY_CARDS : getting ? LOBBY_MAP : LOBBY_WAITING;
            L.host = false;
            L.slots = s_mm.on && s_mm.quick ? tbm::QUICK_SLOTS : MAX_PLAYERS;
            L.quick = s_mm.on && s_mm.quick;
            L.code = s_mm.on && !s_mm.quick ? s_mm.code : "";
            L.address = s_mm.on ? "" : hostname + ":" + std::to_string(port);
            L.count = phase == 0 ? 0 : count ? count : 2;
            L.me = phase == 0 ? -1 : me;
            L.percent = getting ? (int)((pack_got.size() - pack_missing) * 100 / pack_got.size()) : (CHUNKS - missing) * 100 / CHUNKS;
            L.can_start = false;
            for (int k = 0; k < MAX_PLAYERS; k++) {
                L.slot[k] = k >= L.count ? LOBBY_SLOT_EMPTY : k == 0 ? LOBBY_SLOT_READY : k != me ? LOBBY_SLOT_IN
                          : phase == 2 ? LOBBY_SLOT_READY : LOBBY_SLOT_JOINING;
                L.ping[k] = k == me && L.count && best < NO_RTT ? (int)best : -1;
            }
        });
        mm_tick(true);
        if (const char* why = mm_fatal()) {
            fail(why);
            if (have_host) { Hdr bye = {MAGIC, P_BYE}; for (int i = 0; i < 3; i++) send_to(bye, host); }
            return false;
        }
        // P_NEED (the card's chunks still missing) again once the last answer had time to come: 1.5x the ping
        const u32 need_every = best < NO_RTT ? std::clamp<u32>(best * 3 / 2, 60, 1000) : 60;
        // to the host: what this phase needs (also the keep-alive). Matchmaking: a HELLO every second after that
        // too, so the host keeps the address this player really uses (it may have seen it at several).
        if ((phase == 0 && now - last_send > 150) || (s_mm.on && have_host && now - last_hello > 1000)) {
            Hello hi;
            init_hdr(hi, P_HELLO);
            hi.proto = PROTO;
            hi.build = build_id();
            hi.disc = disc;
            hi.t = now;
            hi.id = my_id;
            hi.lan = my_lan;
            memcpy(hi.name, my_name, NAME_BYTES);
            sockaddr_in to[5];
            const int n = have_host ? (to[0] = host, 1) : candidates(to);
            for (int i = 0; i < n; i++) send_to(hi, to[i]);
            if (phase == 0) last_send = now;
            last_hello = now;
        } else if (phase == 1 && now - last_send > need_every) {
            Need nd;
            init_hdr(nd, P_NEED);
            for (int i = 0; i < CHUNKS; i++) if (!have[i]) nd.bits[i / 8] |= (u8)(1 << (i % 8));
            send_to(nd, host);
            last_send = now;
        } else if (phase == 2 && pack && pack_have != pack && pack_missing && now - pack_last > need_every) {
            // the custom level's chunks still missing, from the first of them on
            PackNeed pn;
            init_hdr(pn, P_PACKNEED);
            pn.pack = pack;
            pn.first = 0;
            while (pn.first < pack_got.size() && pack_got[pn.first]) pn.first++;
            for (u32 i = 0; i < 256 && pn.first + i < pack_got.size(); i++)
                if (!pack_got[pn.first + i]) pn.bits[i / 8] |= (u8)(1 << (i % 8));
            send_to(pn, host);
            pack_last = now;
        } else if (phase == 2 && now - last_send > 100) {
            Ready r;
            init_hdr(r, P_READY);
            r.pack = pack_have;
            r.delay = (u8)(forced_delay > 0 ? forced_delay : 0);
            r.rev = lobby_rev;
            r.rtt_host = (u16)(best < NO_RTT ? best : NO_RTT - 1);
            for (int j = 0; j < MAX_PLAYERS; j++) {
                r.rtt[j] = NO_RTT;
                if (j >= 1 && j < count && j != me && rm[j].direct) { r.direct |= (u8)(1 << j); r.rtt[j] = rm[j].rtt; }
            }
            send_to(r, host);
            last_send = now;
        }
        if (const int w = s_emote_req.exchange(0)) // this machine's quick chat: the host passes it on
            if (have_host && me > 0 && emote_show(me, w)) send_to(emote_pkt(me, w), host);
        std::string said;
        if (have_host && me > 0 && chat_next(me, said) && chat_show(me, said, 0)) send_to(chat_pkt(me, said), host);
        // to the other clients: punches to both their addresses, so both NATs open
        if (count && now - last_punch > 100) {
            last_punch = now;
            for (int j = 1; j < count; j++) {
                if (j == me || blocked(me, j)) continue;
                send_punch(j, rm[j].has_addr ? rm[j].addr : rm[j].pub, now, 0);
                if (!rm[j].has_addr && rm[j].lan.sin_addr.s_addr && !same_addr(rm[j].lan, rm[j].pub)) send_punch(j, rm[j].lan, now, 0);
                sockaddr_in own = rm[j].pub; // its own port at its public address: open when its router forwards it
                own.sin_port = rm[j].lan.sin_port;
                if (!rm[j].has_addr && own.sin_port && !same_addr(own, rm[j].pub) && !same_addr(own, rm[j].lan)) send_punch(j, own, now, 0);
            }
        }
        while (int n = recv_one(buf, sizeof buf, from)) {
            const u8 type = buf[4];
            if (type == P_PUNCH && n < (int)sizeof(Punch)) { // the host's (no slot): it opens the way, and says from where
                if (!have_host && !relay_only && member_present(0) && virt_slot(from) < 0 && !same_addr(from, seen)) {
                    const sockaddr_in pub = from_addr4(s_mm.info.m[0].pub), lan = from_addr4(s_mm.info.m[0].lan);
                    if (from.sin_addr.s_addr == pub.sin_addr.s_addr || from.sin_addr.s_addr == lan.sin_addr.s_addr) {
                        seen = from;
                        plog("netplay: the host's punches come from %s\n", addr_str(from).c_str());
                    }
                }
                continue;
            }
            if (type == P_PUNCH) {
                Punch p = read_pkt<Punch>(buf, n);
                int j = p.slot;
                if (j < 1 || j >= count || j == me || rm[j].id != p.id || blocked(me, j)) continue;
                if (!rm[j].has_addr) plog("netplay: player %d answers at %s\n", j + 1, addr_str(from).c_str());
                rm[j].heard = rm[j].has_addr = true;
                rm[j].addr = from;
                if (p.heard && !rm[j].direct) { rm[j].direct = true; plog("netplay: player %d reached directly\n", j + 1); }
                if (p.t) send_punch(j, from, 0, p.t); // answer at once: the ping
                if (p.t_echo) {
                    u32 rtt = now_ms() - p.t_echo;
                    if (rtt < rm[j].rtt) rm[j].rtt = (u16)rtt;
                }
                continue;
            }
            if (!have_host && (type == P_WELCOME || type == P_REJECT)) {
                sockaddr_in to[5];
                const int nc = candidates(to);
                // a direct answer may come from another port of an address that was tried (the host's NAT gives each
                // destination a port of its own): that port is the one to use
                for (int i = 0; i < nc && !have_host; i++)
                    if (same_addr(from, to[i]) || (virt_slot(to[i]) < 0 && virt_slot(from) < 0 && from.sin_addr.s_addr == to[i].sin_addr.s_addr)) {
                        host = from;
                        have_host = true;
                        plog("netplay: the host answers at %s\n", addr_str(from).c_str());
                    }
            }
            if (!have_host || !same_addr(from, host)) continue;
            last_rx = now;
            if (type == P_EMOTE) {
                const Emote e = read_pkt<Emote>(buf, n);
                if (e.player != me) emote_show(e.player, e.what);
                continue;
            }
            if (type == P_CHAT) {
                const Chat c = read_pkt<Chat>(buf, n);
                if (c.player != me) chat_show(c.player, chat_clean(c.text, sizeof c.text), 0);
                continue;
            }
            if (type == P_REJECT) {
                Reject r = read_pkt<Reject>(buf, n);
                r.reason[sizeof r.reason - 1] = 0;
                fail(r.reason);
                return false;
            }
            if (type == P_BYE) { fail("The host closed the game."); return false; }
            if (type == P_WELCOME && n >= (int)sizeof(Welcome)) {
                Welcome w = read_pkt<Welcome>(buf, n);
                u32 rtt = now_ms() - w.t_echo;
                if (rtt < best) best = rtt;
                cpi = w.cpi;
                widescreen = w.widescreen != 0;
                analog = w.analog != 0;
                if (!welcomes) { me = w.slot; plog("netplay: joined as player %d\n", me + 1); }
                if (phase == 0 && ++welcomes >= 5) {
                    phase = 1;
                    last_send = 0;
                    plog("netplay: connected, ping %u ms\n", best);
                }
                if (phase == 0) last_send = 0; // next ping right away
            } else if (type == P_CARD && phase == 1 && n >= (int)sizeof(CardChunk)) {
                CardChunk ch = read_pkt<CardChunk>(buf, n);
                if (ch.index < CHUNKS && !have[ch.index]) {
                    memcpy(&img[(size_t)ch.index * CHUNK], ch.data, CHUNK);
                    have[ch.index] = true;
                    missing--;
                }
            } else if (type == P_PACK && n >= (int)sizeof(PackChunk)) {
                const PackChunk c = read_pkt<PackChunk>(buf, n);
                if (!pack || c.pack != pack || pack_have == pack || c.index >= pack_got.size() || pack_got[c.index]) continue;
                const size_t at = (size_t)c.index * CHUNK;
                if (c.len > CHUNK || at + c.len > pack_buf.size()) continue;
                memcpy(&pack_buf[at], c.data, c.len);
                pack_got[c.index] = true;
                if (--pack_missing) continue;
                if (fnv(pack_buf.data(), pack_buf.size()) == pack) {
                    pack_have = pack;
                    s_rx_pack = pack_buf;
                    plog("netplay: the host's custom level is here (%zu bytes)\n", pack_buf.size());
                } else { // damaged on the way: again
                    plog("netplay: the host's custom level came damaged: asking again\n");
                    std::fill(pack_got.begin(), pack_got.end(), false);
                    pack_missing = pack_got.size();
                }
            } else if (type == P_LOBBY) {
                Lobby lb = read_pkt<Lobby>(buf, n);
                if (lb.pack != pack) { // the host's custom level: here already, or to get
                    pack = lb.pack;
                    pack_have = 0;
                    pack_buf.clear();
                    pack_got.clear();
                    pack_missing = 0;
                    s_rx_pack.clear();
                    if (pack && cd_has_pack(pack)) pack_have = pack;
                    else if (pack && lb.pack_bytes && lb.pack_bytes <= tbmap::MAX_PACKAGE_BYTES) {
                        pack_buf.assign(lb.pack_bytes, 0);
                        pack_got.assign((lb.pack_bytes + CHUNK - 1) / CHUNK, false);
                        pack_missing = pack_got.size();
                        plog("netplay: the host's battle is on a custom level this machine lacks: getting it (%u bytes)\n", lb.pack_bytes);
                    }
                }
                if (lb.count < 1 || lb.count > MAX_PLAYERS || lb.you < 1 || lb.you >= lb.count) continue;
                if (lobby_rev && (s16)(u16)(lb.rev - lobby_rev) < 0) continue; // overtaken by a newer one on the way
                lobby_rev = lb.rev;
                {
                    std::lock_guard<std::mutex> lk(s_pick_mtx);
                    s_room_battle = BattleSetup{(u8)(lb.battle[0] != 0), lb.battle[1], lb.battle[2], lb.battle[3], lb.battle[4]};
                }
                if (lb.you != me) plog("netplay: you are player %d now\n", lb.you + 1);
                me = lb.you;
                count = lb.count;
                for (int k = 0; k < count; k++) name_put(lb.name[k], lb.name[k], sizeof lb.name[k]);
                names_publish(lb.name, count);
                for (int j = 1; j < MAX_PLAYERS; j++) {
                    if (j >= count || lb.p[j].id != rm[j].id) { rm[j] = {}; rm[j].rtt = NO_RTT; }
                    if (j >= count || j == me) continue;
                    rm[j].id = lb.p[j].id;
                    rm[j].pub = from_net(lb.p[j].pub);
                    rm[j].lan = from_net(lb.p[j].lan);
                    // the host reaches that player through the server's relay: try its real addresses from the room
                    // first (without them the punches go through the relay too, which also works)
                    const int vs = virt_slot(rm[j].pub);
                    if (vs >= 0 && vs != s_mm.slot && member_present(vs)) {
                        rm[j].pub = from_addr4(s_mm.info.m[vs].pub);
                        const sockaddr_in ml = from_addr4(s_mm.info.m[vs].lan);
                        if (ml.sin_addr.s_addr) rm[j].lan = ml;
                    }
                }
            } else if (type == P_START && n >= (int)sizeof(Start) && phase == 2) {
                // a copy first: the same batch may hold another START, a broken one too; taken only for the room
                // this machine knows, as the player it is there
                const Start got = read_pkt<Start>(buf, n);
                if (!started && lobby_rev && got.rev == lobby_rev && got.you == me && got.players == count &&
                    got.players >= 2 && got.players <= MAX_PLAYERS && got.you >= 1 && got.you < got.players &&
                    got.delay >= 1 && got.delay <= MAX_DELAY) { st = got; started = true; }
            }
        }
        if (phase == 1 && !missing) { // the cards go in with the soft reset (the game is running on its own now)
            phase = 2;
            last_send = 0;
        }
        if (phase == 0 && !welcomes && s_mm.on) {
            // the relay is tried last: give it the same time as a direct connection
            if (!info_at && now - t0 > PEER_TIMEOUT) { fail("The matchmaking server stopped answering. Try again."); return false; }
            // a fresh reading: info_at was taken after `now`, a tick later in some loops (now - info_at wrapped around)
            if (info_at && now_ms() - info_at > RELAY_AFTER + PEER_TIMEOUT) {
                fail("No answer from the host of the room, not even through the matchmaking server.");
                return false;
            }
        } else if (phase == 0 && !welcomes && now - t0 > PEER_TIMEOUT) {
            fail("No answer from the host. Check the address, that the host is waiting, and the host's port forward / firewall.");
            return false;
        }
        if (welcomes && now - last_rx > PEER_TIMEOUT) { fail("The host stopped responding."); return false; }
        if (!started && !lobby_wait(2)) {
            Hdr bye = {MAGIC, P_BYE};
            if (have_host) for (int i = 0; i < 3; i++) send_to(bye, host);
            return false;
        }
    }
    s_players = st.players;
    s_slot = st.you;
    memcpy(s_relay, st.relay, sizeof s_relay);
    s_delay = st.delay;
    s_ref_want = st.ref != 0;
    s_battle = BattleSetup{(u8)(st.battle[0] != 0), st.battle[1], st.battle[2], st.battle[3], st.battle[4]};
    s_session_pack = st.pack;
    if (st.pack) plog("netplay: the battle is on the host's custom level\n");
    if (s_battle.on) plog("netplay: the host's battle: type %d, map %d, limit %d, toys %d\n", s_battle.type, s_battle.map, s_battle.limit, s_battle.toys);
    s_rules = MatchRules{(u8)(std::min)(st.rules & 3, 2), (u8)(st.rules >> 2 & 1)};
    plog("netplay: the host's rules: radar %d, others' stats %d\n", s_rules.radar, s_rules.stats);
    s_to[0] = host;
    s_has_to[0] = true;
    for (int j = 1; j < s_players; j++) {
        if (j == s_slot || relayed(s_slot, j)) continue;
        s_to[j] = rm[j].has_addr ? rm[j].addr : rm[j].pub;
        s_has_to[j] = true;
        s_alt[j][0] = rm[j].pub;
        s_alt[j][1] = rm[j].lan;
        // TB_NET_SPLIT (test harness): the two of a pair settle on different addresses for each other
        static const bool split = getenv("TB_NET_SPLIT") != nullptr;
        if (split && rm[j].lan.sin_addr.s_addr && !same_addr(rm[j].lan, rm[j].pub)) s_to[j] = j > s_slot ? rm[j].pub : rm[j].lan;
    }
    for (int j = 1; j < s_players; j++)
        if (j != s_slot) plog("netplay: player %d: %s\n", j + 1, relayed(s_slot, j) ? "relayed through the host" : addr_str(s_to[j]).c_str());
    for (int j = 0; j < s_players; j++) if (s_has_to[j] && virt_slot(s_to[j]) >= 0) s_mm.relayed = true;
    s_session = {cpi, widescreen, st.multitap != 0, analog};
    s_rx_cards = img;
    return true;
}

// ---------------------------------------------------------------- matchmaking
enum { M_HOST = 1, M_JOIN, M_QUICK, M_ROOM, M_CODE };

// --quick / --room / --code: the server puts this machine in a room; the room's member 0 hosts, the others join it
bool match_session(int mode, const std::string& code, const std::string& server, int port, int delay, u64 disc) {
    // --room still works without the server: an ordinary host (its players join by address)
    auto host_without = [&](const char* why) {
        plog("netplay: %s; hosting without a room code\n", why);
        s_mm = {};
        s_host_note = why;
        return host_session(port, delay, disc);
    };
    std::string name = server;
    int sport = tbm::DEFAULT_PORT;
    const size_t c = server.rfind(':');
    if (c != std::string::npos) { name = server.substr(0, c); sport = atoi(server.c_str() + c + 1); }
    if (name.empty() || sport <= 0 || sport > 65535) {
        if (mode == M_ROOM) return host_without("no matchmaking server is set");
        fail("Quick Match and room codes need a matchmaking server: set match_server in teambuddies.ini.");
        return false;
    }
    // the port players may have forwarded; another copy on this PC has it already: any port
    if (!open_socket(mode == M_CODE ? 0 : port)) {
        close_socket();
        if (!open_socket(0)) { fail("Cannot open a UDP socket."); return false; }
    }
    addrinfo hints = {}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(name.c_str(), std::to_string(sport).c_str(), &hints, &res) != 0 || !res) {
        if (mode == M_ROOM) return host_without("the matchmaking server's name was not found");
        fail(("Cannot find the matchmaking server \"" + name + "\".").c_str());
        return false;
    }
    s_mm = {};
    s_mm.on = true;
    s_mm.quick = mode == M_QUICK;
    memcpy(&s_mm.server, res->ai_addr, sizeof s_mm.server);
    freeaddrinfo(res);
    std::random_device rd;
    s_mm.ticket = ((u64)rd() << 32 | rd()) | 1;
    s_mm.lan.port = htons((u_short)bound_port());
    inet_pton(AF_INET, local_ip().c_str(), &s_mm.lan.ip);
    tbm::Find f;
    mm_hdr(f, tbm::T_FIND);
    f.ticket = s_mm.ticket;
    f.mode = mode == M_QUICK ? tbm::MODE_QUICK
           : mode == M_ROOM ? (s_listed ? tbm::MODE_PUBLIC : tbm::MODE_CREATE) : tbm::MODE_JOIN;
    if (mode == M_CODE) memcpy(f.code, code.data(), code.size() < (size_t)tbm::CODE_LEN ? code.size() : (size_t)tbm::CODE_LEN);
    f.build = build_id();
    f.disc = disc;
    f.lan = s_mm.lan;
    set_title("Team Buddies - %s: asking the matchmaking server...", mode == M_QUICK ? "Quick Match" : mode == M_ROOM ? "New room" : code.c_str());
    publish([&](LobbyInfo& L) {
        L.stage = LOBBY_SEARCHING;
        L.host = mode == M_ROOM;
        L.quick = mode == M_QUICK;
        L.code = mode == M_CODE ? code : "";
    });
    const u32 t0 = now_ms();
    u32 last = 0;
    u8 buf[2048];
    sockaddr_in from;
    while (!s_mm.joined) {
        const u32 now = now_ms();
        if (now - last >= 500 || f.cookie != s_mm.cookie) { // at once with the cookie it asked for
            f.cookie = s_mm.cookie;
            mm_raw(&f, sizeof f);
            last = now;
        }
        while (recv_one(buf, sizeof buf, from)) {} // the server's answers are handled on the way; nobody else knows us yet
        if (const char* why = mm_fatal()) {
            if (mode != M_ROOM) { fail(why); return false; }
            plog("netplay: %s\n", why);
            return host_without("the matchmaking server refused");
        }
        if (now - t0 > FIND_WAIT) {
            if (mode == M_ROOM) return host_without("the matchmaking server did not answer");
            fail("The matchmaking server does not answer. Try again later, or host / join by address.");
            return false;
        }
        if (!lobby_wait(20)) return false;
    }
    plog("netplay: room %s (%s), member %d\n", s_mm.code, s_mm.quick ? "Quick Match" : "code", s_mm.slot);
    s_host_note.clear();
    return s_mm.slot == 0 ? host_session(port, delay, disc) : join_session("", delay, disc);
}

// ---------------------------------------------------------------- per frame
void store(int slot, u32 frame, const NetInput& in) {
    s_in[slot][frame % RING] = in;
    s_in_frame[slot][frame % RING] = frame;
    s_in_at[slot][frame % RING] = now_us();
}
bool have_input(int slot, u32 frame) { return s_in_frame[slot][frame % RING] == frame; }

bool dropped(int j) { return (s_drop >> j) & 1; }
bool gone(int j) { return (s_gone >> j) & 1; }

// the first frame, from the current one on, that player k's input is not here for (a gone player: its last at most)
u32 known_upto(int k) {
    u32 f = s_frame;
    const u32 end = gone(k) ? s_from[k] : s_frame + RING / 2;
    while (f < end && have_input(k, f)) f++;
    return f < end ? f : end;
}

// a dropped player's inputs up to frame `end` (not included), as many as a packet holds, to one machine
void pass_on(int k, u32 end, const sockaddr_in& to) {
    u32 first = end;
    while (first > 0 && end - first < (u32)IN_MAX && have_input(k, first - 1)) first--;
    if (first == end) return;
    InputPkt p;
    init_hdr(p, P_INPUT);
    p.slot = (u8)k;
    p.first = first;
    p.count = (u8)(end - first);
    for (u32 f = first; f < end; f++) p.in[f - first] = s_in[k][f % RING];
    send_to(p, to);
}

// players as the log names them: "3", "2+4+5+6", "nobody"
std::string who(u8 m) {
    std::string s;
    for (int j = 0; j < MAX_PLAYERS; j++)
        if ((m >> j) & 1) {
            if (!s.empty()) s += '+';
            s += (char)('1' + j);
        }
    return s.empty() ? "nobody" : s;
}

// to every player this machine reaches directly (relayed ones get it from the host)
// ---- the ping chip: display only
const sockaddr_in& ping_route(int j) { return relayed(s_slot, j) ? s_to[0] : s_to[j]; }

void ping_publish(u32 now) { // the chip's copy: the middle one of the last round trips of each player
    {
        u8 out = 0;
        for (int j = 0; j < s_players; j++) if (dropped(j) || gone(j)) out |= (u8)(1 << j);
        std::lock_guard<std::mutex> lock(s_ping_mtx);
        s_out_info = out;
    }
    PingInfo info;
    info.players = s_players;
    info.me = s_slot;
    if (s_ref.on) { // with a referee: every player's round trip to the server, this machine's own too
        info.me = -1;
        for (int j = 0; j < s_players; j++) {
            if (gone(j)) continue;
            const u32 v = j == s_slot ? s_ref.rtt : s_ref.rtts[j];
            info.ms[j] = v == 0xFFFF ? -1 : (int)v;
            info.via[j] = 2;
            info.stall[j] = s_stall_at[j] && now - s_stall_at[j] < STALL_SHOWN;
            info.there[j] = true;
        }
        std::lock_guard<std::mutex> lock(s_ping_mtx);
        s_ping_info = info;
        return;
    }
    for (int j = 0; j < s_players; j++) {
        if (j == s_slot || dropped(j)) continue;
        const int n = (int)std::min<u32>(s_ping_n[j], PING_KEPT);
        if (n) {
            u16 v[PING_KEPT];
            std::copy(s_ping_hist[j], s_ping_hist[j] + n, v);
            std::sort(v, v + n);
            info.ms[j] = v[n / 2];
        }
        info.via[j] = relayed(s_slot, j) ? 1 : s_has_to[j] && virt_slot(s_to[j]) >= 0 ? 2 : 0;
        info.stall[j] = s_stall_at[j] && now - s_stall_at[j] < STALL_SHOWN;
        info.there[j] = s_ping_n[j] != 0 || s_ping_asked[j] < PING_SILENT; // never answered: an older build
    }
    std::lock_guard<std::mutex> lock(s_ping_mtx);
    s_ping_info = info;
}

void ping_send() { // once a second: asks every other player
    const u32 now = now_ms();
    if (now - s_ping_at < PING_EVERY) return;
    s_ping_at = now;
    if (s_ref.on) { ping_publish(now); return; } // nobody to ask: the referee passes the numbers on
    Ping p;
    init_hdr(p, P_PING);
    p.from = (u8)s_slot;
    p.t = now ? now : 1;
    for (int j = 0; j < s_players; j++) {
        if (j == s_slot || dropped(j) || !s_has_to[relayed(s_slot, j) ? 0 : j]) continue;
        p.to = (u8)j;
        send_to(p, ping_route(j));
        if (s_ping_asked[j] < PING_SILENT) s_ping_asked[j]++;
    }
    ping_publish(now);
}

void ping_got(int k, const Ping& p) { // from player k's address
    if (p.from >= s_players || p.to >= s_players || p.from == s_slot || dropped(p.from)) return;
    if (p.to != s_slot) { // the host passes it on, for a pair that only reaches each other through it
        if (s_slot == 0 && p.from == k && p.to != k && !dropped(p.to) && s_has_to[p.to]) send_to(p, s_to[p.to]);
        return;
    }
    if (p.from != k && k != 0) return; // only the host passes on
    if (p.t) { // asked: answered at once
        Ping a;
        init_hdr(a, P_PING);
        a.from = (u8)s_slot;
        a.to = p.from;
        a.t_echo = p.t;
        send_to(a, ping_route(p.from));
        return;
    }
    const u32 rtt = now_ms() - p.t_echo;
    if (rtt > 5000) return;
    s_ping_hist[p.from][s_ping_n[p.from]++ % PING_KEPT] = (u16)rtt;
}

void send_inputs() {
    s_sent_at = now_ms();
    ping_send();
    InputPkt p;
    init_hdr(p, P_INPUT);
    p.slot = (u8)s_slot;
    u32 last = s_local_upto;
    u32 first = last >= (u32)IN_MAX - 1 ? last - (IN_MAX - 1) : 0;
    p.first = first;
    p.count = (u8)(last - first + 1);
    for (u32 f = first; f <= last; f++) p.in[f - first] = s_in[s_slot][f % RING];
    p.hash_frame = s_last_hash_frame;
    p.hash = s_last_hash_frame ? s_my_hash[(s_last_hash_frame / HASH_EVERY) % 64] : 0;
    p.drop = s_drop;
    if (s_slot == 0) {
        p.gone = s_gone;
        p.left = s_left;
        for (int k = 1; k < s_players; k++) if (gone(k)) p.from[k] = s_from[k];
    } else {
        p.deaf = s_deaf;
        if (s_deaf != s_deaf_told) {
            plog("netplay: frame %u: tells the host it does not hear %s (was %s)\n", s_frame, who(s_deaf).c_str(),
                 who(s_deaf_told).c_str());
            s_deaf_told = s_deaf;
        }
        for (int k = 1; k < s_players; k++) if (dropped(k)) p.from[k] = known_upto(k);
    }
    if (s_hand_set)
        for (int j = 0; j < s_players; j++)
            if (j != s_slot && !dropped(j)) p.hand[j] = (u8)std::min<u32>((s_hand[j] >> 8) + 1, 255);
    for (int j = 0; j < s_players; j++)
        if (j != s_slot && s_has_to[j] && !dropped(j) && !relayed(s_slot, j)) send_to(p, s_to[j]);
    if (!s_drop) return;
    // a dropped player's last inputs must be the same everywhere: the clients give the host what they have of them,
    // the host settles the last frame and gives the clients what they lack
    for (int k = 1; k < s_players; k++) {
        if (!dropped(k)) continue;
        if (s_slot != 0) {
            if (!gone(k)) pass_on(k, known_upto(k), s_to[0]);
        } else if (gone(k)) {
            for (int c = 1; c < s_players; c++)
                if (c != k && !dropped(c) && s_has_to[c] && s_report[c][k] < s_from[k]) pass_on(k, s_from[k], s_to[c]);
        }
    }
}

void send_bye_to(int j, const char* reason, u8 kind, int times) {
    Bye bye;
    init_hdr(bye, P_BYE);
    snprintf(bye.reason, sizeof bye.reason, "%s", reason);
    bye.kind = kind;
    for (int i = 0; i < times; i++) send_to(bye, s_to[j]);
}

// to everyone still in the session (before it began: to everyone)
void send_bye(const char* reason, u8 kind = BYE_LEFT) {
    if (s_ref.on && s_active) ref_bye();
    const u8 skip = s_active ? s_drop : 0;
    for (int j = 0; j < s_players; j++)
        if (j != s_slot && s_has_to[j] && !((skip >> j) & 1)) send_bye_to(j, reason, kind, 3);
}

// where the game keeps player i of a battle (+12 its number, +14 its pad); g_six: the moved table (six.cpp)
const u32 PLAYER_SIZE = 316;
u32 player_at(u32 i) { return (g_six ? 0x8000A400u : ra(0x800BA764u)) + PLAYER_SIZE * i; }

// The pause menu listens to the player who paused and to nobody else. When that player is out (the bits), nobody could
// end the pause any more: the menu goes to player `next`, from its first page.
void pass_pause(u32 out, u32 next) {
    const u32 STATE = ra(0x800BDF8Cu), WHO = ra(0x800BDFA0u), PAGE = ra(0x800BC2A4u), ROW = ra(0x800BC2A0u);
    if (mem_read32(STATE) != 2) return;            // 2: paused
    const u32 off = mem_read32(WHO) - player_at(0); // nobody (0): CONTROLLER REMOVED, which listens to everyone
    if (off % PLAYER_SIZE || off / PLAYER_SIZE >= (u32)MAX_PLAYERS || !((out >> (off / PLAYER_SIZE)) & 1)) return;
    plog("netplay: player %u paused and is out: player %u has the pause menu\n", off / PLAYER_SIZE + 1, next + 1);
    mem_write32(WHO, player_at(next));
    mem_write32(PAGE, 0);
    mem_write16(ROW, 0);
}

// After a session ended by itself the game goes on offline. In a match the other players' pads stay plugged in with
// nothing pressed: a pad that goes away stops the match (CONTROLLER REMOVED) until it is back, which it never is. This
// machine's pad stays that of its own team. In the menus (not while they leave for a battle: BATTLE SELECT counts down
// from START first) the others are unplugged, this machine is player 1, and a six-player game becomes a normal one
// again. BATTLE SELECT starts no battle without the pads of its players: it goes back to TEAM SELECT, where they are not
// players any more. It takes the pads from the last battle's players (not those of a six-player one, which are
// elsewhere), so they are written there.
void keep_ghosts() {
    const u32 MNU_RUN = ra(0x800CF3BCu), MNU_STATE = ra(0x800CF3C0u), BS_COUNTDOWN = ra(0x800CD558u);
    if (!s_ghosts) return;
    const bool menus = rec_loaded_overlays().find("MNU") != std::string::npos;
    const bool leaving = mem_read32(MNU_RUN) == 2 || (mem_read32(MNU_STATE) == 2 && (s16)mem_read16(BS_COUNTDOWN) >= 0);
    if (s_warp || (menus && !leaving)) { // s_warp: the menus were not even there yet
        for (u32 p = 0; menus && p < 4; p++) mem_write8(ra(0x800BA764u) + PLAYER_SIZE * p + 14, (u8)p);
        s_ghosts = 0;
        six_session(0);
        return;
    }
    for (int p = 1; p < s_ghosts; p++) g_pads[p].connected = true;
    if (s_slot >= 0 && s_slot < s_ghosts) pass_pause(~(1u << s_slot), (u32)s_slot);
    if (s_slot <= 0 || s_slot >= s_ghosts) return;
    PadState &mine = g_pads[s_slot], &first = g_pads[0];
    mine.buttons = first.buttons;
    mine.lx = first.lx; mine.ly = first.ly; mine.rx = first.rx; mine.ry = first.ry;
    first.buttons = 0;
    first.lx = first.ly = first.rx = first.ry = 0x80;
}

// why = shown here; peer_why = what the other players are told (nullptr: they already know)
void end_session(const char* why, const char* peer_why, u8 kind = BYE_LEFT) {
    plog("netplay: session ended: %s\n", why);
    launcher_link_bye(why); // the launcher says it when it shows again
    if (peer_why) send_bye(peer_why, kind);
    else if (s_ref.on && s_active) ref_bye();   // no one left to tell but the server: it frees the room at once
    // in the party's screens nothing would go on offline: this machine leaves too, as a player who left (the game
    // restarts with its own settings and cards, and HOME opens the ONLINE screen)
    // so does a client that the host's DISBAND finds a screen behind (it has not run the host's yes yet)
    const bool party = s_active && (online_flow_party() || (s_slot != 0 && !strcmp(why, PARTY_CLOSED)));
    if (s_active) s_ghosts = s_players;
    s_active = false;
    keep_ghosts();   // this frame's pads too
    s_warp = false;
    s_gone_now = 0;
    set_title("Team Buddies - Offline (%s)", why);
    std::string msg = why; // over the picture: the game keeps running
    if (!msg.empty() && msg[0] >= 'a' && msg[0] <= 'z') msg[0] = (char)(msg[0] - 'a' + 'A');
    if (party) {
        s_party_over = true;
        online_menu_reopen(msg.c_str());
        msg += "\nThe party is over: back to the online menu.";
    } else {
        msg += s_exit_after ? "\nThe online session ended. Back to the launcher in a moment."
                            : "\nThe online session ended. The game continues offline.";
        if (s_exit_after) s_exit_at = now_ms() + 5000; // the note is read first
        if (card_borrowed()) msg += "\nSaves are not kept now: the memory cards were the host's.";
    }
    notice_show(msg.c_str(), 8);
}

// how far player j has come: the last frame its packet has a pad for
void note_upto(int j, const InputPkt& p) {
    if (!p.count) return;
    const u32 last = p.first + p.count - 1;
    if (last > s_rx_upto[j] && last <= s_frame + RING / 2) {
        Arrivals& a = s_arr[j];
        const u64 t = now_us();
        if (a.last_us) { // the first packet of a session only starts the count
            const u64 g = t - a.last_us;
            a.gaps++;
            a.frames += last - s_rx_upto[j];
            a.gap_sum += g;
            a.gap_sq += g * g;
            a.gap_max = (std::max)(a.gap_max, g);
        }
        a.last_us = t;
        s_rx_upto[j] = last;
    }
}

// how long a mismatch waits for the server's vote (a strict majority stays, the others are dropped)
const u32 VOTE_WAIT_MS = 2000;

void check_hashes() {
    int in = 0; // players still in, this machine too
    for (int j = 0; j < s_players; j++) in += j == s_slot || !dropped(j);
    bool mismatch = false;
    for (int j = 0; j < s_players; j++) {
        if (j == s_slot || dropped(j) || !s_peer_hash_frame[j]) continue;
        u32 f = s_peer_hash_frame[j];
        int k = (f / HASH_EVERY) % 64;
        if (s_my_hash_frame[k] != f) continue; // not there yet (or too old)
        if (s_my_hash[k] != s_peer_hash[j]) {
            if (s_ref.on && s_ref.vote && in >= 3) { // the server can find a majority: its word first
                mismatch = true;
                const u32 now = now_ms();
                if (!s_ref.desync_at) {
                    s_ref.desync_at = now | 1;
                    plog("netplay: fingerprints of players %d and %d differ at frame %u: waiting for the server's "
                         "vote\n", s_slot + 1, j + 1, f);
                }
                if ((s32)(now - s_ref.desync_at) < (s32)VOTE_WAIT_MS) continue; // (desync_at may be now + 1)
            }
            char b[128];
            snprintf(b, sizeof b, "desync at frame %u (the games of players %d and %d diverged)", f, s_slot + 1, j + 1);
            end_session(b, b, BYE_FATAL);
            return;
        }
        s_peer_hash_frame[j] = 0;
    }
    if (!mismatch && s_ref.desync_at) {
        plog("netplay: the fingerprints agree again (the server dropped who was out of step)\n");
        s_ref.desync_at = 0;
    }
}

void notice_player(int k, bool left) {
    char b[48];
    snprintf(b, sizeof b, left ? "Player %d left" : "Player %d disconnected", k + 1);
    notice_show(b);
}

// The host: player k is out of the session (left: it said goodbye; else its connection is gone). The others play on
// without it and learn it from the host's input packets. With nobody else left the session ends.
void host_drop(int k, bool left) {
    if (k <= 0 || k >= s_players || dropped(k)) return;
    if (s_ref.on) return; // the referee says who is out, at one frame for everyone
    bool others = false;
    for (int j = 1; j < s_players; j++) if (j != k && !dropped(j)) others = true;
    if (!others) {
        char why[64];
        snprintf(why, sizeof why, left ? "player %d left" : "connection to player %d lost", k + 1);
        end_session(why, left ? nullptr : "connection to the host lost", BYE_LOST);
        return;
    }
    const u8 bit = (u8)(1 << k);
    s_drop |= bit;
    if (left) s_left |= bit;
    s_peer_hash_frame[k] = 0;
    for (int c = 0; c < MAX_PLAYERS; c++) { s_report[c][k] = 0; s_ack[c] &= (u8)~bit; }
    s_drop_at[k] = s_bye_at[k] = now_ms();
    plog("netplay: player %d %s at frame %u: the others play on\n", k + 1, left ? "left" : "lost its connection", s_frame);
    notice_player(k, left);
    if (!left) send_bye_to(k, "connection to the other players lost", BYE_LOST, 3); // in case it still listens
}

// The host: a dropped player's last frame is settled once every client knows of the drop and the host has all the
// inputs any of them got from that player. From that frame on its pads are neutral, on every machine.
void settle(u32 now) {
    for (int k = 1; k < s_players; k++) {
        if (!dropped(k) || gone(k)) continue;
        const u32 upto = known_upto(k);
        bool ok = true;
        for (int c = 1; c < s_players && ok; c++)
            if (c != k && !dropped(c) && (!((s_ack[c] >> k) & 1) || s_report[c][k] > upto)) ok = false;
        if (ok) {
            s_gone |= (u8)(1 << k);
            s_from[k] = upto;
            plog("netplay: player %d's pads are neutral from frame %u\n", k + 1, upto);
        } else if (now - s_drop_at[k] > DROP_STALL) {
            end_session("the players fell out of step", "the players fell out of step", BYE_FATAL);
            return;
        }
    }
}

// a gone player's pad for the current frame (over anything of its own that came in late: the same everywhere)
void fill_gone() {
    const NetInput neutral = {0, 0x80, 0x80, 0x80, 0x80};
    for (int k = 1; k < s_players; k++)
        if (gone(k) && s_frame >= s_from[k]) store(k, s_frame, neutral);
}

// TB_NET_DEAF_LATE="700" (test harness): this client tells the host of a player it does not hear that much later
// (a slow machine whose word comes late); "750 4:650": of player 4 after 650 instead (a word that comes in parts)
u32 deaf_late(int j) {
    struct Late { u32 ms[MAX_PLAYERS] = {}; };
    static const Late late = [] {
        Late l;
        const char* e = getenv("TB_NET_DEAF_LATE");
        if (!e) return l;
        char* p = nullptr;
        const u32 all = (u32)strtoul(e, &p, 10);
        for (u32& m : l.ms) m = all;
        while (*p) { // " 4:650": player number, then its own wait; each round moves on or stops
            const long n = strtol(p, &p, 10);
            if (*p != ':') break;
            const u32 v = (u32)strtoul(p + 1, &p, 10);
            if (n >= 1 && n <= MAX_PLAYERS) l.ms[n - 1] = v;
        }
        return l;
    }();
    return late.ms[j];
}

// A client: the players it reaches directly and has not heard for PEER_TIMEOUT, whether it waits for their input or
// not (one that lost everyone names them all, so its own word is enough to find it)
u8 deaf_mask(u32 now) {
    u8 m = 0;
    for (int j = 1; j < s_players; j++)
        if (j != s_slot && !dropped(j) && s_has_to[j] && !relayed(s_slot, j) && now - s_last_rx[j] > PEER_TIMEOUT + deaf_late(j))
            m |= (u8)(1 << j);
    return m;
}

int count_bits(u8 b) {
    int c = 0;
    for (; b; b &= (u8)(b - 1)) c++;
    return c;
}

// The clients' word on players they reach directly and do not hear (DEAF_WAIT for all of it to come in): of the
// players in such pairs the one in the most is out (on a tie the higher number), again until no pair is left. A broken
// link between two costs one of them, not both; a player who lost everyone goes alone. A pair counts on the word of
// either of its two. A tie waits up to DEAF_WAIT more and is decided as soon as it breaks: a slow machine's word may
// still come, or come in parts (its links time out one by one, tens of ms apart), and a player cut from several then
// is in more pairs than anyone. A tie that never breaks (one broken link, either way) is decided after that.
// A session made through the server (room or Quick Match) puts nobody out for it: from the first word on, the host
// passes on what the two of such a pair send each other, as for a pair that never reached each other (START). A player
// the host does not hear either is still out by the host's own PEER_TIMEOUT.
void deaf_decide() {
    u8 pair[MAX_PLAYERS] = {};
    for (int k = 1; k < s_players; k++)
        for (int j = 1; j < s_players; j++)
            if (j != k && !dropped(k) && !dropped(j) && !relayed(k, j) && ((s_deaf_rep[k] >> j) & 1)) {
                pair[k] |= (u8)(1 << j);
                pair[j] |= (u8)(1 << k);
            }
    const u32 waited = now_ms() - s_deaf_at;
    if (s_mm.on) {
        memset(s_deaf_rep, 0, sizeof s_deaf_rep);
        s_deaf_at = 0;
        s_deaf_held = false;
        for (int a = 1; a < s_players; a++)
            for (int b = a + 1; b < s_players; b++)
                if ((pair[a] >> b) & 1) {
                    s_relay[a] |= (u8)(1 << b);
                    s_relay[b] |= (u8)(1 << a);
                    plog("netplay: players %d and %d do not hear each other: relayed through the host from frame %u (%u ms "
                         "after the first report)\n", a + 1, b + 1, s_frame, waited);
                }
        return;
    }
    if (waited <= 2 * DEAF_WAIT) {
        int most = 0, tied = 0;
        for (int k = 1; k < s_players; k++) {
            const int c = count_bits(pair[k]);
            if (c > most) { most = c; tied = 0; }
            if (c && c == most) tied++;
        }
        if (tied > 1) { // gather on
            if (!s_deaf_held)
                plog("netplay: a tie, %u ms after the first report: up to %u ms more\n", waited, 2 * DEAF_WAIT - waited);
            s_deaf_held = true;
            return;
        }
    }
    std::string l;
    for (int k = 1; k < s_players; k++)
        if (!dropped(k) && (s_deaf_rep[k] & ~s_drop)) l += " " + std::to_string(k + 1) + ":" + who((u8)(s_deaf_rep[k] & ~s_drop));
    plog("netplay: deciding at frame %u, %u ms after the first report, on what each does not hear:%s\n", s_frame, waited,
         l.c_str());
    memset(s_deaf_rep, 0, sizeof s_deaf_rep);
    s_deaf_at = 0;
    s_deaf_held = false;
    for (;;) {
        int out = 0, most = 0;
        for (int k = 1; k < s_players; k++) {
            const int c = count_bits(pair[k]);
            if (c > 0 && c >= most) { most = c; out = k; }
        }
        if (!out) return;
        plog("netplay: player %d is not heard by %d of the others\n", out + 1, most);
        host_drop(out, false);
        if (!s_active) return;
        for (int k = 0; k < MAX_PLAYERS; k++) pair[k] &= (u8)~(1 << out);
        pair[out] = 0;
    }
}

// A wait of over a second for player j's input: a chip over the picture says whom for and about how long until the
// game goes on anyway: a player not heard for PEER_TIMEOUT is out (outside the server, a pair that does not hear each
// other is decided DEAF_WAIT later; through it the pair is relayed at once). The time counts from the player's last
// word or from the wait's start, whichever is earlier. No frame is shown meanwhile, so the picture is shown again
// with the chip, 20 times a second. TB_SHOT_WAIT=ms (test harness): one screenshot of it once a wait is that long.
void wait_chip(int j, u32 now, u32 waited) {
    static u32 shown_at = 0;
    static const char* const shot_env = hidden_run() ? getenv("TB_SHOT_WAIT") : nullptr;   // hidden runs only
    static const u32 shot_at = shot_env ? (u32)atoi(shot_env) : 0;
    static bool shot_done = false;
    const u32 past = std::max<u32>(waited, now - s_last_rx[j]), after = PEER_TIMEOUT + (s_mm.on ? 0 : DEAF_WAIT);
    char b[96];
    if (past + 1000 <= after)
        snprintf(b, sizeof b, "Waiting for player %d\nThe game goes on in about %u s", j + 1,
                 (after - past + 999) / 1000);
    else snprintf(b, sizeof b, "Waiting for player %d\nThe game goes on in a moment", j + 1);
    notice_status(b);
    if (now - shown_at < 50) return;
    shown_at = now;
    const bool shot = shot_at && !shot_done && waited >= shot_at;
    shot_done |= shot;
    platform_reshow(shot);
}

void receive() {
    u8 buf[2048];
    sockaddr_in from;
    if (lag_ms()) lag_flush();
    while (int n = recv_one(buf, sizeof buf, from)) {
        int k = -1;
        for (int j = 0; j < s_players && k < 0; j++) if (j != s_slot && s_has_to[j] && same_addr(from, s_to[j])) k = j;
        // two clients on one network answer each other at the public and at the LAN address, and each may have
        // settled on a different one: a packet then comes from the address this machine does not send to
        for (int j = 1; j < s_players && k < 0; j++)
            if (j != s_slot && s_has_to[j] && (same_addr(from, s_alt[j][0]) || same_addr(from, s_alt[j][1]))) k = j;
        const u8 type = buf[4];
        if (k < 0) {
            if (type == P_HELLO && s_slot == 0) reject(from, "the game already started");
            continue;
        }
        if (dropped(k)) { // out of the session: nothing of it counts any more
            // it still plays (it did not hear, or its connection came back): the host tells it again, now and then
            const u32 now = now_ms();
            if (s_slot == 0 && !((s_left >> k) & 1) && now - s_bye_at[k] >= 1000) {
                s_bye_at[k] = now;
                send_bye_to(k, "connection to the other players lost", BYE_LOST, 1);
            }
            continue;
        }
        if (type == P_BYE) {
            Bye bye = read_pkt<Bye>(buf, n);
            bye.reason[sizeof bye.reason - 1] = 0;
            const char* fatal = bye.reason[0] ? bye.reason : "the players fell out of step";
            if (s_slot == 0) {
                if (bye.kind == BYE_FATAL) { end_session(fatal, fatal, BYE_FATAL); return; } // the host tells everyone
                if (!strcmp(bye.reason, PARTY_CLOSED) && online_flow_party()) { // a client saw this machine's yes
                    end_session("you disbanded the party", PARTY_CLOSED);    // first: the same frame comes here too
                    return;
                }
                host_drop(k, bye.kind != BYE_LOST);
                if (!s_active) return;
                continue;
            }
            if (k != 0) { // another player
                if (bye.kind != BYE_FATAL) continue; // it is gone: the host says how the session goes on
                end_session(fatal, nullptr);
                return;
            }
            if (s_ref.on && bye.kind != BYE_FATAL && strcmp(bye.reason, PARTY_CLOSED) && !online_flow_party()) {
                if (!s_ref.host_bye)
                    plog("netplay: the host said goodbye in a battle: the referee says from which frame it is out\n");
                s_ref.host_bye = true;
                continue; // (ref_sync: the battle goes on without it)
            }
            end_session(bye.reason[0] ? bye.reason : bye.kind == BYE_LOST ? "connection to the host lost" : "the host left", nullptr);
            return;
        }
        if (type == P_READY && s_slot == 0) { // START was lost
            s_start_pkt.you = (u8)k;
            send_to(s_start_pkt, from);
            continue;
        }
        if (type == P_EMOTE) { // quick chat: the host shows a player's and passes it on, a client shows the host's
            const Emote e = read_pkt<Emote>(buf, n);
            if (s_slot == 0 && k > 0 && emote_show(k, e.what))
                for (int j = 1; j < s_players; j++) if (j != k && !dropped(j)) send_to(emote_pkt(k, e.what), s_to[j]);
            if (s_slot != 0 && k == 0 && e.player != s_slot) emote_show(e.player, e.what);
            continue;
        }
        if (type == P_CHAT) { // typed chat: the same way
            const Chat c = read_pkt<Chat>(buf, n);
            const std::string t = chat_clean(c.text, sizeof c.text);
            if (s_slot == 0 && k > 0 && chat_show(k, t, CHAT_RELAY_GAP))
                for (int j = 1; j < s_players; j++) if (j != k && !dropped(j)) send_to(chat_pkt(k, t), s_to[j]);
            if (s_slot != 0 && k == 0 && c.player != s_slot) chat_show(c.player, t, 0);
            continue;
        }
        if (type == P_PING) { // the ping chip's echo
            if (n >= (int)sizeof(Ping)) ping_got(k, read_pkt<Ping>(buf, n));
            continue;
        }
        if (type != P_INPUT || n < (int)sizeof(InputPkt)) continue;
        InputPkt p = read_pkt<InputPkt>(buf, n);
        const int o = p.slot;
        if (o >= s_players || o == s_slot || p.count > IN_MAX) continue;
        if (o != k) { // another player's inputs, passed on
            u32 before = 0xFFFFFFFFu; // only frames before this one
            if (s_slot == 0) {
                if (!dropped(o) || gone(o)) continue; // the host: a dropped player's only, until its last frame is settled
            } else {
                if (k != 0) continue; // only the host passes on
                if (dropped(o)) { // not before the host settled its last frame, and nothing from there on
                    if (!gone(o)) continue;
                    before = s_from[o];
                }
            }
            for (int i = 0; i < p.count; i++) {
                u32 f = p.first + i;
                if (f < before && f + RING / 2 > s_frame && !have_input(o, f)) store(o, f, p.in[i]);
            }
            if (!dropped(o)) {
                s_last_rx[o] = now_ms();
                note_upto(o, p);
                if (p.hash_frame && p.hash_frame > s_peer_hash_frame[o]) { s_peer_hash_frame[o] = p.hash_frame; s_peer_hash[o] = p.hash; }
                // the host passes on a player this machine reaches directly: the two did not hear each other
                // (deaf_decide, a session through the server). From here on it goes through the host both ways.
                if (s_slot != 0 && !relayed(s_slot, o)) {
                    s_relay[s_slot] |= (u8)(1 << o);
                    s_relay[o] |= (u8)(1 << s_slot);
                    plog("netplay: frame %u: player %d is relayed through the host from now on\n", s_frame, o + 1);
                }
                if (s_mm.on && p.hand[s_slot]) s_peer_hand[o] = p.hand[s_slot]; // its word for keeping level
            }
            continue;
        }
        s_last_rx[k] = now_ms();
        note_upto(k, p);
        s_peer_hand[k] = p.hand[s_slot];
        for (int i = 0; i < p.count; i++) {
            u32 f = p.first + i;
            if (f + RING / 2 > s_frame && !have_input(k, f)) store(k, f, p.in[i]);
        }
        if (p.hash_frame && p.hash_frame > s_peer_hash_frame[k]) { s_peer_hash_frame[k] = p.hash_frame; s_peer_hash[k] = p.hash; }
        if (s_slot == 0) {
            // what this client knows of the dropped players
            const u8 ack = p.drop & s_drop;
            s_ack[k] |= ack;
            for (int j = 1; j < s_players; j++)
                if (((ack >> j) & 1) && p.from[j] <= s_frame + RING / 2 && p.from[j] > s_report[k][j]) s_report[k][j] = p.from[j];
            // players it reaches directly and does not hear any more: gathered from everyone, decided when all had
            // time to say so (one word does not undo another: a link that came back still broke for 10 s)
            if (!dropped(k)) {
                const u8 was = s_deaf_rep[k];
                s_deaf_rep[k] |= (u8)(p.deaf & ~s_drop & ~(1u << k) & ~1u);
                if (s_deaf_rep[k] != was) {
                    char t[48] = "no report pending";
                    if (s_deaf_at) snprintf(t, sizeof t, "%u ms after the first report", now_ms() - s_deaf_at);
                    plog("netplay: player %d says it does not hear %s (was %s), frame %u, %s\n", k + 1,
                         who(s_deaf_rep[k]).c_str(), who(was).c_str(), s_frame, t);
                }
                if (s_deaf_rep[k] && !s_deaf_at) { // 0 means none; never a time ahead of now (now - at would wrap)
                    const u32 t = now_ms();
                    s_deaf_at = t ? t : ~0u;
                }
            }
            // the host passes it on to the players this one cannot reach
            for (int j = 1; j < s_players; j++)
                if (j != k && !dropped(j) && relayed(k, j)) send_raw(buf, n, s_to[j]);
        } else if (k == 0 && !s_warp) {
            // the host's word on who is out (in the warp nobody's input counts yet: taken when the lockstep begins)
            if ((p.drop >> s_slot) & 1) { end_session("connection to the other players lost", nullptr); return; }
            for (int j = 1; j < s_players; j++) {
                const u8 bit = (u8)(1 << j);
                if ((p.drop & bit) && !dropped(j)) { // from here on only what the host passes on of this player counts
                    const bool left = (p.left & bit) != 0;
                    s_drop |= bit;
                    if (left) s_left |= bit;
                    s_peer_hash_frame[j] = 0;
                    plog("netplay: player %d %s: the others play on\n", j + 1, left ? "left" : "lost its connection");
                    notice_player(j, left);
                }
                if ((p.gone & s_drop & bit) && !gone(j)) {
                    s_gone |= bit;
                    s_from[j] = p.from[j];
                    plog("netplay: player %d's pads are neutral from frame %u\n", j + 1, s_from[j]);
                }
            }
        }
    }
    if (s_slot == 0 && s_active && s_deaf_at && (s_mm.on || now_ms() - s_deaf_at > DEAF_WAIT)) deaf_decide();
}

} // namespace

// ---------------------------------------------------------------- interface
bool online_args(OnlineMode mode, const std::string& address, std::vector<std::string>& args, std::string& why) {
    args.clear();
    if (netplay_active()) { why = "Already playing online."; return false; }
    std::string a = address;
    while (!a.empty() && a.back() == ' ') a.pop_back();
    while (!a.empty() && a.front() == ' ') a.erase(a.begin());
    const std::string port = std::to_string(g_settings.online_port);
    const bool server = !g_settings.match_server.empty();
    if (mode == ONLINE_QUICK) {
        if (!server) { why = "Quick Match needs a matchmaking server: set match_server in teambuddies.ini."; return false; }
        args = {"--quick", port};
        return true;
    }
    if (mode == ONLINE_HOST) {
        args = {server ? "--room" : "--host", port};
        return true;
    }
    if (mode == ONLINE_LISTED) { // offered only once the server answered the room list
        if (!server) {
            why = "A listed room needs a matchmaking server: set match_server in teambuddies.ini.";
            return false;
        }
        args = {"--listed", port};
        return true;
    }
    if (a.empty()) { why = server ? "Enter the room code or the host's address." : "Enter the host's address."; return false; }
    // a room code (with a server; without one it can only be a host name)
    std::string code = a;
    bool is_code = server && code.size() == (size_t)tbm::CODE_LEN;
    for (char& ch : code) {
        ch = (char)toupper((u8)ch);
        if (!ch || !strchr(tbm::CODE_ALPHABET, ch)) is_code = false;
    }
    if (is_code) { args = {"--code", code}; return true; }
    // only plain host names / IPs reach the command line
    for (char ch : a)
        if (!isalnum((u8)ch) && ch != '.' && ch != '-' && ch != ':' && ch != '[' && ch != ']') { why = "The address contains invalid characters."; return false; }
    g_settings.online_address = a;
    args = {"--join", a.find(':') == std::string::npos ? a + ":" + port : a};
    return true;
}

bool netplay_active() { return s_active; }
PingInfo netplay_pings() {
    std::lock_guard<std::mutex> lock(s_ping_mtx);
    return s_ping_info;
}
NetPlayers netplay_players() {
    NetPlayers r;
    if (!s_active) return r;
    std::lock_guard<std::mutex> lock(s_ping_mtx);
    const PingInfo& pi = s_ping_info;
    r.count = std::clamp(s_players, 0, MAX_PLAYERS);
    r.me = s_slot;
    r.referee = pi.me < 0;
    for (int k = 0; k < r.count; k++) {
        NetPlayer& p = r.p[k];
        p.named = s_names[k][0] != 0;
        if (p.named) memcpy(p.name, s_names[k], NAME_BYTES);
        else snprintf(p.name, sizeof p.name, "Player %d", k + 1);
        p.me = k == s_slot;
        p.host = k == 0;
        p.out = (s_out_info >> k) & 1;
        p.ms = pi.ms[k];
        p.via = pi.via[k];
        p.stall = pi.stall[k];
    }
    return r;
}
u32 netplay_frame() { return s_active ? s_frame : 0; }
bool netplay_warping() { return s_active && s_warp; }
bool netplay_rushing() { return s_active && !s_warp && s_ref.on && s_ref.rush; }
double netplay_ref_hz() { return s_active && s_ref.on && !s_ref.free_clock ? 1e6 / tbm::REF_TICK_US : 0; }
bool netplay_ghosts() { return s_ghosts != 0; }
int netplay_local_slot() { return s_active || s_ghosts ? s_slot : 0; }
// the player is out of the session: its pad stays neutral (the same answer on every machine, frame by frame)
bool netplay_player_gone(int slot) { return s_active && slot >= 0 && slot < MAX_PLAYERS && ((s_gone_now >> slot) & 1); }

// ---------------------------------------------------------------- the room list (ONLINE > ROOM LIST)
// LIST every 2 s (and at once with a new cookie), answered with ROOMS, from a thread of its own with its own socket
// while the screen is open, so a slow name lookup never holds the game. An older server does not answer LIST: after
// LIST_QUIET the screen says so and offers no listed room; it keeps asking meanwhile.
namespace {
const u32 LIST_EVERY = 2000, LIST_QUIET = 5000, LIST_POLL_US = 100000;
struct ListJob {
    std::atomic<bool> stop{false};
    std::mutex m;
    RoomListInfo info;
};
std::shared_ptr<ListJob> s_list; // the game thread's; a stopped job's thread ends by itself

void list_set(ListJob& job, const std::function<void(RoomListInfo&)>& f) {
    std::lock_guard<std::mutex> lk(job.m);
    f(job.info);
}

void list_ask(ListJob& job, SOCKET sk, const sockaddr_in& to, u64 build, u64 disc) {
    std::random_device rd;
    tbm::List q;
    mm_hdr(q, tbm::T_LIST);
    q.ticket = ((u64)rd() << 32 | rd()) | 1;
    q.build = build;
    q.disc = disc;
    const u32 t0 = now_ms();
    u32 last = 0;
    bool sent = false, again = false, heard = false;
    u8 buf[512];
    while (!job.stop) {
        const u32 now = now_ms();
        if (!sent || again || now - last >= LIST_EVERY) {
            sendto(sk, (const char*)&q, sizeof q, 0, (const sockaddr*)&to, sizeof to);
            last = now;
            sent = true;
            again = false;
        }
        if (!heard && now - t0 >= LIST_QUIET)
            list_set(job, [](RoomListInfo& i) { if (i.state == ROOMS_ASKING) i.state = ROOMS_NO_ANSWER; });
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(sk, &rf);
        timeval tv = {0, (int)LIST_POLL_US};
        if (select((int)sk + 1, &rf, nullptr, nullptr, &tv) <= 0) continue;
        sockaddr_in from = {};
        socklen_t fl = sizeof from;
        const int n = (int)recvfrom(sk, (char*)buf, sizeof buf, 0, (sockaddr*)&from, &fl);
        if (n < (int)(sizeof(tbm::Header) + 8) || !same_addr(from, to)) continue;
        tbm::Header h;
        u64 ticket;
        memcpy(&h, buf, sizeof h);
        memcpy(&ticket, buf + sizeof h, 8);
        if (h.magic != tbm::MAGIC || h.version != tbm::VERSION || ticket != q.ticket) continue;
        if (h.type == tbm::T_COOKIE && n == (int)sizeof(tbm::Cookie)) {
            tbm::Cookie c;
            memcpy(&c, buf, sizeof c);
            q.cookie = c.cookie;
            again = true;
        } else if (h.type == tbm::T_ROOMS && n == (int)sizeof(tbm::Rooms)) {
            tbm::Rooms r;
            memcpy(&r, buf, sizeof r);
            q.cookie = r.cookie;
            if (!heard) plog("netplay: room list: %d listed rooms\n", (int)r.total);
            heard = true;
            list_set(job, [&](RoomListInfo& i) {
                i.state = ROOMS_OK;
                i.total = r.total;
                i.rooms.clear();
                for (int k = 0; k < r.count && k < tbm::LIST_ROOMS; k++) {
                    ListedRoomInfo room;
                    for (int j = 0; j < tbm::CODE_LEN; j++) {
                        const char ch = r.r[k].code[j];
                        room.code += ch && strchr(tbm::CODE_ALPHABET, ch) ? ch : '?';
                    }
                    room.players = r.r[k].players;
                    if (room.code.find('?') == std::string::npos) i.rooms.push_back(room);
                }
            });
        }
    }
}

void list_thread(std::shared_ptr<ListJob> job, std::string server, u64 build, u64 disc) {
    std::string name = server;
    int sport = tbm::DEFAULT_PORT;
    const size_t c = server.rfind(':');
    if (c != std::string::npos) { name = server.substr(0, c); sport = atoi(server.c_str() + c + 1); }
#ifdef _WIN32
    WSADATA wd;
    const bool wsa = WSAStartup(MAKEWORD(2, 2), &wd) == 0;
#else
    const bool wsa = true;
#endif
    addrinfo hints = {}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    sockaddr_in to = {};
    SOCKET sk = INVALID_SOCKET;
    if (wsa && !name.empty() && sport > 0 && sport <= 65535 &&
        getaddrinfo(name.c_str(), std::to_string(sport).c_str(), &hints, &res) == 0 && res) {
        memcpy(&to, res->ai_addr, sizeof to);
        freeaddrinfo(res);
        sk = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    }
    if (sk == INVALID_SOCKET) {
        plog("netplay: room list: the matchmaking server \"%s\" was not found\n", server.c_str());
        list_set(*job, [](RoomListInfo& i) { i.state = ROOMS_NO_SERVER; });
    } else {
        list_ask(*job, sk, to, build, disc);
        closesocket(sk);
    }
#ifdef _WIN32
    if (wsa) WSACleanup();
#endif
}
} // namespace

void netplay_room_list(bool on) {
    if (on == (s_list != nullptr)) return;
    if (!on) {
        s_list->stop = true;
        s_list.reset();
        return;
    }
    s_list = std::make_shared<ListJob>();
    if (g_settings.match_server.empty()) { s_list->info.state = ROOMS_NO_SERVER; return; }
    std::thread(list_thread, s_list, g_settings.match_server, build_id(), s_disc).detach();
}

RoomListInfo netplay_rooms() {
    if (!s_list) return RoomListInfo{};
    std::lock_guard<std::mutex> lk(s_list->m);
    return s_list->info;
}

// ---------------------------------------------------------------- the waiting room
// the socket, the router's port forward and the server's room let go (the session over, or never begun)
static void end_net() {
    int p, g;
    {
        std::lock_guard<std::mutex> l(s_upnp_mx);
        p = s_upnp_port;
        g = s_upnp_gen;
        s_upnp_port = 0;
    }
    s_upnp_cv.notify_all(); // its renewal ends
    // the router may take a while; a later session's forward (another owner) stays
    if (p) std::thread([p, g] { port_forward(p, false, std::string(), nullptr, g, nullptr); }).detach();
    mm_leave();
    s_mm = {};
    close_socket();
}

static void lobby_thread(int mode, std::string target, std::string server, int port, int delay) {
    t_lobby = true;
    const bool ok = mode == M_HOST ? host_session(port, delay, s_disc)
                  : mode == M_JOIN ? join_session(target, delay, s_disc)
                  : match_session(mode, target, server, port, delay, s_disc);
    if (!ok) {
        end_net();
        set_title("Team Buddies");
        publish([](LobbyInfo& L) { L.stage = L.error.empty() ? LOBBY_OFF : LOBBY_FAILED; });
    } else if (!s_cancel) {
        // the waiting room says so for a few frames: that picture stays up while the game restarts into the session
        publish([](LobbyInfo& L) { L.stage = LOBBY_STARTING; });
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
    }
    s_worker_ok = ok;
    s_worker_done = true; // after everything above (seq_cst): lobby_poll joins
}

// the game thread, every frame: the lobby's window title; once the lobby thread is done, the session begins
static void lobby_poll() {
    std::string t;
    {
        std::lock_guard<std::mutex> lk(s_lobby_mtx);
        if (s_title != s_title_shown) t = s_title_shown = s_title;
    }
    if (!t.empty()) platform_set_title(t.c_str());
    if (!s_worker.joinable() || !s_worker_done) return;
    s_worker.join();
    s_worker_done = false;
    const bool ok = s_worker_ok, cancelled = s_cancel.exchange(false);
    s_worker_ok = false;
    if (ok && !cancelled) {
        s_pending_start = true;
        plog("netplay: everyone is in: the game restarts into the session\n");
        machine_request_reset(); // netplay_machine_reset() does the rest
        return;
    }
    if (ok) { send_bye(""); end_net(); } // left just as it started: the others are told
    if (cancelled) publish([](LobbyInfo& L) { L = LobbyInfo{}; });
}

// the next soft reset begins the session: everyone at power-on with the same settings, cards and first inputs
static void activate() {
    s_active = true;
    s_warp = true;
    ref_reset(s_ref_want && s_mm.on && s_mm.joined);
    if (s_ref.on) s_mm.relayed = true; // the binding is kept alive (mm_tick)
    memset(s_ping_n, 0, sizeof s_ping_n);
    memset(s_ping_asked, 0, sizeof s_ping_asked);
    memset(s_stall_at, 0, sizeof s_stall_at);
    s_ping_at = 0;
    s_lagged.clear();
    {
        std::lock_guard<std::mutex> lock(s_ping_mtx);
        std::string who;
        for (int k = 0; k < s_players && k < MAX_PLAYERS; k++)
            who += (k ? ", " : "") + std::to_string(k + 1) + " " + (s_names[k][0] ? s_names[k] : "-");
        plog("netplay: players %s\n", who.c_str());
    }
    { std::lock_guard<std::mutex> lock(s_ping_mtx); s_ping_info = PingInfo{}; s_out_info = 0; }
    s_frame = 0;
    memset(s_in_frame, 0xFF, sizeof s_in_frame);
    memset(s_my_hash_frame, 0, sizeof s_my_hash_frame);
    s_last_hash_frame = 0;
    for (int j = 0; j < MAX_PLAYERS; j++) { s_last_rx[j] = now_ms(); s_peer_hash_frame[j] = 0; }
    s_drop = s_gone = s_left = s_deaf = s_deaf_told = s_gone_now = 0;
    memset(s_deaf_rep, 0, sizeof s_deaf_rep);
    s_deaf_at = 0;
    s_deaf_held = false;
    memset(s_from, 0, sizeof s_from);
    memset(s_ack, 0, sizeof s_ack);
    memset(s_hand, 0, sizeof s_hand);
    memset(s_peer_hand, 0, sizeof s_peer_hand);
    s_hand_set = false;
    memset(s_report, 0, sizeof s_report);
    memset(s_drop_at, 0, sizeof s_drop_at);
    memset(s_bye_at, 0, sizeof s_bye_at);
    memset(s_rx_upto, 0, sizeof s_rx_upto);
    memset(s_arr, 0, sizeof s_arr);
    s_stat_t0_us = 0;
    s_sent_at = 0;
    platform_loading_reset(); // the machine was just reset on every player's side: the same from here on
    // the first `delay` frames have no input from anyone yet: neutral pads
    NetInput neutral = {0, 0x80, 0x80, 0x80, 0x80};
    for (u32 f = 0; f < (u32)s_delay; f++)
        for (int j = 0; j < s_players; j++) store(j, f, neutral);
    s_local_upto = s_delay ? s_delay - 1 : 0;
    plog("netplay: started as player %d of %d, input delay %d frames%s\n", s_slot + 1, s_players, s_delay,
         s_players >= 3 ? ", multitap" : "");
    set_title("Team Buddies - Starting the online game...");
}

struct Plan { int mode = 0, port = DEFAULT_PORT, delay = 0; std::string target, server; };

static Plan parse_args(int argc, char** argv) {
    Plan pl;
    s_listed = false;
    int& mode = pl.mode;
    int& port = pl.port;
    int& delay = pl.delay;
    std::string& target = pl.target;
    std::string& server = pl.server;
    server = g_settings.match_server;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        const bool has_port = i + 1 < argc && isdigit((u8)argv[i + 1][0]);
        if (a == "--listed") { a = "--room"; s_listed = true; } // a room code, and the room list shows it
        if (a == "--host" || a == "--room" || a == "--quick") {
            mode = a == "--host" ? M_HOST : a == "--room" ? M_ROOM : M_QUICK;
            if (has_port) port = atoi(argv[++i]);
        }
        else if (a == "--join" && i + 1 < argc) { mode = M_JOIN; target = argv[++i]; }
        else if (a == "--code" && i + 1 < argc) {
            mode = M_CODE;
            target = argv[++i];
            for (char& ch : target) ch = (char)toupper((u8)ch);
        }
        else if (a == "--server" && i + 1 < argc) server = argv[++i];
        else if (a == "--delay" && i + 1 < argc) delay = std::max<int>(0, std::min<int>(atoi(argv[++i]), MAX_DELAY));
        else if (a == "--exit-after-session") s_exit_after = true;
    }
    if (port <= 0 || port > 65535) port = DEFAULT_PORT;
    return pl;
}

static bool s_lobby_from_args = false; // the waiting room was opened by netplay_start

// the waiting room opens: the lobby thread starts (the game keeps running)
static void start_lobby(const Plan& p) {
    s_lobby_from_args = false;
    if (s_sock != INVALID_SOCKET) end_net(); // what a session that ended left open
    s_mm = {};
    s_host_note.clear();
    memset(s_has_to, 0, sizeof s_has_to);
    memset(s_alt, 0, sizeof s_alt);
    memset(s_relay, 0, sizeof s_relay);
    s_drop = s_gone = s_left = s_gone_now = 0;
    s_slot = 0;
    s_players = 2;
    s_delay = 3;
    // what the host's players get: this machine's own settings and its cards as they are now
    s_snap_cpi = s_settings_applied ? s_saved_cpi : g_settings.cpu_cpi;
    s_snap_widescreen = s_settings_applied ? s_saved_widescreen : g_settings.widescreen;
    s_snap_analog = s_settings_applied ? s_saved_analog : g_settings.analog_stick;
    for (int k = 0; k < 2; k++) s_snap_card[k] = card_image(k);
    s_cancel = false;
    s_start_req = false;
    s_emote_req = 0;
    memset(s_emote_at, 0, sizeof s_emote_at);
    memset(s_chat_at, 0, sizeof s_chat_at);
    { std::lock_guard<std::mutex> lk(s_chat_mtx); s_chat_req.clear(); s_chat_feed.clear(); }
    s_worker_done = false;
    s_worker_ok = false;
    publish([&](LobbyInfo& L) {
        L = LobbyInfo{};
        L.stage = p.mode == M_HOST || p.mode == M_JOIN ? LOBBY_CONNECTING : LOBBY_SEARCHING;
        L.host = p.mode == M_HOST || p.mode == M_ROOM;
        L.slots = p.mode == M_QUICK ? tbm::QUICK_SLOTS : MAX_PLAYERS;
        L.quick = p.mode == M_QUICK;
    });
    static const char* const names[] = {"", "host", "join", "quick match", "room", "room code"};
    plog("netplay: waiting room (%s)\n", names[p.mode]);
    s_worker = std::thread(lobby_thread, p.mode, p.target, p.server, p.port, p.delay);
}

// the disc's fingerprint: its executable, Four Fords and the custom levels (cdrom.cpp), and BUDDIES.DAT's index and
// level entries (cd_dat_hash: an edited disc image): only machines with the same levels play together
static u64 disc_id(const std::vector<u8>& exe) {
    u64 d = fnv(exe.data(), exe.size());
    if (const u64 h = extra_level_hash()) d = fnv(&h, sizeof h, d);
    const u64 dat = cd_dat_hash();
    return fnv(&dat, sizeof dat, d);
}

void netplay_ids(const std::vector<u8>& exe, u64& build, u64& disc) {
    build = build_id();
    disc = disc_id(exe);
}

bool netplay_start(int argc, char** argv, const std::vector<u8>& exe) {
    s_disc = disc_id(exe);
    // players can only meet with the same build id: compare this line across platforms
    plog("netplay: PROTO %d, game build %016llx\n", (int)PROTO, (unsigned long long)build_id());
    const Plan p = parse_args(argc, argv);
    if (p.mode) { start_lobby(p); s_lobby_from_args = true; } // --host / --join ...: the game boots meanwhile
    return true;
}

bool netplay_lobby_held() { return s_lobby_from_args && s_worker.joinable(); }

bool netplay_needs_leave() { return s_active || s_settings_applied || s_foreign_cards; }

const char* online_start(OnlineMode mode, const std::string& address) {
    static std::string why;
    std::vector<std::string> args;
    if (netplay_needs_leave()) why = "Leave the online session first.";
    else if (s_worker.joinable()) why = "Already in a waiting room.";
    else if (online_args(mode, address, args, why)) {
        std::vector<char*> argv = {const_cast<char*>("teambuddies")};
        for (std::string& a : args) argv.push_back(&a[0]);
        start_lobby(parse_args((int)argv.size(), argv.data()));
        return nullptr;
    }
    plog("netplay: not started: %s\n", why.c_str());
    publish([&](LobbyInfo& L) { L = LobbyInfo{}; L.stage = LOBBY_FAILED; L.error = why; });
    return why.c_str();
}

LobbyInfo netplay_lobby() {
    const bool leaving = s_cancel && s_worker.joinable();
    std::lock_guard<std::mutex> lk(s_lobby_mtx);
    LobbyInfo L = s_lobby;
    if (leaving) L.stage = LOBBY_LEAVING;
    return L;
}

void netplay_lobby_start() { s_start_req = true; }
void netplay_set_battle(const BattleSetup& b) { std::lock_guard<std::mutex> lk(s_pick_mtx); s_battle_pick = b; }
BattleSetup netplay_battle() { return s_active ? s_battle : BattleSetup{}; }
void netplay_set_rules(const MatchRules& r) { std::lock_guard<std::mutex> lk(s_pick_mtx); s_rules_pick = r; s_rules_picked = true; }
MatchRules netplay_rules() { return s_active ? s_rules : MatchRules{}; }
BattleSetup netplay_battle_pick() { std::lock_guard<std::mutex> lk(s_pick_mtx); return s_battle_pick; }
BattleSetup netplay_room_battle() { std::lock_guard<std::mutex> lk(s_pick_mtx); return s_room_battle; }

bool netplay_emote(int what) {
    if (what < 1 || what > EMOTE_COUNT || !(s_active || s_worker.joinable())) return false;
    s_emote_req = what;
    return true;
}

bool netplay_chat(const char* text) {
    if (!text || !(s_active || s_worker.joinable())) return false;
    const std::string t = chat_clean(text, strlen(text));
    if (t.empty()) return false;
    std::lock_guard<std::mutex> lk(s_chat_mtx);
    if (s_chat_req.size() < 4) s_chat_req.push_back(t);
    return true;
}

bool netplay_chat_take(std::string& line) {
    std::lock_guard<std::mutex> lk(s_chat_mtx);
    if (s_chat_feed.empty()) return false;
    line = s_chat_feed.front();
    s_chat_feed.pop_front();
    return true;
}

void netplay_lobby_leave() {
    if (s_exit_after) { plog("netplay: left the waiting room: back to the launcher\n"); platform_request_quit(); }
    if (s_worker.joinable()) {
        if (!s_cancel) plog("netplay: leaving the waiting room\n");
        s_cancel = true; // lobby_poll joins the thread once it has said goodbye
        return;
    }
    publish([](LobbyInfo& L) { L = LobbyInfo{}; }); // an error read
}

bool netplay_leave(const char* reason) {
    s_party_over = false;
    if (s_worker.joinable()) return false; // a waiting room, not a session
    if (s_active) {
        if (reason && !strcmp(reason, PARTY_CLOSED)) // as when the other side's BYE comes first (end_session)
            plog("netplay: session ended: %s\n", s_slot == 0 ? "you disbanded the party" : PARTY_CLOSED);
        send_bye(reason ? reason : "");
        s_active = false;
    }
    plog("netplay: left the session: the game restarts offline\n");
    end_net();
    s_pending_offline = true;
    machine_request_reset();
    return true;
}

void netplay_machine_reset() {
    online_flow_reset();
    s_ghosts = 0;
    if (s_pending_start) {
        s_pending_start = false;
        // 5 or 6 players (six.cpp): the busy frames of Bomb-Ball with 18 units need more than the console's CPU time,
        // so the session's CPU runs at SIX_CPI cycles per instruction, whatever the host's setting. Every machine works
        // it out from the number of players alone; cpi() only multiplies or divides by it
        const double cpi = s_players >= 5 ? SIX_CPI : s_session.cpi;
        apply_session_settings(cpi, s_session.widescreen, s_session.multitap, s_session.analog);
        six_session(s_players);
        if (s_players >= 5) plog("six: CPU %.3g cycles per instruction (the host's setting %.3g)\n", cpi, s_session.cpi);
        if (s_slot != 0) { // the host's cards, in memory only
            card_replace(0, &s_rx_cards[0]);
            card_replace(1, &s_rx_cards[CARD_BYTES]);
            s_foreign_cards = true;
        } else {
            for (int k = 0; k < 2; k++)
                if (s_snap_card[k].size() == (size_t)CARD_BYTES && card_image(k) != s_snap_card[k]) {
                    // saved in the waiting room: on disk, but the session plays the cards its players got
                    card_replace(k, s_snap_card[k].data());
                    s_foreign_cards = true;
                    plog("netplay: card %d changed in the waiting room: the session uses it as the players got it\n", k + 1);
                }
        }
        s_rx_cards = std::vector<u8>();
        cd_session_pack(s_session_pack, std::move(s_rx_pack), false); // BATTLE SELECT: the session's custom level alone
        s_rx_pack.clear();
        publish([](LobbyInfo& L) { L = LobbyInfo{}; });
        activate();
        return;
    }
    if (s_pending_offline) {
        s_pending_offline = false;
        s_battle = BattleSetup{};
        s_rules = MatchRules{};
        s_session_pack = 0;
        cd_session_pack(0, {}, true); // every custom level of this machine again
        if (s_exit_after) { plog("netplay: the session is over: back to the launcher\n"); platform_request_quit(); }
        if (online_menu_reopen_pending()) platform_restart_hide(); // back to the ONLINE screen, unseen
        restore_settings();
        six_session(0);
        if (s_foreign_cards) {
            cards_open_own();
            s_foreign_cards = false;
            plog("netplay: this machine's own memory cards again\n");
        }
    }
}

// the RAM fingerprint at fixed frames (the state at this frame boundary is the same on every machine)
static void frame_hash() {
    if (!s_frame || s_frame % HASH_EVERY) return;
    int k = (s_frame / HASH_EVERY) % 64;
    s_my_hash[k] = ram_hash();
    s_my_hash_frame[k] = s_frame;
    s_last_hash_frame = s_frame;
}

// every player's pad for this frame; the frame is done
static void frame_step() {
    s_gone_now = 0;
    if (s_active) {
        for (int k = 1; k < s_players; k++) if (gone(k) && s_frame >= s_from[k]) s_gone_now |= (u8)(1 << k);
        if (s_gone_now) pass_pause(s_gone_now, 0);
        if (g_pad_override.frames > 0) g_pad_override.frames--;
        for (int p = 0; p < MAX_PLAYERS; p++) {
            g_pads[p].buttons = 0;
            g_pads[p].connected = p < s_players;
            g_pads[p].lx = g_pads[p].ly = g_pads[p].rx = g_pads[p].ry = 0x80;
        }
        for (int p = 0; p < s_players; p++) {
            const NetInput& in = s_in[p][s_frame % RING];
            g_pads[p].buttons = in.buttons;
            g_pads[p].lx = in.lx; g_pads[p].ly = in.ly; g_pads[p].rx = in.rx; g_pads[p].ry = in.ry;
        }
        // the game's pause would stop the battle for everyone: no START reaches it in a battle (online_pause.cpp)
        if (online_battle_running())
            for (int p = 0; p < s_players; p++) g_pads[p].buttons &= (u16)~PAD_START;
    }
    if (s_frame % 600 == 0 && g_settings.log_level >= 2) plog("netplay: frame %u (vblank %llu)\n", s_frame, g_dbg_frames);
    // TB_NET_DESYNC=frame corrupts one RAM byte on player 2 (test harness: desync detection)
    static u32 corrupt_at = getenv("TB_NET_DESYNC") ? (u32)atoi(getenv("TB_NET_DESYNC")) : 0;
    if (corrupt_at && s_slot == 1 && s_frame == corrupt_at) g_ram[0x180] ^= 0x5A; // unused kernel area: harmless, but the fingerprint must differ
    s_frame++;
}

// The session's start. Nothing here waits for anyone: what a frame gets depends on the frame and the game's own
// state alone, so every machine arrives at the same frame in the same state, each in its own time. Player 1 taps
// START through the logos, the movies and the title; the menus' flow (online_menu.cpp) then goes on to BATTLE SELECT.
// False: the warp ended at this frame (on every machine), the lockstep goes on from it.
static bool warp_frame() {
    receive(); // a player leaving; the others' packets are their own made-up pads, or wait in the ring
    if (s_active) check_hashes();
    if (!s_active) return true;
    const NetInput neutral = {0, 0x80, 0x80, 0x80, 0x80};
    if (online_flow_at_battle() || s_frame >= WARP_CAP) {
        if (!online_flow_at_battle()) plog("netplay: the menus were not reached: the players' own buttons from here\n");
        // as at power-on: the first `delay` frames have no input from anyone yet
        for (u32 f = s_frame; f < s_frame + (u32)s_delay; f++)
            for (int j = 0; j < s_players; j++) store(j, f, neutral);
        s_warp = false;
        for (int j = 0; j < MAX_PLAYERS; j++) s_last_rx[j] = s_drop_at[j] = now_ms();
        plog("netplay: in step from frame %u\n", s_frame);
        return false;
    }
    // stored right before it is used: a packet from a machine far ahead may have landed in this ring slot
    // (that machine sends it again while it waits)
    for (int j = 0; j < s_players; j++) {
        NetInput in = neutral;
        if (j == 0 && online_flow_idle() && s_frame % 16 < 6) in.buttons = PAD_START;
        store(j, s_frame, in);
    }
    s_local_upto = s_frame;
    frame_hash();
    static u32 sent = 0; // the others see this machine is alive (and get its fingerprints)
    if (!s_ref.on && now_ms() - sent >= 100) { sent = now_ms(); send_inputs(); }
    frame_step();
    return true;
}

// at the start of a frame, after the packets that were waiting: how much of every player's input is in hand
void note_hand() {
    for (int j = 0; j < s_players; j++) {
        if (j == s_slot || dropped(j)) continue;
        const u32 v = std::min<u32>(known_upto(j) - s_frame, 30) * 8 * 256;
        s_hand[j] = s_hand_set ? (u32)((int)s_hand[j] + ((int)v - (int)s_hand[j]) / 32) : v;
    }
    s_hand_set = true;
}

// ahead of a player (see s_hand): the frames to come are due a little later
void level() {
    if (!s_hand_set || platform_fast()) return;
    int ahead = 0;
    for (int j = 0; j < s_players; j++)
        if (j != s_slot && !dropped(j) && s_peer_hand[j]) ahead = std::max<int>(ahead, (int)s_peer_hand[j] - 1 - (int)(s_hand[j] >> 8));
    if (ahead <= LEVEL_GAP) return;
    platform_pace_shift(LEVEL_STEP_US);
    s_stat_held_us += LEVEL_STEP_US;
}

const int REF_LATE_US = 500; // a frame that had to wait for its decided inputs: the next ones are due this much later
const int REF_RUSH_FROM = 3; // decided frames to run that start a catch-up (ref_sync's end)
bool ref_have(u32 f) { return s_ref.ring_frame[f % REF_HOLD] == f; }
int ref_hand() { // decided frames in hand, from the next one to run
    int n = 0;
    while (n < (int)REF_HOLD && ref_have(s_ref.need + (u32)n)) n++;
    return n;
}

// to the referee: this machine's newest inputs (each packet repeats the last REF_IN_MAX) and what it needs next
void ref_send(bool load) {
    u8 b[sizeof(tbm::RefIn) + tbm::REF_IN_MAX * tbm::REF_INPUT];
    tbm::RefIn in = {};
    in.type = tbm::REF_IN;
    in.player = (u8)s_slot;
    in.count = (u8)std::min<u32>(s_ref.seq, tbm::REF_IN_MAX);
    in.flags = load ? tbm::REF_LOADING : 0;
    in.seq = s_ref.seq;
    in.need = s_ref.need;
    in.clock = now_ms();
    in.rtt = (u16)std::min<u32>(s_ref.rtt, 0xFFFF);
    in.hash_frame = s_last_hash_frame;
    in.hash = s_last_hash_frame ? s_my_hash[(s_last_hash_frame / HASH_EVERY) % 64] : 0;
    memcpy(b, &in, sizeof in);
    for (u32 k = 0; k < in.count; k++)
        memcpy(b + sizeof in + k * tbm::REF_INPUT, &s_ref.hist[(s_ref.seq - in.count + 1 + k) % tbm::REF_IN_MAX],
               tbm::REF_INPUT);
    send_raw(b, (int)(sizeof in + in.count * tbm::REF_INPUT), virt(tbm::REF_MEMBER));
    s_ref.sent_at = in.clock;
}

void ref_dropped() { // the server says why (servers before 117 don't)
    const char* why = "the match server dropped this machine (silent or too far behind)";
    switch (s_ref.out_why) {
    case tbm::REF_WHY_NEVER_CAME: why = "this machine never reached the match server"; break;
    case tbm::REF_WHY_SILENT: why = "the match server stopped hearing this machine (connection lost)"; break;
    case tbm::REF_WHY_TOO_FAR:
    case tbm::REF_WHY_BEHIND: why = "this machine fell too far behind the others (slow PC or connection)"; break;
    case tbm::REF_WHY_LOADING: why = "this machine took too long to load"; break;
    case tbm::REF_WHY_DESYNC: why = "this machine's game went out of step with the others (desync)"; break;
    default: break;
    }
    end_session(why, nullptr, BYE_LOST);
}

// One frame of a session with a referee (netplay_sync, after the warp).
static void ref_sync() {
    const NetInput neutral = {0, 0x80, 0x80, 0x80, 0x80};
    if (s_ref.out) { ref_dropped(); return; }
    frame_hash();
    if (platform_loading_frame()) { // no decided frame: neutral pads, as fast as this machine loads
        receive();
        if (!s_active) return;
        check_hashes();
        if (!s_active) return;
        // A machine that is behind comes to a load the others have left already. Its load holds the clock (and
        // with it the others) only once it has lasted LOAD_HOLD_MS: a short one is caught up afterwards.
        const u32 now = now_ms(), due = s_ref.server_next - s_ref.need;
        if (!s_ref.was_load) s_ref.load_at = now;
        const bool late = !s_ref.free_clock && due >= 2 && due < 0x80000000u && now - s_ref.load_at < LOAD_HOLD_MS;
        if (!s_ref.was_load || now - s_ref.sent_at >= LOAD_SEND_MS) ref_send(!late);
        s_ref.was_load = true;
        s_ref.rush = false;
        for (int j = 0; j < s_players; j++) store(j, s_frame, neutral);
        frame_step();
        return;
    }
    s_ref.was_load = false;
    // 1. this machine's pad: one sample per frame it runs at its own pace (a frame run to catch up takes none: the
    //    server has already filled that time). The server holds 2 or more of them: one is held back and merged into
    //    the next, so a short press is not lost.
    if (!s_ref.rush) {
        const PadState& lp = g_pads[0];
        NetInput li = {lp.buttons, lp.lx, lp.ly, lp.rx, lp.ry};
        if (s_ref.carrying) li.buttons |= s_ref.carry.buttons;
        if (s_ref.queue >= 2 && !s_ref.free_clock && s_ref.need - s_ref.held_at > 10) {
            s_ref.carry = li;
            s_ref.carrying = true;
            s_ref.held_at = s_ref.need;
            s_ref.held_n++;
        } else {
            s_ref.carrying = false;
            s_ref.hist[++s_ref.seq % tbm::REF_IN_MAX] = li;
        }
    }
    ref_send(false);
    ping_send(); // the ping chip, once a second
    // TB_NET_SLOW=ms (hidden test runs): every frame this machine shows takes that much longer, a PC too slow
    // to draw at full speed. After the send: the server hears at once that a load is over.
    static const int slow = hidden_run() && getenv("TB_NET_SLOW") ? atoi(getenv("TB_NET_SLOW")) : 0;
    if (slow > 0 && !s_ref.rush) std::this_thread::sleep_for(std::chrono::milliseconds(slow));
    // 2. the decided inputs for this frame
    const auto t0 = std::chrono::steady_clock::now();
    const u32 wait_start = now_ms();
    // The server is lost when it has not answered for PEER_TIMEOUT while this machine was asking. Time this
    // machine spent elsewhere does not count: the start's warp (the server is not asked during it; on a slow or
    // busy PC it can take longer than that), or a stall (a suspended process, a starved PC).
    u32 asked_from = wait_start, last = wait_start;
    bool warned = false;
    for (;;) {
        receive();
        if (!s_active) return;
        check_hashes();
        if (!s_active) return;
        if (s_ref.out) { ref_dropped(); return; }
        if (ref_have(s_ref.need)) break;
        const u32 now = now_ms();
        if (now - last > 1000) asked_from = now; // this machine stood still: it asks again from now
        last = now;
        if (now - s_ref.sent_at > 30) ref_send(false);
        if (now - s_ref.heard_at > 1000 && now - s_mm.last_bind > 1000) { // this machine's address may have changed
            mm_member(tbm::T_RELAY_BIND);
            s_mm.last_bind = now;
        }
        if (now - s_ref.heard_at > PEER_TIMEOUT && now - asked_from > PEER_TIMEOUT) {
            end_session("connection to the match server lost", "", BYE_LOST);
            return;
        }
        if (now - wait_start > 1000 && !warned) {
            set_title("Team Buddies - Waiting for the match server...");
            warned = true;
        }
        if (!idle(5)) return; // closing: the quit path ends the session
    }
    const auto waited = std::chrono::steady_clock::now() - t0;
    const u64 us = (u64)std::chrono::duration_cast<std::chrono::microseconds>(waited).count();
    s_ref.wait_us += us;
    if (us > s_ref.wait_max_us) s_ref.wait_max_us = us;
    // The decided frame was not here when this frame was due (a display a little faster than the server's clock, or
    // a longer way to the server): the frames to come are due a little later, until they are in hand when wanted.
    if (us > 1000 && !s_ref.free_clock && !platform_fast()) platform_pace_shift(REF_LATE_US);
    // 3. every player's pad for this frame, as decided
    const tbm::RefDecided d = s_ref.ring[s_ref.need % REF_HOLD];
    for (int p = 0; p < s_players; p++) {
        const u8 bit = (u8)(1 << p);
        NetInput in = neutral;
        if (!((d.gone | d.idle) & bit)) memcpy(&in, d.in[p], sizeof in);
        if (d.idle & bit) s_stall_at[p] = now_ms() | 1; // the ping chip's mark: the server has nothing from it
        store(p, s_frame, in);
        if (!(d.gone & bit) || gone(p)) continue;
        if (p == s_slot) { ref_dropped(); return; }
        // player 1 drives the party menus: out there, the session ends; out in a battle, the battle goes on to its
        // end (its pad neutral, as any player's who is out) and the party menus end it (netplay_sync)
        if (p == 0 && online_flow_party()) { end_session("the host left", nullptr); return; }
        if (p == 0) s_ref.host_out = true;
        s_drop |= bit;
        s_gone |= bit;
        s_from[p] = s_frame;
        s_peer_hash_frame[p] = 0;
        plog("netplay: player %d is out from frame %u (the referee's word): the others play on\n", p + 1, s_frame);
        notice_player(p, false);
        bool others = false;
        for (int j = 0; j < s_players; j++) if (j != s_slot && !gone(j)) others = true;
        if (!others) { end_session("the other players left", nullptr, BYE_LOST); return; }
    }
    s_ref.need++;
    frame_step();
    // 3 or more decided frames to run (in hand, or decided by the server and still on their way: a packet holds
    // 12 at most): this machine is behind. One extra frame at a time (every other frame unpaced and not shown:
    // gpu_vblank); far behind, all of them. 2 stays: that one frame in hand takes a late packet without a wait
    // (with vsync a wait costs a shown frame, and each catch-up frame one more).
    const int hand = ref_hand();
    const u32 due = s_ref.server_next - s_ref.need;
    const int behind = std::max<int>(hand, due < 0x80000000u ? (int)std::min<u32>(due, 1000) : 0);
    s_ref.rush = !s_ref.free_clock && behind >= REF_RUSH_FROM && (behind > 10 || !s_ref.rush);
    s_ref.rushed += s_ref.rush;
    if (s_ref.rush) (hand >= behind ? s_ref.rushed_hand : s_ref.rushed_due)++;
    const u32 now = now_ms();
    if ((warned || now - s_ref.title_at > 2000) && s_active) {
        s_ref.title_at = now;
        set_title("Team Buddies - Online as player %d of %d (server referee)", s_slot + 1, s_players);
    }
    if (s_ref.need % 600 == 0 && g_settings.log_level >= 2) {
        plog("netplay: referee: decided frame %u, %d in hand, the server holds %u of this machine's inputs, "
             "ping %u ms, waited %.1f ms in all (longest %.1f), held back %u, caught up %u "
             "(in hand %u, on the way %u)\n", s_ref.need, hand,
             s_ref.queue, s_ref.rtt == 0xFFFF ? 0 : s_ref.rtt, s_ref.wait_us / 1000.0, s_ref.wait_max_us / 1000.0,
             s_ref.held_n, s_ref.rushed, s_ref.rushed_hand, s_ref.rushed_due);
        s_ref.wait_us = s_ref.wait_max_us = 0;
    }
}

void netplay_sync() {
    lobby_poll();
    if (s_exit_at && (s32)(now_ms() - s_exit_at) >= 0) {
        s_exit_at = 0;
        plog("netplay: the session is over: back to the launcher\n");
        platform_request_quit();
    }
    if (s_party_over) { if (!netplay_leave()) online_menu_reopen(nullptr); return; } // end_session in the party's screens
    if (!s_active) { keep_ghosts(); return; }
    if (s_ref.host_out && online_flow_party()) { end_session(HOST_PLAYED_OUT, nullptr); return; }
    mm_tick(false); // the host's START to the server, the relay binding
    // TB_NET_END=frame ends the session on this machine there, as if the host had left (test harness)
    static const u32 end_at = getenv("TB_NET_END") ? (u32)atoi(getenv("TB_NET_END")) : 0;
    if (end_at && s_frame == end_at) { end_session("the host left", "left"); return; }
    // test harness, at the session's frames (the same point of the game on every machine): TB_NET_DUMP="f1,f2" writes
    // RAM to ram_<frame>.bin in TB_SHOT_DIR; TB_NET_POKE="hexaddr=byte@frame;.." writes a byte (give every player
    // the same, or the session desyncs)
    if (const char* e = getenv("TB_NET_DUMP"))
        for (const char* p = e; *p; p = strchr(p, ',') ? strchr(p, ',') + 1 : "")
            if ((u32)atoi(p) == s_frame) {
                const std::string dir = getenv("TB_SHOT_DIR") ? getenv("TB_SHOT_DIR") : ".";
                if (FILE* f = fopen((dir + "/ram_" + std::to_string(s_frame) + ".bin").c_str(), "wb")) {
                    fwrite(g_ram, 1, 0x200000, f);
                    fclose(f);
                }
                plog("netplay: test: RAM at frame %u\n", s_frame);
            }
    if (const char* e = getenv("TB_NET_POKE"))
        for (const char* p = e; *p; p = strchr(p, ';') ? strchr(p, ';') + 1 : "") {
            unsigned a = 0, v = 0, at = 0;
            if (sscanf(p, "%x=%u@%u", &a, &v, &at) == 3 && at == s_frame) { g_ram[a & 0x1FFFFF] = (u8)v; plog("netplay: test: poke %x=%u\n", a, v); }
        }
    if (s_warp && warp_frame()) return;
    if (!s_active) return;
    if (const int w = s_emote_req.exchange(0)) // this machine's quick chat: the host to everyone, a client to it
        if (emote_show(s_slot, w)) {
            for (int j = s_slot ? 0 : 1; j < (s_slot ? 1 : s_players); j++)
                if (!dropped(j)) send_to(emote_pkt(s_slot, w), s_to[j]);
        }
    std::string said;
    if (chat_next(s_slot, said) && chat_show(s_slot, said, 0))
        for (int j = s_slot ? 0 : 1; j < (s_slot ? 1 : s_players); j++)
            if (!dropped(j)) send_to(chat_pkt(s_slot, said), s_to[j]);
    if (s_ref.on) { ref_sync(); return; } // the match server decides the inputs
    // 1. schedule this machine's pad for frame + delay
    const PadState& lp = g_pads[0];
    NetInput li = {lp.buttons, lp.lx, lp.ly, lp.rx, lp.ry};
    u32 target = s_frame + s_delay;
    store(s_slot, target, li);
    s_local_upto = target;
    // 2. the RAM fingerprint
    frame_hash();
    s_deaf = s_slot ? deaf_mask(now_ms()) : 0;
    // A frame of a load takes nobody's buttons: every pad is neutral. Which frames those are follows from the game's
    // own state (platform_loading_frame), so every machine says the same of every frame. Such a frame waits for
    // nobody's input, and a machine goes through the load as fast as it can. Its own pad is still scheduled: the
    // first frames after the load use it. It may not get further ahead of another player than a packet's inputs
    // reach back: whatever that player still lacks of this one is then in every packet (and a dropped player's last
    // inputs fit in the one the host passes on).
    const bool load = platform_loading_frame();
    const u32 ahead_max = (u32)std::max<int>(1, IN_MAX - 2 - s_delay);
    const auto waits_for = [&](int j) {
        return load ? !dropped(j) && s_local_upto > s_rx_upto[j] + ahead_max : !have_input(j, s_frame);
    };
    if (!load || now_ms() - s_sent_at >= LOAD_SEND_MS) send_inputs();
    // 3. wait for every other player's input for this frame (a player who is out: the host settles its last frame,
    //    from there on its pad is neutral); in a load: for a player this machine is too far ahead of
    u32 wait_start = now_ms();
    bool warned = false, chip = false;
    bool stalled = false;
    const auto stat_t0 = std::chrono::steady_clock::now();
    int stat_for = -1;
    s_stat_frames++;
    if (!load) for (int j = 0; j < s_players; j++) if (j != s_slot && !gone(j)) s_stat_ahead[j] += known_upto(j) - s_frame;
    bool noted = false;
    for (;;) {
        if (!s_active) break;
        receive();
        if (!s_active) break;
        if (!noted) { if (!load) note_hand(); noted = true; } // a load's frames are not paced: they say nothing
        check_hashes();
        if (!s_active) break;
        const u32 now = now_ms();
        if (s_drop) {
            if (s_slot == 0) { settle(now); if (!s_active) break; }
            fill_gone();
        }
        int missing = -1;
        for (int j = 0; j < s_players && missing < 0; j++) if (j != s_slot && waits_for(j)) missing = j;
        if (missing < 0) break;
        stat_for = missing;
        if (now - s_sent_at > (load ? LOAD_SEND_MS - 1 : 30)) send_inputs();
        if (now - wait_start > 1000 && !stalled) { // diagnostic: what this machine has of everyone, and when it last heard them
            stalled = true;
            std::string l;
            char b[96];
            for (int j = 0; j < s_players; j++) {
                if (j == s_slot) continue;
                snprintf(b, sizeof b, " player %d up to %u (its own %u) heard %u ms ago%s;", j + 1, known_upto(j), s_rx_upto[j],
                         now - s_last_rx[j], dropped(j) ? " (out)" : "");
                l += b;
            }
            plog("netplay: frame %u%s waits for player %d, own inputs up to %u:%s\n", s_frame, load ? " (a load)" : "", missing + 1,
                 s_local_upto, l.c_str());
        }
        if (now - wait_start > 1000 && !warned && !dropped(missing)) { set_title("Team Buddies - Waiting for player %d...", missing + 1); warned = true; }
        if (now - wait_start > 1000 && !dropped(missing)) { wait_chip(missing, now, now - wait_start); chip = true; }
        if (s_slot == 0) {
            // a silent player is out; the others play on
            for (int j = 1; j < s_players && s_active; j++)
                if (!dropped(j) && now - s_last_rx[j] > PEER_TIMEOUT) host_drop(j, false);
            if (!s_active) break;
        } else {
            if (now - s_last_rx[0] > PEER_TIMEOUT) { end_session("connection to the host lost", "", BYE_LOST); break; }
            // the players this machine reaches directly and does not hear: the host is told
            s_deaf = deaf_mask(now);
        }
        if (!idle(5)) return; // closing: the quit path ends the session
    }
    if (s_active && !load) { // the link line's spare: how long before this frame began each player's input for it came
        const long long start = (long long)std::chrono::duration_cast<std::chrono::microseconds>(stat_t0.time_since_epoch()).count();
        for (int j = 0; j < s_players; j++) {
            if (j == s_slot || dropped(j) || !have_input(j, s_frame)) continue;
            const long long d = start - (long long)s_in_at[j][s_frame % RING];
            s_spare_min[j] = s_spare_n[j] ? (std::min)(s_spare_min[j], d) : d;
            s_spare_sum[j] += d;
            s_spare_n[j]++;
        }
    }
    if (stat_for >= 0) {
        const u64 us = (u64)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - stat_t0).count();
        s_stat_wait_us[stat_for] += us;
        if (us >= STALL_WAIT_US) s_stall_at[stat_for] = now_ms() | 1; // the ping chip's stall mark
        if (us > s_stat_wait_max_us) s_stat_wait_max_us = us;
    }
    if (warned && s_active) set_title("Team Buddies - Online");
    if (chip) notice_status(nullptr); // fades out over the frames that run again
    if (s_active && !load) level();
    // 4. every player's pad for this frame
    if (s_active && load) { // over what came in for it: the same everywhere
        const NetInput neutral = {0, 0x80, 0x80, 0x80, 0x80};
        for (int j = 0; j < s_players; j++) store(j, s_frame, neutral);
    }
    frame_step();
    static u32 title_at = 0;
    if (s_active && now_ms() - title_at > 2000) {
        title_at = now_ms();
        set_title("Team Buddies - Online as player %d of %d (input delay %d frames)", s_slot + 1, s_players, s_delay);
    }
}

// the log's speed line (every 60 frames, log_level 2): who this machine waited for, and whose input came early
// log_level 2, after the net line: what tells a slow link (or relay) apart from a slow machine. For each player: the
// way its packets come; how its new frames came since the last line (every so many ms on average, +- the spread, the
// longest gap; frames a packet: over 1, packets were lost on the way); the spare (how long before this machine
// needed them its frames were here, on average and the least; below 0 it was waited for); from the frames in hand
// both ways (s_hand and its InputPkt::hand) how many frames that player is behind this machine. Last, this machine's
// busy time a frame: the time less the pacing, the presents' waits for the monitor and the waits for the others.
// Reading it: a machine too slow for the game is busy for more than a frame (16.7 ms) in its own log; in the
// others' it is behind and has no spare (they wait for it, it does not wait for them) while its frames come evenly.
// A link or relay too slow for the input delay: no spare both ways, nobody behind. A bad one: long gaps, bunches.
void log_link(u64 window_us) {
    std::string line = "    link:";
    char b[200];
    u64 waited = 0;
    for (int j = 0; j < s_players; j++) {
        waited += s_stat_wait_us[j];
        if (j == s_slot || gone(j)) continue;
        const Arrivals& a = s_arr[j];
        snprintf(b, sizeof b, " player %d %s", j + 1,
                 relayed(s_slot, j) ? "through the host" : s_has_to[j] && virt_slot(s_to[j]) >= 0 ? "through the server's relay" : "direct");
        line += b;
        if (a.gaps) {
            const double avg = (double)a.gap_sum / a.gaps, spread = std::sqrt((std::max)(0.0, (double)a.gap_sq / a.gaps - avg * avg));
            snprintf(b, sizeof b, ", frames every %.1f ms (+-%.1f, longest %.0f), %.2f a packet", avg / 1000.0, spread / 1000.0,
                     a.gap_max / 1000.0, (double)a.frames / a.gaps);
            line += b;
        } else {
            line += ", no new frames";
        }
        if (s_spare_n[j]) {
            snprintf(b, sizeof b, ", spare %.1f ms (least %.0f)", s_spare_sum[j] / 1000.0 / s_spare_n[j], s_spare_min[j] / 1000.0);
            line += b;
        }
        if (s_peer_hand[j]) {
            const double behind = ((s_peer_hand[j] - 1) / 8.0 - s_hand[j] / 2048.0) / 2;
            if (std::fabs(behind) < 0.5) {
                line += ", level";
            } else {
                snprintf(b, sizeof b, ", %.1f frames %s", std::fabs(behind), behind > 0 ? "behind" : "ahead");
                line += b;
            }
        }
        line += ";";
    }
    const u64 idle = platform_idle_us(), busy = window_us > idle + waited ? window_us - idle - waited : 0;
    snprintf(b, sizeof b, " this machine busy %.1f ms a frame\n", busy / 1000.0 / s_stat_frames);
    plog("%s", (line + b).c_str());
}

void netplay_log_stats() {
    if (!s_active || !s_stat_frames) return;
    { // the player list as netplay_players gives it
        const NetPlayers np = netplay_players();
        std::string line = "    players:";
        for (int k = 0; k < np.count; k++)
            line += " " + std::to_string(k + 1) + "=" + np.p[k].name + (np.p[k].me ? "(me)" : "") + (np.p[k].out ? "(out)" : "") +
                    "/" + (np.p[k].ms < 0 ? std::string("-") : std::to_string(np.p[k].ms) + "ms");
        plog("%s\n", line.c_str());
    }
    if (!s_warp) { // the warp's frames are unpaced: not counted
        std::string line = "    net:";
        char b[96];
        for (int j = 0; j < s_players; j++) {
            if (j == s_slot || gone(j)) continue;
            snprintf(b, sizeof b, " player %d wait %.1f ms/frame, ahead %.1f, in hand %.1f", j + 1,
                     s_stat_wait_us[j] / 1000.0 / s_stat_frames, (double)s_stat_ahead[j] / s_stat_frames, s_hand[j] / 2048.0);
            line += b;
            if (s_peer_hand[j]) { snprintf(b, sizeof b, " (theirs %.1f)", (s_peer_hand[j] - 1) / 8.0); line += b; }
            line += ";";
        }
        snprintf(b, sizeof b, " longest wait %.0f ms, held back %.1f ms\n", s_stat_wait_max_us / 1000.0, s_stat_held_us / 1000.0);
        plog("%s", (line + b).c_str());
        if (s_stat_t0_us) log_link(now_us() - s_stat_t0_us);
        const PingInfo pi = netplay_pings(); // what the ping chip shows
        std::string pl = "    ping:";
        for (int j = 0; j < s_players; j++) {
            if (j == s_slot || gone(j)) continue;
            const char* via = pi.via[j] == 1 ? " through the host" : pi.via[j] == 2 ? " through the server" : "";
            if (pi.ms[j] >= 0) snprintf(b, sizeof b, " player %d %d ms%s;", j + 1, pi.ms[j], via);
            else snprintf(b, sizeof b, " player %d --%s;", j + 1, via);
            pl += b;
        }
        plog("%s\n", pl.c_str());
    }
    for (Arrivals& a : s_arr) a.gaps = a.frames = 0, a.gap_sum = a.gap_sq = a.gap_max = 0;
    memset(s_spare_sum, 0, sizeof s_spare_sum);
    memset(s_spare_n, 0, sizeof s_spare_n);
    platform_idle_us(); // the next window starts now
    s_stat_t0_us = now_us();
    s_stat_held_us = 0;
    memset(s_stat_wait_us, 0, sizeof s_stat_wait_us);
    memset(s_stat_ahead, 0, sizeof s_stat_ahead);
    s_stat_wait_max_us = 0;
    s_stat_frames = 0;
}

// quitting in the waiting room: the lobby thread says goodbye and ends (it may be stuck in a slow DNS lookup or
// router request: then it is left behind, with the socket it owns)
static bool stop_worker() {
    if (!s_worker.joinable()) return true;
    s_cancel = true;
    for (int i = 0; i < 300 && !s_worker_done; i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (!s_worker_done) {
        s_worker.detach();
        plog("netplay: the waiting room did not close in time\n");
        return false;
    }
    s_worker.join();
    if (s_worker_ok) send_bye(""); // everyone was in, the session not begun yet
    s_worker_ok = false;
    return true;
}

void netplay_shutdown() {
    if (!stop_worker()) return;
    if (s_active) {
        send_bye("");
        s_active = false;
    }
    restore_settings(); // the session's settings must not reach the ini
    upnp_stop();
    mm_leave();
    s_mm = {};
    close_socket();
}
