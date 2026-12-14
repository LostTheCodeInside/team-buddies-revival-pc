// app.cpp - the launcher: settings for teambuddies.ini, disc choice, patch notes, updates and Play. Shared by
// Windows and Linux; the window, files and processes come from the platform layer (plat.h).
// The launcher only edits the ini (atomically, through runtime/settings.cpp) and starts the game; it hides while
// the game runs and comes back, re-reading the ini, when the game exits.
#include "plat.h"
#include "ui.h"
#include "settings.h"
#include "update.h"
#include "update_impl.h" // release_notes: the snapshots feed it a release as GitHub sends it
#include "online.h"
#include "tbmap.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <cwchar>
#include <cwctype>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <mutex>
#include <atomic>
#include <random>
#include <thread>
#include <cstring>
#include <cerrno>
#include <cstdint>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

static const float kWinW = 1040, kWinH = 680;  // DIPs
static const float kNavW = 248, kFooterH = 80;
enum { TIMER_POLL = 1, TIMER_SNACK, TIMER_PROGRESS, TIMER_DLG_PAD, TIMER_ROOM, TIMER_PICS, TIMER_EDITOR, TIMER_PREP };

// ---------------------------------------------------------------- text helpers
static std::wstring file_name(const std::wstring& p) {
    size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? p : p.substr(s + 1);
}
static std::wstring dir_of(const std::wstring& p) {
    size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? L"" : p.substr(0, s + 1);
}
static bool exists(const std::wstring& p) {
    plat::FileInfo f = plat::file_info(p);
    return f.exists && !f.dir;
}
static bool absolute(const std::wstring& p) {
    return (!p.empty() && (p[0] == L'/' || p[0] == L'\\')) || p.find(L':') != std::wstring::npos;
}
static std::wstring ago(long long t) {
    long long s = std::max(0LL, plat::now_seconds() - t);
    wchar_t buf[64];
    if (s < 90) return L"just now";
    if (s < 120) return L"a minute ago";
    if (s < 3600) swprintf(buf, 64, L"%lld minutes ago", s / 60);
    else if (s < 2 * 3600) return L"an hour ago";
    else if (s < 86400) swprintf(buf, 64, L"%lld hours ago", s / 3600);
    else if (s < 2 * 86400) return L"yesterday";
    else if (s < 30 * 86400) swprintf(buf, 64, L"%lld days ago", s / 86400);
    else {
        time_t tt = (time_t)t;
        struct tm lt = {};
#ifdef _WIN32
        localtime_s(&lt, &tt);
#else
        localtime_r(&tt, &lt);
#endif
        static const wchar_t* mon[] = {L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun", L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec"};
        swprintf(buf, 64, L"on %d %ls %d", lt.tm_mday, mon[lt.tm_mon % 12], lt.tm_year + 1900);
    }
    return buf;
}

// ---------------------------------------------------------------- app state
static std::wstring s_dir;         // folder of the launcher (and the game)
static std::string s_ini;          // teambuddies.ini (TB_INI overrides, like the game)
static std::wstring s_saves;       // savedata/SLUS-00869 (TB_CARD_DIR overrides the savedata root, like the game)
static std::wstring s_legacy;      // folder of old cardN.mcd images
static int s_page = 0;             // 0 play, 1 settings, 2 patch notes, 3 online, 4 maps, 5 level editor
static int s_tab = 0;              // settings: graphics, display, game, controls
static bool s_game;                // the game is running
static std::wstring s_snack;       // M3 snackbar message
static unsigned long long s_snack_until;
static float s_notes_scroll;
static std::wstring s_version;     // this build: the newest released version in the embedded CHANGELOG.md
enum UpdateState { UPD_IDLE, UPD_CHECKING, UPD_LATEST, UPD_AVAILABLE, UPD_FAILED, UPD_INSTALLING, UPD_INSTALL_FAILED, UPD_RESTARTING };
static int s_update = UPD_IDLE;
static std::wstring s_update_tag;  // the newer release's version (UPD_AVAILABLE and after)
static bool s_play_after_choose;   // Play was pressed with no disc: start once one is chosen

// the discs the port knows: the boot executable's name in SYSTEM.CNF, the game's code (its save folder), the region
// and what the game recompiled from that disc is called after plat::kGameExe's name ("TeamBuddiesEU").
// A game accepts only the disc it was recompiled from: the launcher starts the one of the disc it sees.
struct KnownDisc { const char* key; const wchar_t* code; const wchar_t* region; const wchar_t* exe_suffix; };
static const KnownDisc k_discs[] = {{"SLUS_008.69", L"SLUS-00869", L"USA", L""}, {"SCES_029.86", L"SCES-02986", L"Europe", L"EU"},
                                     {"SCES_019.23", L"SCES-01923", L"Europe", L"EU2"}};
struct DiscInfo { int state = 0; std::wstring title, detail, code; const KnownDisc* known = nullptr; } static s_disc; // 0 none, 1 recognised, 2 other game, 3 missing
static const wchar_t* const kDefaultCode = L"SLUS-00869";
static std::wstring s_saves_root;   // savedata/ (or TB_CARD_DIR): s_saves is this + the disc's code
struct SaveInfo { int count = 0; long long newest = 0; bool legacy = false; } static s_save;
static std::vector<std::wstring> s_pads;

static void snack(const std::wstring& s) {
    s_snack = s;
    s_snack_until = plat::ticks_ms() + 6000;
    plat::set_timer(TIMER_SNACK, 6100);
    plat::redraw();
}

static void save() {
    if (!settings_save(s_ini)) snack(L"Couldn't save teambuddies.ini. Is the game folder read-only?");
}

// .cue -> first FILE's .bin; Team Buddies (USA) has SLUS_008.69 in SYSTEM.CNF near the start of the data track.
// Cached by path and timestamp: it runs whenever the window is activated.
static void check_disc() {
    static std::string last_path;
    static long long last_time;
    const std::wstring path = plat::from_ini_path(g_settings.disc);
    const plat::FileInfo fa = g_settings.disc.empty() ? plat::FileInfo() : plat::file_info(path);
    // only a playable result is kept: a missing track file may have been added since
    if (fa.exists && (s_disc.state == 1 || s_disc.state == 2) && last_path == g_settings.disc && last_time == fa.mtime) return;
    last_path = g_settings.disc;
    last_time = fa.mtime;
    s_disc = DiscInfo();
    if (g_settings.disc.empty()) return;
    if (!fa.exists || fa.dir) {
        s_disc.state = 3;
        s_disc.title = L"Disc image not found";
        s_disc.detail = path;
        return;
    }
    std::wstring bin = path;
    std::wstring low = path;
    std::transform(low.begin(), low.end(), low.begin(), ::towlower);
    if (low.size() > 4 && low.substr(low.size() - 4) == L".cue") {
        bin.clear();
        if (FILE* f = plat::open_file(path, "rb")) {
            char line[1024];
            while (fgets(line, sizeof line, f)) {
                std::string ln = line;
                size_t p = ln.find("FILE");
                if (p == std::string::npos) continue;
                size_t q0 = ln.find('"', p), q1 = q0 == std::string::npos ? q0 : ln.find('"', q0 + 1);
                if (q1 == std::string::npos) continue;
                std::wstring name = plat::from_ini_path(ln.substr(q0 + 1, q1 - q0 - 1));
                bin = absolute(name) ? name : dir_of(path) + name;
                break;
            }
            fclose(f);
        }
        if (bin.empty() || !exists(bin)) {
            s_disc.state = 3;
            s_disc.title = L"Track file missing";
            s_disc.detail = bin.empty() ? file_name(path) + L" lists no track file" : file_name(bin) + L" is not next to the .cue";
            return;
        }
    }
    const KnownDisc* found = nullptr;
    if (FILE* f = plat::open_file(bin, "rb")) {
        static char buf[1 << 16];
        size_t total = 0, n;
        std::string tail;
        while (!found && total < (8u << 20) && (n = fread(buf, 1, sizeof buf, f)) > 0) {
            std::string chunk = tail + std::string(buf, n);
            for (const KnownDisc& d : k_discs)
                if (chunk.find(d.key) != std::string::npos) { found = &d; break; }
            tail = chunk.substr(chunk.size() > 16 ? chunk.size() - 16 : 0);
            total += n;
        }
        fclose(f);
    }
    std::wstring needs;
    for (const KnownDisc& d : k_discs) needs += (needs.empty() ? L"" : L" or ") + std::wstring(d.code);
    s_disc.state = found ? 1 : 2;
    s_disc.title = found ? L"Team Buddies (" + std::wstring(found->region) + L")" : L"Not Team Buddies";
    s_disc.detail = found ? file_name(path) + L" · " + found->code : file_name(path) + L" · the port needs " + needs;
    s_disc.code = found ? found->code : L"";
    s_disc.known = found;
    s_saves = s_saves_root + (found ? found->code : kDefaultCode) + plat::kSep;
}

// the same search the game does: a .cue next to the launcher or up to two folders above
static void find_disc() {
    if (!g_settings.disc.empty()) return;
    std::wstring d = s_dir;
    for (int up = 0; up < 3 && !d.empty(); up++) {
        std::vector<std::wstring> cues = plat::list_files(d, L".cue");
        if (!cues.empty()) {
            std::sort(cues.begin(), cues.end());
            std::string a;
            if (plat::to_ini_path(d + cues[0], a)) { g_settings.disc = a; save(); }
            return;
        }
        if (d.size() < 2) break;
        size_t s = d.find_last_of(L"\\/", d.size() - 2);
        if (s == std::wstring::npos) break;
        d = d.substr(0, s + 1);
    }
}

// saves are one file each in savedata/SLUS-00869 (card 1) and its card2 folder; an old memcards/card1.mcd
// still counts until the game's next start splits it up
static void check_saves() {
    SaveInfo v;
    for (const std::wstring& sub : {std::wstring(), std::wstring(L"card2") + plat::kSep}) {
        const std::wstring d = s_saves + sub;
        for (const std::wstring& n : plat::list_files(d, L".bin")) {
            v.count++;
            v.newest = std::max(v.newest, plat::file_info(d + n).mtime);
        }
    }
    const std::wstring mcd = s_legacy + L"card1.mcd";
    const plat::FileInfo fa = plat::file_info(mcd);
    if (fa.exists && !fa.dir && fa.size == 131072) {
        if (FILE* f = plat::open_file(mcd, "rb")) {
            unsigned char dir[128 * 16];
            if (fread(dir, 1, sizeof dir, f) == sizeof dir)
                for (int b = 1; b < 16; b++) if (dir[b * 128] == 0x51) { v.count++; v.legacy = true; } // first block of a save
            fclose(f);
        }
        if (v.legacy) v.newest = std::max(v.newest, fa.mtime);
    }
    s_save = v;
}

static void open_saves() {
    plat::make_dirs(s_saves);
    plat::open_folder(s_saves);
}

static void check_pads() {
    std::vector<std::wstring> v;
    if (SDL_WasInit(SDL_INIT_GAMEPAD)) {
        SDL_UpdateGamepads();
        int n = 0;
        if (SDL_JoystickID* ids = SDL_GetGamepads(&n)) {
            for (int i = 0; i < n; i++) {
                const char* name = SDL_GetGamepadNameForID(ids[i]);
                v.push_back(name ? plat::from_utf8(name) : L"Controller");
            }
            SDL_free(ids);
        }
    }
    if (v != s_pads) { s_pads = v; plat::redraw(); }
}

// aicache/: the pictures texture_filtering = ai has redrawn, kept by the game next to itself (like savedata/)
static long long s_aic_bytes; // its size, read at start, on activation, after the game and after Clear
static std::filesystem::path aicache_dir() {
#ifdef _WIN32
    return std::filesystem::path(s_dir + L"aicache");
#else
    return std::filesystem::path(plat::to_utf8(s_dir) + "aicache");
#endif
}
static std::vector<std::filesystem::path> aicache_files(long long* bytes) { // never throws
    std::vector<std::filesystem::path> v;
    std::error_code ec;
    long long n = 0;
    for (std::filesystem::directory_iterator it(aicache_dir(), ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e;
        const auto size = it->is_regular_file(e) ? it->file_size(e) : 0;
        if (!e) n += (long long)size;
        v.push_back(it->path());
    }
    if (bytes) *bytes = n;
    return v;
}
static void aicache_scan() { aicache_files(&s_aic_bytes); }
static std::wstring mb_text(long long b) {
    wchar_t t[32];
    swprintf(t, 32, L"%.1f MB", std::max(b / 1048576.0, 0.1));
    return t;
}
// the launcher runs while the game is closed, so it deletes the files itself (a game started some other way keeps
// what it has in memory and makes the folder again); a file it can't delete (in use, read-only) is reported
static void aicache_clear() {
    int left = 0;
    for (const auto& p : aicache_files(nullptr)) {
        std::error_code e;
        std::filesystem::remove_all(p, e);
        if (e) left++;
    }
    std::error_code e;
    std::filesystem::remove(aicache_dir(), e); // empty now, or kept with what is left
    aicache_scan();
    snack(left ? std::to_wstring(left) + (left == 1 ? L" file" : L" files") +
                     L" of the cache couldn't be deleted (in use or read-only). " + mb_text(s_aic_bytes) + L" left."
               : L"Cache cleared.");
}

static void refresh_all() {
    find_disc();
    check_disc();
    check_saves();
    check_pads();
    aicache_scan();
}

static void play();
#ifdef __linux__
static void prepare_if_missing(); // the game made from the disc (a package with no game)
#endif
static void choose_disc() { plat::choose_disc(); }

// the .cue that lists this track file, in its folder ("" if none): a .bin was picked instead of its .cue
static std::wstring cue_of(const std::wstring& track) {
    std::wstring want = file_name(track);
    std::transform(want.begin(), want.end(), want.begin(), ::towlower);
    for (const std::wstring& n : plat::list_files(dir_of(track), L".cue")) {
        const std::wstring cue = dir_of(track) + file_name(n);
        FILE* f = plat::open_file(cue, "rb");
        if (!f) continue;
        char line[1024];
        bool lists = false;
        while (!lists && fgets(line, sizeof line, f)) {
            const std::string ln = line;
            const size_t p = ln.find("FILE"), q0 = p == std::string::npos ? p : ln.find('"', p);
            const size_t q1 = q0 == std::string::npos ? q0 : ln.find('"', q0 + 1);
            if (q1 == std::string::npos) continue;
            std::wstring name = file_name(plat::from_ini_path(ln.substr(q0 + 1, q1 - q0 - 1)));
            std::transform(name.begin(), name.end(), name.begin(), ::towlower);
            lists = name == want;
        }
        fclose(f);
        if (lists) return cue;
    }
    return L"";
}

void app_disc_chosen(const std::wstring& picked) {
    std::wstring path = picked, low = picked;
    std::transform(low.begin(), low.end(), low.begin(), ::towlower);
    if (low.size() < 4 || low.substr(low.size() - 4) != L".cue") { // the game opens the .cue (it lists the tracks)
        path = cue_of(picked);
        if (path.empty()) { snack(L"Pick the .cue file of the disc image, not " + file_name(picked) + L"."); return; }
    }
    std::string a;
    if (!plat::to_ini_path(path, a)) { snack(L"That folder name has characters the game can't open. Move the disc image to a plain-named folder."); return; }
    g_settings.disc = a;
    save();
    check_disc();
    if (s_disc.state == 2) snack(L"That disc isn't a Team Buddies disc this port knows. " + s_disc.detail);
    plat::redraw();
    if (s_play_after_choose && (s_disc.state == 1 || s_disc.state == 2)) { s_play_after_choose = false; play(); }
#ifdef __linux__
    else prepare_if_missing();
#endif
}

// ---------------------------------------------------------------- game process
static void start(const std::vector<std::string>& args, bool hide = true);
static void play() { start({}); }
static void room_ended();
// the ONLINE page's game in the background (page_room): its waiting room as it sent it last
static bool s_room;
static RoomView s_rv;
static std::string s_pick_sent;  // the "battle ..." line the game has, as far as the launcher knows

// the game for the disc at hand (an unknown disc: the first one's, which says what it needs)
static std::wstring game_name() {
    std::wstring name = plat::kGameExe;
    if (s_disc.known) {
        const size_t dot = name.rfind(L'.');
        name.insert(dot == std::wstring::npos ? name.size() : dot, s_disc.known->exe_suffix);
    }
    return name;
}

#ifdef __linux__
// A package made by tools/package_linux_kit.sh holds no game, only the port's source (source/ next to the launcher):
// the game is made here from the player's own disc by source/tools/prepare_game.sh, which installs what the build
// needs (pkexec pacman on Arch) and builds it. Its log's PROGRESS lines feed the Play page's bar, a NEEDS line is the
// command the player has to run when the packages could not be installed.
enum { PREP_IDLE, PREP_RUNNING, PREP_FAILED };
static int s_prep;
static long long s_prep_h;
static int s_prep_pct;
static std::wstring s_prep_step, s_prep_need, s_prep_err;
static std::wstring prep_script() { return s_dir + L"source/tools/prepare_game.sh"; }
static std::wstring prep_log() { return s_dir + L"prepare_game.log"; }
static bool can_prepare() { return s_disc.state == 1 && s_disc.known && exists(prep_script()); }

static void prepare_game() {
    if (s_prep == PREP_RUNNING || !can_prepare()) return;
    s_prep_need.clear();
    s_prep_err.clear();
    s_prep_pct = 0;
    s_prep_step = L"Getting ready";
    const std::vector<std::string> args = {plat::to_utf8(prep_script()), plat::to_utf8(plat::from_ini_path(g_settings.disc)),
                                           plat::to_utf8(s_dir), plat::to_utf8(game_name())};
    s_prep_h = plat::bg_start(L"/bin/sh", s_dir, args, {}, prep_log());
    if (!s_prep_h) {
        s_prep = PREP_FAILED;
        s_prep_err = L"The build couldn't start";
        return;
    }
    s_prep = PREP_RUNNING;
    s_page = 0; // the Play page shows the bar
    plat::set_timer(TIMER_PREP, 500);
    plat::redraw();
}

// a recognised disc whose game is not in the folder: make it
static void prepare_if_missing() {
    if (can_prepare() && !exists(s_dir + game_name())) prepare_game();
}

static void prep_tick() {
    std::string last;
    if (FILE* f = plat::open_file(prep_log(), "rb")) {
        char buf[1024];
        while (fgets(buf, sizeof buf, f)) {
            std::string l = buf;
            while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
            if (l.rfind("PROGRESS ", 0) == 0) {
                s_prep_pct = std::clamp(atoi(l.c_str() + 9), 0, 100);
                const size_t sp = l.find(' ', 9);
                s_prep_step = sp == std::string::npos ? L"" : plat::from_utf8(l.substr(sp + 1));
            } else if (l.rfind("NEEDS ", 0) == 0) s_prep_need = plat::from_utf8(l.substr(6));
            else if (!l.empty()) last = l;
        }
        fclose(f);
    }
    int code = -1;
    if (plat::bg_running(s_prep_h, &code)) { plat::redraw(); return; }
    plat::kill_timer(TIMER_PREP);
    plat::bg_stop(s_prep_h);
    s_prep_h = 0;
    if (code == 0 && exists(s_dir + game_name())) {
        s_prep = PREP_IDLE;
        snack(L"The game is ready. Have fun!");
    } else {
        s_prep = PREP_FAILED;
        s_prep_err = plat::from_utf8(last);
    }
    plat::redraw();
}
#endif

// args: the ONLINE page's room to go to (none: the game as usual); hide: the launcher hides at once
static void start(const std::vector<std::string>& args, bool hide) {
    if (s_game) return;
    if (s_update == UPD_INSTALLING || s_update == UPD_RESTARTING) return; // the game's files may be mid-swap
    if (s_disc.state == 3 || s_disc.state == 0) { s_play_after_choose = true; choose_disc(); return; }
    const std::wstring name = game_name();
    const std::wstring exe = s_dir + name;
    if (!exists(exe)) {
#ifdef __linux__
        if (can_prepare()) { // made from the disc first; the player starts it again once it is ready
            prepare_game();
            snack(L"Making the game from your disc first. It takes a few minutes.");
            return;
        }
#endif
        snack(s_disc.known && s_disc.known->exe_suffix[0]
                  ? L"This folder has no game for the " + std::wstring(s_disc.known->region) + L" disc (" + name + L" is missing)."
                  : name + L" is missing from this folder.");
        return;
    }
    save();
    // let the game own the controllers while it runs
    if (SDL_WasInit(SDL_INIT_GAMEPAD)) SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    std::wstring err;
    online_list_stop(); // the game asks the server itself
    plat::text_input(false);
    if (!plat::start_game(exe, s_dir, args, err, hide)) {
        snack(L"Couldn't start the game (" + err + L").");
        SDL_InitSubSystem(SDL_INIT_GAMEPAD);
        return;
    }
    s_game = true;
    ui::close_popup();
}

static bool s_solo_again;   // the solo room's battle ended (not left): its room opens again
static void solo_go();
static void game_exited(int code) {
    s_game = false;
    std::string bye; // an online session from here: why it ended, as the game said
    if (s_room) { room_link_poll(s_rv); bye = room_bye(); }
    room_ended();
    if (s_solo_again && code == 0) { // the room's game runs unseen: the launcher shows the room again
        s_solo_again = false;
        SDL_InitSubSystem(SDL_INIT_GAMEPAD);
        plat::game_ended();
        solo_go();
        return;
    }
    s_solo_again = false;
    settings_load(s_ini); // the game saves hotkey changes (F2-F11) on exit
    SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    refresh_all();
    plat::game_ended();
    if (code == 0 && !bye.empty()) {
        std::wstring w = plat::from_utf8(bye);
        if (!w.empty()) w[0] = (wchar_t)towupper(w[0]);
        snack(L"The online session ended: " + w + L".");
    }
    if (code != 0) {
        wchar_t msg[200];
        swprintf(msg, 200, L"The game quit with an error (code %u). teambuddies.log has the details.", (unsigned)code);
        snack(msg);
    }
}

// ---------------------------------------------------------------- patch notes (CHANGELOG.md, embedded)
struct NoteLine { int kind; std::wstring text; }; // 0 version, 1 section, 2 bullet, 3 paragraph
static std::vector<NoteLine> s_notes;

static std::wstring strip_md(std::wstring s) {
    std::wstring o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == L'`') continue;
        if (s[i] == L'*' && i + 1 < s.size() && s[i + 1] == L'*') { i++; continue; }
        o += s[i];
    }
    return o;
}

// CHANGELOG-style markdown (## version, ### section, - bullet, paragraphs) as lines to draw; version: the first
// "## 0.2.0 - ..." heading is this build's (the CHANGELOG's own, not a release's notes)
static void parse_notes(const std::wstring& all, std::vector<NoteLine>& out, bool version) {
    size_t p = 0;
    bool joined = false; // the line before was text of the same paragraph (no blank line since)
    while (p <= all.size()) {
        size_t e = all.find(L'\n', p);
        std::wstring ln = all.substr(p, e == std::wstring::npos ? std::wstring::npos : e - p);
        p = e == std::wstring::npos ? all.size() + 1 : e + 1;
        while (!ln.empty() && (ln.back() == L'\r' || ln.back() == L' ')) ln.pop_back();
        const bool follows = joined;
        joined = false;
        if (ln.empty() || ln.rfind(L"# ", 0) == 0) continue;
        if (follows && ln[0] != L'#' && ln.rfind(L"- ", 0) != 0) { // a paragraph wrapped over several lines
            out.back().text += L" " + strip_md(ln);
            joined = true;
            continue;
        }
        if (version && ln.rfind(L"## ", 0) == 0 && s_version.empty() && ln.size() > 3 && iswdigit(ln[3])) // "## 0.2.0 - 2026-10-31"
            s_version = ln.substr(3, ln.find(L' ', 3) == std::wstring::npos ? std::wstring::npos : ln.find(L' ', 3) - 3);
        if (ln.rfind(L"## ", 0) == 0) out.push_back({0, ln.substr(3)});
        else if (ln.rfind(L"### ", 0) == 0) out.push_back({1, ln.substr(4)});
        else if (ln.rfind(L"- ", 0) == 0) out.push_back({2, strip_md(ln.substr(2))});
        else if (ln.rfind(L"  ", 0) == 0 && !out.empty() && out.back().kind == 2) {
            size_t a = ln.find_first_not_of(L' ');
            out.back().text += L" " + strip_md(ln.substr(a));
        } else {
            out.push_back({3, strip_md(ln)});
            joined = true;
        }
    }
}

static void load_notes() { parse_notes(plat::from_utf8(plat::changelog()), s_notes, true); }

// ---------------------------------------------------------------- updates (update.cpp / linux/update_linux.cpp)
// The check runs when the launcher opens (check_updates in the ini) and from the side bar; an install from the
// update card. Each runs on a worker thread that posts its result; the install's progress is polled for the bar.
static std::wstring s_update_raw_tag;          // the newer release's tag as GitHub has it ("v0.3.0")
static std::wstring s_update_error;            // why an install failed
static std::wstring s_worker_tag, s_worker_err; // a worker's answer, written before it posts, read after
static UpdateProgress s_progress;
static bool s_update_quiet;  // the check at start: offline is no news, only a check the player asked for says so
static bool s_update_auto;   // test harness (TB_UPDATE_AUTO): install what the check finds, then close
static std::string s_worker_notes;  // the check's notes (the CHANGELOG's, else the release's; UTF-8), as s_worker_tag
static std::wstring s_update_notes; // the newer release's notes, for the pop-up ("" if GitHub had none)
static void update_dialog_open();   // the pop-up the check at start opens (drawn further down)
static int s_cleanup_tries;  // after an update: the old launcher may still be closing, its files go a moment later

static int run_check() {
    std::wstring tag, err;
    std::string notes;
    int result = UPD_FAILED;
    if (update_latest(tag, err, &notes, s_version))
        result = !tag.empty() && update_newer(tag, s_version) ? UPD_AVAILABLE : UPD_LATEST;
    s_worker_tag = tag;
    s_worker_err = err;
    s_worker_notes = notes;
    update_log(L"check: latest '%ls' (this is %ls) %ls", tag.c_str(), s_version.c_str(), err.c_str());
    return result;
}

static void check_worker() { plat::post(MSG_UPDATE_CHECKED, run_check()); }

static void install_worker() {
    std::wstring err;
    const bool ok = update_install(s_dir, s_update_raw_tag, s_progress, err);
    s_worker_err = err;
    if (!ok) update_log(L"install failed: %ls", err.c_str());
    plat::post(MSG_UPDATE_INSTALLED, ok);
}

static void check_updates(bool quiet = false) {
    if (s_update == UPD_CHECKING || s_update == UPD_INSTALLING || s_update == UPD_RESTARTING) return;
#ifdef __linux__
    if (exists(prep_script())) return; // a package that makes its game here: a release would replace it with another build
#endif
    s_update = UPD_CHECKING;
    s_update_quiet = quiet;
    if (!plat::run_thread(check_worker)) s_update = quiet ? UPD_IDLE : UPD_FAILED;
    plat::redraw();
}

static void install_update() {
    if (s_update != UPD_AVAILABLE && s_update != UPD_INSTALL_FAILED) return;
    s_update = UPD_INSTALLING;
    s_update_error.clear();
    s_progress.phase = UPH_DOWNLOAD;
    s_progress.done = s_progress.total = 0;
    if (plat::run_thread(install_worker)) plat::set_timer(TIMER_PROGRESS, 100); // redraws the progress bar
    else {
        s_update = UPD_INSTALL_FAILED;
        s_update_error = L"couldn't start the download";
    }
    plat::redraw();
}

static void update_checked(int result) {
    s_update = result == UPD_FAILED && s_update_quiet ? UPD_IDLE : result;
    if (result == UPD_AVAILABLE) {
        s_update_raw_tag = s_worker_tag;
        s_update_tag = s_worker_tag.size() > 1 && (s_worker_tag[0] == L'v' || s_worker_tag[0] == L'V') ? s_worker_tag.substr(1) : s_worker_tag;
        s_update_notes = plat::from_utf8(s_worker_notes);
        // the check at start asks once (the side bar's check does not), unless this version was skipped: the card
        // still offers it
        if (s_update_quiet && !s_update_auto) {
            if (plat::to_utf8(s_update_raw_tag) != g_settings.update_skip) update_dialog_open();
            else update_log(L"popup: %ls was skipped, not shown", s_update_raw_tag.c_str());
        }
    }
    if (s_update_auto) {
        if (result == UPD_AVAILABLE) install_update();
        else plat::close();
    }
    plat::redraw();
}

static void open_release() { plat::open_url(update_release_page()); }

// the new files are in place: start the new launcher (it deletes the old files) and close this one
static void restart_updated() {
    if (plat::restart_updated(s_dir)) { plat::quit(); return; }
    s_update = UPD_LATEST;
    snack(L"Updated. Open the launcher again to use the new version.");
}

static void update_installed(bool ok) {
    plat::kill_timer(TIMER_PROGRESS);
    if (ok) {
        s_update = UPD_RESTARTING;
        restart_updated();
        return;
    }
    s_update = UPD_INSTALL_FAILED;
    s_update_error = s_worker_err;
    if (!s_update_error.empty()) s_update_error[0] = (wchar_t)towupper(s_update_error[0]);
    if (s_update_auto) plat::close();
    plat::redraw();
}

