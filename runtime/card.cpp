// card.cpp - memory cards. The game sees two standard 128 KB cards; on disk every save is its own file:
//   savedata\SLUS-00869\<PS1 file name>.bin          card 1: the save's raw 8 KB blocks
//   savedata\SLUS-00869\card2\<PS1 file name>.bin    card 2
//   ...\backup\<PS1 file name>.bin                   the previous version of a save the game overwrote or deleted
// The card image is assembled from those files at start. Game writes go to the image; once the game has
// stopped writing for half a second (and at exit) the changed saves are written back (temp file + rename), on a
// thread of its own.
// An old memcards\cardN.mcd is split into files once and kept as cardN.mcd.migrated.
#include "psx.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include "files.h"
#include "platform_common.h"

// the save folder is named after the game's code (rec.h game_code(): SLUS-00869 for the USA disc)
static const int FRAME = 128, BLOCK = 8192, CARD_SIZE = 128 * 1024, SYNC_DELAY = 30; // vblanks
// at quit, a card written less than this many vblanks ago may be in the middle of a save (the game writes a save's
// sectors 6-10 vblanks apart, measured): it is not written then
static const int QUIT_QUIET = 20;
static const int QUIT_WAIT_MS = 2000; // the longest a quit waits for a save being written (a stuck disk)

struct Slot {
    std::vector<u8> img;
    std::string dir;              // this card's save folder; empty = memory only (online client)
    std::string legacy;           // an .mcd that could not be split: written through as before
    int dirty = 0;                // vblanks since the last game write, 0 = nothing pending
};
static Slot s_slot[2];
// saves known to be on disk (only these may be moved to backup): the I/O thread's while it runs (card_init stops it)
static std::set<std::string> s_files[2];

static void checksum(u8* f) {
    u8 x = 0;
    for (int i = 0; i < 127; i++) x ^= f[i];
    f[127] = x;
}

static void format(std::vector<u8>& c) {
    c.assign(CARD_SIZE, 0);
    c[0] = 'M'; c[1] = 'C';
    c[127] = 0x0E;
    for (int n = 1; n < 16; n++) {
        u8* f = &c[n * FRAME];
        f[0] = 0xA0;
        f[8] = f[9] = 0xFF;
        checksum(f);
    }
    for (int n = 16; n < 36; n++) {
        u8* f = &c[n * FRAME];
        f[0] = f[1] = f[2] = f[3] = 0xFF;
        f[8] = f[9] = 0xFF;
        checksum(f);
    }
    // write test frame copies the header
    memcpy(&c[63 * FRAME], &c[0], FRAME);
}

// ---------------------------------------------------------------- saves <-> card image
struct Save { std::string name; std::vector<u8> data; };

static u16 rd16(const u8* p) { return (u16)(p[0] | p[1] << 8); }

// the saves in a card image's directory; names whose block chain is damaged go to `bad` (left alone on disk)
static bool parse(const std::vector<u8>& img, std::vector<Save>& out, std::set<std::string>& bad) {
    if (img.size() != CARD_SIZE || img[0] != 'M' || img[1] != 'C') return false;
    for (int i = 1; i < 16; i++) {
        const u8* f = &img[i * FRAME];
        if (f[0] != 0x51) continue; // first block of a save
        std::string name((const char*)f + 0x0A, strnlen((const char*)f + 0x0A, 20));
        if (name.empty()) continue;
        std::vector<int> blocks;
        int b = i;
        bool ok = true;
        u32 seen = 0;
        for (;;) {
            if (b < 1 || b > 15 || (seen & (1u << b))) { ok = false; break; }
            seen |= 1u << b;
            blocks.push_back(b);
            u16 next = rd16(&img[b * FRAME + 8]);
            if (next == 0xFFFF) break;
            b = next + 1;
        }
        if (!ok) { bad.insert(name); continue; }
        Save s;
        s.name = name;
        for (int k : blocks) s.data.insert(s.data.end(), img.begin() + k * BLOCK, img.begin() + (k + 1) * BLOCK);
        out.push_back(std::move(s));
    }
    return true;
}

