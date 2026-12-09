// launcher_link.cpp - the launcher's ONLINE page and a game it started in the background (launcher/online.cpp).
// --background: the game boots without showing its window and without sound, runs the waiting room as usual
// (netplay.cpp) and shows its window when the session's match begins (its first lockstep frame).
// --control PORT: every 250 ms (and at once when it changes) the waiting room's state goes as one line of text to
// 127.0.0.1:PORT, the launcher's socket; the launcher answers with commands: "start" (the host's START), "leave"
// (the waiting room or the session), "emote N", "chat TEXT". Only datagrams from 127.0.0.1:PORT are read.
// State line: "TBROOM 1 stage=N host=0|1 quick=0|1 code=ABCDE count=N me=N slots=N percent=N start=0|1
// playing=0|1 slot=a,b,c,d,e,f ping=a,b,c,d,e,f names=a,b,c,d,e,f error=text" (error last: the rest of the line;
// names: each player's nickname in hex, empty when it chose none).
// The battles, once the menus have them (every 2 s): "TBMAPS 1 map:type/most,type/most;map:..." (BATTLE SELECT's maps:
// each record's battle type as the records hold it and the most players) and "TBTEXT 1 limits=a|b|.. toys=a|b|.."
// (the rows' words in the game's text, its language). The host's launcher answers with "battle TYPE MAP LIMIT TOYS"
// (netplay_set_battle: it comes with START) or "battle off", and "rules RADAR STATS REFEREE" (netplay_set_rules: the
// host's rules for the match, MatchRules; REFEREE 1: the match server as input referee). When a session ends: "TBBYE 1 why".
// Chat: the launcher sends "chat TEXT" (netplay_chat); what anyone says comes as "TBCHAT 1 PLAYER KIND HEX"
// (netplay_chat_take: kind 0 typed, 1 quick chat). With a battle from the launcher the window waits for the
// battle itself (the GAME overlay), not just the first frame of the match.
// Between battles (a battle was played and the menus are back at BATTLE SELECT) the window hides again and the state
// line says between=1; the host's launcher sends its next battle ("battle ...") and "next": the host's game puts it
// in its own input of one frame (launcher_link_input, read by the flow in online_menu.cpp), so every game takes it
// on the same frame, and the window shows when that battle has loaded. The state line also says battle=1 in a battle.
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "psx.h"
#include "region.h"
#include "platform_common.h"

#ifdef _WIN32
typedef SOCKET LinkSock;
static const LinkSock NO_SOCK = INVALID_SOCKET;
static void sock_close(LinkSock s) { closesocket(s); }
#else
typedef int LinkSock;
static const LinkSock NO_SOCK = -1;
static void sock_close(LinkSock s) { close(s); }
#endif