static void cleanup_tick() {
    if (!s_cleanup_tries) return;
    const bool clean = update_cleanup(s_dir);
    if (clean || --s_cleanup_tries == 0) {
        s_cleanup_tries = 0;
        update_log(L"cleanup %ls", clean ? L"done" : L"left files behind");
        if (s_update_auto) plat::close();
    }
}

// ---------------------------------------------------------------- drawing: shared pieces
enum Ids { // widget ids (segmented buttons use id*32+segment, keep these below 1000)
    ID_MIN = 1, ID_CLOSE, ID_SAVES, ID_NEWS, ID_SEAT, // ID_SEAT + 0..3: the Play page's four players
    ID_NAV = 10, ID_TABS = 20, ID_RESET = 30, ID_CHOOSE, ID_PLAY, ID_PLAY_BIG, ID_DISC_ROW,
    ID_RENDERER = 40, ID_SCALE, ID_TRUECOLOR, ID_TEXFILTER, ID_VSYNC, ID_FRAMERATE, ID_AA, ID_HDTEXT, ID_RECOMMEND,
    ID_AICLEAR = 49,
    ID_DISPLAY = 50, ID_WINSIZE, ID_ASPECT, ID_SCALING, ID_WIDESCREEN, ID_SHOWFPS, ID_FSRES, ID_HUDSCALE,
    ID_SKIPINTRO = 60, ID_CPU, ID_VOLUME, ID_MULTITAP, ID_DISCORD, ID_SMOOTH, ID_LANGUAGE,
    ID_ICONS = 70, ID_VIBRATION, ID_ANALOG,
    ID_UPDATE = 80, ID_UPDATE_AUTO, ID_UPDATE_PAGE, ID_UPDATE_BAR, ID_PREP_BAR,
    ID_BIND_DEV = 90, ID_BIND_MODERN, ID_BIND_CLASSIC, ID_BIND = 100, // ID_BIND + action * 8 + 0/1: key slots, 2/3: their clear buttons, 4: controller
    ID_HUDSTYLE = 58,
    ID_ONLINE = 800, ID_ONL_QUICK, ID_ONL_PUBLIC, ID_ONL_PRIVATE, ID_ONL_JOIN, ID_ONL_CODE, ID_ONL_NAME,
    ID_ONL_ROOM = 810, // + 0..11: the listed rooms' Join buttons
    ID_ONL_START = 830, ID_ONL_LEAVE, ID_ONL_EMOTE, // ID_ONL_EMOTE + 0..3: quick chat
    ID_ONL_CHAT = 836, ID_ONL_SEND,                   // the room's typed chat
    ID_BT_TYPE = 840, ID_BT_MAP, ID_BT_LIMIT, ID_BT_TOYS, ID_BT_RADAR, ID_BT_STATS, ID_BT_REFEREE, // the host's battle and rules
    ID_MAPS = 860, ID_MAPS_ADD, ID_MAPS_FOLDER, ID_MAPS_LIST, ID_SOLO, ID_SOLO_CPUS, ID_PICK_CLOSE, ID_BT_TILE,
    ID_ED_OPEN = 880, ID_ED_STOP, ID_ED_UPDATE, ID_ED_BAR, ID_ED_NEW, ID_ED_EMPTY,
    ID_ED_ROW = 3000, // + row: the Level editor page's custom maps' Edit
    ID_MAPS_ROW = 2000, // + 4 * row: Remove, its confirmation, Play, Edit
    ID_PICK_TILE = 1000, // + map: the map picker's tiles
    ID_DLG = 900, ID_DLG_SKIP, ID_DLG_LATER, ID_DLG_UPDATE, ID_DLG_NOTES, // the update pop-up
    ID_HUD = 910, ID_HUD_KEEP, ID_HUD_USE,                                // the first start's HUD pop-up
};

static float content_x() { return kNavW + 40; }
static float content_w() { return ui::W - kNavW - 80; }

// bottom of the navigation rail: this build's version, and the update check; a newer release shows as a
// crate-yellow card with the way to get it
static void update_panel() {
    using namespace ui;
    const float bottom = H - kFooterH;
    std::wstring date = plat::from_utf8(__DATE__); // "Nov  1 2026": one space, not the padding of a one-digit day
    for (size_t i; (i = date.find(L"  ")) != std::wstring::npos;) date.erase(i, 1);
    std::wstring ver = (s_version.empty() ? L"" : L"v" + s_version + L" · ") + L"built " + date;
    text(ver, {28, bottom - 34, kNavW - 40, 20}, F_BODY_SMALL, col::alpha(col::on_surface_variant, 0.7f));
#ifdef __linux__
    if (exists(prep_script())) return; // no updates (check_updates)
#endif
    const u32 ink = col::on_tertiary_container, ink2 = col::alpha(col::on_tertiary_container, 0.8f);
    if (s_update == UPD_AVAILABLE) {
        Rc c = {16, bottom - 164, kNavW - 32, 124};
        fill(c, col::tertiary_container, 16);
        text(L"Version " + s_update_tag + L" is out", {c.x + 16, c.y + 14, c.w - 32, 24}, F_LABEL, ink);
        text(s_version.empty() ? L"A newer version" : L"You have " + s_version, {c.x + 16, c.y + 38, c.w - 32, 20}, F_BODY_SMALL, ink2);
        if (button_tertiary(ID_UPDATE, {c.x + 16, c.y + 72, c.w - 32, 36}, L"Update now", ic::download)) install_update();
        return;
    }
    if (s_update == UPD_INSTALLING || s_update == UPD_RESTARTING) {
        // M3 linear progress: the download's share, then full while the files are checked and swapped
        Rc c = {16, bottom - 132, kNavW - 32, 92};
        fill(c, col::tertiary_container, 16);
        const int phase = s_progress.phase;
        const long long done = s_progress.done, total = s_progress.total;
        std::wstring title = s_update == UPD_RESTARTING ? L"Installed " : phase == UPH_DOWNLOAD ? L"Downloading " : L"Installing ";
        text(title + s_update_tag, {c.x + 16, c.y + 14, c.w - 32, 24}, F_LABEL, ink);
        Rc bar = {c.x + 16, c.y + 46, c.w - 32, 4};
        float share = s_update == UPD_RESTARTING || phase != UPH_DOWNLOAD ? 1.0f : total > 0 ? (float)std::min(1.0, (double)done / total) : 0.0f;
        fill(bar, col::alpha(ink, 0.24f), 2);
        if (share > 0) fill({bar.x, bar.y, std::max(4.0f, bar.w * anim(ID_UPDATE_BAR, share, 12)), bar.h}, col::tertiary, 2);
        wchar_t detail[64] = L"Restarting…"; // not by swprintf: on macOS it fails on a non-ASCII character
        if (s_update == UPD_RESTARTING) {}
        else if (phase == UPH_CHECK) swprintf(detail, 64, L"Checking the files");
        else if (phase == UPH_REPLACE) swprintf(detail, 64, L"Replacing the files");
        else if (total > 0) swprintf(detail, 64, L"%.1f of %.1f MB", done / 1048576.0, total / 1048576.0);
        else swprintf(detail, 64, L"%.1f MB", done / 1048576.0);
        text(detail, {c.x + 16, c.y + 58, c.w - 32, 20}, F_BODY_SMALL, ink2);
        return;
    }
    if (s_update == UPD_INSTALL_FAILED) {
        // nothing was changed: try again, or take the release by hand
        Rc c = {16, bottom - 222, kNavW - 32, 182};
        fill(c, col::surface_high, 16);
        text(L"Update failed", {c.x + 16, c.y + 14, c.w - 32, 24}, F_LABEL, col::error);
        text(s_update_error + L". Your files are unchanged.", {c.x + 16, c.y + 38, c.w - 32, 52}, F_BODY_SMALL, col::on_surface_variant, A_LEFT, true);
        if (button_tonal(ID_UPDATE, {c.x + 16, c.y + 94, c.w - 32, 36}, L"Try again", ic::sync)) install_update();
        if (button_text(ID_UPDATE_PAGE, {c.x + 16, c.y + 134, c.w - 32, 36}, L"Get it from GitHub", ic::download)) open_release();
        return;
    }
    const bool busy = s_update == UPD_CHECKING;
    const std::wstring label = busy ? L"Checking…" : L"Check for updates";
    if (button_text(ID_UPDATE, {16, bottom - 98, text_width(label, F_LABEL) + 18 + 8 + 32, 36}, label, ic::sync, !busy)) check_updates();
    if (s_update == UPD_LATEST)
        text(L"You're up to date", {28, bottom - 58, kNavW - 40, 20}, F_BODY_SMALL, col::success);
    else if (s_update == UPD_FAILED) text(L"Couldn't reach GitHub", {28, bottom - 58, kNavW - 40, 20}, F_BODY_SMALL, col::error);
}

static void maps_scan(); // the Maps page

static void nav() {
    using namespace ui;
    fill({0, 0, kNavW, H - kFooterH}, col::surface_low);
    // wordmark: the game's name, BUDDIES in the crate yellow
    text(L"TEAM", {28, 34, 200, 32}, F_WORDMARK, col::on_surface);
    text(L"BUDDIES", {28, 62, 200, 32}, F_WORDMARK, col::primary);
    text(L"Native PC port", {29, 98, 200, 18}, F_BODY_SMALL, col::on_surface_variant);
    // top to bottom; page: s_page's value for it (Online came last, so its number is 3)
    struct Item { const wchar_t* label; wchar_t glyph; int page; } items[] = {
        {L"Play", ic::play, 0}, {L"Online", ic::game, 3}, {L"Maps", ic::folder, 4}, {L"Editor", ic::edit, 5},
        {L"Settings", ic::settings, 1},
        {L"Patch notes", ic::notes, 2}};
    const int n_items = (int)(sizeof items / sizeof items[0]);
    float y = 148;
    int at = 0;
    for (int i = 0; i < n_items; i++) if (items[i].page == s_page) at = i;
    float ind = anim(ID_NAV + 9, (float)at, 18); // the active indicator slides between items
    fill({16, y + ind * 56, kNavW - 32, 52}, col::secondary_container, 26);
    for (int i = 0; i < n_items; i++) {
        Rc r = {16, y + i * 56, kNavW - 32, 52};
        const int pg = items[i].page;
        bool sel = s_page == pg;
        state_layer(r, ID_NAV + pg, col::on_surface, 26);
        u32 fg = sel ? col::on_secondary_container : col::on_surface_variant;
        icon(items[i].glyph, {r.x + 16, r.y, 24, r.h}, fg, F_ICON_LARGE);
        text(items[i].label, {r.x + 56, r.y, r.w - 64, r.h}, F_LABEL, sel ? col::on_secondary_container : col::on_surface);
        if (clicked(ID_NAV + pg, r) && s_page != pg) {
            s_page = pg;
            s_notes_scroll = 0;
            close_popup();
            if (pg == 4 || pg == 5) maps_scan();
            request_frame();
        }
    }
    update_panel();
}

static void title_bar() {
    using namespace ui;
    if (icon_button(ID_MIN, {W - 96, 0, 48, 40}, ic::minimize, col::surface_highest)) plat::minimize();
    if (icon_button(ID_CLOSE, {W - 48, 0, 48, 40}, ic::close, 0xFFC42B1C)) plat::close();
}

static void footer() {
    using namespace ui;
    Rc f = {0, H - kFooterH, W, kFooterH};
    fill(f, col::surface_container);
    line(0, f.y + 0.5f, W, f.y + 0.5f, col::outline_variant);
    u32 dot = s_disc.state == 1 ? col::success : s_disc.state == 0 ? col::primary : col::error;
    circle(36, f.y + f.h / 2, 5, dot);
    std::wstring t = s_disc.state == 0 ? L"No disc yet" : s_disc.title;
    std::wstring d = s_disc.state == 0 ? L"Pick your Team Buddies .cue and you're good to go" : s_disc.detail;
    float bw = 148, cw = text_width(L"Choose disc", F_LABEL) + 18 + 8 + 48;
    text(t, {52, f.y + 18, W - bw - cw - 120, 22}, F_TITLE, col::on_surface);
    text(d, {52, f.y + 40, W - bw - cw - 120, 20}, F_BODY_SMALL, col::on_surface_variant);
    if (button_outlined(ID_CHOOSE, {W - 28 - bw - 12 - cw, f.y + 18, cw, 44}, L"Choose disc", ic::disc)) choose_disc();
    const bool updating = s_update == UPD_INSTALLING || s_update == UPD_RESTARTING; // the game's files may be mid-swap
    bool can_play = (s_disc.state == 1 || s_disc.state == 2) && !updating;
#ifdef __linux__
    can_play = can_play && s_prep != PREP_RUNNING;
#endif
    if (button_hero(ID_PLAY, {W - 28 - bw, f.y + 14, bw, 52}, L"Play", ic::play, can_play)) play();
}

static void snackbar() {
    using namespace ui;
    if (s_snack.empty() || plat::ticks_ms() > s_snack_until) return;
    float w = std::min(text_width(s_snack, F_BODY) + 32, W - kNavW - 48);
    Rc r = {kNavW + (W - kNavW - w) / 2, H - kFooterH - 64, w, 48};
    fill({r.x, r.y + 2, r.w, r.h}, 0x40000000, 6);
    fill(r, col::inverse_surface, 6);
    text(s_snack, r.inset(16, 0), F_BODY, col::inverse_on_surface);
}

static void page_header(const wchar_t* title, const wchar_t* sub) {
    using namespace ui;
    text(title, {content_x(), 36, content_w() - 140, 44}, F_HEADLINE, col::on_surface);
    text(sub, {content_x(), 82, content_w() - 40, 40}, F_BODY, col::on_surface_variant, A_LEFT, true);
}

// one settings row: title + supporting text on the left, the control's rect returned on the right
// refresh rate of the monitor the launcher is on (the game follows the one its own window is on)
static int monitor_hz() { return plat::monitor_hz(); }

static int s_rows = 6; // rows on the settings tab being drawn
static Rc row(int i, const std::wstring& title, const std::wstring& sub, float control_w, bool enabled = true) {
    using namespace ui;
    // 66 DIPs per row; a tab with more rows than fit above the footer packs them closer
    const float pitch = std::min(66.0f, std::floor((H - kFooterH - 196 - 4) / s_rows)), off = std::floor((pitch - 66) / 2);
    float y = 196 + i * pitch;
    float cx = content_x(), cw = content_w();
    u32 a = enabled ? 0 : 1;
    text(title, {cx, y + 12 + off, cw - control_w - 24, 24}, F_TITLE, a ? col::alpha(col::on_surface, 0.38f) : col::on_surface);
    text(sub, {cx, y + 36 + off, cw - control_w - 24, 22}, F_BODY_SMALL, a ? col::alpha(col::on_surface_variant, 0.38f) : col::on_surface_variant);
    if (i > 0) line(cx, y + 0.5f, cx + cw, y + 0.5f, col::outline_variant);
    return {cx + cw - control_w, y + 12 + off, control_w, 48};
}

// ---------------------------------------------------------------- pages
// c darkened by k (0 to 1)
static u32 darker(u32 c, float k) {
    auto ch = [&](int sh) { return (u32)(((c >> sh) & 255) * (1 - k)) << sh; };
    return 0xFF000000 | ch(16) | ch(8) | ch(0);
}

// A buddy, the game's capsule fellow: a pill, two feet, two hands and two eyes looking towards the Play button.
// x, y: the pill's top left; w: its width. on: somebody plays in this seat; otherwise an outline with its eyes
// shut (dim: the seat needs the multitap first).
static void buddy(float x, float y, float w, u32 c, bool on, bool dim) {
    using namespace ui;
    const float h = std::floor(w * 1.34f), mid = x + w / 2, ey = y + h * 0.36f, ex = w * 0.19f;
    if (!on) {
        const u32 o = col::alpha(col::outline, dim ? 0.35f : 0.8f);
        stroke({x, y, w, h}, o, w / 2, 1.5f);
        line(mid - ex - 4, ey, mid - ex + 4, ey, o, 1.5f);
        line(mid + ex - 4, ey, mid + ex + 4, ey, o, 1.5f);
        return;
    }
    const u32 sole = darker(c, 0.3f);
    fill({x + w * 0.06f, y + h - 6, w * 0.38f, 10}, sole, 5); // feet, behind the pill
    fill({x + w * 0.56f, y + h - 6, w * 0.38f, 10}, sole, 5);
    circle(x - 2, y + h * 0.62f, w * 0.15f, c); // hands
    circle(x + w + 2, y + h * 0.62f, w * 0.15f, c);
    fill({x, y, w, h}, c, w / 2);
    for (float s : {-1.0f, 1.0f}) {
        circle(mid + s * ex, ey, w * 0.14f, 0xFFFFFFFF);
        circle(mid + s * ex + 1.5f, ey + 1.5f, w * 0.065f, 0xFF1A1B21);
    }
}

// s wrapped into r; what does not fit is cut at a word and ends in an ellipsis
static void text_fit(std::wstring s, Rc r, Font f, u32 c) {
    using namespace ui;
    if (text_height(s, f, r.w) > r.h + 1) {
        const std::wstring dots = L"\u2026";
        while (!s.empty() && text_height(s + dots, f, r.w) > r.h + 1) {
            const size_t sp = s.find_last_of(L' ');
            s.erase(sp == std::wstring::npos ? 0 : sp);
        }
        s += dots;
    }
    text(s, r, f, c, A_LEFT, true);
}

static void keycaps(float x, float y, const std::vector<std::wstring>& keys, const std::wstring& action, float colw) {
    using namespace ui;
    float kx = x;
    for (auto& k : keys) {
        float w = std::max(28.0f, text_width(k, F_LABEL_SMALL) + 16);
        fill({kx, y, w, 26}, col::surface_high, 6); // a key cap
        stroke({kx, y, w, 26}, col::outline_variant, 6);
        text(k, {kx, y, w, 26}, F_LABEL_SMALL, col::on_surface, A_CENTER);
        kx += w + 4;
    }
    text(action, {kx + 6, y, x + colw - kx - 10, 26}, F_BODY_SMALL, col::on_surface_variant);
}

// the keys on BindAction a (the first only unless all), arrows as arrows, long names as their caps
static std::vector<std::wstring> keys_of(int a, bool all = false, bool mouse = true) {
    std::vector<std::wstring> v;
    for (int i = 0; i < (all ? BIND_KEYS : 1); i++) {
        const int k = g_settings.bind.key[a][i];
        if (k < 0 || k >= KEY_COUNT || (!mouse && key_mouse(k))) continue;
        const std::string n = key_info(k).name;
        v.push_back(n == "Up" ? L"↑" : n == "Down" ? L"↓" : n == "Left" ? L"←" : n == "Right" ? L"→"
                    : plat::from_utf8(n.size() > 6 ? key_info(k).cap : n.c_str())); // long names as caps: SHIFT, LMB, ESC

    }
    return v;
}
static std::vector<std::wstring> keys_of(std::initializer_list<int> as) {
    std::vector<std::wstring> v;
    for (int a : as) for (auto& k : keys_of(a)) v.push_back(k);
    return v;
}

// the Play page's controls, as teambuddies.ini has them (Settings, Buttons): the keyboard's keys in two columns, and
// a drawing of the mouse with what its buttons and wheel do pointed at them
static const struct { int a; const wchar_t* does; } kLegend[] = {
    {-1, L"Move"}, {BA_CROSS, L"Jump"}, {BA_SQUARE, L"Fire, pick up"}, {BA_R1, L"Lock on"},
    {BA_TRIANGLE, L"Switch buddy"}, {BA_CIRCLE, L"Action"}, {BA_L1, L"Orders"}, {BA_L2, L"Build"},
    {BA_R2, L"Binoculars"}, {BA_SELECT, L"Rotate view"}, {BA_START, L"Pause"}};

// what the mouse key m (key_mouse) does, "" if nothing; the wheel's either way counts for up and down too
static std::wstring mouse_does(int m) {
    for (int a = 0; a < BA_FAST; a++)
        for (int k : g_settings.bind.key[a]) {
            const int km = key_mouse(k);
            if (km == m || (km == 6 && (m == 7 || m == 8))) {
                for (auto& l : kLegend) if (l.a == a) return l.does;
                return bind_action(a).does;
            }
        }
    return L"";
}

static void controls_legend(float cx, float cw) {
    using namespace ui;
    const float kw = cw * 0.62f, colw = kw / 2, pitch = 31;
    text(L"Keyboard", {cx, 364, kw, 22}, F_LABEL, col::tertiary);
    int n = 0;
    for (auto& l : kLegend) {
        std::vector<std::wstring> k = l.a < 0 ? keys_of({BA_UP, BA_LEFT, BA_DOWN, BA_RIGHT}) : keys_of(l.a, true, false);
        if (l.a >= 0 && k.empty()) continue; // on the mouse only: the drawing shows it
        keycaps(cx + n % 2 * colw, 392 + n / 2 * pitch, k, l.does, colw);
        n++;
    }
    // the mouse: a body with its two buttons and the wheel, each in its own colour with a line to what it does
    const float x0 = cx + kw + 16, w = cw - kw - 16, mx = x0 + w / 2, my = 462, bw = 76;
    text(L"Mouse", {x0, 364, w, 22}, F_LABEL, col::tertiary);
    const u32 c_left = 0xFFE7A0DA, c_right = 0xFF8FB8F0, c_wheel = 0xFF7FD4B0;
    const std::wstring left = mouse_does(1), right = mouse_does(3), mid = mouse_does(2);
    const std::wstring up = mouse_does(7), down = mouse_does(8);
    const std::wstring scroll = up == down ? up : up.empty() ? down : down.empty() ? up : up + L" / " + down;
    // the side buttons, if the ini puts them on something: on one line under the body, or a line each when that is
    // too wide; the body gives up height for them so they end above the footer
    const std::wstring back = mouse_does(4), fwd = mouse_does(5);
    std::wstring side = back.empty() ? L"" : L"Back button: " + back;
    if (!fwd.empty()) {
        const std::wstring f = L"Forward: " + fwd, one = side + L"   " + f;
        side = side.empty() ? f : text_width(one, F_BODY_SMALL) <= w ? one : side + L"\n" + f;
    }
    const float side_h = side.empty() ? 0 : text_height(side, F_BODY_SMALL, w) + 6;
    const float bh = std::floor(std::clamp(H - kFooterH - 6 - side_h - my, 84.f, 118.f));
    fill({mx - bw / 2, my, bw, bh}, col::surface_high, bw / 2);
    stroke({mx - bw / 2, my, bw, bh}, col::outline, bw / 2, 1.5f);
    line(mx - bw / 2 + 3, my + 50, mx + bw / 2 - 3, my + 50, col::outline, 1.5f); // where the buttons end
    line(mx, my + 2, mx, my + 50, col::outline, 1.5f);
    if (!left.empty()) fill({mx - bw / 2 + 6, my + 6, bw / 2 - 12, 40}, col::alpha(c_left, 0.85f), 13);
    if (!right.empty()) fill({mx + 6, my + 6, bw / 2 - 12, 40}, col::alpha(c_right, 0.85f), 13);
    fill({mx - 6, my + 12, 12, 26}, !scroll.empty() || !mid.empty() ? c_wheel : col::outline_variant, 6);
    stroke({mx - 6, my + 12, 12, 26}, col::surface, 6, 1.5f);
    const float lw = mx - bw / 2 - 14 - x0; // the room either side of the mouse for a label
    auto callout = [&](const std::wstring& does, const wchar_t* part, u32 c, float px, float py, bool on_left) {
        if (does.empty()) return;
        const float ex = on_left ? mx - bw / 2 - 10 : mx + bw / 2 + 10, ly = py + 34;
        line(px, py, px, ly, c, 1.5f);
        line(px, ly, ex, ly, c, 1.5f);
        circle(px, py, 3, c);
        const Rc r = {on_left ? x0 : ex + 4, ly - 20, lw, 20};
        text(part, r, F_LABEL_SMALL, c, on_left ? A_RIGHT : A_LEFT);
        text(does, {r.x, ly + 2, lw, 40}, F_BODY_SMALL, col::on_surface, on_left ? A_RIGHT : A_LEFT, true);
    };
    callout(left, L"LEFT CLICK", c_left, mx - bw / 4 - 2, my + 26, true);
    callout(right, L"RIGHT CLICK", c_right, mx + bw / 4 + 2, my + 26, false);
    // the wheel: turned and pressed, above the mouse
    if (!scroll.empty() || !mid.empty()) {
        line(mx, my + 12, mx, my - 6, c_wheel, 1.5f);
        text(L"WHEEL", {x0, my - 62, w, 18}, F_LABEL_SMALL, c_wheel, A_CENTER);
        float y = my - 44;
        if (!scroll.empty()) { text(L"Scroll: " + scroll, {x0, y, w, 18}, F_BODY_SMALL, col::on_surface, A_CENTER); y += 18; }
        if (!mid.empty()) text(L"Press: " + mid, {x0, y, w, 18}, F_BODY_SMALL, col::on_surface, A_CENTER);
    }
    if (!side.empty()) text(side, {x0, my + bh + 6, w, side_h}, F_BODY_SMALL, col::on_surface_variant, A_CENTER, true);
}

static void page_play() {
    using namespace ui;
    float cx = content_x(), cw = content_w();
    // the headline says where things stand, the line under it what to do next
    std::wstring head = L"Ready when you are.";
    std::wstring sub = L"Team Buddies (PlayStation, 2000) by Psygnosis, running natively on ";
    sub += std::wstring(plat::kSystem) + L".";
    if (s_game) {
        head = L"Game on!";
        sub = L"Team Buddies is up and running. Have fun!";
    } else if (s_disc.state == 0) {
        head = L"First, find your disc.";
        sub = L"Pick your Team Buddies .cue with Choose disc, down in the corner.";
    } else if (s_disc.state == 2) {
        head = L"Is that the right disc?"; // not recognised; Play stays on, the check may miss
        sub = L"It doesn't look like Team Buddies. Pick another disc, or hit Play to try it anyway.";
    } else if (s_disc.state != 1) {
        head = L"Can't find your disc.";
        sub = L"The disc image isn't where it used to be. Choose it again down below.";
    }
#ifdef __linux__
    if (s_prep == PREP_RUNNING) {
        head = L"Making the game from your disc.";
        sub = s_prep_step + L" (" + std::to_wstring(s_prep_pct) + L"%). It takes a few minutes, once.";
    } else if (s_prep == PREP_FAILED && !s_prep_need.empty()) {
        head = L"A few packages are missing.";
        sub = L"Run this in a terminal, then press Play: " + s_prep_need;
    } else if (s_prep == PREP_FAILED) {
        head = L"Couldn't make the game.";
        sub = (s_prep_err.empty() ? L"The build stopped" : s_prep_err) + L". Press Play to try again.";
    }
#endif
    text(head, {cx, 30, cw, 56}, F_DISPLAY, col::on_surface);
    text(sub, {cx, 86, cw, 22}, F_BODY, col::on_surface_variant);
#ifdef __linux__
    if (s_prep == PREP_RUNNING) {
        const Rc bar = {cx, 114, cw, 4};
        fill(bar, col::alpha(col::primary, 0.24f), 2);
        fill({bar.x, bar.y, std::max(4.0f, bar.w * anim(ID_PREP_BAR, s_prep_pct / 100.0f, 12)), bar.h}, col::primary, 2);
    }
#endif

    // who can play on this PC right now: the keyboard is player 1 and shares it with the first controller; every
    // controller after that is the next player, up to two, or four with the multitap
    const int pads = (int)s_pads.size(), seats = g_settings.multitap ? 4 : 2, ready = std::clamp(pads, 1, seats);
    Rc pc = {cx, 128, 464, 152};
    fill(pc, col::surface_container, 16);
    text(L"WHO'S PLAYING", {pc.x + 20, pc.y + 18, 200, 18}, F_LABEL_SMALL, col::tertiary);
    static const wchar_t* const kHowMany[] = {L"Just you so far", L"Two players in", L"Three players in",
                                              L"Full house"};
    text(kHowMany[ready - 1], {pc.x + 20, pc.y + 38, 200, 26}, F_TITLE, col::on_surface);
    std::wstring hint;
    if (g_settings.multitap)
        hint = ready == 4 ? L"Four controllers, four players. Go easy on each other."
                          : L"Multitap is on, so up to four can play. Plug in controllers to fill the seats.";
    else if (pads == 0) hint = L"The keyboard's ready. Plug a controller in whenever you like.";
    else if (pads == 1) hint = s_pads[0] + L" shares player 1 with the keyboard. One more brings in player 2.";
    else if (pads == 2) hint = L"Two controllers, two players. For three or four, turn on Multitap in Settings.";
    else
        hint = std::to_wstring(pads) +
               L" controllers, but only two can play. Turn on Multitap in Settings to seat everyone.";
    text_fit(hint, {pc.x + 20, pc.y + 68, 184, 72}, F_BODY_SMALL, col::on_surface_variant);
    static const u32 kTeam[] = {col::primary, col::tertiary, 0xFFFFB4AB, col::success}; // yellow, blue, red, green
    const float bw = 42, pitch = 58, x0 = pc.r() - 28 - (3 * pitch + bw);
    for (int i = 0; i < 4; i++) {
        const bool on = i < ready, locked = i >= seats;
        const float sx = x0 + i * pitch;
        const float k = anim(ID_SEAT + i, on ? 1.0f : 0.0f, 14); // a new player hops in
        buddy(sx, pc.y + 26 - (on ? 24 * k * (1 - k) : 0), bw, kTeam[i], on, locked);
        const u32 ink = on ? col::on_surface : col::alpha(col::on_surface_variant, locked ? 0.38f : 0.7f);
        text(L"P" + std::to_wstring(i + 1), {sx - 10, pc.y + 94, bw + 20, 18}, F_LABEL_SMALL, ink, A_CENTER);
        // what plays there: the keyboard and the first controller for player 1, a controller for the others
        if (i == 0) {
            const float gx = sx + bw / 2 - (pads ? 20 : 9);
            icon(ic::keyboard, {gx, pc.y + 112, 18, 18}, col::on_surface_variant);
            if (pads) icon(ic::game, {gx + 22, pc.y + 112, 18, 18}, col::on_surface_variant);
        } else if (on) icon(ic::game, {sx + bw / 2 - 9, pc.y + 112, 18, 18}, col::on_surface_variant);
    }

    // what's new: the first line of the newest notes; the card opens them all
    Rc nc = {cx + 480, 128, cw - 480, 152};
    fill(nc, col::surface_container, 16);
    state_layer(nc, ID_NEWS, col::on_surface, 16);
    std::wstring ver, news;
    for (const NoteLine& n : s_notes) {
        if (n.kind == 0) ver = n.text.substr(0, n.text.find(L' '));
        if (n.kind == 2) { news = n.text; break; }
    }
    const bool numbered = !ver.empty() && ver[0] >= L'0' && ver[0] <= L'9';
    const std::wstring over = numbered ? L"NEW IN " + ver : L"LATEST CHANGES";
    text(over, {nc.x + 20, nc.y + 18, nc.w - 40, 18}, F_LABEL_SMALL, col::tertiary);
    text_fit(news.empty() ? L"Nothing to report yet." : news, {nc.x + 20, nc.y + 40, nc.w - 40, 72}, F_BODY_SMALL,
             col::on_surface);
    text(L"All patch notes", {nc.x + 20, nc.y + 118, nc.w - 40, 20}, F_LABEL, col::primary);
    if (clicked(ID_NEWS, nc)) { s_page = 2; s_notes_scroll = 0; close_popup(); request_frame(); }

    // saves: the strip opens the savedata folder
    Rc sc = {cx, 292, cw, 52};
    fill(sc, col::surface_container, 16);
    state_layer(sc, ID_SAVES, col::on_surface, 16);
    circle(sc.x + 30, sc.y + 26, 16, col::secondary_container);
    icon(ic::save, {sc.x + 14, sc.y + 10, 32, 32}, col::on_secondary_container);
    const std::wstring mv = s_save.count == 0 ? L"No saves yet"
                          : std::to_wstring(s_save.count) + (s_save.count == 1 ? L" save" : L" saves");
    const std::wstring md = s_save.count == 0 ? std::wstring(L"They'll land in savedata") + plat::kSep + (s_disc.code.empty() ? kDefaultCode : s_disc.code.c_str())
                                              : L"Last saved " + ago(s_save.newest);
    const float mw = text_width(mv, F_TITLE);
    text(mv, {sc.x + 60, sc.y, mw + 4, sc.h}, F_TITLE, col::on_surface);
    text(md, {sc.x + 74 + mw, sc.y + 1, sc.w - 74 - mw - 150, sc.h}, F_BODY_SMALL, col::on_surface_variant);
    icon(ic::folder, {sc.r() - 138, sc.y, 18, sc.h}, col::primary);
    text(L"Open folder", {sc.r() - 112, sc.y, 100, sc.h}, F_LABEL, col::primary);
    if (clicked(ID_SAVES, sc)) open_saves();

    controls_legend(cx, cw);
}