// lays saves out on a freshly formatted card in the given order; returns how many fitted
static size_t build(std::vector<u8>& img, const std::vector<Save>& saves) {
    format(img);
    int nextb = 1;
    size_t placed = 0;
    for (const Save& s : saves) {
        int n = (int)(s.data.size() / BLOCK);
        if (n < 1 || nextb + n > 16) continue;
        for (int k = 0; k < n; k++) {
            int b = nextb + k;
            u8* f = &img[b * FRAME];
            memset(f, 0, FRAME);
            f[0] = k == 0 ? 0x51 : k == n - 1 ? 0x53 : 0x52; // first, middle, last block
            if (k == 0) {
                u32 size = (u32)s.data.size();
                memcpy(f + 4, &size, 4);
                memcpy(f + 0x0A, s.name.data(), std::min<size_t>(s.name.size(), 20));
            }
            u16 next = k == n - 1 ? 0xFFFF : (u16)b; // the next block, numbered from 0
            f[8] = (u8)next;
            f[9] = (u8)(next >> 8);
            checksum(f);
            memcpy(&img[b * BLOCK], &s.data[k * BLOCK], BLOCK);
        }
        nextb += n;
        placed++;
    }
    return placed;
}

// ---------------------------------------------------------------- files
// PS1 file names are ASCII; characters Windows does not allow in names are written as %XX
static std::string encode(const std::string& n) {
    std::string o;
    for (size_t i = 0; i < n.size(); i++) {
        unsigned char c = (unsigned char)n[i];
        bool tail = i + 1 == n.size() && (c == '.' || c == ' ');
        if (c < 0x20 || c >= 0x7F || strchr("<>:\"/\\|?*%", c) || tail) {
            char h[4];
            snprintf(h, sizeof h, "%%%02X", c);
            o += h;
        } else o += (char)c;
    }
    return o;
}

static std::string decode(const std::string& n) {
    std::string o;
    for (size_t i = 0; i < n.size(); i++) {
        if (n[i] == '%' && i + 2 < n.size() && isxdigit((unsigned char)n[i + 1]) && isxdigit((unsigned char)n[i + 2])) {
            o += (char)strtol(n.substr(i + 1, 2).c_str(), nullptr, 16);
            i += 2;
        } else o += n[i];
    }
    return o;
}

static bool read_file(const std::string& p, std::vector<u8>& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

static bool write_atomic(const std::string& p, const std::vector<u8>& data) {
    std::string tmp = p + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f.write((const char*)data.data(), data.size());
        f.flush();
        if (!f) { f.close(); file_delete(tmp); return false; }
    }
    return file_move(tmp, p, MOVE_DURABLE);
}

static bool to_backup(const std::string& dir, const std::string& file) {
    make_dirs(dir + PATH_SEP "backup");
    return file_move(dir + PATH_SEP + file, dir + PATH_SEP "backup" PATH_SEP + file, MOVE_ANY_VOLUME);
}

// what a write-back has to say: handed to the game's thread (the log is written from there only)
struct Out {
    std::vector<std::pair<bool, std::string>> lines; // true: logged once per run
    bool failed = false;                              // the "could not save" notice is due
    void line(bool once, const std::string& s) { lines.emplace_back(once, s); }
};

// a save that could not be written (a locked file, a full disk): in the log and on screen
static void save_failed(Out& out, int s, const char* what, const std::string& path) {
    out.line(false, "card " + std::to_string(s + 1) + ": " + what + " " + path + "\n");
    out.failed = true;
}

// a whole save as the game writes it: 1 to 15 blocks, the first starting with the title frame ("SC")
static bool save_ok(const std::vector<u8>& d) {
    return !d.empty() && d.size() % BLOCK == 0 && d.size() <= 15u * BLOCK && d[0] == 'S' && d[1] == 'C';
}