namespace {
// --solo: the launcher's solo room, a battle against the computer (online_menu.cpp: g_quick). Its state line is a room
// of one that can start; "cpus N" sets the computer teams, "start" the battle (the window shows once it has loaded);
// when the battle is over the game ends, and the launcher's room starts another one.
bool s_solo = false;
int s_solo_cpus = -1;          // -1: as many as the map holds
int s_solo_state = 0;          // 0 waiting, 1 asked to start, 2 the battle is on
bool s_background = false;   // the window is not shown yet (or hidden again between battles)
bool s_seen_battle = false;  // this session has played a battle (the GAME overlay was loaded)
bool s_between = false;      // back at BATTLE SELECT after a battle, the window hidden
bool s_next = false;         // the host's launcher said "next": its battle goes out with the next frame
LinkSock s_sock = NO_SOCK;
sockaddr_in s_to = {};
std::string s_last;          // the state line sent last
long long s_sent_ms = 0;
long long s_maps_ms = 0;     // the battles were sent then

const u32 MAP_FILE = ra(0x800CDBB4u); // -> BATTLE SELECT's maps (six.cpp six_menu_maps): +4 per map a u16 count and
                                      // a u16 first record; records of 4 bytes (most players, battle type, u16 level)
const u32 STRINGS = ra(0x80046B14u);  // -> the game's text, by byte offset (online_menu.cpp)
const u32 TXT_LIMITS = 640, TXT_TOYS = 660; // the limits (5) and the toys (25), 4 bytes apart
const int MAPS_MOST = 48;             // the game's 46 and the port's two extra maps (cdrom.cpp)

std::string game_word(u32 off) {
    const u32 t = mem_read32(STRINGS);
    if ((t & RAM_MASK) == 0 || (t & RAM_MASK) >= RAM_BYTES - 0x1000) return "";
    const u32 a = mem_read32(t + off) & RAM_MASK;
    std::string s;
    for (u32 i = 0; a && i < 24; i++) {
        const u8 ch = g_ram[(a + i) & RAM_MASK];
        if (!ch) break;
        if (ch == ' ' || ch == '\n') s += '_';                     // a space, or the line break of a two-line word
        else if (ch >= 32 && ch < 127 && ch != '|') s += (char)ch; // the rest (control bytes, accents) left out
    }
    return s;
}

// BATTLE SELECT's maps and the rows' words, if the menus have them in memory
std::string maps_lines() {
    const u32 a = mem_read32(MAP_FILE) & RAM_MASK;
    if (!a || a >= RAM_BYTES - 0x1000) return "";
    const u32 t = 0x80000000u | a;
    std::string m = "TBMAPS 1 ";
    for (int k = 0; k < MAPS_MOST; k++) {
        const u32 n = mem_read16(t + 4 + 4 * k), first = mem_read16(t + 6 + 4 * k);
        if (n == 0 || n > 8 || (a + (first + n) * 4) >= RAM_BYTES - 0x1000) continue;
        std::string recs;
        for (u32 r = 0; r < n; r++) {
            const u32 at = t + (first + r) * 4;
            recs += (recs.empty() ? "" : ",") + std::to_string(mem_read8(at + 1)) + "/" + std::to_string(mem_read8(at));
        }
        m += std::to_string(k) + ":" + recs + ";";
    }
    // the custom levels (cdrom.cpp): their base map's records of the types they offer, and their names
    std::string names = "TBPACKS 1 ";
    for (u32 f = cd_session_pack_file();; f++) {
        u32 base, modes;
        std::string name;
        if (!cd_pack_info(f, base, modes, name) || f >= 64) break;
        const u32 at_map = extra_rec(f);   // its own battles (format 2), or its base map's
        (void)base;
        const u32 n = mem_read16(t + 4 + 4 * at_map), first = mem_read16(t + 6 + 4 * at_map);
        if (n == 0 || n > 8 || (a + (first + n) * 4) >= RAM_BYTES - 0x1000) continue;
        static const u32 kBit[5] = {0, 1, 8, 4, 2};   // record type -> tbmap::Mode bit (DM, Capture, Domination, Bomb Ball)
        std::string recs;
        for (u32 r = 0; r < n; r++) {
            const u32 at = t + (first + r) * 4, type = mem_read8(at + 1);
            if (modes && (type >= 5 || !(modes & kBit[type]))) continue;
            recs += (recs.empty() ? "" : ",") + std::to_string(type) + "/" + std::to_string(mem_read8(at));
        }
        if (recs.empty()) continue;
        m += std::to_string(f) + ":" + recs + ";";
        std::string w;
        for (char ch : name) w += ch == ' ' || ch == '|' || ch == '/' || ch == '\n' ? '_' : ch;
        names += std::to_string(f) + "=" + w + "/" + cd_pack_id(f) + "|";   // the id: the map picker's picture
    }
    std::string w = "TBTEXT 1 limits=";
    for (int i = 0; i < 5; i++) w += (i ? "|" : "") + game_word(TXT_LIMITS + 4 * i);
    w += " toys=";
    for (int i = 0; i < 25; i++) w += (i ? "|" : "") + game_word(TXT_TOYS + 4 * i);
    return m + "\n" + w + "\n" + names;
}

} // namespace