static const struct { int w, h; } kSizes[] = {{960, 720}, {1280, 960}, {1440, 1080}, {1600, 1200}, {1920, 1440},
                                              {1280, 720}, {1600, 900}, {1920, 1080}, {2560, 1440}};

// "1920 × 1080  (16:9)": the common shapes named, within 3%
static std::wstring size_label(int w, int h) {
    static const struct { int a, b; const wchar_t* name; } shapes[] = {
        {16, 9, L"16:9"}, {16, 10, L"16:10"}, {4, 3, L"4:3"}, {5, 4, L"5:4"}, {21, 9, L"21:9"}, {32, 9, L"32:9"}};
    std::wstring s = std::to_wstring(w) + L" × " + std::to_wstring(h);
    for (const auto& k : shapes)
        if (std::abs(w * k.b - h * k.a) * 100 <= 3 * h * k.a) return s + L"  (" + k.name + L")";
    return s;
}

// the resolutions of the main monitor (where the game opens), widest first, without the desktop's own
struct ScreenModes {
    int desk_w = 0, desk_h = 0;
    std::vector<std::pair<int, int>> sizes;
};
static const ScreenModes& screen_modes() {
    static ScreenModes m;
    static bool done;
    if (done) return m;
    done = true;
    plat::screen_modes(m.desk_w, m.desk_h, m.sizes);
    std::sort(m.sizes.begin(), m.sizes.end(), [](const auto& a, const auto& b) { return a > b; }); // widest first
    return m;
}

static void reset_tab() {
    Settings d;
    Settings& s = g_settings;
    switch (s_tab) {
    case 0: s.renderer = d.renderer; s.scale = d.scale; s.anti_aliasing = d.anti_aliasing; s.frame_rate = d.frame_rate; s.true_color = d.true_color; s.texture_filter = d.texture_filter; s.hd_text = d.hd_text; break;
    case 1: s.display = d.display; s.window_w = d.window_w; s.window_h = d.window_h; s.fullscreen_w = d.fullscreen_w; s.fullscreen_h = d.fullscreen_h; s.aspect = d.aspect; s.bilinear = d.bilinear; s.widescreen = d.widescreen; s.vsync = d.vsync; s.show_fps = d.show_fps; s.hud_scale = d.hud_scale; break;
    case 2: // CPU speed and smooth sound are set in the ini only, so Reset leaves them
        s.skip_intro = d.skip_intro; s.language = d.language; s.volume = d.volume;
        s.check_updates = d.check_updates; s.discord = d.discord; break;
    case 3: s.button_icons = d.button_icons; s.vibration = d.vibration; s.multitap = d.multitap; s.analog_stick = d.analog_stick; break;
    case 4: s.bind = d.bind; break;
    }
    save();
    static const wchar_t* names[] = {L"Graphics", L"Display", L"Game", L"Controls", L"Buttons"};
    snack(std::wstring(names[s_tab]) + L" settings are back to their defaults.");
}

// what the picture is shown on: the window, or the screen at the Display tab's resolution (the game works the
// multiple out again from the real window, and as it resizes)
static void picture_size(const Settings& s, int& ow, int& oh) {
    ow = s.window_w;
    oh = s.window_h;
    if (s.display == DISPLAY_FULLSCREEN && s.fullscreen_w > 0) { ow = s.fullscreen_w; oh = s.fullscreen_h; }
    else if (s.display != DISPLAY_WINDOW && screen_modes().desk_w > 0) { ow = screen_modes().desk_w; oh = screen_modes().desk_h; }
}

// "Recommended": a good picture for this machine in one click. The hardware renderer at the resolution that fills
// the window or screen, MSAA 4x (the game lowers the samples at high resolutions), xBR up to 4x and Smooth above
// (xBR gets heavy there), the monitor's frame rate with V-Sync, HD text and true color. Each stays changeable.
static void recommend() {
    Settings& s = g_settings;
    int ow, oh;
    picture_size(s, ow, oh);
    const int fill = screen_scale(s, ow, oh, false);
    const bool xbr = fill <= 4;
    s.renderer = 1;
    s.scale = SCALE_SCREEN;
    s.anti_aliasing = AA_MSAA4;
    s.texture_filter = xbr ? TEX_XBR : TEX_BILINEAR;
    s.frame_rate = FRAME_RATE_MONITOR;
    s.vsync = true;
    s.hd_text = true;
    s.true_color = true;
    save();
    snack(L"Recommended: " + std::to_wstring(fill) + L"x, MSAA 4x, " + (xbr ? L"xBR" : L"Smooth") + L" textures, " +
          std::to_wstring(monitor_hz()) + L" fps with V-Sync.");
}

// ---------------------------------------------------------------- settings: the Buttons tab
static int s_bind_dev;            // what the Buttons tab shows: 0 = the keyboard's keys, 1 = the controller's buttons
static int s_cap_action = -1;     // the key slot waiting for its key (action, slot); -1 = none
static int s_cap_slot;

static std::wstring key_wname(int k) { // the mouse's as a player says them
    static const wchar_t* const mouse[] = {L"", L"Left click", L"Wheel click", L"Right click", L"Back button",
                                           L"Fwd button", L"Wheel", L"Wheel up", L"Wheel down"};
    if (const int m = key_mouse(k)) return mouse[m];
    return k >= 0 && k < KEY_COUNT ? plat::from_utf8(key_info(k).name) : L"";
}
static std::wstring act_name(int a) { return bind_action(a).does; }

static void compact_keys(int a) { // an emptied first slot takes the second's key
    int* k = g_settings.bind.key[a];
    if (k[0] < 0 && k[1] >= 0) { k[0] = k[1]; k[1] = -1; }
}

// key k onto slot i of action a. A button that had it gets a's old key there instead (a swap), so no button loses
// its key without the snackbar saying so. Fast-forward (not on the tab, only in the ini) just lets it go.
static void bind_key(int a, int i, int k) {
    Bindings& b = g_settings.bind;
    const int old = b.key[a][i];
    std::wstring msg = key_wname(k) + L" is " + act_name(a) + L" now";
    for (int o = 0; o < BA_COUNT; o++)
        for (int j = 0; j < BIND_KEYS; j++)
            if (o != a && b.key[o][j] == k) {
                b.key[o][j] = o == BA_FAST ? -1 : old;
                compact_keys(o);
                if (o == BA_FAST) msg += L"; " + key_wname(k) + L" no longer fast-forwards";
                else msg += old >= 0 ? L"; " + key_wname(old) + L" is " + act_name(o) : b.key[o][0] < 0 ? L"; " + act_name(o) + L" has no key" : L"";
            }
    b.key[a][i] = k;
    compact_keys(a);
    save();
    snack(msg + L".");
}

static void bind_pad(int a, int p) {
    Bindings& b = g_settings.bind;
    const int old = b.pad[a];
    std::wstring msg = p < 0 ? act_name(a) + L" has no controller button now" : pad_info(p).name + std::wstring(L" is ") + act_name(a) + L" now";
    for (int o = 0; o < BA_COUNT && p >= 0; o++)
        if (o != a && b.pad[o] == p) {
            b.pad[o] = o == BA_FAST ? -1 : old;
            if (o != BA_FAST) msg += old >= 0 ? L"; " + std::wstring(pad_info(old).name) + L" is " + act_name(o) : L"; " + act_name(o) + L" has none";
        }
    b.pad[a] = p;
    save();
    snack(msg + L".");
}

bool app_key_capture(int key, bool) {
    if (s_cap_action < 0) return false;
    const int a = s_cap_action, i = s_cap_slot;
    if (key < 0) snack(L"That key stays the game's own (F1 to F12). Press another, or click elsewhere to keep the old one.");
    else {
        s_cap_action = -1;
        if (g_settings.bind.key[a][i] != key && g_settings.bind.key[a][1 - i] != key) bind_key(a, i, key);
    }
    plat::redraw();
    return true;
}

bool app_mouse_capture(int m) {
    if (s_cap_action < 0) return false;
    app_key_capture(key_by_mouse(m), false);
    return true;
}

// the PlayStation button's own mark, small, centred on x, y
static void ps_mark(int a, float x, float y) {
    using namespace ui;
    const u32 blue = 0xFF8FB8F0, red = 0xFFF0908C, pink = 0xFFE7A0DA, green = 0xFF7FD4B0, grey = col::on_surface_variant;
    switch (a) {
    case BA_UP: case BA_DOWN: case BA_LEFT: case BA_RIGHT: { // an arrow: shaft and head along (dx, dy)
        static const float dir[4][2] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};
        const float dx = dir[a][0], dy = dir[a][1], tx = x + dx * 7, ty = y + dy * 7;
        line(x - dx * 7, y - dy * 7, tx, ty, grey, 2);
        line(tx, ty, tx - dx * 5 - dy * 5, ty - dy * 5 - dx * 5, grey, 2);
        line(tx, ty, tx - dx * 5 + dy * 5, ty - dy * 5 + dx * 5, grey, 2);
        break;
    }
    case BA_CROSS: line(x - 6, y - 6, x + 6, y + 6, blue, 2); line(x - 6, y + 6, x + 6, y - 6, blue, 2); break;
    case BA_CIRCLE: stroke({x - 7, y - 7, 14, 14}, red, 7, 2); break;
    case BA_SQUARE: stroke({x - 6, y - 6, 12, 12}, pink, 1, 2); break;
    case BA_TRIANGLE: line(x - 7, y + 5, x, y - 7, green, 2); line(x, y - 7, x + 7, y + 5, green, 2); line(x + 7, y + 5, x - 7, y + 5, green, 2); break;
    case BA_START: line(x - 5, y - 6, x + 6, y, grey, 2); line(x + 6, y, x - 5, y + 6, grey, 2); line(x - 5, y + 6, x - 5, y - 6, grey, 2); break;
    case BA_SELECT: stroke({x - 8, y - 3, 16, 6}, grey, 3, 2); break;
    case BA_FAST: for (float d : {-6.0f, 1.0f}) { line(x + d, y - 6, x + d + 6, y, grey, 2); line(x + d + 6, y, x + d, y + 6, grey, 2); } break;
    default: {
        static const wchar_t* sh[] = {L"L1", L"R1", L"L2", L"R2"};
        static const wchar_t* st[] = {L"L3", L"R3"};
        const wchar_t* t = a >= BA_L1 && a <= BA_R2 ? sh[a - BA_L1] : st[a - BA_L3];
        stroke({x - 12, y - 9, 24, 18}, grey, 5, 1);
        text(t, {x - 12, y - 9, 24, 18}, F_LABEL_SMALL, grey, A_CENTER);
    }
    }
}

// a key slot: an M3 input chip with the key and a clear button, "Add key" when empty, "Press a key" while waiting
static bool key_chip(int a, int i, Rc r) {
    using namespace ui;
    const int k = g_settings.bind.key[a][i], id = ID_BIND + a * 8 + i;
    const bool wait = s_cap_action == a && s_cap_slot == i;
    bool hit = false;
    if (wait) {
        fill(r, col::primary_container, 8);
        stroke(r, col::primary, 8, 2);
        text(L"Key or click", r.inset(6, 0), F_LABEL_SMALL, col::on_primary_container, A_CENTER);
    } else if (k >= 0) {
        stroke(r, col::outline_variant, 8, 1);
        state_layer(r, id, col::on_surface, 8);
        text(key_wname(k), {r.x + 12, r.y, r.w - 40, r.h}, F_LABEL_SMALL, col::on_surface);
    } else {
        stroke(r, col::alpha(col::outline_variant, 0.6f), 8, 1);
        state_layer(r, id, col::on_surface, 8);
        text(L"Add key", r, F_LABEL_SMALL, col::on_surface_variant, A_CENTER);
    }
    if (clicked(id, r)) {
        hit = true;
        if (wait) app_mouse_capture(1); // clicked on while waiting: the left mouse button is the new key
        else { s_cap_action = a; s_cap_slot = i; }
        request_frame();
    }
    if (!wait && k >= 0) { // the clear button, drawn (and asked) after the chip so it takes its own clicks
        Rc x = {r.r() - 30, r.y + (r.h - 24) / 2, 24, 24};
        state_layer(x, id + 2, col::on_surface, 12);
        const float mx = x.x + 12, my = x.y + 12; // a small cross, the input chip's remove icon
        line(mx - 4.5f, my - 4.5f, mx + 4.5f, my + 4.5f, col::on_surface_variant, 1.5f);
        line(mx - 4.5f, my + 4.5f, mx + 4.5f, my - 4.5f, col::on_surface_variant, 1.5f);
        if (clicked(id + 2, x)) {
            g_settings.bind.key[a][i] = -1;
            compact_keys(a);
            save();
            snack(key_wname(k) + L" is off " + act_name(a) + L".");
            hit = true;
        }
    }
    return hit;
}

static void tab_buttons() {
    using namespace ui;
    const float cx = content_x(), cw = content_w();
    std::vector<std::wstring> dev = {L"Keyboard", L"Controller"};
    if (segmented(ID_BIND_DEV, {cx, 198, segmented_width(dev), 40}, dev, s_bind_dev)) s_cap_action = -1;
    float tw = cw - segmented_width(dev) - 20;
    if (s_bind_dev == 0) { // the two sets of keys: Modern (WASD and the mouse) and Classic (the game's first keys)
        const float wm = text_width(L"Modern", F_LABEL) + 48, wc = text_width(L"Classic", F_LABEL) + 48;
        const bool modern = button_tonal(ID_BIND_MODERN, {cx + cw - wc - 8 - wm, 198, wm, 40}, L"Modern");
        const bool classic = button_tonal(ID_BIND_CLASSIC, {cx + cw - wc, 198, wc, 40}, L"Classic");
        if (modern || classic) {
            bind_keys_preset(g_settings.bind.key, classic);
            s_cap_action = -1;
            save();
            snack(classic ? L"Classic keys: the arrows, Z, X, A, S, Q, W, E, R." : L"Modern keys: WASD, Space and the mouse.");
        }
        tw -= wm + wc + 28;
    }
    text(s_bind_dev == 0 ? L"Click a slot, then a key or mouse button."
                         : L"Every controller plays with these; the left stick always walks.",
         {cx + segmented_width(dev) + 20, 198, tw, 40}, F_BODY_SMALL, col::on_surface_variant);
    // two columns: the d-pad, the face buttons and Start; Select, the shoulders and the sticks (fast-forward: ini only)
    const float y0 = 256, pitch = std::min(40.0f, std::floor((H - kFooterH - 8 - y0) / 9)), colw = (cw - 32) / 2;
    static const int order[2][9] = {{BA_UP, BA_DOWN, BA_LEFT, BA_RIGHT, BA_CROSS, BA_CIRCLE, BA_SQUARE, BA_TRIANGLE, BA_START},
                                    {BA_SELECT, BA_L1, BA_R1, BA_L2, BA_R2, BA_L3, BA_R3, -1, -1}};
    bool hit = false;
    for (int c = 0; c < 2; c++)
    for (int n = 0; n < 9 && order[c][n] >= 0; n++) {
        const int a = order[c][n];
        const float x = cx + c * (colw + 32), y = y0 + n * pitch;
        if (n > 0) line(x, y + 0.5f, x + colw, y + 0.5f, col::outline_variant);
        ps_mark(a, x + 14, y + pitch / 2);
        text(act_name(a), {x + 36, y, colw - 36, pitch}, F_BODY, col::on_surface);
        const float ch = 30, cy = y + (pitch - ch) / 2;
        if (s_bind_dev == 0) {
            const float w = 104;
            for (int i = 0; i < BIND_KEYS; i++) hit |= key_chip(a, i, {x + colw - (BIND_KEYS - i) * (w + 8) + 8, cy, w, ch});
        } else {
            // the menu in the pad's own order: face buttons, shoulders, triggers, sticks, Start, Select, d-pad, guide
            static const int menu[PI_COUNT + 1] = {-1, PI_SOUTH, PI_EAST, PI_WEST, PI_NORTH, PI_LEFT_SHOULDER,
                PI_RIGHT_SHOULDER, PI_LEFT_TRIGGER, PI_RIGHT_TRIGGER, PI_LEFT_STICK, PI_RIGHT_STICK, PI_START, PI_BACK,
                PI_DPAD_UP, PI_DPAD_DOWN, PI_DPAD_LEFT, PI_DPAD_RIGHT, PI_GUIDE};
            std::vector<std::wstring> items;
            int v = 0;
            for (int i = 0; i <= PI_COUNT; i++) {
                items.push_back(menu[i] < 0 ? L"None" : pad_info(menu[i]).name);
                if (menu[i] == g_settings.bind.pad[a]) v = i;
            }
            if (dropdown(ID_BIND + a * 8 + 4, {x + colw - 176, cy - 1, 176, ch + 2}, items, v)) bind_pad(a, menu[v]);
        }
    }
    if (in.released && !hit && s_cap_action >= 0) s_cap_action = -1; // a click anywhere else: never mind
}