// card image -> files: changed saves rewritten, saves the game deleted moved to backup (on the I/O thread)
struct Job { int slot; std::vector<u8> img; std::string dir; };
static void write_back(const Job& j, Out& out) {
    const int s = j.slot;
    const std::string& dir = j.dir;
    const std::string card = "card " + std::to_string(s + 1) + ": ";
    std::set<std::string>& files = s_files[s];
    std::vector<Save> saves;
    std::set<std::string> bad;
    if (!parse(j.img, saves, bad)) { out.line(true, card + "directory unreadable, saves not written\n"); return; }
    make_dirs(dir);
    std::set<std::string> now;
    for (const Save& v : saves) {
        std::string file = encode(v.name) + ".bin", path = dir + PATH_SEP + file;
        now.insert(v.name);
        std::vector<u8> old;
        bool had = read_file(path, old);
        if (had && old == v.data) continue;
        if (had) {
            // keep the previous version: new data goes to a temp file first, then the swap. A failed swap brings
            // the old file back (the new one stays in <file>.new); a crash in between leaves <file>.new too, and
            // the next start finishes the swap (load).
            std::string tmp = path + ".new";
            if (!write_atomic(tmp, v.data)) { save_failed(out, s, "cannot write", path); continue; }
            const bool kept = to_backup(dir, file);
            if (!file_move(tmp, path, MOVE_DURABLE)) {
                if (kept) file_move(dir + PATH_SEP "backup" PATH_SEP + file, path, MOVE_ANY_VOLUME | MOVE_DURABLE);
                save_failed(out, s, "cannot replace", path);
                continue;
            }
        } else if (!write_atomic(path, v.data)) {
            save_failed(out, s, "cannot write", path);
            continue;
        } else {
            file_delete(path + ".new"); // an older version a failed swap left: not to be finished at the next start
        }
        out.line(false, card + "saved " + v.name + " (" + std::to_string(v.data.size() / BLOCK) + " blocks)\n");
    }
    for (const std::string& n : files)
        if (!now.count(n) && !bad.count(n)) {
            to_backup(dir, encode(n) + ".bin");
            file_delete(dir + PATH_SEP + encode(n) + ".bin.new");
            out.line(false, card + n + " deleted by the game (moved to backup)\n");
        }
    now.insert(bad.begin(), bad.end());
    files = now;
}

// files -> card image (sorted by name, so the layout is the same every run)
static void load(int s) {
    Slot& sl = s_slot[s];
    // a save whose swap was interrupted (a crash, a power cut, a failed rename): <file>.new is its new version,
    // complete (written through a temp file of its own), so the swap is finished now
    for (const std::string& n : list_files(sl.dir, ".new")) {
        if (n.size() <= 8 || n.compare(n.size() - 8, 8, ".bin.new") != 0) continue;
        const std::string file = n.substr(0, n.size() - 4), path = sl.dir + PATH_SEP + file;
        if (file_exists(path)) to_backup(sl.dir, file);
        if (file_move(path + ".new", path, MOVE_DURABLE)) plog("card %d: finished saving %s\n", s + 1, file.c_str());
    }
    std::vector<Save> saves;
    for (const std::string& file : list_files(sl.dir, ".bin")) {
        std::string name = decode(file.substr(0, file.size() - 4));
        Save v;
        v.name = name;
        if (name.empty() || name.size() > 20 || !read_file(sl.dir + PATH_SEP + file, v.data)) continue;
        std::vector<u8> prev; // damaged (a power cut can leave a file of zeros): its previous version, if whole
        if (!save_ok(v.data) && read_file(sl.dir + PATH_SEP "backup" PATH_SEP + file, prev) && save_ok(prev)) {
            plog("card %d: %s is damaged, its previous version (backup) is used\n", s + 1, file.c_str());
            v.data = std::move(prev);
        }
        if (v.data.empty() || v.data.size() % BLOCK || v.data.size() > 15u * BLOCK) {
            plog("card %d: %s is not a save (size %u), ignored\n", s + 1, file.c_str(), (unsigned)v.data.size());
            continue;
        }
        saves.push_back(std::move(v));
    }
    std::sort(saves.begin(), saves.end(), [](const Save& a, const Save& b) { return a.name < b.name; });
    size_t placed = build(sl.img, saves);
    s_files[s].clear();
    // only saves that made it onto the card can be treated as deleted later
    std::vector<Save> on;
    std::set<std::string> bad;
    parse(sl.img, on, bad);
    for (const Save& v : on) s_files[s].insert(v.name);
    if (placed < saves.size()) plog("card %d: %d saves did not fit on the 15-block card and stay on disk only\n", s + 1, (int)(saves.size() - placed));
}

