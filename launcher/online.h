// online.h - the launcher's ONLINE page asks the matchmaking server (server/tbmatch, protocol in
// server/tbmatch_proto.h) for its listed rooms, as the game's ROOM LIST does (runtime/netplay.cpp): LIST every 2 s
// from a thread of its own while the page is open, answered with ROOMS. Joining, creating and Quick Match are the
// game's: the launcher starts it with --code, --listed, --room or --quick.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

enum OnlineState { ONL_OFF, ONL_ASKING, ONL_OK, ONL_NO_ANSWER, ONL_NO_SERVER };
struct OnlineRoom {
    std::string code; // 5 letters of tbm::CODE_ALPHABET
    int players = 0;
};
struct OnlineList {
    OnlineState state = ONL_OFF;
    int total = 0;                 // listed rooms this game could join (more than rooms: not all fit in one answer)
    std::vector<OnlineRoom> rooms; // the fullest first
    // players waiting in open rooms this game can't join (the server's OTHERS; older servers don't say: all 0):
    // another version (same disc), another disc image or custom levels (same version), or both differ
    int other_build = 0, other_disc = 0, other_both = 0;
};

// server: match_server of teambuddies.ini (host name or IPv4, optionally :port); build and disc: the game's own
// fingerprints (--online-ids), which the server matches. Stops a list that runs. on_change: called from the list's
// thread when the answer changes.
void online_list_start(const std::string& server, uint64_t build, uint64_t disc, void (*on_change)());
void online_list_stop();
OnlineList online_list(); // a copy, any time
void online_list_feed(const OnlineList& l); // test harness: a list as if the server sent it (no thread, no socket)

// The waiting room of a game the ONLINE page started in the background (--background --control PORT, the game's
// runtime/launcher_link.cpp): its state as the game sends it, and the launcher's commands back. Window thread only.
struct RoomView {
    bool heard = false;         // a state line came
    int stage = 0;              // the game's LobbyStage: 0 off, 1 searching, 2 connecting, 3 cards, 4 waiting,
                                // 5 starting, 6 leaving, 7 failed
    bool host = false, quick = false, can_start = false, playing = false, solo = false; // solo: a battle against the computer
    bool battle = false, between = false; // in a battle (the game's window up); back at BATTLE SELECT after one
    int players = 0;                       // the session's players (the waiting room's count before it)
    int pick[5] = {};                      // the host's battle so far: on, type, map, limit, toys
    int count = 0, me = 0, slots = 6, percent = 0;
    int slot[6] = {}, ping[6] = {-1, -1, -1, -1, -1, -1}; // LobbySlot: 0 empty, 1 joining, 2 in, 3 ready; ms
    std::string code, error;
    std::string name[6]; // nicknames ("" = none chosen)
};
// BATTLE SELECT's choices as the game sends them (TBMAPS, TBTEXT): each map's records (battle type as the records
// hold it, most players), and the words of the limits and the toys in the game's own text
struct BattleCatalog {
    bool have = false;
    std::vector<std::vector<std::pair<int, int>>> maps; // by map index: {record type, most players}
    std::vector<std::string> limits, toys;
    struct Custom { int map; std::string name, id; };
    std::vector<Custom> custom; // the custom levels' maps (TBPACKS): index, name (UTF-8), id
};
const BattleCatalog& room_battles();
void room_battles_feed(const char* line); // test harness: TBMAPS / TBTEXT / TBPACKS as the game sends them
int room_link_open();                 // a local port for the game's --control; 0: none
bool room_link_poll(RoomView& v);     // the newest state line, if any came (true)
void room_link_send(const char* cmd); // "start", "leave", "emote N"
void room_link_close();
std::string room_bye();               // why the game's session ended, as it said ("": it did not)
// the room's chat as the game passes it on (TBCHAT): who (0..5), kind (0 typed, 1 quick chat), the text (ASCII)
struct RoomChat { int player = 0, kind = 0; std::string text; };
const std::vector<RoomChat>& room_chat(); // oldest first, the last 50 (cleared when a game is started)
bool room_chat_new();                     // a line came since the last call