static void page_settings() {
    using namespace ui;
    Settings& s = g_settings;
    page_header(L"Settings", L"Changes save on their own. The game picks them up the next time it starts.");
    if (button_text(ID_RESET, {content_x() + content_w() - 120, 40, 120, 40}, L"Reset tab", ic::reset)) reset_tab();
    if (s_tab == 0) { // one click to a good picture for this machine
        const float w = text_width(L"Recommended", F_LABEL) + 26 + 48;
        if (button_tonal(ID_RECOMMEND, {content_x() + content_w() - 128 - w, 40, w, 40}, L"Recommended", ic::check)) recommend();
    }
    // M3 primary tabs
    const wchar_t* tabs[] = {L"Graphics", L"Display", L"Game", L"Controls", L"Buttons"};
    float tx = content_x(), ty = 130;
    float xs[6];
    for (int i = 0; i < 5; i++) {
        float w = text_width(tabs[i], F_LABEL) + 32;
        xs[i] = tx;
        Rc r = {tx, ty, w, 48};
        state_layer(r, ID_TABS + i, col::on_surface, 0);
        text(tabs[i], r, F_LABEL, s_tab == i ? col::primary : col::on_surface_variant, A_CENTER);
        if (clicked(ID_TABS + i, r) && s_tab != i) { s_tab = i; close_popup(); request_frame(); }
        tx += w;
    }
    xs[5] = tx;
    line(content_x(), ty + 48.5f, content_x() + content_w(), ty + 48.5f, col::outline_variant);
    float ix = anim(ID_TABS + 8, xs[s_tab], 18), iw = anim(ID_TABS + 9, xs[s_tab + 1] - xs[s_tab], 18);
    fill({ix + 8, ty + 45, iw - 16, 3}, col::primary, 1.5f);

    bool hw = s.renderer == 1;
    s_rows = s_tab == 0 ? 8 : s_tab == 1 ? 9 : 6; // Graphics has 8 rows, Display 9
    switch (s_tab) {
    case 0: {
        std::vector<std::wstring> ren = {L"Hardware", L"Software"};
        int v = hw ? 0 : 1;
        if (segmented(ID_RENDERER,
                      row(0, L"Renderer", L"Hardware looks sharper (uses your GPU). Software is the plain original.",
                          segmented_width(ren)),
                      ren, v)) {
            s.renderer = v == 0;
            save();
        }
        // first "screen": the multiple that fills what the picture is shown on
        const bool win = s.display == DISPLAY_WINDOW;
        int ow, oh;
        picture_size(s, ow, oh);
        const int fill = screen_scale(s, ow, oh, false);
        std::vector<std::wstring> sc = {(win ? L"Window · " : L"Screen · ") + std::to_wstring(ow) + L" × " + std::to_wstring(oh)};
        for (int k = 1; k <= 8; k++) sc.push_back(std::to_wstring(k) + L"x · " + std::to_wstring(320 * k) + L" × " + std::to_wstring(240 * k) + (k == 1 ? L" (original)" : L""));
        int sv = s.scale == SCALE_SCREEN ? 0 : s.scale;
        std::wstring scsub = s.scale != SCALE_SCREEN ? L"Higher is sharper, and heavier to run (F2/F3 in game)"
                           : (win ? L"Just enough to fill the window: " : L"Just enough to fill your screen: ") +
                                 std::to_wstring(fill) + L"x (F2/F3 in game)";
        if (dropdown(ID_SCALE, row(1, L"Resolution", scsub, 240, hw), sc, sv, hw)) { s.scale = sv == 0 ? SCALE_SCREEN : sv; save(); }
        // anti-aliasing; the game caps the samples so the multisampled VRAM stays within 512 MB
        std::vector<std::wstring> aa = {L"Off", L"FXAA", L"MSAA 2x", L"MSAA 4x", L"MSAA 8x", L"SSAA 2x", L"SSAA 4x", L"SSAA 8x"};
        int aav = std::clamp(s.anti_aliasing, 0, AA_COUNT - 1);
        int cap = 8;
        const int eff = s.scale == SCALE_SCREEN ? fill : s.scale;
        while (cap > 1 && cap * eff * eff > 256) cap /= 2;
        std::wstring capped = aa_samples(aav) > cap ? L" (" + std::to_wstring(cap) + L" samples at this resolution)" : L"";
        std::wstring aasub = !hw ? L"Needs the hardware renderer"
                           : aav == AA_OFF ? L"Takes the jaggies off edges (F1 in game)"
                           : aav == AA_FXAA ? L"A light blur over the whole picture. Text goes a bit soft."
                           : aa_per_sample(aav) ? L"Smooths edges and textures, the heavy one" + capped
                           : L"Smooths 3D edges, text stays sharp" + capped;
        if (dropdown(ID_AA, row(2, L"Anti-aliasing", aasub, 240, hw), aa, aav, hw)) { s.anti_aliasing = aav; save(); }
        // frame rate: the game's own, fixed rates or the monitor's; a rate typed into the ini keeps an entry
        const int mhz = monitor_hz();
        std::vector<int> rv = {0, 60, 120, 144, 165, 240};
        if (s.frame_rate > 0 && std::find(rv.begin(), rv.end(), s.frame_rate) == rv.end()) { rv.push_back(s.frame_rate); std::sort(rv.begin(), rv.end()); }
        rv.push_back(FRAME_RATE_MONITOR);
        std::vector<std::wstring> fr;
        for (int r : rv) fr.push_back(r == 0 ? L"Original" : r == FRAME_RATE_MONITOR ? L"Monitor · " + std::to_wstring(mhz) + L" Hz" : std::to_wstring(r) + L" fps");
        int fv = (int)(std::find(rv.begin(), rv.end(), s.frame_rate) - rv.begin());
        std::wstring fsub = !hw ? L"Above Original needs the hardware renderer"
                          : s.frame_rate == 0 ? L"Just as the game shipped: 30 fps in battle"
                          : settings_vsync(s) && s.frame_rate > mhz
                                ? L"V-Sync caps it at your monitor's " + std::to_wstring(mhz) + L" Hz"
                          : L"Adds in-between frames, the game itself runs no faster (F10)";
        if (dropdown(ID_FRAMERATE, row(3, L"Frame rate", fsub, 240, hw), fr, fv, hw)) { s.frame_rate = rv[fv]; save(); }
        std::vector<std::wstring> tf = {L"Off", L"Smooth", L"xBR", L"AI"};
        int tv = std::clamp(s.texture_filter, 0, TEX_COUNT - 1);
        static const wchar_t* tf_sub[] = {L"Chunky pixels, just like the original (F7)",
                                          L"Softens the pixels, text and small sprites stay sharp (F7)",
                                          L"Redraws pixel art with clean edges. Heavy above 4x (F7)",
                                          L"A neural network repaints menus, units and the ground (F7)"};
        if (segmented(ID_TEXFILTER, row(4, L"Texture filtering", hw ? tf_sub[tv] : L"Needs the hardware renderer", segmented_width(tf), hw), tf, tv, hw)) {
            s.texture_filter = tv;
            save();
        }
        { // hd_text and font: the game's letters as they were, redrawn smooth (HD), or in the pixel font
            std::vector<std::wstring> tx = {L"Original", L"HD", L"Pixel"};
            int xv = !s.hd_text ? 0 : s.font == 1 ? 2 : 1;
            static const wchar_t* tx_sub[] = {L"The game's letters, as they were", L"Crisp letters and HUD numbers, whatever the resolution",
                                              L"Every letter in a crisp pixel font (Pixel Operator)"};
            if (segmented(ID_HDTEXT, row(5, L"Text", hw ? tx_sub[xv] : L"Needs the hardware renderer", segmented_width(tx), hw), tx, xv, hw)) {
                s.hd_text = xv > 0;
                s.font = xv == 2 ? 1 : 0;
                save();
            }
        }
        if (toggle(ID_TRUECOLOR,
                   row(6, L"True color", L"Smoother shading, without the PlayStation's dotted pattern", 52, hw),
                   s.true_color, hw))
            save();
        // the cache: pictures the AI texture filter drew, kept on disk (aicache/)
        const bool aic = s_aic_bytes > 0 && !s_game;
        const std::wstring aisub = s_aic_bytes > 0
                                       ? L"Pictures saved so they show up right away: " + mb_text(s_aic_bytes)
                                       : L"Empty for now. Pictures land here once they're drawn.";
        const float aiw = std::ceil(text_width(L"Clear cache", F_LABEL)) + 48;
        if (button_outlined(ID_AICLEAR, row(7, L"Cache", aisub, aiw), L"Clear cache", 0, aic)) aicache_clear();
        break;
    }
    case 1: {
        std::vector<std::wstring> dm = {L"Window", L"Borderless", L"Fullscreen"};
#ifdef __APPLE__ // macOS keeps F11 for itself
        const wchar_t* const full_key = L"Option+Return flips it mid-game";
#else
        const wchar_t* const full_key = L"F11 or Alt+Enter flips it mid-game";
#endif
        if (segmented(ID_DISPLAY, row(0, L"Display", full_key, segmented_width(dm)), dm, s.display)) save();
        if (s.display == DISPLAY_WINDOW) {
            std::vector<std::wstring> ws;
            int wv = -1;
            for (int k = 0; k < (int)(sizeof kSizes / sizeof kSizes[0]); k++) {
                ws.push_back(size_label(kSizes[k].w, kSizes[k].h));
                if (kSizes[k].w == s.window_w && kSizes[k].h == s.window_h) wv = k;
            }
            if (wv < 0) { ws.push_back(std::to_wstring(s.window_w) + L" × " + std::to_wstring(s.window_h) + L"  (your size)"); wv = (int)ws.size() - 1; }
            if (dropdown(ID_WINSIZE, row(1, L"Window size", L"How big the game window opens", 240), ws, wv) &&
                wv < (int)(sizeof kSizes / sizeof kSizes[0])) {
                s.window_w = kSizes[wv].w;
                s.window_h = kSizes[wv].h;
                save();
            }
        } else {
            // the screen's resolution: Fullscreen switches the monitor to it, Borderless keeps the desktop's
            const ScreenModes& sm = screen_modes();
            const bool ex = s.display == DISPLAY_FULLSCREEN;
            std::vector<std::wstring> rs = {sm.desk_w > 0 ? L"Desktop · " + std::to_wstring(sm.desk_w) + L" × " + std::to_wstring(sm.desk_h) : L"Desktop"};
            std::vector<std::pair<int, int>> rv = {{0, 0}};
            for (const auto& z : sm.sizes) { rs.push_back(size_label(z.first, z.second)); rv.push_back(z); }
            int v = 0;
            if (ex && s.fullscreen_w > 0 && !(s.fullscreen_w == sm.desk_w && s.fullscreen_h == sm.desk_h)) {
                auto it = std::find(rv.begin(), rv.end(), std::make_pair(s.fullscreen_w, s.fullscreen_h));
                if (it != rv.end()) v = (int)(it - rv.begin());
                else {
                    rs.push_back(std::to_wstring(s.fullscreen_w) + L" × " + std::to_wstring(s.fullscreen_h) + L"  (not on this screen)");
                    rv.push_back({s.fullscreen_w, s.fullscreen_h});
                    v = (int)rv.size() - 1;
                }
            }
            const wchar_t* fssub = ex ? L"Your screen switches to this while you play"
                                      : L"Borderless keeps your desktop's. Fullscreen can change it.";
            if (dropdown(ID_FSRES, row(1, L"Screen resolution", fssub, 240, ex), rs, v, ex)) {
                s.fullscreen_w = rv[v].first;
                s.fullscreen_h = rv[v].second;
                save();
            }
        }
        std::vector<std::wstring> asp = {L"4:3", L"16:9", L"Wide", L"Stretch", L"Pixels"};
        static const wchar_t* asp_sub[] = {L"The original shape (F6 cycles in game)", L"Always 16:9",
                                           L"Your screen's shape (with Widescreen)",
                                           L"Fills the window, whatever its shape",
                                           L"Whole-number zoom, pixels all one size"};
        // the buttons' order is not the setting's: Wide and Stretch swap places
        static const int asp_mode[] = {ASPECT_4_3, ASPECT_16_9, ASPECT_WIDE, ASPECT_STRETCH, ASPECT_PIXELS};
        int av = 0;
        for (int i = 0; i < 5; i++) if (asp_mode[i] == s.aspect) av = i;
        if (segmented(ID_ASPECT, row(2, L"Aspect", asp_sub[av], segmented_width(asp)), asp, av)) { s.aspect = asp_mode[av]; save(); }
        std::vector<std::wstring> scl = {L"Sharp", L"Smooth"};
        int bv = s.bilinear ? 1 : 0;
        if (segmented(ID_SCALING,
                      row(3, L"Scaling", L"How the picture gets blown up to fit the window (F5)",
                          segmented_width(scl)),
                      scl, bv)) {
            s.bilinear = bv == 1;
            save();
        }
        if (toggle(ID_WIDESCREEN,
                   row(4, L"Widescreen",
                       L"A wider 3D view (F4). The HUD stays in the corners; things can pop in at the edges.", 52),
                   s.widescreen))
            save();
#ifdef __APPLE__ // always on (settings_vsync): shown switched on and locked, the ini value stays as it is
        bool vs_on = true;
        toggle(ID_VSYNC, row(5, L"V-Sync", L"Always on: macOS shows every window at the monitor's rate", 52, false), vs_on, false);
#else
        if (toggle(ID_VSYNC, row(5, L"V-Sync", L"Waits for your monitor, so the picture never tears", 52), s.vsync))
            save();
#endif
        if (toggle(ID_SHOWFPS,
                   row(6, L"FPS counter",
                       L"Frames per second in the top left, next to the game's own rate (Shift+F10)", 52),
                   s.show_fps))
            save();
        {
            static const int hud_pct[] = {60, 75, 90, 100};
            std::vector<std::wstring> hs = {L"60%", L"75%", L"90%", L"100%"};
            int hv = 1;
            for (int i = 0; i < 4; i++) if (hud_pct[i] == s.hud_scale) hv = i;
            if (s.hud_scale != hud_pct[hv]) { hs.push_back(std::to_wstring(s.hud_scale) + L"%"); hv = 4; }
            if (segmented(ID_HUDSCALE, row(7, L"HUD size", L"Health, ammo and the map, each in its corner",
                                         segmented_width(hs)), hs, hv) && hv < 4) {
                s.hud_scale = hud_pct[hv];
                save();
            }
        }
        {
            std::vector<std::wstring> hs = {L"Original", L"Modern"};
            int hv = s.hud_style == 1 ? 1 : 0;
            if (segmented(ID_HUDSTYLE,
                          row(8, L"HUD style",
                              hv ? L"Health above ammo in the corner, the timer on top: crisp pixel art at any size"
                                 : L"The game's own health, ammo and timer",
                              segmented_width(hs)),
                          hs, hv)) {
                s.hud_style = hv;
                save();
            }
        }
        break;
    }
    case 2: {
        Rc dr = row(0, L"Disc image",
                    g_settings.disc.empty() ? L"Not picked yet" : plat::from_ini_path(g_settings.disc), 128);
        if (button_tonal(ID_DISC_ROW, {dr.x, dr.y + 4, dr.w, 40}, L"Choose", ic::folder)) choose_disc();
        if (toggle(ID_SKIPINTRO,
                   row(1, L"Skip intro movies", L"Straight to the main menu, no logos, movies or title screen", 52),
                   s.skip_intro))
            save();
        { // the European disc's language screen, answered before it shows (rt_language in the game)
            static const std::vector<std::wstring> langs = {L"Ask every time", L"English", L"Italiano", L"Espa\u00F1ol"};
            int v = std::clamp(s.language + 1, 0, 3);
            if (dropdown(ID_LANGUAGE, row(2, L"Language (European disc)", L"The game starts in it, no language screen", 200),
                         langs, v)) {
                s.language = v - 1;
                save();
            }
        }
        // CPU speed (cpu_cycles_per_instruction) and smooth sound are set in the ini only
        Rc vr = row(3, L"Volume", L"Music, voices and effects. 100% is how the game shipped.", 280);
        int vol = s.volume;
        Rc track = {vr.x + 10, vr.y, vr.w - 70, vr.h};
        if (slider(ID_VOLUME, track, vol, 0, 200)) { s.volume = vol; request_frame(); }
        // stop indicator at 100%, the original loudness (hidden under the handle)
        if (std::abs(s.volume - 100) > 6) circle(track.x + track.w / 2, track.y + track.h / 2, 2, s.volume > 100 ? col::on_primary : col::primary);
        static int saved_volume = -1;
        if (!held(ID_VOLUME) && saved_volume != s.volume) { if (saved_volume >= 0) save(); saved_volume = s.volume; } // one write per drag
        text(std::to_wstring(s.volume) + L"%", {vr.r() - 48, vr.y, 48, vr.h}, F_LABEL, col::on_surface, A_RIGHT);
        if (toggle(ID_UPDATE_AUTO,
                   row(4, L"Check for updates", L"Has a look on GitHub for a new version when the launcher opens", 52),
                   s.check_updates))
            save();
        if (toggle(ID_DISCORD,
                   row(5, L"Discord status",
                       L"Shows your Discord friends you're playing, and whether it's menus or a battle", 52),
                   s.discord))
            save();
        break;
    }
    case 3: {
        std::vector<std::wstring> icons = {L"Auto", L"PlayStation", L"Xbox", L"Keyboard"};
        if (segmented(ID_ICONS,
                      row(0, L"Button prompts", L"Auto goes with whatever you touched last", segmented_width(icons)),
                      icons, s.button_icons))
            save();
        if (toggle(ID_VIBRATION, row(1, L"Vibration", L"Rumble in your controller", 52), s.vibration)) save();
        if (toggle(ID_MULTITAP,
                   row(2, L"Multitap", L"Four players on one screen, a controller each (MULTI games)", 52),
                   s.multitap))
            save();
        if (toggle(ID_ANALOG,
                   row(3, L"Analog stick", L"Walk any way you like with the left stick (off: 8 directions)", 52),
                   s.analog_stick))
            save();
        break;
    }
    case 4: tab_buttons(); break;
    }
}

// a note's height in a list cw wide (the room left of its scroll bar)
static float note_h(const NoteLine& n, float cw) {
    return n.kind == 0 ? 52 : n.kind == 1 ? 34 : ui::text_height(n.text, F_BODY, n.kind == 2 ? cw - 20 : cw) + 10;
}

// notes in view, scrolled by the wheel over them (eased by anim_id), with their scroll bar: the patch notes page
// and the update pop-up. The furthest scroll, 0 if they fit.
static float notes_list(const std::vector<NoteLine>& notes, Rc view, float& scroll, int anim_id) {
    using namespace ui;
    const float cx = view.x, cw = view.w - 24;
    // measure, then draw with the scroll offset
    float total = 0;
    std::vector<float> hs(notes.size());
    for (size_t i = 0; i < notes.size(); i++) {
        hs[i] = note_h(notes[i], cw);
        total += hs[i];
    }
    float maxs = std::max(0.0f, total - view.h + 16);
    if (hovered(view)) scroll -= in.wheel * 72;
    scroll = std::clamp(scroll, 0.0f, maxs);
    float sy = anim(anim_id, scroll, 20);
    push_clip(view);
    float y = view.y - sy;
    for (size_t i = 0; i < notes.size(); i++) {
        const NoteLine& n = notes[i];
        if (y + hs[i] >= view.y && y <= view.b()) {
            if (n.kind == 0) text(n.text, {cx, y + 14, cw, 32}, F_TITLE_LARGE, col::on_surface);
            else if (n.kind == 1) text(n.text, {cx, y + 8, cw, 22}, F_LABEL, col::tertiary);
            else if (n.kind == 2) {
                circle(cx + 6, y + 11, 2.5f, col::on_surface_variant);
                text(n.text, {cx + 20, y, cw - 20, hs[i]}, F_BODY, col::on_surface, A_LEFT, true);
            } else text(n.text, {cx, y, cw, hs[i]}, F_BODY, col::on_surface_variant, A_LEFT, true);
        }
        y += hs[i];
    }
    pop_clip();
    if (maxs > 0) { // scroll position
        float th = std::max(32.0f, view.h * view.h / (total + 16));
        float ty = view.y + (view.h - th) * (sy / maxs);
        fill({view.r() - 4, ty, 4, th}, col::alpha(col::on_surface_variant, 0.38f), 2);
    }
    return maxs;
}

// ---------------------------------------------------------------- the ONLINE page
// The server's listed rooms (online.cpp), a room code to type, Quick Match and new rooms. Each starts the game of
// the disc at hand with its room (--code, --listed, --room, --quick) and --exit-after-session: the game opens in
// the room's waiting room and, once the room or the session is left, the launcher shows again. The list needs the
// game's own fingerprints (build and disc, which the server matches): the game writes them (--online-ids) once per
// game and disc, on a thread of its own.
struct OnlineIds { int state = 0; std::wstring key; uint64_t build = 0, disc = 0; } static s_ids; // 0 none, 1 asking, 2 known, 3 failed
static std::mutex s_ids_mutex;
static std::string s_code;      // the room code being typed
static std::string s_name;      // the nickname being typed (its cleaned copy is g_settings.nickname)
static bool s_name_on = false;  // keys go to the nickname, not the room code
static bool s_name_read = false; // s_name holds the settings' nickname
static bool s_list_on;          // the room list runs (online_list_start)

static void online_changed() { plat::post(MSG_ONLINE, 0); }

// the game's fingerprints for the disc at hand: known, being asked for (false meanwhile), or failed
static bool online_ids(uint64_t& build, uint64_t& disc) {
    const std::wstring exe = s_dir + game_name();
    const plat::FileInfo fe = plat::file_info(exe);
    const std::wstring key = exe + L"|" + plat::from_ini_path(g_settings.disc) + L"|" + std::to_wstring(fe.mtime);
    std::lock_guard<std::mutex> g(s_ids_mutex);
    if (s_ids.key == key) {
        build = s_ids.build;
        disc = s_ids.disc;
        return s_ids.state == 2;
    }
    if (s_ids.state == 1 || !fe.exists) return false; // one at a time; no game: nothing to ask
    s_ids = OnlineIds();
    s_ids.state = 1;
    s_ids.key = key;
    const std::wstring dir = s_dir, file = s_dir + L"online_ids.tmp";
    std::thread([exe, dir, file, key] {
        std::string path;
        plat::to_ini_path(file, path);
        const int code = plat::run_wait(exe, dir, {"--online-ids", path});
        unsigned long long b = 0, d = 0;
        bool ok = false;
        if (FILE* f = code == 0 ? plat::open_file(file, "rb") : nullptr) {
            ok = fscanf(f, "%llx %llx", &b, &d) == 2;
            fclose(f);
        }
        std::remove(path.c_str());
        {
            std::lock_guard<std::mutex> g2(s_ids_mutex);
            if (s_ids.key == key) {
                s_ids.state = ok ? 2 : 3;
                s_ids.build = b;
                s_ids.disc = d;
            }
        }
        plat::post(MSG_ONLINE, 0);
    }).detach();
    return false;
}

// the list runs while the page is up and the game is not, and in a Quick Match waiting room (others_note)
static void online_tick() {
    const RoomView& v = s_rv;
    const bool quick_wait = s_room && v.quick && !v.between && !v.playing && (v.stage == 1 || v.stage == 4);
    const bool want = s_page == 3 && s_disc.state == 1 && (s_room ? quick_wait : !s_game);
    if (!s_room) plat::text_input(s_page == 3 && !s_game);
    uint64_t build = 0, disc = 0;
    if (want && !s_list_on && online_ids(build, disc)) {
        online_list_start(g_settings.match_server, build, disc, online_changed);
        s_list_on = true;
    } else if (!want && s_list_on) {
        online_list_stop();
        s_list_on = false;
    }
}

// Why Quick Match and the list find nobody: players wait in open rooms this game can't join (the server's OTHERS
// counts; an older server sends none). Another version: the update check tells who is behind, when it ran.
static std::wstring others_note(const OnlineList& L) {
    const auto who = [](int n) {
        return n == 1 ? std::wstring(L"1 player here is") : std::to_wstring(n) + L" players here are";
    };
    if (L.state != ONL_OK) return L"";
    if (L.other_build > 0) {
        if (s_update == UPD_AVAILABLE)
            return who(L.other_build) + L" on another version, and a newer one is out: update to play with them.";
        if (s_update == UPD_LATEST)
            return who(L.other_build) + L" on an older version: they need to update to play with you.";
        return who(L.other_build) + L" on another version of the game: only the same version can play together.";
    }
    if (L.other_disc > 0)
        return who(L.other_disc) +
               L" using another disc image or other custom maps: you need the same ones to play together.";
    if (L.other_both > 0 && s_update == UPD_AVAILABLE)
        return who(L.other_both) +
               L" on another version or the other region's disc (USA / Europe). A newer version is out: update first.";
    if (L.other_both > 0)
        return who(L.other_both) +
               L" using the other region's disc (USA / Europe) or another version: you can't play together.";
    return L"";
}
static void others_banner(const std::wstring& note, Rc r) {
    using namespace ui;
    fill(r, col::secondary_container, 12);
    icon(ic::info, {r.x + 12, r.y + (r.h - 24) / 2, 24, 24}, col::on_secondary_container);
    const float w = r.w - 60, h = std::min(r.h, text_height(note, F_BODY_SMALL, w));
    text(note, {r.x + 48, r.y + (r.h - h) / 2, w, h + 1}, F_BODY_SMALL, col::on_secondary_container, A_LEFT, true);
}

// the waiting room of the game started in the background: the game sends its state (launcher_link.cpp), the page
// draws it and sends START and LEAVE back; the launcher hides once the match begins and shows when the game ends
static std::string s_rules_sent; // the "rules ..." line the game has, as s_pick_sent
static unsigned long long s_rules_at;

static std::string s_chat;       // the room's chat line being typed (printable ASCII; room_chat_box)
static bool s_chat_on = true;    // keys go to it
static void room_ended() {
    if (!s_room) return;
    s_chat.clear();
    s_chat_on = true;
    s_pick_sent.clear(); // a new room's game hears the choice again (the choice itself stays)
    s_rules_sent.clear();
    s_room = false;
    s_rv = RoomView();
    room_link_close();
    plat::kill_timer(TIMER_ROOM);
}

static void room_tick() {
    if (!s_room) return;
    online_tick();
    if (!room_link_poll(s_rv)) {
        if (room_chat_new()) plat::redraw(); // a chat line came on its own
        return;
    }
    room_chat_new();
    if (s_rv.playing) plat::hide_window();      // the match's window is up
    else if (s_rv.between) plat::show_window(); // a battle is over: the next one is picked here
    if (s_rv.solo && s_rv.playing) s_solo_again = true; // when the battle ends the game ends: the room comes back
    plat::redraw();
}

static void online_go(std::vector<std::string> args) {
    args.push_back("--exit-after-session");
    s_list_on = false; // start() stops it; the page asks again when the launcher shows
    const int port = room_link_open();
    if (!port) { start(args); return; } // no local link: the game shows its own waiting room
    args.push_back("--background");
    args.push_back("--control");
    args.push_back(std::to_string(port));
    s_room = true;
    s_rv = RoomView();
    start(args, false);
    if (!s_game) { room_ended(); return; }
    plat::set_timer(TIMER_ROOM, 100);
}

// The solo room: the game in the background as for a room online, alone with computer teams (--solo,
// runtime/launcher_link.cpp); the page is the waiting room's, the battle the host's choice; Start plays it, and the
// room comes back when the battle ends
static std::string s_solo_want;   // a custom level the room opens with (the Maps page's Play), by id
static int s_solo_cpus = 0;       // 0: as many as the map holds, else 1-3
static std::string s_solo_cpus_sent;
static void solo_go() {
    if (s_game || s_room) return;
    s_list_on = false;
    const int port = room_link_open();
    if (!port) { snack(L"The solo room needs a local port, and none could be opened."); return; }
    s_room = true;
    s_rv = RoomView();
    s_rv.solo = true; // no chat box before its first state line
    s_solo_cpus_sent.clear();
    s_page = 3;
    start({"--solo", "--background", "--control", std::to_string(port)}, false);
    if (!s_game) { room_ended(); return; }
    plat::set_timer(TIMER_ROOM, 100);
}

// The battle the host picks here (BATTLE SELECT's rows: the game's START brings it to every player). The battle types
// in BATTLE SELECT's order and the battle type their maps' records hold; a map fits a type with a record of it for at
// least the room's players (exactly that many for the Bomb Ball maps, as the game's own map choice does). The maps'
// names are pictures in the game: these are their titles; one the game has but this table not reads "Map N".
static const wchar_t* const kBattleTypes[] = {L"Death Match", L"Bomb Ball", L"Domination", L"Capture"};
static const int kRecordType[] = {1, 4, 3, 2};
static const struct { int map; const wchar_t* name; } kMapNames[] = {
    {0, L"Battle Hill"}, {6, L"Quarrelsome Quarry"}, {8, L"Sphinx Jinx"}, {11, L"Flock Rocking Bleats"},
    {17, L"Ice Scream"}, {21, L"Chocks Wahay!"}, {25, L"Temple Tantrum"}, {31, L"Space City"},
    {34, L"Footie Loose"}, {42, L"Flog Raw"}, {43, L"Slippery Pop Shot"}, {44, L"Moon Goes Boom"},
    {35, L"Virtual Brutality"}, {36, L"A Nile-ation"}, {37, L"Chinese Burn"}, {45, L"That's Rubbish"},
    {38, L"The Running Lamb"}, {39, L"Radjy Goo Goo Choppa"}, {40, L"Hot Doggie"}, {41, L"Pork Scratchin'"},
    {46, L"Four Fords"}, {47, L"The 48th map"}};
// the story's levels and the tutorial (the same numbering, entry 512 + n), which a new custom map can start from: the
// level editor makes them battle maps (tb_tbmap.py --new). Their names as their files have them.
static const struct { int map; const wchar_t* name; } kStoryNames[] = {
    {1, L"That's Rubbish"}, {2, L"Bow Wow Kapow"}, {3, L"Piggy in the Middle"}, {4, L"Rong Bros"}, {5, L"Countryvile"},
    {7, L"A Nile-ation"}, {9, L"Camel Strain"}, {10, L"Who'ra"}, {12, L"Camouflage Sabotage"}, {13, L"Nursery Crimes"},
    {14, L"Ewe Fiend"}, {15, L"Sub Zero Hero"}, {16, L"Herdie Birdie"}, {18, L"Kill 'Em 'n' Scarpa"}, {19, L"Chinese Burn"},
    {20, L"Return to Sender"}, {22, L"Mad Mechs"}, {23, L"Inflammable Cannibals"}, {24, L"Fumble in the Jungle"},
    {26, L"In for a Pound"}, {27, L"On Yer Bike"}, {28, L"Gangstar"}, {29, L"Lava Palaver"}, {30, L"Bossa Nova"},
    {32, L"Tutorial"}};
static bool story_level(int m) {
    for (const auto& n : kStoryNames) if (n.map == m) return true;
    return false;
}
struct BattlePick { int type = 0, map = 0, limit = 1, toys = 0; };
static BattlePick s_pick;
static unsigned long long s_pick_at;

static std::wstring map_name(int m) {
    for (const auto& c : room_battles().custom) if (c.map == m) return plat::from_utf8(c.name);   // a custom level
    for (const auto& n : kMapNames) if (n.map == m) return n.name;
    for (const auto& n : kStoryNames) if (n.map == m) return n.name;
    return L"Map " + std::to_wstring(m + 1);
}
// The game's menus count at most four players (with 5 or 6 the match takes them all, six.cpp), and Battle Hill's
// Death Match, a two-player map on the disc, is open for 3 to 6 online (six_menu_maps). The game checks the same at
// START (launcher_link.cpp: launcher_battle_fits).
static bool map_fits(const BattleCatalog& c, int m, int type, int players) {
    if (m < 0 || m >= (int)c.maps.size()) return false;
    const bool exact = m == 34 || m == 42 || m == 43 || m == 44;
    const int want = std::min(players, 4);
    for (const auto& r : c.maps[m]) {
        if (r.first != kRecordType[type]) continue;
        if (m == 0 && r.first == 1 && players <= 6) return true; // Battle Hill's Death Match
        if (exact ? r.second == want : r.second >= want) return true;
    }
    return false;
}
// the host's battle to its game, again every 2 s (the game may have missed one): it goes with START
// ---------------------------------------------------------------- the maps' pictures and the map picker
// Each map from above, as the game draws it (--map-pictures, runtime/cdrom.cpp: map_<n>.png, custom_<id>.png, made
// once per disc in mappics/<disc code>/ and again when a custom level has none yet), shown by the map picker: the
// game's maps and the custom levels apart, a tile each.
static std::map<std::string, ui::Picture> s_pics;   // by file name without .png
static std::atomic<int> s_pics_state{0};             // 0 not asked, 1 being made, 2 made (to read)
static std::wstring s_pics_exe, s_pics_dir;          // for the worker
static std::wstring pics_dir() { return s_dir + L"mappics" + plat::kSep + (s_disc.code.empty() ? std::wstring(L"disc") : s_disc.code) + plat::kSep; }
static void pics_worker() {
    plat::run_wait(s_pics_exe, s_dir, {"--map-pictures", plat::to_utf8(s_pics_dir)});
    s_pics_state = 2;
}
static const ui::Picture* map_picture(const std::string& key) {
    auto it = s_pics.find(key);
    return it == s_pics.end() ? nullptr : &it->second;
}
static std::string map_key(int m) {
    for (const auto& c : room_battles().custom) if (c.map == m) return "custom_" + c.id;
    return "map_" + std::to_string(m);
}
// its cover: the game's loading picture, its art with the map's name (a custom level's loading.png)
static std::string cover_key(int m) {
    const std::string k = map_key(m);
    return "cover_" + (k.compare(0, 4, "map_") == 0 ? k.substr(4) : k);
}
// a map's pictures in r: its cover with the map from above in a corner, or the one it has; false none
static bool map_pictures(Rc r, const std::string& cover, const std::string& mini, float radius) {
    using namespace ui;
    const Picture* cv = map_picture(cover);
    const Picture* mp = map_picture(mini);
    if (!cv && !mp) return false;
    image(cv ? *cv : *mp, r, radius);
    if (cv && mp && r.w >= 90) {   // in the corner the name (in the middle) leaves free
        const float w = r.w * 0.32f, h = w * 0.75f;
        const Rc m = {r.r() - w - 5, r.b() - h - 5, w, h};
        fill({m.x - 2, m.y - 2, m.w + 4, m.h + 4}, col::surface_container, radius * 0.5f + 2);
        image(*mp, m, radius * 0.5f);
    }
    return true;
}
// the pictures: read when made; made once a launcher run (a custom level may have changed), after the maps change
// (maps_scan) and when a map has none (once per set of maps). A game may be running: the pictures are another run of
// it, with its own log (runtime/main.cpp).
static bool s_pics_stale = true;
static bool s_shooting;   // app_shots: the pictures earlier runs made, no game is run
static std::wstring ed_data();   // the level editor's folder of the disc's levels (its ground pictures)
static void pics_tick(const std::vector<std::string>& want) {
    if (s_pics_state == 1) return;
    if (s_pics_state == 2) {
        s_pics_state = 0;
        plat::kill_timer(TIMER_PICS);
        s_pics.clear();   // what the folder holds now (a removed level's pictures are gone)
        for (const std::wstring& f : plat::list_files(pics_dir(), L".png")) {
            std::vector<unsigned char> b;
            FILE* fp = plat::open_file(pics_dir() + f, "rb");
            if (!fp) continue;
            unsigned char buf[65536];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, fp)) > 0) b.insert(b.end(), buf, buf + n);
            fclose(fp);
            tbmap::Image img;
            if (!tbmap::png_read(b.data(), b.size(), img)) continue;
            ui::Picture& p = s_pics[plat::to_utf8(f.substr(0, f.size() - 4))];
            p.w = img.w;
            p.h = img.h;
            p.rgba = std::move(img.rgba);
            p.serial++;
        }
        // the story's levels: the game makes no pictures of them; the level editor's view from above, once it has one
        for (const auto& n : kStoryNames) {
            const std::wstring f = ed_data() + plat::kSep + L"grounds" + plat::kSep + std::to_wstring(512 + n.map) + L".png";
            FILE* fp = plat::open_file(f, "rb");
            if (!fp) continue;
            std::vector<unsigned char> b;
            unsigned char buf[65536];
            size_t got;
            while ((got = fread(buf, 1, sizeof buf, fp)) > 0) b.insert(b.end(), buf, buf + got);
            fclose(fp);
            tbmap::Image img;
            if (!tbmap::png_read(b.data(), b.size(), img)) continue;
            ui::Picture& p = s_pics["map_" + std::to_string(n.map)];
            p.w = img.w;
            p.h = img.h;
            p.rgba = std::move(img.rgba);
            p.serial++;
        }
        ui::request_frame();
        return;
    }
    if (s_disc.state != 1 || s_shooting) return;
    static bool s_read;
    static std::wstring s_for;   // the disc they are of: another disc, its own pictures
    if (s_for != pics_dir()) {
        s_for = pics_dir();
        s_pics.clear();
        s_read = false;
        s_pics_stale = true;
    }
    if (!s_read) { // what earlier runs made first: shown at once, while they are made again
        s_read = true;
        s_pics_state = 2;
        pics_tick(want);
    }
    static std::string s_tried_set;
    std::string missing;
    for (const std::string& k : want) if (!s_pics.count(k)) missing += k + ";";
    if (!s_pics_stale && (missing.empty() || missing == s_tried_set)) return;
    s_pics_stale = false;
    s_tried_set = missing;
    s_pics_exe = s_dir + game_name();
    s_pics_dir = pics_dir();
    plat::make_dirs(s_pics_dir);
    s_pics_state = 1;
    plat::set_timer(TIMER_PICS, 250);
    if (!plat::run_thread(pics_worker)) s_pics_state = 0;
}