// old cardN.mcd -> one file per save (this game's into the card folder, other games' into savedata\<code>)
static bool migrate(int s, const std::string& root, const std::string& mcd) {
    std::vector<u8> img;
    if (!read_file(mcd, img) || img.size() != CARD_SIZE) return false;
    std::vector<Save> saves;
    std::set<std::string> bad;
    if (!parse(img, saves, bad)) return false;
    for (const Save& v : saves) {
        std::string code = v.name.size() >= 12 ? v.name.substr(2, 10) : "unknown";
        std::string dir = root + PATH_SEP + encode(code) + (s ? PATH_SEP "card2" : "");
        make_dirs(dir);
        std::string path = dir + PATH_SEP + encode(v.name) + ".bin";
        if (path_exists(path)) continue; // never overwrite a save already split out
        if (!write_atomic(path, v.data)) return false;
    }
    file_move(mcd, mcd + ".migrated");
    plog("card %d: %s split into %d save files under %s\n", s + 1, mcd.c_str(), (int)saves.size(), root.c_str());
    return true;
}

// ---------------------------------------------------------------- the I/O thread
// A save written to disk (temp file, fsync, rename, backup) takes 30-150 ms on a slow disk or SD card: that is done on
// a thread of its own, so the game never waits for it. Jobs run one after another, in the order given; a job not
// started yet is replaced by a newer image of the same card (each job writes a whole card: the files end up the same).
// card_flush waits for all of them. Their log lines and the notice are handed back to the game's thread.
struct Io {
    std::mutex m;
    std::condition_variable cv;
    std::deque<Job> q;
    Out out;                       // not yet handed back
    std::atomic<bool> news{false}; // out has something
    bool stop = false, done = true; // done: io_main has returned
    std::condition_variable ended;  // done set
    std::thread t;                  // touched by the game's thread only
};
static Io* const s_io = new Io; // never destroyed (plat_exit ends the program without static destructors)

static void io_publish() { // game thread
    Out o;
    {
        std::lock_guard<std::mutex> lk(s_io->m);
        std::swap(o, s_io->out);
        s_io->news.store(false, std::memory_order_relaxed);
    }
    for (const auto& l : o.lines) {
        if (l.first) log_once("card-unreadable", "%s", l.second.c_str());
        else plog("%s", l.second.c_str());
    }
    if (o.failed) notice_show("Could not save to the memory card.\nThe log says which file.", 8);
}

static void io_hand_back(const Out& o) { // with s_io->m held
    s_io->out.lines.insert(s_io->out.lines.end(), o.lines.begin(), o.lines.end());
    s_io->out.failed |= o.failed;
    if (!o.lines.empty() || o.failed) s_io->news.store(true, std::memory_order_release);
}

static void io_main() {
    std::unique_lock<std::mutex> lk(s_io->m);
    for (;;) {
        s_io->cv.wait(lk, [] { return s_io->stop || !s_io->q.empty(); });
        if (s_io->q.empty()) { // stopped, nothing left
            s_io->done = true;
            s_io->ended.notify_all();
            return;
        }
        Job j = std::move(s_io->q.front());
        s_io->q.pop_front();
        lk.unlock();
        Out o;
        write_back(j, o);
        lk.lock();
        io_hand_back(o);
    }
}

static void io_submit(Job&& j) { // game thread
    std::unique_lock<std::mutex> lk(s_io->m);
    for (Job& w : s_io->q)
        if (w.slot == j.slot) { w = std::move(j); return; } // that card still waiting: its newer image instead
    s_io->q.push_back(std::move(j));
    if (!s_io->t.joinable()) { // not running: the queue held nothing before this job
        s_io->stop = false;
        s_io->done = false;
        try {
            s_io->t = std::thread(io_main);
        } catch (const std::exception&) { // no thread to be had: written here, as before
            s_io->done = true;
            Job k = std::move(s_io->q.back());
            s_io->q.pop_back();
            lk.unlock();
            Out o;
            write_back(k, o);
            lk.lock();
            io_hand_back(o);
            return;
        }
    }
    s_io->cv.notify_one();
}