// netplay.cpp, at the host's START: does the battle from the launcher fit the room's players as they are now (someone
// may have come in after the launcher last sent it)? The rule of the launcher's map list (app.cpp map_fits): a record
// of the battle type for at least that many players (exactly that many for the Bomb Ball maps), the menus counting at
// most four (six.cpp: with 5 or 6 the match takes them all), and Battle Hill's Death Match for 3 to 6 too
// (six_menu_maps). No maps in memory: nothing to check against, it goes as picked.
bool launcher_battle_fits(const BattleSetup& b, int players) {
    static const int k_record_type[4] = {1, 4, 3, 2};
    if (!b.on || b.type > 3 || b.map >= MAPS_MOST) return true;
    if (b.map == 0 && b.type == 0 && players >= 2 && players <= 6) return true; // Battle Hill's Death Match
    const u32 a = mem_read32(MAP_FILE) & RAM_MASK;
    if (!a || a >= RAM_BYTES - 0x1000) return true;
    const u32 t = 0x80000000u | a, n = mem_read16(t + 4 + 4 * b.map), first = mem_read16(t + 6 + 4 * b.map);
    if (n == 0 || n > 8 || (a + (first + n) * 4) >= RAM_BYTES - 0x1000) return true; // not the table (yet): as picked
    const int want = (std::min)(players, 4), type = k_record_type[b.type];
    const bool exact = b.map == 34 || b.map == 42 || b.map == 43 || b.map == 44;
    for (u32 r = 0; r < n; r++) {
        const u32 at = t + (first + r) * 4;
        const int most = mem_read8(at), rt = mem_read8(at + 1);
        if (rt == type && (exact ? most == want : most >= want)) return true;
    }
    return false;
}