static bool s_picker;                 // open
static std::vector<int> s_picker_maps;
static int* s_picker_to;              // where the pick goes
static float s_picker_scroll;
static void picker_open(const std::vector<int>& maps, int* to) {
    s_picker = true;
    s_picker_maps = maps;
    s_picker_to = to;
    s_picker_scroll = 0;
    ui::close_popup();
}

// a map's tile: its picture (or its name's first letter), its name under it; true when clicked
static bool map_tile(int id, Rc r, const std::string& cover, const std::string& key, const std::wstring& name, bool selected) {
    using namespace ui;
    state_layer(r, id, col::on_surface, 12);
    fill(r, selected ? col::secondary_container : col::surface_high, 12);
    const Rc pic = {r.x + 8, r.y + 8, r.w - 16, (r.w - 16) * 0.75f};
    if (!map_pictures(pic, cover, key, 8)) {
        fill(pic, col::surface_low, 8);
        text(name.substr(0, 1), pic, F_HEADLINE, col::on_surface_variant, A_CENTER);
    }
    text(name, {r.x + 10, pic.b() + 6, r.w - 20, 20}, F_LABEL, selected ? col::on_secondary_container : col::on_surface, A_CENTER);
    return clicked(id, r);
}

static void picker_draw() {
    using namespace ui;
    if (!s_picker) return;
    fill({0, 0, W, H}, 0xB0000000);
    const Rc p = {kNavW + 24, 56, W - kNavW - 48, H - 56 - 24};
    fill(p, col::surface_container, 20);
    text(L"Choose a map", {p.x + 28, p.y + 20, p.w - 120, 36}, F_TITLE_LARGE, col::on_surface);
    if (icon_button(ID_PICK_CLOSE, {p.r() - 60, p.y + 16, 44, 44}, ic::close) || in.escape) { s_picker = false; request_frame(); return; }
    std::vector<int> game, story, custom;
    for (int m : s_picker_maps) (m >= 48 ? custom : story_level(m) ? story : game).push_back(m);
    std::vector<std::string> keys;
    for (int m : s_picker_maps) keys.push_back(map_key(m));
    pics_tick(keys);
    const Rc view = {p.x + 20, p.y + 68, p.w - 40, p.h - 88};
    const float gap = 14;
    const int cols = std::max(1, (int)((view.w + gap) / (150 + gap)));   // tiles of about 150, filling the width
    const float tw = (view.w - (cols - 1) * gap) / cols, th = (tw - 16) * 0.75f + 48;
    const auto rows_of = [&](size_t n) { return (int)((n + cols - 1) / cols); };
    const float total = 30 + rows_of(game.size()) * (th + gap) + (story.empty() ? 0 : 40 + rows_of(story.size()) * (th + gap)) +
                        (custom.empty() ? 0 : 40 + rows_of(custom.size()) * (th + gap));
    if (hovered(view)) s_picker_scroll -= in.wheel * 60;
    s_picker_scroll = std::clamp(s_picker_scroll, 0.0f, std::max(0.0f, total - view.h));
    push_clip(view);
    float y = view.y - s_picker_scroll;
    const auto section = [&](const wchar_t* title, const std::vector<int>& maps) {
        text(title, {view.x, y, view.w, 22}, F_LABEL_SMALL, col::tertiary);
        y += 30;
        for (size_t i = 0; i < maps.size(); i++) {
            const Rc t = {view.x + (i % cols) * (tw + gap), y + (i / cols) * (th + gap), tw, th};
            if (t.b() < view.y || t.y > view.b()) continue;
            if (map_tile(ID_PICK_TILE + maps[i], t, cover_key(maps[i]), map_key(maps[i]), map_name(maps[i]), s_picker_to && *s_picker_to == maps[i])) {
                if (s_picker_to) *s_picker_to = maps[i];
                s_picker = false;
                request_frame();
            }
        }
        y += rows_of(maps.size()) * (th + gap) + 10;
    };
    section(story.empty() ? L"THE GAME'S MAPS" : L"BATTLE MAPS", game);
    if (!story.empty()) section(L"STORY AND TUTORIAL  \u00B7  MADE A DEATH MATCH MAP, WITHOUT THE STORY", story);
    if (!custom.empty()) section(L"CUSTOM MAPS", custom);
    pop_clip();
}

static void pick_send(const BattleCatalog& c, int players) {
    if (!c.have) return;
    if (!map_fits(c, s_pick.map, s_pick.type, players)) // the room grew or the type changed: the first map that fits
        for (int m = 0; m < (int)c.maps.size(); m++)
            if (map_fits(c, m, s_pick.type, players)) { s_pick.map = m; break; }
    const bool ok = map_fits(c, s_pick.map, s_pick.type, players);
    char line[64];
    if (ok) snprintf(line, sizeof line, "battle %d %d %d %d", s_pick.type, s_pick.map, s_pick.limit, s_pick.toys);
    else snprintf(line, sizeof line, "battle off"); // no map of that type for this many: the players pick in the game
    if (s_pick_sent != line || plat::ticks_ms() - s_pick_at > 2000) {
        room_link_send(line);
        s_pick_sent = line;
        s_pick_at = plat::ticks_ms();
    }
}
// the host's rules to its game (MatchRules: they go with START), when they change and every 2 s
static void rules_send(bool now = false) {
    char line[32];
    snprintf(line, sizeof line, "rules %d %d %d", std::clamp(g_settings.online_radar, 0, 2), g_settings.online_stats ? 1 : 0,
             g_settings.online_referee ? 1 : 0);
    if (now || s_rules_sent != line || plat::ticks_ms() - s_rules_at > 2000) {
        room_link_send(line);
        s_rules_sent = line;
        s_rules_at = plat::ticks_ms();
    }
}

// the second row: the host's rules for the match (online_radar, online_stats, online_referee in the ini)
static void page_rules(Rc r, const RoomView& v) {
    using namespace ui;
    if (!v.host) {
        text(L"The host also decides what the radar shows and whether the player list shows everyone's health and buddies.",
             {r.x, r.y + 8, r.w, 40}, F_BODY_SMALL, col::on_surface_variant, A_LEFT, true);
        return;
    }
    const float gap = 12, w = (r.w - 3 * gap) / 4;
    const bool live = v.stage == 4 || v.stage == 3 || v.stage == 2 || v.stage == 1;
    text(L"Radar", {r.x, r.y, w, 18}, F_LABEL_SMALL, col::on_surface_variant);
    text(L"Others' health and buddies", {r.x + w + gap, r.y, 2 * w, 18}, F_LABEL_SMALL, col::on_surface_variant);
    // the order on screen: the default first
    static const int k_radar[] = {1, 2, 0};
    std::vector<std::wstring> radar = {L"Map and bases", L"Everything", L"Off"};
    int rv = 0;
    for (int i = 0; i < 3; i++) if (k_radar[i] == g_settings.online_radar) rv = i;
    if (dropdown(ID_BT_RADAR, {r.x, r.y + 20, w, 40}, radar, rv, live)) { g_settings.online_radar = k_radar[rv]; save(); }
    std::vector<std::wstring> stats = {L"Hidden", L"Shown"};
    int sv = g_settings.online_stats ? 1 : 0;
    if (dropdown(ID_BT_STATS, {r.x + w + gap, r.y + 20, w, 40}, stats, sv, live)) { g_settings.online_stats = sv == 1; save(); }
    // the match server as input referee: on by default; off, the players' games agree among themselves (with it every
    // frame waits for the server, and a player ~300 ms away is dropped)
    text(L"Server referee", {r.x + 2 * (w + gap), r.y, w, 18}, F_LABEL_SMALL, col::on_surface_variant);
    std::vector<std::wstring> referee = {L"Off", L"On"};
    int fv = g_settings.online_referee ? 1 : 0;
    if (dropdown(ID_BT_REFEREE, {r.x + 2 * (w + gap), r.y + 20, w, 40}, referee, fv, live)) {
        g_settings.online_referee = fv == 1;
        save();
    }
    static const wchar_t* const k_radar_sub[] = {L"No radar for anyone", L"The map and every base, not the others' buddies",
                                                 L"Everything, the others' buddies too"};
    // the hint beside them starts a little under the labels; a longer one (three lines at this width) starts higher,
    // so it always ends with the row, above START
    const std::wstring hint = g_settings.online_referee
                                  ? L"Referee on: every frame waits for the server, far players get dropped"
                                  : k_radar_sub[std::clamp(g_settings.online_radar, 0, 2)];
    const float hy = std::max(r.y, std::min(r.y + 14, r.y + r.h - text_height(hint, F_BODY_SMALL, w)));
    text(hint, {r.x + 3 * (w + gap), hy, w, r.y + r.h - hy}, F_BODY_SMALL, col::on_surface_variant, A_LEFT, true);
    rules_send();
}

static void page_battle(Rc r, const RoomView& v) {
    using namespace ui;
    text(L"BATTLE", {r.x, r.y, 200, 18}, F_LABEL_SMALL, col::tertiary);
    const BattleCatalog& c = room_battles();
    if (!(v.between ? v.me == 0 : v.host)) { // the host's choice so far, as its game told the others'
        std::wstring what = L"The host picks the battle. The game opens straight in it once the host starts.";
        if (v.pick[0] && v.pick[1] >= 0 && v.pick[1] < 4) {
            what = std::wstring(kBattleTypes[v.pick[1]]) + L"  \u00B7  " + map_name(v.pick[2]);
            if (c.have && v.pick[3] >= 0 && v.pick[3] < 5) what += L"  \u00B7  " + plat::from_utf8(c.limits[v.pick[3]]);
            if (c.have && v.pick[4] >= 0 && v.pick[4] < 25) what += L"  \u00B7  " + plat::from_utf8(c.toys[v.pick[4]]);
            text(what, {r.x, r.y + 26, r.w, 26}, F_TITLE, col::on_surface);
            text(L"The host's choice so far.", {r.x, r.y + 56, r.w, 20}, F_BODY_SMALL, col::on_surface_variant);
            return;
        }
        text(what, {r.x, r.y + 26, r.w, 40}, F_BODY_SMALL, col::on_surface_variant);
        return;
    }
    if (!c.have) {
        text(L"Reading the game's battles...", {r.x, r.y + 26, r.w, 20}, F_BODY_SMALL, col::on_surface_variant);
        return;
    }
    const int players = v.solo ? (s_solo_cpus ? 1 + s_solo_cpus : 2) : std::max(2, v.between ? v.players : v.count);
    const float gap = 12, w = (r.w - 3 * gap) / 4;
    const bool live = v.stage == 4 || v.stage == 3 || v.stage == 2 || v.stage == 1 || v.stage == 8 || v.between;
    const auto label = [&](int i, const wchar_t* s) { text(s, {r.x + i * (w + gap), r.y + 22, w, 18}, F_LABEL_SMALL, col::on_surface_variant); };
    label(0, L"Type");
    label(1, L"Map");
    label(2, L"Limit");
    label(3, L"Toys");
    std::vector<std::wstring> types(std::begin(kBattleTypes), std::end(kBattleTypes));
    if (dropdown(ID_BT_TYPE, {r.x, r.y + 42, w, 40}, types, s_pick.type, live)) s_pick.map = -1;
    std::vector<int> maps;
    for (int m = 0; m < (int)c.maps.size(); m++) if (map_fits(c, m, s_pick.type, players)) maps.push_back(m);
    if (maps.empty()) {
        text(L"No map for this many players", {r.x + w + gap, r.y + 42, w, 40}, F_BODY_SMALL, col::error);
    } else {
        if (std::find(maps.begin(), maps.end(), s_pick.map) == maps.end()) s_pick.map = maps[0];
        // the map: its picture and name, a click opens the map picker
        const Rc mb = {r.x + (w + gap), r.y + 42, w, 40};
        state_layer(mb, ID_BT_TILE, col::on_surface, 8);
        stroke(mb, col::outline, 8);
        map_pictures({mb.x + 4, mb.y + 4, 43, 32}, cover_key(s_pick.map), map_key(s_pick.map), 4);
        text(map_name(s_pick.map), {mb.x + 54, mb.y, mb.w - 84, mb.h}, F_BODY, col::on_surface);
        icon(ic::chevron, {mb.r() - 30, mb.y, 24, mb.h}, col::on_surface_variant);
        if (live && clicked(ID_BT_TILE, mb)) picker_open(maps, &s_pick.map);
        std::vector<std::string> keys;
        for (int m : maps) keys.push_back(map_key(m));
        pics_tick(keys);
    }
    std::vector<std::wstring> limits, toys;
    for (const std::string& s : c.limits) limits.push_back(plat::from_utf8(s));
    for (const std::string& s : c.toys) toys.push_back(plat::from_utf8(s));
    dropdown(ID_BT_LIMIT, {r.x + 2 * (w + gap), r.y + 42, w, 40}, limits, s_pick.limit, live);
    dropdown(ID_BT_TOYS, {r.x + 3 * (w + gap), r.y + 42, w, 40}, toys, s_pick.toys, live);
    pick_send(c, players);
}

// The room's chat: the last lines that fit (quick chat too), and a box to type in (focused while the room shows;
// Enter or Send says it). Names as the room has them, in their seat's colour.
static const size_t kChatMost = 80;
// the game passes chat on from the waiting room (its stages 3, 4 and 8) and between battles
static bool chat_live(const RoomView& v) { return !v.solo && (v.stage == 3 || v.stage == 4 || v.stage == 8 || v.between); }
static void chat_send() {
    if (s_chat.empty() || !chat_live(s_rv)) return; // not now: the line stays in the box
    room_link_send(("chat " + s_chat).c_str());
    s_chat.clear();
}
static void room_chat_box(Rc r, const RoomView& v, const u32* team) {
    using namespace ui;
    fill(r, col::surface_high, 12);
    const float ih = 32, lh = 18;
    const Rc in = {r.x + 8, r.b() - ih - 8, r.w - 16 - 96, ih};
    const auto& said = room_chat();
    const int fit = std::max(0, (int)((in.y - 4 - (r.y + 6)) / lh));
    if (said.empty())
        text(L"Chat with the room: type here, Enter sends. The quick chat buttons say it too.", {r.x + 14, r.y + 6, r.w - 28, lh},
             F_BODY_SMALL, col::on_surface_variant);
    const int first = std::max(0, (int)said.size() - fit);
    for (int i = first; i < (int)said.size(); i++) {
        const RoomChat& c = said[i];
        const float y = r.y + 6 + (i - first) * lh;
        std::wstring who = c.player == v.me ? L"You" : !v.name[c.player].empty() ? plat::from_utf8(v.name[c.player])
                                                     : L"Player " + std::to_wstring(c.player + 1);
        who += L":";
        const float ww = text_width(who, F_LABEL) + 8;
        text(who, {r.x + 14, y, ww, lh}, F_LABEL, team[c.player % 6]);
        text(plat::from_utf8(c.text), {r.x + 14 + ww, y, r.w - 28 - ww, lh}, F_BODY_SMALL,
             c.kind ? col::on_surface_variant : col::on_surface);
    }
    if (clicked(ID_ONL_CHAT, in)) s_chat_on = true;
    fill(in, col::surface_highest, 8);
    if (s_chat_on) stroke(in, col::primary, 8, 2);
    const bool typed = !s_chat.empty() || s_chat_on;
    text(typed ? plat::from_utf8(s_chat) + (s_chat_on ? L"|" : L"") : L"Say something", {in.x + 12, in.y, in.w - 24, in.h},
         F_BODY, typed ? col::on_surface : col::on_surface_variant);
    if (button_tonal(ID_ONL_SEND, {in.r() + 8, in.y, 88, ih}, L"Send", 0, !s_chat.empty() && chat_live(v))) chat_send();
}

static void page_room() {
    using namespace ui;
    const float cx = content_x(), cw = content_w();
    const RoomView& v = s_rv;
    const float top = v.solo ? 132 : 44; // online: no page header, so the chat fits below the buttons
    Rc rc = {cx, top, cw, H - kFooterH - top - 16};
    fill(rc, col::surface_container, 16);
    const std::wstring kind = v.solo ? L"SOLO" : v.quick ? L"QUICK MATCH" : v.host ? L"YOUR ROOM" : L"WAITING ROOM";
    text(kind, {rc.x + 24, rc.y + 20, 300, 18}, F_LABEL_SMALL, col::tertiary);
    std::wstring code = v.code.empty() ? L"" : plat::from_utf8(v.code);
    if (v.solo) text(L"Solo battle", {rc.x + 24, rc.y + 42, rc.w - 48 - 460, 44}, F_HEADLINE, col::on_surface);
    else text(code.empty() ? L"No code yet" : L"Room " + code, {rc.x + 24, rc.y + 42, rc.w - 48, 44}, F_HEADLINE, col::on_surface);
    if (v.solo) { // a custom level asked for (the Maps page's Play): picked once the game has told its maps
        for (const auto& c : room_battles().custom)
            if (!s_solo_want.empty() && c.id == s_solo_want) { s_pick.map = c.map; s_solo_want.clear(); }
        const std::string cl = "cpus " + std::to_string(s_solo_cpus ? s_solo_cpus : -1);
        if (cl != s_solo_cpus_sent) { room_link_send(cl.c_str()); s_solo_cpus_sent = cl; }
    }
    std::wstring status;
    switch (v.stage) {
    case 1: status = v.quick ? L"Looking for a room..." : L"Asking the server for a room..."; break;
    case 2: status = L"Connecting to the host..."; break;
    case 3: status = L"Getting the host's memory cards: " + std::to_wstring(v.percent) + L"%"; break;
    case 8: status = L"Getting the host's map: " + std::to_wstring(v.percent) + L"%"; break;
    case 4: status = v.solo ? L"Pick the battle and the computer teams, then start." :
                     v.host ? (v.can_start ? L"Everyone's ready. Start when you like."
                                           : L"Waiting for players. Send them the code, or they'll find the room in the list.")
                            : L"Waiting for the host to start."; break;
    case 5: status = L"Starting: the game shows in a moment."; break;
    case 6: status = L"Leaving..."; break;
    case 7: status = v.error.empty() ? std::wstring(L"The room is gone.") : plat::from_utf8(v.error); break;
    default: status = !v.heard ? L"Starting the game in the background..." : v.playing ? L"Match in progress." : L"Starting the match..."; break;
    }
    if (v.between) status = v.me == 0 ? L"Battle over. Pick the next one, or leave." : L"Battle over. Waiting for the host's next battle.";
    text(status, {rc.x + 24, rc.y + 90, rc.w - 48, 22}, F_BODY, v.stage == 7 ? col::error : col::on_surface_variant);

    // the players: a seat each, the room's size (solo: you and the computer teams, as many as chosen; between
    // battles: the session's players, as they came in)
    if (v.between) {
        text(std::to_wstring(v.players) + L" players in the session" + (v.me == 0 ? L": you are the host." : L"."),
             {rc.x + 24, rc.y + 130, rc.w - 48, 22}, F_BODY, col::on_surface_variant);
    }
    static const u32 kTeam[] = {col::primary, col::tertiary, 0xFFFFB4AB, col::success, 0xFFE0B0FF, 0xFFFFCC80};
    if (v.solo) {
        static const std::vector<std::wstring> kCpus = {L"As the map holds", L"1", L"2", L"3"};
        const float sw2 = segmented_width(kCpus);
        text(L"COMPUTER TEAMS", {rc.r() - 24 - sw2, rc.y + 20, sw2, 18}, F_LABEL_SMALL, col::tertiary);
        segmented(ID_SOLO_CPUS, {rc.r() - 24 - sw2, rc.y + 44, sw2, 40}, kCpus, s_solo_cpus, v.stage == 4);
        const int cpus = s_solo_cpus ? s_solo_cpus : 3;
        const float sw = (rc.w - 48 - 3 * 10) / 4;
        for (int k = 0; k < 4; k++) {
            Rc st = {rc.x + 24 + k * (sw + 10), rc.y + 130, sw, 64}; // as tall as a room's seats: BATTLE starts below
            const bool on = k <= cpus;
            fill(st, on ? col::surface_high : col::surface_low, 12);
            if (on) fill({st.x, st.y, 6, st.h}, kTeam[k], 3);
            text(k == 0 ? L"You" : on ? L"Computer" : L"Empty", {st.x + 16, st.y + 10, st.w - 24, 20}, F_LABEL,
                 on ? col::on_surface : col::on_surface_variant);
            text(k == 0 ? L"Player 1" : on && !s_solo_cpus ? L"If the map holds it" : on ? L"Full strength" : L"",
                 {st.x + 16, st.y + 34, st.w - 24, 20}, F_BODY_SMALL, col::on_surface_variant);
        }
    }
    const int seats = std::clamp(v.slots, 2, 6);
    const float sw = (rc.w - 48 - (seats - 1) * 10) / seats;
    // alone in a Quick Match: why nobody comes, over the empty seats (players on another version or disc)
    const bool alone = v.quick && !v.between && v.count <= 1 && (v.stage == 1 || v.stage == 4);
    const std::wstring note = alone ? others_note(online_list()) : L"";
    if (!note.empty()) others_banner(note, {rc.x + 24 + sw + 10, rc.y + 130, rc.w - 48 - sw - 10, 64});
    for (int k = 0; k < seats && !v.solo && !v.between; k++) {
        if (k > 0 && !note.empty()) break;
        Rc s = {rc.x + 24 + k * (sw + 10), rc.y + 130, sw, 64};
        const int st = v.slot[k];
        fill(s, st ? col::surface_high : col::surface_low, 12);
        if (st) fill({s.x, s.y, 6, s.h}, kTeam[k], 3);
        const std::wstring who = st && !v.name[k].empty() ? plat::from_utf8(v.name[k]) : L"P" + std::to_wstring(k + 1);
        text(who + (k == v.me && st ? L"  (you)" : L""), {s.x + 16, s.y + 10, s.w - 24, 20}, F_LABEL,
             st ? col::on_surface : col::on_surface_variant);
        static const wchar_t* const kState[] = {L"Empty", L"Joining...", L"In", L"Ready"};
        std::wstring state = k == 0 && st ? L"Host" : kState[std::clamp(st, 0, 3)];
        if (st && k != v.me && v.ping[k] >= 0) state += L"  \u00B7  " + std::to_wstring(v.ping[k]) + L" ms";
        text(state, {s.x + 16, s.y + 34, s.w - 24, 20}, F_BODY_SMALL, st == 3 || (k == 0 && st) ? col::success : col::on_surface_variant);
    }

    page_battle({rc.x + 24, rc.y + 206, rc.w - 48, 82}, v);
    page_rules({rc.x + 24, rc.y + 294, rc.w - 48, 60}, v);

    // quick chat, START (the host), LEAVE
    const float by = rc.y + 362;
    static const wchar_t* const kEmote[] = {L"GG", L"Wait", L"Go!", L"Thanks"};
    float ex = rc.x + 24;
    for (int i = 0; i < 4; i++) {
        const float w = text_width(kEmote[i], F_LABEL) + 36;
        if (v.solo) break; // nobody to chat with
        if (button_tonal(ID_ONL_EMOTE + i, {ex, by, w, 40}, kEmote[i], 0, v.stage == 4 || v.stage == 3)) {
            const std::string c = "emote " + std::to_string(i + 1);
            room_link_send(c.c_str());
        }
        ex += w + 8;
    }
    const float lw = 110;
    if (button_outlined(ID_ONL_LEAVE, {rc.r() - 24 - lw, by, lw, 40}, v.stage == 7 ? L"Back" : L"Leave", 0, v.stage != 6)) {
        s_solo_again = false;
        room_link_send("leave");
    }
    if (v.between && v.me == 0) { // the session goes on: the next battle, in every player's game at once
        if (button_filled(ID_ONL_START, {rc.r() - 24 - lw - 12 - 140, by, 140, 40}, L"Next battle", ic::play,
                          s_pick_sent.compare(0, 7, "battle ") == 0 && s_pick_sent != "battle off")) {
            room_link_send(s_pick_sent.c_str());
            room_link_send("next");
        }
    } else if (v.host && !v.between &&
               button_filled(ID_ONL_START, {rc.r() - 24 - lw - 12 - 140, by, 140, 40}, v.solo ? L"Start battle" : L"Start match", ic::play, v.can_start && v.stage == 4)) {
        pick_send(room_battles(), std::max(2, v.count)); // the battle for the room as it is now (someone may just have come)
        rules_send(true);
        if (v.solo) room_link_send(("cpus " + std::to_string(s_solo_cpus ? s_solo_cpus : -1)).c_str());
        if (!s_pick_sent.empty()) room_link_send(s_pick_sent.c_str()); // the battle first: it goes with START
        room_link_send("start");
    }
    if (v.solo) {
        text(L"The game window opens when the battle starts, and this room comes back when it ends.",
             {rc.x + 24, rc.b() - 40, rc.w - 48, 20}, F_BODY_SMALL, col::on_surface_variant);
        return;
    }
    room_chat_box({rc.x + 24, by + 52, rc.w - 48, rc.b() - 16 - (by + 52)}, v, kTeam);
}

void app_char(wchar_t c) {
    if (s_page == 3 && s_room && !s_rv.solo) { // the room's chat (the game runs in the background meanwhile)
        if (!s_chat_on) return;
        if (c == L'\b') { if (!s_chat.empty()) s_chat.pop_back(); }
        else if (c >= L' ' && c <= L'~' && s_chat.size() < kChatMost && !(c == L' ' && s_chat.empty())) s_chat += (char)c;
        plat::redraw();
        return;
    }
    if (s_page != 3 || s_game) return;
    if (s_name_on) { // the nickname: printable ASCII, saved as it is typed
        if (c == L'\b') { if (!s_name.empty()) s_name.pop_back(); }
        else if (c >= L' ' && c <= L'~' && (int)s_name.size() < NICKNAME_MAX && !(c == L' ' && s_name.empty())) s_name += (char)c;
        g_settings.nickname = settings_nickname(s_name);
        save();
        plat::redraw();
        return;
    }
    if (c == L'\b') { if (!s_code.empty()) s_code.pop_back(); }
    else {
        const char u = (char)towupper(c);
        static const char kAlphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"; // tbm::CODE_ALPHABET
        if (u && strchr(kAlphabet, u) && s_code.size() < 5) s_code += u;
    }
    plat::redraw();
}