// game thread: every job done and the thread ended (the next job starts it again). wait_ms >= 0 (quit only: the
// program ends right after): at most that long; a write still running then is left to finish on its own or to be
// cut off by the exit (temp file + rename: the files on disk stay whole)
static void io_finish(int wait_ms = -1) {
    if (s_io->t.joinable()) {
        std::unique_lock<std::mutex> lk(s_io->m);
        s_io->stop = true;
        s_io->cv.notify_one();
        bool ended = true;
        if (wait_ms < 0) s_io->ended.wait(lk, [] { return s_io->done; });
        else ended = s_io->ended.wait_for(lk, std::chrono::milliseconds(wait_ms), [] { return s_io->done; });
        lk.unlock();
        if (ended) {
            s_io->t.join();
        } else {
            s_io->t.detach();
            plog("card: a save was still being written after %d ms: not waited for any longer (the files on disk "
                 "stay whole)\n", wait_ms);
        }
    }
    io_publish();
}

// the game stopped writing: the card as it is now goes to the I/O thread
static void sync(int s) {
    Slot& sl = s_slot[s];
    sl.dirty = 0;
    if (sl.dir.empty()) return;
    io_submit(Job{s, sl.img, sl.dir});
}

void card_init(const std::string& root, const std::string& legacy_dir) {
    io_finish(); // a write-back still running ends first: the cards are read again
    for (int s = 0; s < 2; s++) {
        Slot& sl = s_slot[s];
        sl = Slot();
        sl.dir = root + PATH_SEP + game_code() + (s ? PATH_SEP "card2" : "");
        std::string mcd = legacy_dir + PATH_SEP "card" + std::to_string(s + 1) + ".mcd";
        if (path_exists(mcd) && !migrate(s, root, mcd)) {
            // unreadable old card: keep using it exactly as before rather than lose anything
            if (read_file(mcd, sl.img) && sl.img.size() == CARD_SIZE) {
                sl.legacy = mcd;
                sl.dir.clear();
                plog("card %d: %s could not be split into save files, using it as is\n", s + 1, mcd.c_str());
                continue;
            }
        }
        load(s);
    }
}

void card_vblank() {
    for (int s = 0; s < 2; s++)
        if (s_slot[s].dirty && ++s_slot[s].dirty > SYNC_DELAY) sync(s);
    if (s_io->news.load(std::memory_order_acquire)) io_publish();
}

void card_flush() { // every save on disk when it returns
    for (int s = 0; s < 2; s++)
        if (s_slot[s].dirty) sync(s);
    io_finish();
}

void card_quit() { // card_flush, but a card the game may still be writing is left as it is on disk (as before 118)
    for (int s = 0; s < 2; s++) {
        Slot& sl = s_slot[s];
        if (!sl.dirty) continue;
        const int quiet = sl.dirty - 1; // vblanks since the game's last write
        if (quiet >= QUIT_QUIET) {
            sync(s);
            continue;
        }
        if (!sl.dir.empty())
            plog("card %d: the game wrote to it %d vblanks before quitting (a save may be unfinished): not written, "
                 "the files on disk stay as they were\n", s + 1, quiet);
        sl.dirty = 0;
    }
    io_finish(QUIT_WAIT_MS);
}

bool card_present(int slot) { return slot >= 0 && slot < 2 && !s_slot[slot].img.empty(); }

bool card_read_frame(int slot, int frame, u8* out) {
    if (!card_present(slot) || frame < 0 || frame >= 1024) return false;
    memcpy(out, &s_slot[slot].img[frame * FRAME], FRAME);
    return true;
}

bool card_write_frame(int slot, int frame, const u8* in) {
    if (!card_present(slot) || frame < 0 || frame >= 1024) return false;
    Slot& sl = s_slot[slot];
    memcpy(&sl.img[frame * FRAME], in, FRAME);
    if (!sl.legacy.empty()) { // write through, as the old .mcd handling did
        if (FILE* f = fopen(sl.legacy.c_str(), "r+b")) {
            fseek(f, frame * FRAME, SEEK_SET);
            fwrite(in, 1, FRAME, f);
            fclose(f);
        }
    } else if (!sl.dir.empty()) {
        sl.dirty = 1; // (re)start the quiet period
    }
    return true;
}

// online play: the host's cards are copied to the client and used there in memory only
static bool s_borrowed = false;
bool card_borrowed() { return s_borrowed; }
const std::vector<u8>& card_image(int slot) { return s_slot[slot].img; }
void card_replace(int slot, const u8* data) {
    Slot& sl = s_slot[slot];
    s_borrowed = true;
    sl.img.assign(data, data + CARD_SIZE);
    sl.dir.clear(); // never written back over the client's own saves
    sl.legacy.clear();
    sl.dirty = 0;
}