namespace {
long long now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::string state_line() {
    if (s_solo) {
        char line[200];
        snprintf(line, sizeof line, "TBROOM 1 stage=%d host=1 quick=0 code=- count=1 me=0 slots=4 percent=0 start=%d playing=%d "
                 "slot=3,0,0,0,0,0 ping=-1,-1,-1,-1,-1,-1 solo=1 error=", s_solo_state ? 5 : 4, s_solo_state ? 0 : 1,
                 s_solo_state == 2 ? 1 : 0);
        return line;
    }
    const LobbyInfo L = netplay_lobby();
    const bool playing = netplay_active() && !s_background;
    char head[256];
    const bool in_battle = playing && rec_loaded_overlays().find("GAME") != std::string::npos;
    snprintf(head, sizeof head, "TBROOM 1 stage=%d host=%d quick=%d code=%s count=%d me=%d slots=%d percent=%d start=%d playing=%d"
             " battle=%d between=%d players=%d",
             (int)L.stage, L.host ? 1 : 0, L.quick ? 1 : 0, L.code.empty() ? "-" : L.code.c_str(), L.count,
             netplay_active() ? netplay_local_slot() : L.me, L.slots,
             L.percent, L.can_start ? 1 : 0, playing ? 1 : 0, in_battle ? 1 : 0, s_between ? 1 : 0,
             netplay_active() ? netplay_pings().players : L.count);
    std::string s = head;
    // the battle so far: this machine's choice when it hosts, else what the host's Lobby said
    const BattleSetup b = L.host || (netplay_active() && netplay_local_slot() == 0) ? netplay_battle_pick() : netplay_room_battle();
    char pick[64];
    snprintf(pick, sizeof pick, " pick=%d,%d,%d,%d,%d", b.on, b.type, b.map, b.limit, b.toys);
    s += pick;
    s += " slot=";
    for (int k = 0; k < 6; k++) s += std::to_string(L.slot[k]) + (k < 5 ? "," : "");
    s += " ping=";
    for (int k = 0; k < 6; k++) s += std::to_string(L.ping[k]) + (k < 5 ? "," : "");
    s += " names=";
    for (int k = 0; k < 6; k++) {
        for (unsigned char ch : L.name[k]) {
            char hx[3];
            snprintf(hx, sizeof hx, "%02x", ch);
            s += hx;
        }
        if (k < 5) s += ",";
    }
    std::string err = L.error.empty() ? L.note : L.error;
    for (char& ch : err) if (ch == '\n' || ch == '\r') ch = ' ';
    s += " error=" + err;
    return s;
}

void command(const std::string& c) {
    plog("launcher: %s\n", c.c_str());
    if (c == "start" && s_solo) {
        if (s_solo_state) return;
        const BattleSetup b = netplay_battle_pick();
        g_quick = QuickBattle();
        g_quick.on = true;
        g_quick.map = b.on ? b.map : 0;
        g_quick.type = b.on ? b.type : -1;
        g_quick.limit = b.on ? b.limit : 1;
        g_quick.toys = b.on ? b.toys : 0;
        g_quick.cpus = s_solo_cpus;
        s_solo_state = 1;
        plog("launcher: solo battle: map %d, type %d, limit %d, toys %d, computer teams %d\n", g_quick.map, g_quick.type,
             g_quick.limit, g_quick.toys, g_quick.cpus);
    } else if (c.compare(0, 5, "cpus ") == 0) s_solo_cpus = std::clamp(atoi(c.c_str() + 5), -1, 3);
    else if (c == "leave" && s_solo) platform_request_quit();
    else if (c == "start") netplay_lobby_start();
    else if (c == "leave") {
        if (netplay_lobby().stage != LOBBY_OFF) netplay_lobby_leave(); // --exit-after-session: the game ends
        else if (!netplay_leave()) platform_request_quit();
    } else if (c.compare(0, 6, "emote ") == 0) netplay_emote(atoi(c.c_str() + 6));
    else if (c.compare(0, 5, "chat ") == 0) netplay_chat(c.c_str() + 5);
    else if (c == "next") s_next = s_between && netplay_local_slot() == 0; // only the host's counts
    else if (c == "battle off") netplay_set_battle(BattleSetup{});
    else if (c.compare(0, 7, "battle ") == 0) {
        int t = 0, m = 0, l = 1, y = 0;
        if (sscanf(c.c_str() + 7, "%d %d %d %d", &t, &m, &l, &y) == 4 && t >= 0 && t < 4 && m >= 0 && m < 64 &&   // 48 on: custom levels
            l >= 0 && l < 5 && y >= 0 && y < 25)
            netplay_set_battle(BattleSetup{1, (u8)t, (u8)m, (u8)l, (u8)y});
    } else if (c.compare(0, 6, "rules ") == 0) {
        int r = 1, s = 0, f = 0; // f: the server as input referee (an older launcher sends two numbers: off)
        if (sscanf(c.c_str() + 6, "%d %d %d", &r, &s, &f) >= 2 && r >= 0 && r <= 2 && s >= 0 && s <= 1)
            netplay_set_rules(MatchRules{(u8)r, (u8)s, (u8)(f ? 1 : 0)});
    }
}
} // namespace

void launcher_link_start(int argc, char** argv) {
    int port = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--background")) s_background = true;
        else if (!strcmp(argv[i], "--control") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--solo")) s_solo = true;
    }
    if (port <= 0 || port > 65535) return;
#ifdef _WIN32
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) return;
#endif
    s_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s_sock == NO_SOCK) return;
#ifdef _WIN32
    u_long nb = 1;
    ioctlsocket(s_sock, FIONBIO, &nb);
#else
    fcntl(s_sock, F_SETFL, fcntl(s_sock, F_GETFL, 0) | O_NONBLOCK);
#endif
    s_to.sin_family = AF_INET;
    s_to.sin_port = htons((u16)port);
    s_to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    plog("launcher: the waiting room goes to the launcher (port %d)%s\n", port, s_background ? ", the window waits for the match" : "");
}

bool launcher_background() { return s_background; }

void launcher_link_bye(const char* why) {
    if (s_sock == NO_SOCK || !why) return;
    std::string s = std::string("TBBYE 1 ") + why;
    for (char& ch : s) if (ch == '\n' || ch == '\r') ch = ' ';
    for (int i = 0; i < 2; i++) sendto(s_sock, s.data(), (int)s.size(), 0, (const sockaddr*)&s_to, sizeof s_to);
}