static void page_online() {
    using namespace ui;
    if (s_room) { // the waiting room of the game started from here (online: the chat takes the keys)
        plat::text_input(!s_rv.solo && s_chat_on);
        if (s_rv.solo) page_header(L"Solo", L"A battle of your choice against computer teams.");
        page_room();
        return;
    }
    online_tick();
    const float cx = content_x(), cw = content_w();
    const bool server = !g_settings.match_server.empty();
    const bool ready = s_disc.state == 1 && !s_game;
    page_header(L"Online", L"Up to six players over the internet. The game opens in the room's waiting room and "
                           L"comes back here when you leave.");

    // ways in: Quick Match and a new room on the first line, a friend's code on the second
    Rc mc = {cx, 132, cw, 148};
    fill(mc, col::surface_container, 16);
    text(L"START OR JOIN", {mc.x + 20, mc.y + 16, 300, 18}, F_LABEL_SMALL, col::tertiary);
    float bx = mc.x + 20;
    const auto btn = [&](int id, const std::wstring& label, bool filled) {
        const float w = text_width(label, F_LABEL) + 48;
        const bool hit = filled ? button_filled(id, {bx, mc.y + 42, w, 40}, label, 0, ready && server)
                                : button_tonal(id, {bx, mc.y + 42, w, 40}, label, 0, ready && server);
        bx += w + 10;
        return hit;
    };
    if (btn(ID_ONL_QUICK, L"Quick Match", true)) online_go({"--quick"});
    if (btn(ID_ONL_PUBLIC, L"New public room", false)) online_go({"--listed"});
    if (btn(ID_ONL_PRIVATE, L"New private room", false)) online_go({"--room"});
    { // alone: the same room, with computer teams (no server needed)
        const float w = text_width(L"Solo vs computer", F_LABEL) + 48;
        if (button_outlined(ID_SOLO, {mc.r() - 20 - w, mc.y + 42, w, 40}, L"Solo vs computer", 0, ready)) { s_solo_want.clear(); solo_go(); }
    }
    // the code: five boxes, typed on the keyboard
    const float ky = mc.y + 94, lw = text_width(L"Got a code? Type it:", F_BODY) + 16;
    text(L"Got a code? Type it:", {mc.x + 20, ky, lw, 40}, F_BODY, col::on_surface_variant);
    const float kx = mc.x + 20 + lw;
    if (clicked(ID_ONL_CODE, {kx, ky, 5 * 36, 40})) s_name_on = false;
    for (int i = 0; i < 5; i++) {
        Rc b = {kx + i * 36, ky, 32, 40};
        const bool cur = (int)s_code.size() == i;
        fill(b, col::surface_highest, 8);
        if (cur && ready && !s_name_on) stroke(b, col::primary, 8, 2);
        if (i < (int)s_code.size()) text(std::wstring(1, (wchar_t)s_code[i]), b, F_TITLE, col::on_surface, A_CENTER);
    }
    if (button_filled(ID_ONL_JOIN, {kx + 5 * 36 + 10, ky, 96, 40}, L"Join", 0, ready && server && s_code.size() == 5))
        online_go({"--code", s_code});
    // the nickname the other players see (the game's player list, the waiting room): click, then type
    if (!s_name_read) { s_name = g_settings.nickname; s_name_read = true; }
    const Rc nb = {mc.r() - 20 - 200, ky, 200, 40};
    if (clicked(ID_ONL_NAME, nb)) s_name_on = true;
    fill(nb, col::surface_highest, 8);
    if (s_name_on && !s_game) stroke(nb, col::primary, 8, 2);
    const bool typed = !s_name.empty() || s_name_on;
    text(typed ? plat::from_utf8(s_name) + (s_name_on ? L"|" : L"") : L"Your name", {nb.x + 14, nb.y, nb.w - 28, nb.h},
         F_BODY, typed ? col::on_surface : col::on_surface_variant);

    // the server's listed rooms
    Rc lc = {cx, 292, cw, H - kFooterH - 292 - 16};
    fill(lc, col::surface_container, 16);
    text(L"OPEN ROOMS", {lc.x + 20, lc.y + 16, 300, 18}, F_LABEL_SMALL, col::tertiary);
    const OnlineList L = online_list();
    std::wstring status;
    int ids_state;
    {
        std::lock_guard<std::mutex> g(s_ids_mutex);
        ids_state = s_ids.state;
    }
    if (!server) status = L"No matchmaking server: set match_server in teambuddies.ini.";
    else if (s_game) status = L"The game is running.";
    else if (s_disc.state != 1) status = L"Choose your Team Buddies disc first, down in the corner.";
    else if (!exists(s_dir + game_name())) status = L"This folder has no game for this disc (" + game_name() + L").";
    else if (ids_state == 3) status = L"The game couldn't be asked which rooms fit it.";
    else if (L.state == ONL_OFF || L.state == ONL_ASKING) status = L"Asking the server...";
    else if (L.state == ONL_NO_SERVER) status = L"The matchmaking server wasn't found. Are you online?";
    else if (L.state == ONL_NO_ANSWER) status = L"The matchmaking server isn't answering. Try again in a while.";
    else if (L.rooms.empty()) status = L"No open rooms right now. Make one, and others can find it here.";
    else status = std::to_wstring(L.total) + (L.total == 1 ? L" open room" : L" open rooms") +
                  L" for your disc. Join one:";
    text(status, {lc.x + 20, lc.y + 38, lc.w - 40, 20}, F_BODY_SMALL, col::on_surface_variant);
    float top = lc.y + 66;
    const std::wstring note = server && !s_game ? others_note(L) : L"";
    if (!note.empty()) {
        others_banner(note, {lc.x + 20, top, lc.w - 40, 48});
        top += 60;
    }
    if (L.state == ONL_OK) {
        const float rh = 44;
        const int cols = 2, fit = std::max(0, (int)((lc.b() - 12 - top) / rh)) * cols;
        const float colw = (lc.w - 40 - 12) / cols;
        for (int k = 0; k < (int)L.rooms.size() && k < fit && k < 12; k++) {
            const OnlineRoom& r = L.rooms[k];
            Rc row = {lc.x + 20 + (k % cols) * (colw + 12), top + (k / cols) * rh, colw, rh - 6};
            fill(row, col::surface_high, 10);
            text(plat::from_utf8(r.code), {row.x + 14, row.y, 90, row.h}, F_TITLE, col::on_surface);
            text(std::to_wstring(r.players) + L" of 6 players", {row.x + 100, row.y, 140, row.h}, F_BODY_SMALL,
                 col::on_surface_variant);
            if (button_tonal(ID_ONL_ROOM + k, {row.r() - 80, row.y + 4, 72, row.h - 8}, L"Join", 0, ready))
                online_go({"--code", r.code});
        }
    }
}

// ---------------------------------------------------------------- the Maps page
// Custom levels (.tbmap, runtime/tbmap.h): the packages in the maps folder next to the game, which the game shows in
// BATTLE SELECT after its own maps. Add from file copies one in (a package with the same id is replaced: an update),
// Remove deletes it after a second click. The list is read when the page opens and after each change.
struct MapRow {
    std::wstring file;        // its name in the maps folder
    bool ok = false;
    std::wstring err;         // why the game leaves it out
    std::wstring name, author, version, id, base, modes;
    std::wstring made_from;   // the game's level it was made from (the base map's when it doesn't say)
    long long bytes = 0, level = 0;
    int pictures = 0;
    bool host = false;        // a copy from a host: <id>-<16 lower-case hex digits>.tbmap, the digits its bytes' hash
    std::filesystem::file_time_type time{};
};
static std::vector<MapRow> s_maps;
static int s_maps_confirm = -1;   // the row whose Remove waits for its second click
static float s_maps_scroll = 0;

static std::wstring maps_dir() { return s_dir + L"maps" + plat::kSep; }
static bool remove_file(const std::wstring& path) {
    std::error_code ec;
#ifdef _WIN32
    return std::filesystem::remove(std::filesystem::path(path), ec);
#else
    return std::filesystem::remove(std::filesystem::path(plat::to_utf8(path)), ec);
#endif
}
static std::wstring map_name(int m);

static bool read_all(const std::wstring& path, std::vector<unsigned char>& out, long long most) {
    out.clear();
    FILE* f = plat::open_file(path, "rb");
    if (!f) return false;
    unsigned char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0 && (long long)out.size() <= most) out.insert(out.end(), buf, buf + n);
    fclose(f);
    return (long long)out.size() <= most;
}

static MapRow map_row(const std::wstring& path, const std::wstring& file) {
    MapRow r;
    r.file = file;
    std::vector<unsigned char> bytes;
    tbmap::Map m;
    std::string err;
    if (!read_all(path, bytes, tbmap::MAX_PACKAGE_BYTES)) err = "can't be read, or it is over " + std::to_string(tbmap::MAX_PACKAGE_BYTES >> 20) + " MB";
    else tbmap::parse(bytes, plat::to_utf8(file), m, err);
    r.bytes = (long long)bytes.size();
    const size_t fn = file.size();   // the game's rule (runtime/cdrom.cpp from_host)
    if (fn >= 23 && !file.compare(fn - 6, 6, L".tbmap") && file[fn - 23] == L'-' && !bytes.empty()) {
        unsigned long long h = 0;
        bool hex = true;
        for (size_t i = fn - 22; i < fn - 6; i++) {
            const wchar_t c = file[i];
            hex = hex && ((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f'));
            h = h << 4 | (unsigned long long)(c <= L'9' ? c - L'0' : c - L'a' + 10);
        }
        r.host = hex && tbmap::fnv(bytes.data(), bytes.size()) == h;
    }
    if (r.host) {
        std::error_code ec;
#ifdef _WIN32
        r.time = std::filesystem::last_write_time(std::filesystem::path(path), ec);
#else
        r.time = std::filesystem::last_write_time(std::filesystem::path(plat::to_utf8(path)), ec);
#endif
        if (ec) r.time = std::filesystem::file_time_type::min();
    }
    r.ok = err.empty();
    r.err = plat::from_utf8(err);
    r.name = plat::from_utf8(m.name.empty() ? plat::to_utf8(file) : m.name);
    r.author = plat::from_utf8(m.author);
    r.version = plat::from_utf8(m.version);
    r.id = plat::from_utf8(m.id);
    r.level = (long long)m.level.size();
    r.pictures = (int)m.textures.size();
    if (m.base >= 0) r.base = map_name(m.base);
    r.made_from = m.made_from >= 0 ? map_name(m.made_from) : r.base;
    static const struct { unsigned bit; const wchar_t* name; } kModes[] = {{tbmap::DEATHMATCH, L"Death Match"},
        {tbmap::BOMBBALL, L"Bomb Ball"}, {tbmap::DOMINATION, L"Domination"}, {tbmap::CAPTURE, L"Capture"}};
    for (const auto& k : kModes)
        if (m.modes & k.bit) r.modes += (r.modes.empty() ? L"" : L", ") + std::wstring(k.name);
    if (r.ok && r.modes.empty()) r.modes = L"its map's battle types";
    return r;
}

static void maps_scan() {
    s_maps.clear();
    s_maps_confirm = -1;
    for (const std::wstring& f : plat::list_files(maps_dir(), L".tbmap")) s_maps.push_back(map_row(maps_dir() + f, f));
    // of two packages with one id the game keeps the first (runtime/cdrom.cpp cd_packs): this machine's own in the
    // order of their names' UTF-8 bytes (the game's list_files, the same on every system), then the copies from a
    // host, the newest first. The other shows as left out
    std::stable_sort(s_maps.begin(), s_maps.end(), [](const MapRow& a, const MapRow& b) { return plat::to_utf8(a.file) < plat::to_utf8(b.file); });
    std::stable_sort(s_maps.begin(), s_maps.end(), [](const MapRow& a, const MapRow& b) {
        if (a.host != b.host) return b.host;
        return a.host && a.time > b.time;
    });
    for (size_t i = 0; i < s_maps.size(); i++)
        for (size_t j = 0; j < i && s_maps[i].ok; j++)
            if (s_maps[j].ok && s_maps[j].id == s_maps[i].id) {
                s_maps[i].ok = false;
                s_maps[i].err = L"the same id as " + s_maps[j].file + L": the game uses that one";
            }
    std::sort(s_maps.begin(), s_maps.end(), [](const MapRow& a, const MapRow& b) { return a.name < b.name; });
    static std::wstring s_seen;   // a level new, gone or changed: the pictures are made again (once per change)
    std::wstring seen;
    for (const MapRow& m : s_maps) seen += m.file + L"/" + m.id + L"/" + m.version + L"/" + std::to_wstring(m.bytes) + L"/" + std::to_wstring(m.level) + L";";
    if (seen != s_seen) {
        if (!s_seen.empty() || !seen.empty()) s_pics_stale = true;
        s_seen = seen;
    }
}

static std::wstring kb(long long n) {
    return n >= 1 << 20 ? std::to_wstring((n * 10 >> 20) / 10) + L"." + std::to_wstring((n * 10 >> 20) % 10) + L" MB"
                        : std::to_wstring((n + 1023) >> 10) + L" KB";
}

// Add from file: the package checked, then copied into the maps folder (under its own id when it has one, so the
// same level added again, or a newer version of it, replaces the one there)
void app_map_chosen(const std::wstring& path) {
    size_t slash = path.find_last_of(L"/\\");
    const std::wstring file = slash == std::wstring::npos ? path : path.substr(slash + 1);
    MapRow r = map_row(path, file);
    if (!r.ok) { snack(L"That's not a map the game can read: " + r.err); return; }
    std::vector<unsigned char> bytes;
    read_all(path, bytes, tbmap::MAX_PACKAGE_BYTES);
    plat::make_dirs(maps_dir());
    for (const MapRow& o : s_maps) // the same id under another file name: that one goes
        if (o.ok && o.id == r.id && o.file != r.id + L".tbmap") remove_file(maps_dir() + o.file);
    const std::wstring dst = maps_dir() + r.id + L".tbmap";
    FILE* f = plat::open_file(dst, "wb");
    const bool ok = f && fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    if (f) fclose(f);
    maps_scan();
    snack(ok ? L"Added " + r.name + L": it's in BATTLE SELECT after the game's maps" : L"Couldn't write to the maps folder");
    ui::request_frame();
}

// ---------------------------------------------------------------- the level editor
// The level editor (upd::kEditorRepo) runs in the browser from a small Python server. Its release for this system
// (editor_download, update.cpp) holds the editor and a Python of its own with numpy and Pillow, so nothing is to be
// installed: the launcher unpacks it into leveleditor/ (editor/, python/), has the game copy the disc's files the
// editor reads (--editor-data, runtime/cdrom.cpp) into leveleditor/data/<disc code>/, runs the editor's prepare.py
// (once it unpacks the levels and draws their terrain; then it only looks), and starts editor_server.py on a local
// port with TB_EDITOR_DATA (that folder) and TB_PORT_MAPS (the maps folder: Export .tbmap lands there), then opens
// the browser. The Maps page's Edit puts a custom level back into the editor (tb_tbmap.py --import) and opens it.
// The editor knows the European disc's numbering: SCES-02986 only, for now.
enum EdState { ED_IDLE, ED_INSTALLING, ED_PREPARING, ED_STARTING, ED_RUNNING, ED_FAILED };
static int s_ed = ED_IDLE;
static std::atomic<int> s_ed_work{0};       // the worker: 1 running, 2 done, 3 failed
static std::mutex s_ed_mutex;                // s_ed_step, s_ed_err while the worker runs
static std::wstring s_ed_step, s_ed_err;
static bool s_ed_need_install;               // for the worker: download and unpack first
static UpdateProgress s_ed_progress;
static float s_ed_share = -1;                // prepare.py's share done, -1 none
static long long s_ed_server, s_ed_job;      // editor_server.py; prepare.py or an import
static int s_ed_port, s_ed_tries;
static std::string s_ed_token;               // editor_server.py's token for this start (TB_EDITOR_TOKEN): no other page
                                             // or program on this machine talks to it without it; never in an address
// the page's keys (TB_EDITOR_KEYS_FILE): one line added each time the page is opened; the server reads the file at
// each ?key=, takes a key once and swaps it for the token's cookie. The server and its token stay as they are
static std::wstring ed_keys_file();
static unsigned long long s_ed_since;
static std::string s_ed_open;                // the page to open once the server is up
static std::vector<std::string> s_ed_map;    // tb_tbmap.py's arguments for the map to open: --import <file> or --new ...
static bool s_ed_importing;                  // s_ed_job is that (else prepare.py)
static std::string s_ed_entry;               // the open map's base map entry (0512-0557): the only level it changes
static std::wstring s_ed_map_name;           // the open map's name
static std::atomic<int> s_ed_latest_state{0}; // the newest release: 0 not asked, 1 asking, 2 known
static std::wstring s_ed_latest;
static const int kEdPort = 8790;             // the first port tried
// The oldest editor this launcher runs: older ones had no token (v0.1.2, anyone could post to it), let a request
// name a level outside the data folder (v0.1.3) or another level than the open map (v0.1.4, which also has no keys
// file). An older one installed is replaced before a map opens.
static const wchar_t* const kEditorMin = L"v0.1.5";

static std::wstring ed_root() { return s_dir + L"leveleditor" + plat::kSep; }
static std::wstring ed_keys_file() { return ed_root() + L"keys.txt"; }
static std::wstring ed_work() { return ed_root() + L"work"; }   // the open custom map's edit: made again at each open
static std::wstring ed_data() { return ed_root() + L"data" + plat::kSep + (s_disc.code.empty() ? L"disc" : s_disc.code); }
static std::wstring ed_tool(const wchar_t* name) {
    return ed_root() + L"editor" + plat::kSep + L"tools" + plat::kSep + name;
}
static std::wstring ed_python() {
#ifdef _WIN32
    return ed_root() + L"python\\python.exe";
#else
    return ed_root() + L"python/bin/python3";
#endif
}
static bool ed_disc_ok() { return s_disc.state == 1 && s_disc.code == L"SCES-02986"; }
static std::filesystem::path fs_path(const std::wstring& p) {
#ifdef _WIN32
    return std::filesystem::path(p);
#else
    return std::filesystem::path(plat::to_utf8(p));
#endif
}
static std::string read_text(const std::wstring& path, size_t most) {
    std::string s;
    if (FILE* f = plat::open_file(path, "rb")) {
        char b[4096];
        size_t n;
        while (s.size() < most && (n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
        fclose(f);
    }
    return s;
}
// the installed editor's version ("" none)
static std::wstring ed_version() {
    std::string v = read_text(ed_root() + L"editor" + plat::kSep + L"VERSION", 64);
    while (!v.empty() && (v.back() == '\n' || v.back() == '\r' || v.back() == ' ')) v.pop_back();
    return plat::file_info(ed_python()).exists ? plat::from_utf8(v) : L"";
}
static void ed_set_step(const std::wstring& s) { std::lock_guard<std::mutex> l(s_ed_mutex); s_ed_step = s; }

// a name in the editor's zip: under editor/ or python/, no way out of the folder
static bool ed_safe_name(const std::string& n) {
    if (n.empty() || n[0] == '/' || n.find('\\') != std::string::npos || n.find(':') != std::string::npos) return false;
    if (n.compare(0, 7, "editor/") != 0 && n.compare(0, 7, "python/") != 0) return false;
    size_t a = 0;
    while (a <= n.size()) {
        size_t b = n.find('/', a);
        if (b == std::string::npos) b = n.size();
        const std::string part = n.substr(a, b - a);
        if (part.empty() || part == "." || part == "..") return false;
        a = b + 1;
    }
    return true;
}

// the downloaded zip into root: unpacked beside (root/new/), then editor/ and python/ swapped in; data/ is kept
static bool ed_unpack(const std::wstring& zip, const std::wstring& root, std::wstring& err) {
    std::vector<unsigned char> bytes;
    FILE* f = plat::open_file(zip, "rb");
    if (!f) { err = L"can't read the download"; return false; }
    unsigned char buf[1 << 16];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) bytes.insert(bytes.end(), buf, buf + n);
    fclose(f);
    namespace fs = std::filesystem;
    std::error_code ec;
    const std::wstring stage = root + L"new" + plat::kSep;
    fs::remove_all(fs_path(stage), ec);
    plat::make_dirs(stage);
    std::vector<std::pair<std::wstring, std::string>> links; // made after every file is there
    std::string e;
    long long done = 0;
    const bool ok = tbmap::unzip_each(bytes, 65535, 512u << 20, [&](const std::string& name, uint32_t mode, std::vector<uint8_t>& data) {
        if (!ed_safe_name(name)) { e = "an unexpected file: " + name; return false; }
        std::wstring path = stage + plat::from_utf8(name);
        for (wchar_t& c : path) if (c == L'/') c = plat::kSep;
        plat::make_dirs(path.substr(0, path.find_last_of(plat::kSep) + 1));
        if ((mode & 0170000) == 0120000) { links.emplace_back(path, std::string(data.begin(), data.end())); return true; }
        FILE* o = plat::open_file(path, "wb");
        const bool w = o && fwrite(data.data(), 1, data.size(), o) == data.size();
        if (o && fclose(o) != 0) { e = "couldn't write " + name; return false; }
        if (!w) { e = "couldn't write " + name; return false; }
#ifndef _WIN32
        if (mode & 0111) chmod(plat::to_utf8(path).c_str(), 0755);
#endif
        s_ed_progress.done = done += (long long)data.size();
        return true;
    }, e);
    if (!ok) { err = plat::from_utf8(e); fs::remove_all(fs_path(stage), ec); return false; }
    for (const auto& l : links) { // a link stays inside python/ (the shared libraries' short names)
#ifdef _WIN32
        err = L"the package holds links";
        return false;
#else
        const std::string& t = l.second;
        const fs::path at = fs::path(plat::to_utf8(l.first)), to = (at.parent_path() / t).lexically_normal();
        const std::string base = fs::path(plat::to_utf8(stage)).lexically_normal().string();
        if (t.empty() || t[0] == '/' || to.string().compare(0, base.size(), base) != 0) { err = L"the package holds a link out of it"; return false; }
        if (symlink(t.c_str(), at.c_str()) != 0) { err = L"couldn't make a link in the editor's folder"; return false; }
#endif
    }
    for (const wchar_t* part : {L"editor", L"python"}) {
        fs::remove_all(fs_path(root + part), ec);
        fs::rename(fs_path(stage + part), fs_path(root + part), ec);
        if (ec) { err = L"couldn't put the editor in place (is it running?)"; return false; }
    }
    fs::remove_all(fs_path(stage), ec);
    return true;
}

// the worker: the editor downloaded and unpacked (s_ed_need_install), then the disc's files for it when not there
static void ed_worker() {
    auto fail = [](const std::wstring& e) { { std::lock_guard<std::mutex> l(s_ed_mutex); s_ed_err = e; } s_ed_work = 3; };
    const std::wstring root = ed_root();
    plat::make_dirs(root);
    if (s_ed_need_install) {
        std::wstring tag, err;
        ed_set_step(L"Asking GitHub for the level editor");
        if (!editor_latest(tag, err)) return fail(err);
        if (tag.empty()) return fail(L"the level editor has no release yet");
        if (update_newer(kEditorMin, tag)) return fail(L"the level editor's release (" + tag + L") is older than this launcher needs (" + kEditorMin + L")");
        const std::wstring zip = root + L"download.zip";
        ed_set_step(L"Downloading the level editor " + tag);
        if (!editor_download(tag, zip, s_ed_progress, err)) return fail(err);
        ed_set_step(L"Unpacking the level editor " + tag);
        s_ed_progress.phase = UPH_CHECK;
        s_ed_progress.done = 0;
        if (!ed_unpack(zip, root, err)) return fail(err);
        remove_file(zip);
        { std::lock_guard<std::mutex> l(s_ed_mutex); s_ed_latest = tag; }
        s_ed_latest_state = 2;
    }
    const std::wstring data = ed_data();
    if (!plat::file_info(data + plat::kSep + L"estratto" + plat::kSep + L"BUDDIES.DAT.orig").exists) {
        ed_set_step(L"Copying the disc's levels for the editor");
        s_ed_progress.phase = UPH_REPLACE;
        plat::make_dirs(data + plat::kSep);
        const int rc = plat::run_wait(s_dir + game_name(), s_dir, {"--editor-data", plat::to_utf8(data)});
        if (rc != 0) return fail(L"the game couldn't copy the disc's files (exit code " + std::to_wstring(rc) + L")");
    }
    s_ed_work = 2;
}

static void ed_fail(const std::wstring& e) {
    s_ed = ED_FAILED;
    s_ed_err = e;
    update_log(L"editor: %ls", e.c_str());
    ui::request_frame();
}
static void ed_timer(bool on) { if (on) plat::set_timer(TIMER_EDITOR, 200); else plat::kill_timer(TIMER_EDITOR); }
// the last line of a log, and the PROGRESS line prepare.py printed last
static std::wstring ed_log_tail(const std::wstring& log, float* share = nullptr) {
    const std::string t = read_text(log, 1 << 20);
    std::string last, prog;
    size_t a = 0;
    while (a < t.size()) {
        size_t b = t.find('\n', a);
        if (b == std::string::npos) b = t.size();
        std::string line = t.substr(a, b - a);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (!line.empty()) (line.compare(0, 9, "PROGRESS ") == 0 ? prog : last) = line;
        a = b + 1;
    }
    if (share) {
        int i = 0, m = 0, k = 0;
        *share = -1;
        if (sscanf(prog.c_str(), "PROGRESS %d %d %n", &i, &m, &k) == 2 && m > 0) {
            *share = (float)i / (float)m;
            last = prog.substr(k);
            if (!last.empty()) last[0] = (char)toupper((unsigned char)last[0]);
        }
    }
    return plat::from_utf8(last.substr(0, 200));
}
static bool s_ed_ready; // prepare.py done in this run of the launcher: opening a map needs only the map
static bool s_ed_test; // test harness (TB_EDITOR_TEST): the address goes to the update log, not to a browser
static std::string ed_new_token();
// the keys file, opened to add a key. fresh: a new, empty file. POSIX: the old one (or a link in its place) is removed
// and a new one made 0600, so nothing that had the old file open sees a new key; it is set to 0600 again before any
// key goes in and never opened through a link. Windows: the folder's own rights
static FILE* ed_keys_open(bool fresh) {
#ifdef _WIN32
    return plat::open_file(ed_keys_file(), fresh ? "wb" : "ab");
#else
    const std::string path = plat::to_utf8(ed_keys_file());
    if (fresh && unlink(path.c_str()) != 0 && errno != ENOENT) return nullptr;
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW | (fresh ? O_EXCL : O_APPEND), 0600);
    if (fd < 0) return nullptr;
    FILE* f = fchmod(fd, 0600) == 0 ? fdopen(fd, fresh ? "wb" : "ab") : nullptr;
    if (!f) close(fd);
    return f;
#endif
}
static void ed_open_browser() {
    // a new key, good once, in the address (not the token): the server swaps it for its cookie, so the address left
    // in the browser's history opens nothing
    const std::string key = ed_new_token();
    FILE* f = ed_keys_open(false);
    const bool ok = f && fputs((key + "\n").c_str(), f) >= 0;
    if (f && fclose(f) != 0) { snack(L"Couldn't write the editor's key"); return; }
    if (!ok) { snack(L"Couldn't write the editor's key"); return; }
    const std::string q = (s_ed_open.empty() ? "?" : s_ed_open + "&") + "key=" + key;
    const std::wstring url = L"http://127.0.0.1:" + std::to_wstring(s_ed_port) + L"/" + plat::from_utf8(q);
    if (s_ed_test) update_log(L"editor: open %ls", url.c_str());
    else plat::open_url(url);
    s_ed_open.clear();
}
// 128 random bits as hex, new at each start of the server
static std::string ed_new_token() {
    std::random_device rd; // the system's random source (/dev/urandom, BCryptGenRandom)
    std::string t;
    for (int i = 0; i < 4; i++) {
        char h[9];
        snprintf(h, sizeof h, "%08x", (unsigned)rd());
        t += h;
    }
    return t;
}
// the server, for the one custom map in the work folder: TB_EDIT_LEVEL is the only level it lets the page change
static void ed_start_server() {
    s_ed = ED_STARTING;
    s_ed_since = plat::ticks_ms();
    s_ed_token = ed_new_token();
    // empty: an earlier server's keys open nothing; no keys file, no page
    FILE* kf = ed_keys_open(true);
    if (!kf || fclose(kf) != 0) { ed_fail(L"couldn't write the editor's key file"); return; }
    s_ed_server = plat::bg_start(ed_python(), ed_root(), {plat::to_utf8(ed_tool(L"editor_server.py")), std::to_string(s_ed_port)},
                                 {"TB_EDITOR_DATA=" + plat::to_utf8(ed_data()), "TB_PORT_MAPS=" + plat::to_utf8(maps_dir()),
                                  "TB_EDITOR_WORK=" + plat::to_utf8(ed_work()), "TB_EDIT_LEVEL=" + s_ed_entry,
                                  "TB_EDITOR_TOKEN=" + s_ed_token, "TB_EDITOR_KEYS_FILE=" + plat::to_utf8(ed_keys_file())},
                                 ed_root() + L"server.log");
    if (!s_ed_server) ed_fail(L"couldn't start the editor's Python");
}
// the entry the import printed (its line of 4 digits; notes go to the same log), "" none
static std::string ed_import_entry() {
    const std::string t = read_text(ed_root() + L"import.log", 1 << 16);
    for (size_t a = 0; a + 4 <= t.size();) {
        size_t b = t.find('\n', a);
        if (b == std::string::npos) b = t.size();
        std::string line = t.substr(a, b - a);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.size() == 4 && std::all_of(line.begin(), line.end(), [](char c) { return c >= '0' && c <= '9'; })) return line;
        a = b + 1;
    }
    return "";
}
// the map into an empty work folder: a custom map's package (--import), or a copy of one of the game's maps that
// becomes a new custom map in the maps folder (--new). The disc's files the editor reads are never written.
static void ed_start_map() {
    std::error_code ec;
#ifdef _WIN32
    std::filesystem::remove_all(std::filesystem::path(ed_work()), ec);
#else
    std::filesystem::remove_all(std::filesystem::path(plat::to_utf8(ed_work())), ec);
#endif
    plat::make_dirs(ed_work());
    plat::make_dirs(maps_dir());
    remove_file(ed_root() + L"import.log");
    std::vector<std::string> args = {plat::to_utf8(ed_tool(L"tb_tbmap.py"))};
    args.insert(args.end(), s_ed_map.begin(), s_ed_map.end());
    s_ed_job = plat::bg_start(ed_python(), ed_root(), args,
                              {"TB_EDITOR_DATA=" + plat::to_utf8(ed_data()), "TB_EDITOR_WORK=" + plat::to_utf8(ed_work()),
                               "TB_PORT_MAPS=" + plat::to_utf8(maps_dir())},
                              ed_root() + L"import.log");
    s_ed_map.clear();
    s_ed_importing = s_ed_job != 0;
    if (!s_ed_job) ed_fail(L"couldn't start the editor's Python");
}

static void ed_tick() {
    int code = -1;
    if (s_ed == ED_INSTALLING) {
        const int w = s_ed_work;
        if (w == 1) { ui::request_frame(); return; }
        s_ed_work = 0;
        if (w == 3) { std::lock_guard<std::mutex> l(s_ed_mutex); ed_fail(s_ed_err); return; }
        s_ed = ED_PREPARING;
        s_ed_share = -1;
        s_ed_step = L"Getting the levels ready";
        s_ed_importing = false;
        remove_file(ed_root() + L"prepare.log");
        s_ed_job = plat::bg_start(ed_python(), ed_root(), {plat::to_utf8(ed_tool(L"prepare.py"))},
                                  {"TB_EDITOR_DATA=" + plat::to_utf8(ed_data())}, ed_root() + L"prepare.log");
        if (!s_ed_job) ed_fail(L"couldn't start the editor's Python");
    } else if (s_ed == ED_PREPARING) {
        const bool importing = s_ed_importing;
        if (plat::bg_running(s_ed_job, &code)) {
            if (!importing) {
                const std::wstring t = ed_log_tail(ed_root() + L"prepare.log", &s_ed_share);
                if (!t.empty()) s_ed_step = t;
            }
            ui::request_frame();
            return;
        }
        s_ed_job = 0;
        s_ed_importing = false;
        if (code != 0) { ed_fail((importing ? L"The map couldn't be opened: " : L"The editor couldn't get the levels ready: ") + ed_log_tail(ed_root() + (importing ? L"import.log" : L"prepare.log"))); return; }
        if (!importing) { // the levels are ready: now the map
            s_ed_ready = true;
            if (s_ed_map.empty()) { // an update: nothing to open yet
                s_ed = ED_IDLE;
                ed_timer(false);
                snack(L"The level editor " + ed_version() + L" is ready");
                ui::request_frame();
                return;
            }
            s_ed_step = L"Opening " + s_ed_map_name;
            s_ed_share = -1;
            ed_start_map();
            return;
        }
        s_ed_entry = ed_import_entry();
        if (s_ed_entry.empty()) { ed_fail(L"The map couldn't be opened: " + ed_log_tail(ed_root() + L"import.log")); return; }
        maps_scan(); // a new map is in the maps folder already
        s_ed_port = kEdPort;
        s_ed_tries = 0;
        ed_start_server();
    } else if (s_ed == ED_STARTING) {
        if (!plat::bg_running(s_ed_server, &code)) { // the port is taken (another program, an editor left running): the next
            s_ed_server = 0;
            if (++s_ed_tries >= 10) { ed_fail(L"The editor couldn't start: " + ed_log_tail(ed_root() + L"server.log")); return; }
            s_ed_port++;
            ed_start_server();
            return;
        }
        if (plat::ticks_ms() - s_ed_since < 1200) return;
        s_ed = ED_RUNNING;
        ed_open_browser();
        ui::request_frame();
    } else if (s_ed == ED_RUNNING) {
        if (!plat::bg_running(s_ed_server, &code)) {
            s_ed_server = 0;
            s_ed = ED_IDLE;
            ed_timer(false);
            snack(L"The level editor stopped");
            ui::request_frame();
        }
    } else ed_timer(false);
}
static void ed_stop() {
    plat::bg_stop(s_ed_job);
    plat::bg_stop(s_ed_server);
    s_ed_job = s_ed_server = 0;
    if (s_ed != ED_INSTALLING) s_ed = ED_IDLE;
    ed_timer(false);
}
// A custom map in the editor: args are tb_tbmap.py's (--import <file>: one of yours; --new <entry> --name ...: a new
// one from one of the game's maps). The editor installed the first time and its levels made ready, then the map put in
// an empty work folder and the server started on it alone (a map open before is closed: one at a time).
static void ed_open(const std::vector<std::string>& args, const std::wstring& name) {
    if (!ed_disc_ok()) { snack(L"The level editor needs the European disc (SCES-02986) for now"); return; }
    if (s_game) return;
    if (s_ed == ED_INSTALLING || s_ed == ED_PREPARING || s_ed == ED_STARTING) return;
    s_ed_map = args;
    s_ed_map_name = name;
    s_ed_open.clear();
    s_ed_entry.clear();
    if (s_ed_ready && (s_ed == ED_RUNNING || s_ed == ED_IDLE)) {
        ed_stop(); // the editor is there and its levels are ready: straight to the map
        s_ed = ED_PREPARING;
        s_ed_step = L"Opening " + name;
        s_ed_share = -1;
        ed_start_map();
        if (s_ed == ED_PREPARING) ed_timer(true);
        return;
    }
    s_ed = ED_INSTALLING;
    const std::wstring have = ed_version();
    s_ed_need_install = have.empty() || update_newer(kEditorMin, have); // none, or older than this launcher runs
    s_ed_step = have.empty() ? L"Getting the level editor" : s_ed_need_install ? L"Updating the level editor" : L"Getting the levels ready";
    s_ed_progress.phase = UPH_DOWNLOAD;
    s_ed_progress.done = s_ed_progress.total = 0;
    s_ed_work = 1;
    if (!plat::run_thread(ed_worker)) { s_ed_work = 0; ed_fail(L"couldn't start"); return; }
    ed_timer(true);
}
static void ed_edit_map(const MapRow& m) { ed_open({"--import", plat::to_utf8(maps_dir() + m.file)}, m.name); }
static void ed_new_empty() { // a flat, bare map with 4 pads, to make from nothing (tb_tbmap.py --new-empty)
    std::vector<std::string> args = {"--new-empty", "--name", "Empty map"};
    const std::string nick = settings_nickname(g_settings.nickname);
    if (!nick.empty()) { args.push_back("--author"); args.push_back(nick); }
    ed_open(args, L"Empty map");
}
static void ed_new_map(int base) { // its name: the game's map's, made unique by the editor's id ("-2"...)
    const std::wstring name = map_name(base) + L" custom";
    std::vector<std::string> args = {"--new", std::to_string(512 + base), "--name", plat::to_utf8(name)};
    const std::string nick = settings_nickname(g_settings.nickname);
    if (!nick.empty()) { args.push_back("--author"); args.push_back(nick); }
    ed_open(args, name);
}
static void ed_update() { // a newer release: the running editor stops, the new one goes in its place
    ed_stop();
    s_ed = ED_INSTALLING;
    s_ed_need_install = true;
    s_ed_step = L"Getting the level editor";
    s_ed_progress.phase = UPH_DOWNLOAD;
    s_ed_progress.done = s_ed_progress.total = 0;
    s_ed_work = 1;
    if (!plat::run_thread(ed_worker)) { s_ed_work = 0; ed_fail(L"couldn't start"); return; }
    ed_timer(true);
}
static void ed_latest_worker() {
    std::wstring tag, err;
    editor_latest(tag, err);
    { std::lock_guard<std::mutex> l(s_ed_mutex); s_ed_latest = tag; }
    s_ed_latest_state = 2;
    plat::post(MSG_ONLINE, 0); // a redraw
}

static int s_ed_new = -1;     // the map picker's choice for New map (-1 none yet)
static float s_ed_scroll = 0;

static void page_editor() {
    using namespace ui;
    page_header(L"Level editor", L"Make your own maps from the game's, in your browser. The game's maps stay as they are: what you make is a custom map (.tbmap), in Maps and BATTLE SELECT.");
    const float x = content_x(), w = content_w();
    const Rc card = {x, 140, w, 196};
    fill(card, col::surface_container, 16);
    const Rc in_card = card.inset(24, 20);
    const std::wstring ver = s_ed == ED_INSTALLING ? L"" : ed_version();
    if (!ver.empty() && s_ed_latest_state == 0 && s_ed != ED_INSTALLING) {
        s_ed_latest_state = 1;
        if (!plat::run_thread(ed_latest_worker)) s_ed_latest_state = 2;
    }
    std::wstring latest;
    if (s_ed_latest_state == 2) { std::lock_guard<std::mutex> l(s_ed_mutex); latest = s_ed_latest; }
    const bool newer = !ver.empty() && !latest.empty() && update_newer(latest, ver);
    const bool busy = s_ed == ED_INSTALLING || s_ed == ED_PREPARING || s_ed == ED_STARTING;
    if (s_ed_new >= 0) { const int m = s_ed_new; s_ed_new = -1; ed_new_map(m); } // picked in the map picker
    // the card: making a new map (always offered); under it what the editor is doing
    text(L"Create a new map", {in_card.x, in_card.y, in_card.w, 26}, F_TITLE, col::on_surface);
    std::wstring sub;
    if (!ed_disc_ok()) sub = L"The editor works with the European disc (SCES-02986) for now: choose it below.";
    else if (s_game) sub = L"Close the game to make or change a map.";
    else if (ver.empty()) sub = L"From one of the game's maps, or from an empty one. The first time the editor is downloaded (about 40 MB, nothing else to install).";
    else sub = L"From one of the game's maps, or from an empty one; to change one of yours, use Edit next to it below.";
    text(sub, {in_card.x, in_card.y + 32, in_card.w, 40}, F_BODY, col::on_surface_variant, A_LEFT, true);
    const bool can = ed_disc_ok() && !s_game && !busy;
    const float by = in_card.y + 78;
    const std::wstring o = L"From a game map", e = L"Empty map";
    const float ow = text_width(o, F_LABEL) + 18 + 8 + 48, ew = text_width(e, F_LABEL) + 18 + 8 + 48;
    if (button_filled(ID_ED_NEW, {in_card.x, by, ow, 40}, o, ver.empty() ? ic::download : ic::edit, can)) {
        std::vector<int> maps;
        for (const auto& n : kMapNames) if (n.map <= 45) maps.push_back(n.map);
        for (const auto& n : kStoryNames) maps.push_back(n.map);
        s_ed_new = -1;
        picker_open(maps, &s_ed_new);
    }
    if (button_tonal(ID_ED_EMPTY, {in_card.x + ow + 12, by, ew, 40}, e, ic::edit, can)) { ed_new_empty(); request_frame(); }
    if (newer) {
        const std::wstring u = L"Update to " + latest;
        const float uw = text_width(u, F_LABEL) + 18 + 8 + 48;
        if (button_outlined(ID_ED_UPDATE, {in_card.x + ow + ew + 24, by, uw, 40}, u, ic::download, can)) ed_update();
    }
    // the editor: working (with a way out, should a step hang), open on a map, or what went wrong
    const float sy = by + 56;
    if (busy) {
        std::wstring step;
        { std::lock_guard<std::mutex> l(s_ed_mutex); step = s_ed == ED_STARTING ? L"Starting the editor" : s_ed_step; }
        const long long done = s_ed_progress.done, total = s_ed_progress.total;
        float share = -1;
        wchar_t detail[96] = L"";
        if (s_ed == ED_INSTALLING && s_ed_progress.phase == UPH_DOWNLOAD && total > 0) {
            share = (float)std::min(1.0, (double)done / (double)total);
            swprintf(detail, 96, L"  ·  %.1f of %.1f MB", done / 1048576.0, total / 1048576.0);
        } else if (s_ed == ED_PREPARING && s_ed_share >= 0) {
            share = s_ed_share;
            wcscpy(detail, L"  ·  the first time takes a minute");
        }
        const std::wstring st = L"Cancel";   // not while it downloads (its worker has the files)
        const float sw = s_ed == ED_INSTALLING ? 0 : text_width(st, F_LABEL) + 48;
        text(step + detail, {in_card.x, sy, in_card.w - sw - 16, 22}, F_BODY, col::on_surface);
        const Rc bar = {in_card.x, sy + 28, in_card.w - sw - 16, 4};
        fill(bar, col::alpha(col::primary, 0.24f), 2);
        if (share >= 0) fill({bar.x, bar.y, std::max(4.0f, bar.w * anim(ID_ED_BAR, share, 12)), bar.h}, col::primary, 2);
        else {
            const float t = (float)(plat::ticks_ms() % 1400) / 1400.0f;
            fill({bar.x + (bar.w - bar.w / 4) * t, bar.y, bar.w / 4, bar.h}, col::primary, 2);
            request_frame();
        }
        if (sw > 0 && button_text(ID_ED_STOP, {in_card.r() - sw, sy - 6, sw, 36}, st)) { ed_stop(); s_ed = ED_IDLE; request_frame(); }
    } else if (s_ed == ED_RUNNING) {
        const std::wstring op = L"Open in browser", st = L"Stop";
        const float opw = text_width(op, F_LABEL) + 48, sw = text_width(st, F_LABEL) + 48;
        text(L"Open: " + s_ed_map_name + L"  ·  127.0.0.1:" + std::to_wstring(s_ed_port), {in_card.x, sy, in_card.w - opw - sw - 32, 22}, F_BODY, col::on_surface);
        if (button_text(ID_ED_OPEN, {in_card.r() - opw - sw - 8, sy - 6, opw, 36}, op)) { s_ed_open.clear(); ed_open_browser(); }
        if (button_text(ID_ED_STOP, {in_card.r() - sw, sy - 6, sw, 36}, st)) { ed_stop(); request_frame(); }
    } else if (s_ed == ED_FAILED) {
        text(L"It didn't work: " + s_ed_err, {in_card.x, sy, in_card.w, 40}, F_BODY_SMALL, col::error, A_LEFT, true);
    } else if (!ver.empty()) {
        text(L"Level editor " + ver + (newer ? L"  ·  version " + latest + L" is out" : L""), {in_card.x, sy, in_card.w, 22}, F_BODY_SMALL, col::on_surface_variant);
    }
    // your maps: Edit opens one (the one open before closes)
    const float ty = card.b() + 28;
    text(L"Your custom maps", {x, ty, w, 24}, F_TITLE, col::on_surface);
    const Rc view = {x, ty + 36, w, H - kFooterH - ty - 36 - 16};
    std::vector<const MapRow*> rows;
    for (const MapRow& m : s_maps) if (m.ok) rows.push_back(&m);
    if (rows.empty()) {
        text(L"None yet. A new map shows here, in Maps and in BATTLE SELECT as soon as it's made.",
             {x, view.y, w, 48}, F_BODY, col::on_surface_variant, A_LEFT, true);
        return;
    }
    const float row_h = 64, total = row_h * (float)rows.size();
    if (hovered(view)) s_ed_scroll -= in.wheel * 60;
    s_ed_scroll = std::clamp(s_ed_scroll, 0.0f, std::max(0.0f, total - view.h));
    push_clip(view);
    for (size_t i = 0; i < rows.size(); i++) {
        const MapRow& m = *rows[i];
        const Rc r = {x, view.y + row_h * (float)i - s_ed_scroll, w, row_h - 8};
        if (r.b() < view.y || r.y > view.b()) continue;
        fill(r, col::surface_container, 12);
        const bool open = s_ed == ED_RUNNING && m.name == s_ed_map_name;
        const std::wstring e = open ? L"Open" : L"Edit";
        const float ew = text_width(e, F_LABEL) + 18 + 8 + 48;
        text(m.name + (m.author.empty() ? L"" : L"  ·  " + m.author), {r.x + 20, r.y + 6, r.w - ew - 56, 24}, F_TITLE, col::on_surface);
        text(L"Made from " + m.made_from, {r.x + 20, r.y + 30, r.w - ew - 56, 20}, F_BODY_SMALL, col::on_surface_variant);
        if (button_tonal(ID_ED_ROW + (int)i, {r.r() - ew - 12, r.y + (r.h - 40) / 2, ew, 40}, e, open ? ic::play : ic::edit, !s_game && !busy)) {
            if (open) { s_ed_open.clear(); ed_open_browser(); }
            else ed_edit_map(m);
            request_frame();
            break;
        }
    }
    pop_clip();
}

static void page_maps() {
    using namespace ui;
    page_header(L"Maps", L"Custom levels (.tbmap), after the game's maps in BATTLE SELECT. Play: one against the computer.");
    const float x = content_x(), w = content_w();
    float bx = x;
    const std::wstring add = L"Add from file", folder = L"Open folder";
    const float aw = text_width(add, F_LABEL) + 18 + 8 + 48, fw = text_width(folder, F_LABEL) + 18 + 8 + 48;
    if (button_filled(ID_MAPS_ADD, {bx, 120, aw, 40}, add, ic::download)) plat::choose_map();
    bx += aw + 12;
    if (button_outlined(ID_MAPS_FOLDER, {bx, 120, fw, 40}, folder, ic::folder)) {
        plat::make_dirs(maps_dir());
        plat::open_folder(maps_dir());
    }
    const Rc view = {x, 180, w, H - kFooterH - 180 - 16};
    if (s_maps.empty()) {
        text(L"No custom maps yet. Add a .tbmap file, or make one in the level editor (Export .tbmap).",
             {x, view.y + 8, w, 48}, F_BODY, col::on_surface_variant, A_LEFT, true);
        return;
    }
    std::vector<std::string> keys;
    for (const MapRow& m : s_maps) if (m.ok) keys.push_back("custom_" + plat::to_utf8(m.id));
    pics_tick(keys);
    const float row_h = 96;
    const float total = row_h * (float)s_maps.size();
    if (hovered(view)) s_maps_scroll -= in.wheel * 60;
    s_maps_scroll = std::clamp(s_maps_scroll, 0.0f, std::max(0.0f, total - view.h));
    push_clip(view);
    for (size_t i = 0; i < s_maps.size(); i++) {
        const MapRow& m = s_maps[i];
        const Rc r = {x, view.y + row_h * (float)i - s_maps_scroll, w, row_h - 8};
        if (r.y + r.h < view.y || r.y > view.y + view.h) continue;
        fill(r, col::surface_container, 12);
        const std::wstring title = m.name + (m.version.empty() ? L"" : L"  " + m.version) +
                                   (m.author.empty() ? L"" : L"  \u00B7  " + m.author);
        const std::wstring detail = m.ok ? L"In place of " + m.base + L"  \u00B7  " + m.modes + L"  \u00B7  level " + kb(m.level) +
                                               (m.pictures ? L"  \u00B7  " + std::to_wstring(m.pictures) + L" texture pictures" : L"")
                                         : L"Left out by the game: " + m.err;
        const bool confirm = s_maps_confirm == (int)i;
        const std::wstring rm = confirm ? L"Remove for good" : L"Remove";
        const float rw = text_width(rm, F_LABEL) + 48, pw = m.ok ? 104 : 0, ew = m.ok ? 96 : 0;
        // its pictures: its cover with its map from above in a corner, or the one it has
        const std::string id = plat::to_utf8(m.id);
        float tx = r.x + 20;
        const float ph = r.h - 20;
        if (m.ok && map_pictures({r.x + 12, r.y + 10, ph * 4 / 3, ph}, "cover_custom_" + id, "custom_" + id, 8)) tx = r.x + 12 + ph * 4 / 3 + 18;
        const float tw = r.w - rw - pw - ew - 68 - (tx - r.x - 20);
        text(title, {tx, r.y + 22, tw, 24}, F_TITLE, col::on_surface);
        text(detail, {tx, r.y + 48, tw, 20}, F_BODY_SMALL, m.ok ? col::on_surface_variant : col::error);
        const Rc b = {r.x + r.w - rw - 16, r.y + (r.h - 40) / 2, rw, 40};
        if (m.ok && button_text(ID_MAPS_ROW + 4 * (int)i + 3, {b.x - pw - ew - 16, b.y, ew, 40}, L"Edit", ic::edit, !s_game)) {
            s_page = 5; // in the level editor (the Level editor page shows how far)
            ed_edit_map(m);
            request_frame();
            break;
        }
        if (m.ok && button_tonal(ID_MAPS_ROW + 4 * (int)i + 2, {b.x - pw - 8, b.y, pw, 40}, L"Play", ic::play, !s_game)) {
            s_solo_want = plat::to_utf8(m.id); // the solo room, on this level
            solo_go();
            break;
        }
        if (confirm ? button_tonal(ID_MAPS_ROW + 4 * (int)i + 1, b, rm) : button_text(ID_MAPS_ROW + 4 * (int)i, b, rm)) {
            if (!confirm) s_maps_confirm = (int)i;
            else {
                const std::wstring name = m.name;
                const bool gone = remove_file(maps_dir() + m.file);
                maps_scan();
                snack(gone ? L"Removed " + name : L"Couldn't remove " + name);
            }
            request_frame();
            break;
        }
    }
    pop_clip();
}

static void page_notes() {
    using namespace ui;
    page_header(L"Patch notes", L"Everything new or fixed in this port, newest first.");
    notes_list(s_notes, {content_x(), 132, content_w(), H - kFooterH - 132 - 8}, s_notes_scroll, ID_NAV + 30);
}

// ---------------------------------------------------------------- the update pop-up
// The check at start found a newer release: its version, its notes from GitHub (plain text: release_notes) and
// Update now / Later / Skip this version, over the window, which takes no input until it closes (but for the
// title bar's minimize and close). Keyboard: Tab and the arrows move the focus, Enter or Space choose, Up / Down /
// Page Up / Page Down scroll the notes, Esc is Later. A controller the same: d-pad, A / Cross, B / Circle.
// Update now hands over to the side bar's card, which shows the download; Later asks again the next time the
// launcher opens; Skip this version keeps its tag in the ini (update_skip): no pop-up until a newer one.
enum { DLG_SKIP, DLG_LATER, DLG_UPDATE }; // the buttons, left to right
static bool s_dlg;                  // open
static bool s_dlg_keys;             // the keyboard or a controller was used: the focus ring shows
static int s_dlg_focus = DLG_UPDATE;
static float s_dlg_scroll, s_dlg_page = 160; // the notes' offset, and a page of them (their height less a line)
static Uint64 s_dlg_since;          // when it opened: a key or click in its first half second is not taken (a
                                    // press meant for the window behind, Enter to play)
static std::vector<NoteLine> s_dlg_notes;
static std::vector<SDL_Gamepad*> s_dlg_pads;
static int s_dlg_pad_ids = -1;      // how many controllers were there at the last look
static Uint32 s_dlg_held;           // their buttons held then (a press is a button that was not)
static int s_dlg_test = -1;         // test harness (TB_UPDATE_POPUP, a test server only): the button it presses

static void update_dialog_open() {
    update_log(L"popup: shown for %ls", s_update_raw_tag.c_str());
    s_dlg = true;
    s_dlg_keys = false;
    s_dlg_focus = DLG_UPDATE;
    s_dlg_scroll = 0;
    s_dlg_since = SDL_GetTicks();
    s_dlg_notes.clear();
    parse_notes(s_update_notes, s_dlg_notes, false);
    // a first heading that only names the version ("## 0.4.0 - 2026-12-01") says what the pop-up already does;
    // the CHANGELOG's version headings stay when there are several (0.8.1 and 0.9.0 for a player on 0.8.0)
    int versions = 0;
    for (const NoteLine& n : s_dlg_notes) versions += n.kind == 0;
    if (!s_dlg_notes.empty() && (s_dlg_notes[0].kind == 1 || (s_dlg_notes[0].kind == 0 && versions == 1)) &&
        !s_update_tag.empty() &&
        (s_dlg_notes[0].text.rfind(s_update_tag, 0) == 0 || s_dlg_notes[0].text.rfind(L"v" + s_update_tag, 0) == 0))
        s_dlg_notes.erase(s_dlg_notes.begin());
    s_cap_action = -1; // a key slot waiting on the Buttons tab gives way (Esc is the pop-up's)
    ui::close_popup();
    s_dlg_pad_ids = -1;
    plat::set_timer(TIMER_DLG_PAD, 50);
    plat::redraw();
}

static void dlg_close() {
    s_dlg = false;
    plat::kill_timer(TIMER_DLG_PAD);
    for (SDL_Gamepad* g : s_dlg_pads) SDL_CloseGamepad(g);
    s_dlg_pads.clear();
    plat::redraw();
}

static void dlg_choose(int which) {
    if (SDL_GetTicks() - s_dlg_since < 500) return;
    update_log(L"popup: %ls %ls", which == DLG_UPDATE ? L"update" : which == DLG_SKIP ? L"skip" : L"later", s_update_raw_tag.c_str());
    dlg_close();
    if (which == DLG_UPDATE) install_update(); // the side bar's card shows the download
    else if (which == DLG_SKIP) {
        g_settings.update_skip = plat::to_utf8(s_update_raw_tag); // valid_tag: plain ASCII, no line break
        save();
        snack(L"Skipped version " + s_update_tag + L". The side bar still has it if you change your mind.");
    }
}

// test harness: TB_UPDATE_POPUP's button, pressed once on the pop-up's timer as soon as it takes input
static void dlg_test() {
    if (!s_dlg || s_dlg_test < 0 || SDL_GetTicks() - s_dlg_since < 500) return;
    const int which = s_dlg_test;
    s_dlg_test = -1;
    update_log(L"popup: pressed by TB_UPDATE_POPUP");
    dlg_choose(which);
}

static bool hud_key_nav(int key);

bool app_key_nav(int key) {
    if (hud_key_nav(key)) return true;
    if (!s_dlg) return false;
    s_dlg_keys = true;
    if (key == NK_NEXT) s_dlg_focus = (s_dlg_focus + 1) % 3; // the focus stays in the pop-up
    else if (key == NK_PREV) s_dlg_focus = (s_dlg_focus + 2) % 3;
    else if (key == NK_LEFT) s_dlg_focus = std::max(s_dlg_focus - 1, (int)DLG_SKIP);
    else if (key == NK_RIGHT) s_dlg_focus = std::min(s_dlg_focus + 1, (int)DLG_UPDATE);
    else if (key == NK_UP || key == NK_DOWN) s_dlg_scroll += key == NK_UP ? -40.0f : 40.0f; // notes_list keeps it in range
    else if (key == NK_PAGE_UP || key == NK_PAGE_DOWN) s_dlg_scroll += key == NK_PAGE_UP ? -s_dlg_page : s_dlg_page;
    else if (key == NK_CHOOSE) dlg_choose(s_dlg_focus);
    else if (key == NK_BACK) dlg_choose(DLG_LATER);
    plat::redraw();
    return true;
}

// TIMER_DLG_PAD while it is open: the controllers' d-pad, A / Cross and B / Circle (the launcher has no other use
// for their buttons, and lets them go while the game runs)
static void dlg_pads() {
    if (!s_dlg || !SDL_WasInit(SDL_INIT_GAMEPAD)) return;
    SDL_UpdateGamepads();
    int n = 0;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&n)) {
        if (n != s_dlg_pad_ids) { // at opening, or one came or went: open them (again)
            for (SDL_Gamepad* g : s_dlg_pads) SDL_CloseGamepad(g);
            s_dlg_pads.clear();
            for (int i = 0; i < n; i++)
                if (SDL_Gamepad* g = SDL_OpenGamepad(ids[i])) s_dlg_pads.push_back(g);
            s_dlg_pad_ids = n;
            s_dlg_held = ~0u; // what is held now is no press
        }
        SDL_free(ids);
    }
    static const SDL_GamepadButton kButtons[] = {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_DPAD_LEFT,
                                                 SDL_GAMEPAD_BUTTON_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_DOWN};
    static const int kKeys[] = {NK_CHOOSE, NK_BACK, NK_LEFT, NK_RIGHT, NK_UP, NK_DOWN};
    Uint32 held = 0;
    for (SDL_Gamepad* g : s_dlg_pads)
        for (int b = 0; b < 6; b++)
            if (SDL_GetGamepadButton(g, kButtons[b])) held |= 1u << b;
    const Uint32 pressed = held & ~s_dlg_held;
    s_dlg_held = held;
    for (int b = 0; b < 6 && s_dlg; b++)
        if (pressed & (1u << b)) app_key_nav(kKeys[b]);
}

static void update_dialog() {
    using namespace ui;
    const float t = anim(ID_DLG, s_dlg ? 1.0f : 0.0f, s_dlg ? 14.0f : 1000.0f); // M3: fades and rises in
    if (!s_dlg) return;
    if (s_update != UPD_AVAILABLE) { dlg_close(); return; }
    const float pad = 24, dw = std::min(560.0f, W - 48), nw = dw - 2 * pad;
    float total = 0;
    for (const NoteLine& n : s_dlg_notes) total += note_h(n, nw - 24);
    const float nh = s_dlg_notes.empty() ? 0 : std::min(total + 16, 240.0f);
    const float dh = pad + 24 + 16 + 30 + 8 + 20 + (nh > 0 ? 16 + nh : 0) + 24 + 40 + pad;
    const Rc d = {std::round((W - dw) / 2), std::round((H - dh) / 2 + (1 - t) * 24), dw, dh};
    fill({0, 0, W, H}, col::alpha(0xFF000000, 0.32f * t)); // the scrim
    modal_drawing(true);
    fill(d, col::surface_high, 28);
    float y = d.y + pad;
    icon(ic::download, {d.x, y, d.w, 24}, col::tertiary, F_ICON_LARGE); // the side bar card's blue
    y += 24 + 16;
    text(L"Update available", {d.x + pad, y, nw, 30}, F_TITLE_LARGE, col::on_surface, A_CENTER);
    y += 30 + 8;
    text(L"v" + s_update_tag + (s_version.empty() ? L"" : L" (you have v" + s_version + L")"), {d.x + pad, y, nw, 20}, F_BODY,
         col::on_surface_variant, A_CENTER);
    y += 20;
    if (nh > 0) {
        y += 16;
        const Rc view = {d.x + pad, y, nw, nh};
        s_dlg_page = std::max(40.0f, nh - 40);
        if (notes_list(s_dlg_notes, view, s_dlg_scroll, ID_DLG_NOTES) > 0) { // it scrolls: dividers mark its edges
            line(view.x, view.y, view.r(), view.y, col::outline_variant);
            line(view.x, view.b(), view.r(), view.b(), col::outline_variant);
        }
        y += nh;
    }
    y += 24;
    const std::wstring skip = L"Skip this version", later = L"Later", update = L"Update now";
    const Rc ru = {d.r() - pad - (text_width(update, F_LABEL) + 18 + 8 + 48), y, text_width(update, F_LABEL) + 18 + 8 + 48, 40};
    const Rc rl = {ru.x - 8 - (text_width(later, F_LABEL) + 24), y, text_width(later, F_LABEL) + 24, 40};
    const Rc rs = {d.x + pad - 12, y, text_width(skip, F_LABEL) + 24, 40}; // a text button: its label on the edge
    const Rc focus = s_dlg_focus == DLG_SKIP ? rs : s_dlg_focus == DLG_LATER ? rl : ru;
    int chosen = -1;
    if (button_text(ID_DLG_SKIP, rs, skip)) chosen = DLG_SKIP;
    if (button_text(ID_DLG_LATER, rl, later)) chosen = DLG_LATER;
    if (button_filled(ID_DLG_UPDATE, ru, update, ic::download)) chosen = DLG_UPDATE;
    if (s_dlg_keys) stroke(focus.inset(-3, -3), col::secondary, focus.h / 2 + 3, 3); // M3 focus indicator
    modal_drawing(false);
    if (chosen < 0 && in.escape) chosen = DLG_LATER;
    if (chosen >= 0) dlg_choose(chosen);
}