void launcher_link_input() {
    if (!s_next) return;
    s_next = false;
    const BattleSetup b = netplay_battle_pick();
    if (!b.on || !netplay_active()) return;
    PadState& p = g_pads[0];
    p.buttons = 0;
    p.lx = (u8)(b.type << 6 | (b.map & 63));
    p.ly = (u8)(b.limit << 5 | (b.toys & 31));
    p.rx = 0x5A;
    p.ry = 0xA5;
    plog("launcher: the next battle (type %d, map %d, limit %d, toys %d) goes out with this frame\n", b.type, b.map, b.limit, b.toys);
}

// every frame, on the game thread: the window once the match begins; the state out, the commands in
bool launcher_solo_battle() { return s_solo && s_solo_state == 2; }

void launcher_link_tick() {
    // the window: at the match's first frame, or with a battle from the launcher once the battle has loaded
    const bool game = rec_loaded_overlays().find("GAME") != std::string::npos;
    if (!netplay_active()) s_seen_battle = s_between = false;
    else if (game) s_seen_battle = true;
    if (s_background && netplay_active() && !netplay_warping() && (!netplay_battle().on || game)) {
        s_background = s_between = false;
        plog("launcher: the match begins: the window shows\n");
        platform_show_window();
    }
    // solo: the window when the battle has loaded; the game ends when the battle is over (back in the menus)
    if (s_solo && s_solo_state) {
        const bool battle = rec_loaded_overlays().find("GAME") != std::string::npos;
        if (s_solo_state == 1 && battle) {
            s_solo_state = 2;
            s_background = false;
            plog("launcher: the solo battle begins: the window shows\n");
            platform_show_window();
        } else if (s_solo_state == 2 && !battle && rec_loaded_overlays().find("MNU") != std::string::npos) {
            plog("launcher: the solo battle is over: back to the launcher\n");
            platform_request_quit();
            s_solo_state = 3;
        }
    }
    // between battles (the launcher's sessions only): the window goes, the launcher shows the room
    if (s_sock != NO_SOCK && !s_background && s_seen_battle && netplay_active() && netplay_battle().on && !game &&
        online_flow_party()) {
        s_background = s_between = true;
        plog("launcher: the battle is over: the window hides, the launcher shows\n");
        platform_hide_window();
    }
    if (s_sock == NO_SOCK) return;
    char buf[256];
    for (;;) {
        sockaddr_in from = {};
        socklen_t fl = sizeof from;
        const int n = (int)recvfrom(s_sock, buf, sizeof buf - 1, 0, (sockaddr*)&from, &fl);
        if (n <= 0) break;
        if (from.sin_addr.s_addr != s_to.sin_addr.s_addr || from.sin_port != s_to.sin_port) continue;
        buf[n] = 0;
        command(buf);
    }
    const long long t = now_ms();
    if (!netplay_active() && t - s_maps_ms >= 2000) { // the battles, for the launcher's choice
        s_maps_ms = t;
        const std::string ml = maps_lines();
        for (size_t at = 0; at < ml.size();) { // one datagram a line: TBMAPS, TBTEXT, TBPACKS
            size_t nl = ml.find('\n', at);
            if (nl == std::string::npos) nl = ml.size();
            sendto(s_sock, ml.data() + at, (int)(nl - at), 0, (const sockaddr*)&s_to, sizeof s_to);
            at = nl + 1;
        }
    }
    std::string said; // the chat, as it comes (typed and quick, this player's own too)
    while (netplay_chat_take(said)) {
        const std::string cl = "TBCHAT 1 " + said;
        sendto(s_sock, cl.data(), (int)cl.size(), 0, (const sockaddr*)&s_to, sizeof s_to);
    }
    const std::string s = state_line();
    if (s == s_last && t - s_sent_ms < 250) return;
    s_last = s;
    s_sent_ms = t;
    sendto(s_sock, s.data(), (int)s.size(), 0, (const sockaddr*)&s_to, sizeof s_to);
}