// ---------------------------------------------------------------- the first start's HUD pop-up
// hud_style, hud_scale and font start as the game always looked (original HUD, 100%, its own letters); the first
// time the launcher opens (hud_asked = false in the ini, also for a player who had an older version) it shows the
// modern HUD once and asks. "Use the new HUD" sets hud_style = modern at 75% (Settings, Display: HUD style and HUD
// size change it back); "Keep the original" and Esc leave everything as it is. Either way hud_asked is saved, so it
// asks only once. It waits while the update pop-up is open. The preview is made only of what the port draws itself
// (hud_preview.inc, from tools/hud_preview.py): its pixel art and digits on a plain backdrop, no picture of the game.
#include "hud_preview.inc"
enum { HUD_KEEP, HUD_USE };
static bool s_hud;                  // open
static bool s_hud_keys;             // the keyboard was used: the focus ring shows
static int s_hud_focus = HUD_USE;
static Uint64 s_hud_since;          // as s_dlg_since: a click in its first half second is not taken

static void hud_unpack(const u32* rle, size_t n, int w, int h, std::vector<u32>& out) {
    out.assign((size_t)w * h, 0);
    size_t at = 0;
    for (size_t i = 0; i + 1 < n && at < out.size(); i += 2)
        for (u32 k = 0; k < rle[i] && at < out.size(); k++) out[at++] = rle[i + 1];
}

// the preview: a 16:9 backdrop (grass in two shades) with the pieces where hud_modern_overlays puts them, at 2x
static const ui::Picture& hud_preview() {
    static ui::Picture p;
    if (!p.rgba.empty()) return p;
    const int W = 480, H = 270, K = 2, margin = 12;
    std::vector<u32> left, top;
    hud_unpack(k_hud_left, sizeof k_hud_left / sizeof *k_hud_left, k_hud_left_w, k_hud_left_h, left);
    hud_unpack(k_hud_top, sizeof k_hud_top / sizeof *k_hud_top, k_hud_top_w, k_hud_top_h, top);
    std::vector<u32> px((size_t)W * H);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            const bool tile = ((x / 24) + (y / 24)) & 1; // a field of grass tiles, darker towards the edges
            const float dx = (x - W / 2.0f) / W, dy = (y - H / 2.0f) / H, v = 1.0f - 0.9f * (dx * dx + dy * dy);
            const int r = (int)((tile ? 58 : 50) * v), g = (int)((tile ? 112 : 100) * v), b = (int)((tile ? 52 : 46) * v);
            px[(size_t)y * W + x] = 0xFF000000u | (u32)b << 16 | (u32)g << 8 | (u32)r;
        }
    auto put = [&](const std::vector<u32>& s, int sw, int sh, int x0, int y0) {
        for (int y = 0; y < sh; y++)
            for (int x = 0; x < sw; x++) {
                const u32 c = s[(size_t)y * sw + x], a = c >> 24;
                if (!a || x0 + x < 0 || y0 + y < 0 || x0 + x >= W || y0 + y >= H) continue;
                u32& o = px[(size_t)(y0 + y) * W + x0 + x];
                u32 m = 0xFF000000u;
                for (int k = 0; k < 24; k += 8) m |= (((c >> k) & 255) * a + ((o >> k) & 255) * (255 - a)) / 255 << k;
                o = m;
            }
    };
    put(left, k_hud_left_w, k_hud_left_h, margin - 4, H - margin - k_hud_left_h + 3);
    put(top, k_hud_top_w, k_hud_top_h, (W - k_hud_top_w) / 2, margin - 2);
    p.w = W * K;
    p.h = H * K;
    p.rgba.resize((size_t)p.w * p.h);
    for (int y = 0; y < p.h; y++)
        for (int x = 0; x < p.w; x++) p.rgba[(size_t)y * p.w + x] = px[(size_t)(y / K) * W + x / K];
    return p;
}

static void hud_dialog_open() {
    s_hud = true;
    s_hud_keys = false;
    s_hud_focus = HUD_USE;
    s_hud_since = SDL_GetTicks();
    s_cap_action = -1;
    ui::close_popup();
    plat::redraw();
}

static void hud_choose(int which) {
    if (SDL_GetTicks() - s_hud_since < 500) return;
    s_hud = false;
    g_settings.hud_asked = true;
    if (which == HUD_USE) {
        g_settings.hud_style = 1;
        g_settings.hud_scale = 75;
    }
    save();
    if (which == HUD_USE) snack(L"The new HUD is on. Settings, Display: HUD style and HUD size change it.");
    plat::redraw();
}

static bool hud_key_nav(int key) {
    if (!s_hud || s_dlg) return false;
    s_hud_keys = true;
    if (key == NK_NEXT || key == NK_PREV) s_hud_focus = 1 - s_hud_focus;
    else if (key == NK_LEFT) s_hud_focus = HUD_KEEP;
    else if (key == NK_RIGHT) s_hud_focus = HUD_USE;
    else if (key == NK_CHOOSE) hud_choose(s_hud_focus);
    else if (key == NK_BACK) hud_choose(HUD_KEEP);
    plat::redraw();
    return true;
}

static void hud_dialog() {
    using namespace ui;
    const bool open = s_hud && !s_dlg;
    const float t = anim(ID_HUD, open ? 1.0f : 0.0f, open ? 14.0f : 1000.0f);
    if (!open) return;
    const float pad = 24, dw = std::min(560.0f, W - 48), nw = dw - 2 * pad, ph = std::round(nw * 9 / 16);
    const std::wstring body = L"Health, ammo and the timer redrawn as crisp pixel art that stays sharp on today's screens, "
                              L"health above ammo in the bottom-left corner, a bit smaller (75%). You can switch back "
                              L"any time in Settings, Display.";
    const float bh = text_height(body, F_BODY, nw);
    const float dh = pad + 30 + 16 + ph + 16 + bh + 24 + 40 + pad;
    const Rc d = {std::round((W - dw) / 2), std::round((H - dh) / 2 + (1 - t) * 24), dw, dh};
    fill({0, 0, W, H}, col::alpha(0xFF000000, 0.32f * t));
    modal_drawing(true);
    fill(d, col::surface_high, 28);
    float y = d.y + pad;
    text(L"Try the new HUD?", {d.x + pad, y, nw, 30}, F_TITLE_LARGE, col::on_surface, A_CENTER);
    y += 30 + 16;
    image(hud_preview(), {d.x + pad, y, nw, ph}, 12);
    y += ph + 16;
    text(body, {d.x + pad, y, nw, bh}, F_BODY, col::on_surface_variant, A_LEFT, true);
    y += bh + 24;
    const std::wstring keep = L"Keep the original", use = L"Use the new HUD";
    const Rc ru = {d.r() - pad - (text_width(use, F_LABEL) + 48), y, text_width(use, F_LABEL) + 48, 40};
    const Rc rk = {ru.x - 8 - (text_width(keep, F_LABEL) + 24), y, text_width(keep, F_LABEL) + 24, 40};
    int chosen = -1;
    if (button_text(ID_HUD_KEEP, rk, keep)) chosen = HUD_KEEP;
    if (button_filled(ID_HUD_USE, ru, use)) chosen = HUD_USE;
    if (s_hud_keys) {
        const Rc focus = s_hud_focus == HUD_KEEP ? rk : ru;
        stroke(focus.inset(-3, -3), col::secondary, focus.h / 2 + 3, 3);
    }
    modal_drawing(false);
    if (chosen < 0 && in.escape) chosen = HUD_KEEP;
    if (chosen >= 0) hud_choose(chosen);
}

static void draw() {
    if (!ui::begin_frame()) return;
    pics_tick({});   // the maps' pictures, made once a launcher run
    ui::set_modal(s_dlg || s_picker || s_hud);
    if (s_page != 1 || s_tab != 4) s_cap_action = -1; // the Buttons tab was left while a key slot waited
    nav();
    if (s_page == 0) page_play();
    else if (s_page == 1) page_settings();
    else if (s_page == 3) page_online();
    else if (s_page == 4) page_maps();
    else if (s_page == 5) page_editor();
    else page_notes();
    footer();
    hud_dialog();
    ui::modal_drawing(true);
    picker_draw();
    ui::modal_drawing(false);
    update_dialog();
    ui::modal_drawing(true); // the title bar's minimize and close work under the pop-up too
    title_bar();
    ui::modal_drawing(false);
    ui::popups();
    snackbar();
    ui::end_frame();
}

// ---------------------------------------------------------------- test harness snapshots
// TB_LAUNCHER_SHOTS=<dir>: render every page/tab (and an open menu) to PNGs, then exit
void app_shots(const std::wstring& dir) { // dir ends in the separator
    s_shooting = true;
    s_pics_state = 2; // the pictures earlier runs made
    pics_tick({});
    ui::W = kWinW;
    ui::H = kWinH;
    struct S { int page, tab; const wchar_t* name; } list[] = {
        {0, 0, L"play"}, {1, 0, L"settings_graphics"}, {1, 1, L"settings_display"}, {1, 2, L"settings_game"}, {1, 3, L"settings_controls"}, {1, 4, L"settings_buttons"},
        {2, 0, L"patch_notes"}, {3, 0, L"online"}, {4, 0, L"maps"}, {5, 0, L"editor"}};
    for (auto& s : list) {
        s_page = s.page;
        s_tab = s.tab;
        if (s.page == 4 || s.page == 5) maps_scan();
        ui::snapshot(dir + L"launcher_" + s.name + L".png", draw, 2);
    }
    { // the ONLINE page's waiting room, as a game in the background would send it
        s_page = 3;
        s_room = true;
        s_rv = RoomView();
        s_rv.heard = true;
        s_rv.stage = 4;
        s_rv.host = true;
        s_rv.can_start = true;
        s_rv.code = "XNBH7";
        s_rv.count = 3;
        s_rv.slots = 6;
        s_rv.slot[0] = 3; s_rv.slot[1] = 3; s_rv.slot[2] = 1;
        s_rv.ping[1] = 34; s_rv.ping[2] = 81;
        ui::snapshot(dir + L"launcher_online_room.png", draw, 2);
        s_room = false;
        s_rv = RoomView();
    }
    { // players the server says this game can't meet (OTHERS): the list's note, then alone in a Quick Match
        const int update = s_update;
        const std::wstring tag = s_update_tag;
        s_update_tag = L"0.13.0";
        OnlineList l;
        l.state = ONL_OK;
        struct N { const wchar_t* name; int build, disc, both, upd; } notes[] = {
            {L"version", 2, 0, 0, UPD_IDLE}, {L"version_newer", 1, 0, 0, UPD_AVAILABLE},
            {L"version_older", 3, 0, 0, UPD_LATEST},
            {L"disc", 0, 1, 0, UPD_IDLE}, {L"region", 0, 0, 2, UPD_IDLE}, {L"region_newer", 0, 0, 2, UPD_AVAILABLE}};
        s_page = 3;
        for (const N& n : notes) {
            l.other_build = n.build;
            l.other_disc = n.disc;
            l.other_both = n.both;
            s_update = n.upd;
            online_list_feed(l);
            s_list_on = true; // the page leaves the fed list alone
            ui::snapshot(dir + L"launcher_online_others_" + n.name + L".png", draw, 2);
        }
        l.total = 1;
        l.rooms.push_back({"KQ7RM", 2});
        l.other_build = 2;
        l.other_disc = l.other_both = 0;
        s_update = UPD_IDLE;
        online_list_feed(l);
        ui::snapshot(dir + L"launcher_online_others_rooms.png", draw, 2);
        s_room = true;
        s_rv = RoomView();
        s_rv.heard = true;
        s_rv.stage = 4;
        s_rv.host = true;
        s_rv.quick = true;
        s_rv.code = "TW4HB";
        s_rv.count = 1;
        s_rv.slots = 6;
        s_rv.slot[0] = 2;
        ui::snapshot(dir + L"launcher_online_quick_others.png", draw, 2);
        l = OnlineList();
        l.state = ONL_OK;
        online_list_feed(l);
        ui::snapshot(dir + L"launcher_online_quick_alone.png", draw, 2);
        online_list_stop();
        s_list_on = false;
        s_room = false;
        s_rv = RoomView();
        s_update = update;
        s_update_tag = tag;
    }
    { // the solo room and the map picker, with the battles as the game sends them
        room_battles_feed("TBMAPS 1 0:0/2,1/2;6:0/4,1/4;8:0/4,1/4;11:0/4,1/4;17:0/4,1/4;21:0/3,1/3;25:0/4,1/4;31:0/4,1/4;"
                          "34:4/2;35:3/4;36:3/4;37:3/4;38:2/4;39:2/4;40:2/4;41:2/4;42:4/2;43:4/2;44:4/2;45:3/4;46:1/6;47:1/6;48:1/4;49:1/4;");
        room_battles_feed("TBTEXT 1 limits=INFINITE|SHORT|MEDIUM|LONG|POINTS toys=WORLD1|WORLD2|WORLD3|WORLD4|WORLD5|WORLD6|WORLD7|"
                          "WORLD8|FLAME|LIGHTNING|GRENADES1|GRENADES2|HEAVY1|HEAVY2|ROCKETS|HOMING|LASERS|BEAMS|MINES|"
                          "DEATH_RAY|SPECIAL|ALL|NONE|BRAWL|SHOTGUNS");
        room_battles_feed("TBPACKS 1 48=Flat_Quarry/test.big-flat-quarry|49=Red_Quarry/test.red-quarry|");
        s_page = 3;
        s_room = true;
        s_rv = RoomView();
        s_rv.heard = true;
        s_rv.stage = 4;
        s_rv.host = true;
        s_rv.can_start = true;
        s_rv.solo = true;
        s_rv.count = 1;
        s_pick.map = 49;
        s_pics_state = 2; // the pictures earlier runs made (no game is run here)
        pics_tick({});
        ui::snapshot(dir + L"launcher_solo.png", draw, 2);
        std::vector<int> all;
        for (int m : {0, 6, 8, 11, 17, 21, 25, 31, 46, 47, 48, 49}) all.push_back(m);
        picker_open(all, &s_pick.map);
        ui::snapshot(dir + L"launcher_map_picker.png", draw, 2);
        s_picker = false;
        s_room = false;
        s_rv = RoomView();
    }
    s_notes_scroll = 400; // the patch notes further down (snapshots step a whole second, so the scroll is there)
    ui::snapshot(dir + L"launcher_patch_notes_scrolled.png", draw, 2);
    s_notes_scroll = 0;
    { // the Play page's other faces: no disc, another game, the game running, one, three and four controllers
        const DiscInfo disc = s_disc;
        const std::vector<std::wstring> pads = s_pads;
        const bool tap = g_settings.multitap;
        s_page = 0;
        s_disc = DiscInfo();
        ui::snapshot(dir + L"launcher_play_nodisc.png", draw, 2);
        s_disc.state = 2;
        s_disc.title = L"Not Team Buddies";
        s_disc.detail = L"Other Game.cue \u00B7 the port needs SLUS-00869 or SCES-02986 or SCES-01923";
        ui::snapshot(dir + L"launcher_play_othergame.png", draw, 2);
        s_disc = disc;
        s_game = true;
        ui::snapshot(dir + L"launcher_play_running.png", draw, 2);
        s_game = false;
        s_pads = {L"Xbox Wireless Controller"};
        ui::snapshot(dir + L"launcher_play_pad1.png", draw, 2);
        s_pads = {L"Xbox Wireless Controller", L"DualSense Wireless Controller", L"8BitDo Pro 2"};
        ui::snapshot(dir + L"launcher_play_pad3.png", draw, 2);
        g_settings.multitap = true;
        s_pads.push_back(L"Nintendo Switch Pro Controller");
        ui::snapshot(dir + L"launcher_play_pad4.png", draw, 2);
        g_settings.multitap = tap;
        s_pads = pads;
    }
    // the update check's answers (no network here: the states are set directly)
    s_page = 0;
    s_update_tag = L"9.9.9";
    s_update_error = L"The release's signature is not valid";
    struct U { int state, phase; const wchar_t* name; } updates[] = {
        {UPD_CHECKING, 0, L"update_checking"}, {UPD_LATEST, 0, L"update_latest"}, {UPD_FAILED, 0, L"update_failed"},
        {UPD_AVAILABLE, 0, L"update_available"}, {UPD_INSTALLING, UPH_DOWNLOAD, L"update_downloading"},
        {UPD_INSTALLING, UPH_CHECK, L"update_installing"}, {UPD_RESTARTING, 0, L"update_restarting"}, {UPD_INSTALL_FAILED, 0, L"update_install_failed"}};
    for (auto& u : updates) {
        s_update = u.state;
        s_progress.phase = u.phase;
        s_progress.done = 4404019;
        s_progress.total = 9856000;
        ui::snapshot(dir + L"launcher_" + u.name + L".png", draw, 12); // the progress bar eases in
    }
    // the pop-up: notes from a sample release (as GitHub's JSON has them), its focus ring, the notes scrolled to
    // the end, none at all
    s_update = UPD_AVAILABLE;
    s_update_raw_tag = L"v9.9.9";
    const std::string release =
        "{\"tag_name\":\"v9.9.9\",\"name\":\"Team Buddies 9.9.9\",\"body\":\"## 9.9.9 - 2026-12-01\\r\\n\\r\\n"
        "### Added\\r\\n- **Four Fords**, a new Death Match map: four islands and two streams, for 2-6 players "
        "online ([how to play](https://example.invalid/fords)).\\r\\n- Custom buttons: any key or controller "
        "button on each `PlayStation` button.\\u200b\\r\\n  The game's prompts show the keys you chose.\\r\\n"
        "- Capture with 5 or 6 players online.<br>\\r\\n\\r\\n### Fixed\\r\\n- Online: the radar map is back, "
        "without the other players' buddies.\\r\\n- The launcher asks when a new version is out.\\r\\n"
        "- A \\\"quoted\\\" note, a backslash \\\\ and \\u00e9t\\u00e9 \\u2014 all as text.\\r\\n\\r\\n---\\r\\n"
        "\\r\\n> Thanks to everyone who tested the online party screens.\\r\\n\"}";
    s_update_notes = plat::from_utf8(upd::release_notes(release, 4096));
    update_dialog_open();
    ui::snapshot(dir + L"launcher_update_dialog.png", draw, 3);
    s_dlg_keys = true;
    s_dlg_focus = DLG_LATER;
    ui::snapshot(dir + L"launcher_update_dialog_focus.png", draw, 3);
    s_dlg_keys = false;
    s_dlg_focus = DLG_UPDATE;
    s_dlg_scroll = 10000;
    ui::snapshot(dir + L"launcher_update_dialog_scrolled.png", draw, 3);
    s_update_notes.clear();
    update_dialog_open();
    ui::snapshot(dir + L"launcher_update_dialog_plain.png", draw, 3);
    // the CHANGELOG at the release's tag: the versions since this one (9.9.7 here), Unreleased left out
    const std::wstring had = s_version;
    s_version = L"9.9.7";
    const std::string changelog =
        "# Changelog\r\n\r\n## Unreleased\r\n\r\n### Added\r\n- Not out yet.\r\n\r\n"
        "## 9.9.9 - 2026-12-01\r\n\r\n### Added\r\n- **Four Fords**, a new Death Match map: four islands and two "
        "streams.\r\n- Custom buttons: any key or controller button on each `PlayStation` button.\r\n\r\n"
        "### Fixed\r\n- Online: the radar map is back, without the other players' buddies.\r\n\r\n"
        "## 9.9.8 - 2026-11-28\r\n\r\n### Fixed\r\n- The launcher asks when a new version is out.\r\n"
        "- Capture with 5 or 6 players online.\r\n\r\n"
        "## 9.9.7 - 2026-11-25\r\n\r\n### Added\r\n- Installed already: not shown.\r\n";
    s_update_notes =
        plat::from_utf8(upd::changelog_notes(changelog, s_version, s_update_raw_tag, upd::kChangelogBytes));
    update_dialog_open();
    ui::snapshot(dir + L"launcher_update_dialog_changelog.png", draw, 3);
    s_version = had;
    dlg_close();
    s_update_raw_tag.clear();
    // the first start's HUD pop-up, and with its focus ring
    s_update = UPD_IDLE;
    hud_dialog_open();
    ui::snapshot(dir + L"launcher_hud_dialog.png", draw, 3);
    s_hud_keys = true;
    ui::snapshot(dir + L"launcher_hud_dialog_focus.png", draw, 3);
    s_hud = false;
    s_update_notes.clear();
    s_update = UPD_IDLE;
    // TB_UPDATE_LIVE: also ask GitHub for real (the same request the launcher makes when it opens)
    if (getenv("TB_UPDATE_LIVE")) {
        update_checked(run_check()); // on this thread: the answer goes straight in
        ui::snapshot(dir + L"launcher_update_live.png", draw, 2);
    }
    // Display set to Fullscreen: the screen's resolutions
    s_page = 1;
    s_tab = 1;
    const int display = g_settings.display;
    g_settings.display = DISPLAY_FULLSCREEN;
    ui::close_popup();
    ui::snapshot(dir + L"launcher_settings_display_fullscreen.png", draw, 2);
    // Resolution set to the screen's (Display still Fullscreen)
    const int scale = g_settings.scale;
    g_settings.scale = SCALE_SCREEN;
    s_tab = 0;
    ui::snapshot(dir + L"launcher_settings_graphics_screen.png", draw, 2);
    // the menus open: press and release on the field, then draw the menu
    static int step, menu_id;
    struct M { int tab, id; const wchar_t* name; bool screen; } menus[] = {
        {0, ID_SCALE, L"menu"}, {0, ID_AA, L"menu_aa"}, {0, ID_FRAMERATE, L"menu_framerate"}, {1, ID_FSRES, L"menu_screen_res"},
        {0, ID_SCALE, L"menu_scale_screen", true}};
    for (auto& m : menus) {
        ui::close_popup();
        g_settings.scale = m.screen ? SCALE_SCREEN : scale;
        s_tab = m.tab;
        step = 0;
        menu_id = m.id;
        ui::snapshot(dir + L"launcher_" + m.name + L".png", [] {
            Rc r = ui::last_rect(menu_id);
            ui::in.mx = r.x + r.w / 2;
            ui::in.my = r.y + r.h / 2;
            ui::in.pressed = step == 1;
            ui::in.down = step == 1;
            ui::in.released = step == 2;
            step++;
            draw();
        }, 4);
    }
    g_settings.scale = scale;
    g_settings.display = display;
    // the Buttons tab: a key slot waiting for its key, then the controller's side with a menu open
    ui::close_popup();
    s_page = 1;
    s_tab = 4;
    s_bind_dev = 0;
    s_cap_action = BA_CIRCLE;
    s_cap_slot = 1;
    ui::snapshot(dir + L"launcher_settings_buttons_wait.png", draw, 2);
    s_cap_action = -1;
    s_bind_dev = 1;
    ui::snapshot(dir + L"launcher_settings_buttons_pad.png", draw, 2);
    step = 0;
    menu_id = ID_BIND + BA_START * 8 + 4;
    ui::snapshot(dir + L"launcher_settings_buttons_pad_menu.png", [] {
        Rc r = ui::last_rect(menu_id);
        ui::in.mx = r.x + r.w / 2;
        ui::in.my = r.y + r.h / 2;
        ui::in.pressed = step == 1;
        ui::in.down = step == 1;
        ui::in.released = step == 2;
        step++;
        draw();
    }, 4);
    ui::close_popup();
    s_bind_dev = 0;
}

// ---------------------------------------------------------------- the platform layer's calls
static std::wstring folder(std::wstring d) {
    while (d.size() > 1 && (d.back() == L'/' || d.back() == L'\\')) d.pop_back();
    return d + plat::kSep;
}

void app_init(const AppStart& st) {
    s_dir = st.dir;
    s_ini = st.ini;
    s_saves_root = st.card_dir.empty() ? s_dir + L"savedata" + plat::kSep : folder(st.card_dir);
    s_saves = s_saves_root + kDefaultCode + plat::kSep;   // check_disc() moves it to the disc's own code
    s_legacy = st.card_dir.empty() ? s_dir + L"memcards" + plat::kSep : folder(st.card_dir);
    s_cleanup_tries = st.updated ? 8 : 0;
    settings_load(s_ini);
    load_notes();
    // test harness: pretend to be another version; install what the check finds, then close
    if (const char* v = getenv("TB_UPDATE_VERSION")) s_version = plat::from_utf8(v);
    s_update_auto = getenv("TB_UPDATE_AUTO") != nullptr;
    // test harness: TB_UPDATE_POPUP=update|later|skip answers the pop-up once; only against a test server
    // (TB_UPDATE_SERVER=http://127.0.0.1:<port>, the update code's rule), so a real check never acts on it
    if (const char* p = getenv("TB_UPDATE_POPUP")) {
        const char* srv = getenv("TB_UPDATE_SERVER");
        const std::string pre = "http://127.0.0.1:";
        const int port = srv && std::string(srv).rfind(pre, 0) == 0 ? atoi(srv + pre.size()) : 0;
        const std::string v = p;
        const int which = v == "update" ? DLG_UPDATE : v == "later" ? DLG_LATER : v == "skip" ? DLG_SKIP : -1;
        if (port > 0 && port <= 65535 && which >= 0) s_dlg_test = which;
        else update_log(L"popup: TB_UPDATE_POPUP ignored (update, later or skip, with TB_UPDATE_SERVER)");
    }
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    refresh_all();
}

void app_start() {
    plat::set_timer(TIMER_POLL, 1500); // controllers and memory cards (and the files an update left)
    // test harness: TB_EDITOR_TEST=new:<map> (the Level editor page's New map on one of the game's maps), empty (Empty map) or a .tbmap
    // (Edit on it)
    if (const char* t = getenv("TB_EDITOR_TEST")) {
        s_ed_test = true;
        s_page = 5;
        const std::string a = t;
        if (a.compare(0, 4, "new:") == 0) ed_new_map(atoi(a.c_str() + 4));
        else if (a == "empty") ed_new_empty();
        else ed_open({"--import", a}, plat::from_utf8(a));
    }
    if (s_cleanup_tries) { // started by the launcher that installed this one
        update_log(L"started after the update: %ls", s_version.c_str());
        snack(L"Updated to version " + s_version + L".");
        cleanup_tick();
    } else {
        update_cleanup(s_dir); // what an interrupted install left
        if (g_settings.check_updates || s_update_auto) check_updates(true);
    }
    if (!g_settings.hud_asked) hud_dialog_open();
}

void app_draw() { draw(); }

void app_timer(int id) {
    if (id == TIMER_DLG_PAD) { dlg_test(); dlg_pads(); return; } // draws only on a press
    if (id == TIMER_POLL) { check_pads(); check_saves(); cleanup_tick(); }
    if (id == TIMER_SNACK) plat::kill_timer(TIMER_SNACK); // the snackbar's time is up: draw it away
    if (id == TIMER_ROOM) { room_tick(); return; }
    if (id == TIMER_PICS) { plat::redraw(); return; } // the map pictures are being made: read them when they are
    if (id == TIMER_EDITOR) { ed_tick(); return; }     // the level editor's next step
#ifdef __linux__
    if (id == TIMER_PREP) { prep_tick(); return; }     // the game being made from the disc
#endif
    plat::redraw();
}

void app_message(int msg, int arg) {
    if (msg == MSG_GAME_EXITED) game_exited(arg);
    else if (msg == MSG_UPDATE_CHECKED) update_checked(arg);
    else if (msg == MSG_UPDATE_INSTALLED) update_installed(arg != 0);
    else if (msg == MSG_ONLINE) plat::redraw();
}

void app_activated() {
    check_disc();
    if (s_page == 4 || s_page == 5) maps_scan(); // back from the level editor: its saves are there
    aicache_scan();
    plat::redraw();
}

void app_key_enter() {
    if (s_dlg) { app_key_nav(NK_CHOOSE); return; } // the update pop-up's focused button
    if (s_page == 3 && s_room) { // the room: Enter says the chat line
        if (s_chat_on && !s_rv.solo) chat_send();
        plat::redraw();
        return;
    }
    if (s_page == 3) { // the ONLINE page: Enter joins the room whose code is typed
        if (!s_room && s_code.size() == 5 && s_disc.state == 1 && !g_settings.match_server.empty()) online_go({"--code", s_code});
        return;
    }
    if (!ui::popup_open() && (s_disc.state == 1 || s_disc.state == 2)) play(); // play() refuses during an update
}

// not while files are being swapped (a second or so). Closing claims the gate, so an install that reaches the
// swap afterwards stops instead of being cut off inside it.
bool app_can_close() {
    int gate = UPG_IDLE;
    return s_progress.gate.compare_exchange_strong(gate, UPG_CLOSING) || gate == UPG_CLOSING;
}

void app_shutdown() {
    ed_stop(); // the editor's server goes with the launcher
#ifdef __linux__
    plat::bg_stop(s_prep_h); // and a game being made: the next start begins it again
#endif
    SDL_Quit();
}
