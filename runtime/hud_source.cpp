// hud_source.cpp - hud_style = modern: the battle HUD pieces the port draws itself are found by the game's routine
// that builds them, not by what they look like.
//
// The game builds every frame's primitives into a buffer (DRAW_BUF: its first word is where the next one goes) and
// sends the whole list to the GPU later (sched.cpp, the GPU's linked list DMA). The routines of the battle HUD are
// hooked at their entry and just before they return (recomp/region_*.inc): the buffer's write position at both ends
// is the span of RAM their primitives went to. When the list goes out, a packet in such a span is that piece of the
// HUD: with hud_style = modern it is not drawn (sched.cpp sets g_hud_src, gpu.cpp leaves it out) and the port draws
// the piece in its place (hud_modern.cpp). The game's routines all run as before and nothing is written into the
// game's memory, so the simulation is the same whatever HUD each player chose (online too).
// The routines (USA build, ENG overlay; region_pal.inc has the European ones):
//   80079510  the build icon left of the team's pods (the item's picture, the free build globe, the turn between
//             them), calling 80079A14 for each pod (the capsule, its fill as far as the buddy's health, what is drawn
//             in it, the marker under the one steered): HUD_SRC_ICON, and HUD_SRC_PODS inside it
//   80091B3C  a HUD counter, health or ammo (a widget: +0 the unit, +32 its kind, 0 health): HUD_SRC_STATS; inside it
//             8009200C draws its icon (HUD_SRC_STATS_ICON) and 80091F58 its number
//   80091F58  a number or the match timer (sprintf into its frame at sp+24, then drawn as text): HUD_SRC_TIMER when
//             it is not inside a counter; the text is read where it was formatted (80091FD0), as the game will draw it.
//             A counter mostly draws the text it keeps at +40 (80091E04 at 80091EA8), counting up to its value
// The pods are drawn again from their own primitives (their states, as the game draws them); the counters and the
// timer from the text the game formatted and the icon's texels. In split screen (more than one view: the routines run
// once per view) nothing is left out and the game's HUD shows as it is.
#include "psx.h"
#include "region.h"
#include "platform_common.h"
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

int g_hud_src = HUD_SRC_NONE, g_hud_src_kind = 0;

namespace {

const u32 DRAW_BUF = ra(0x80042F50u); // -> the frame buffer record in use; its first word = where the next primitive goes
const u32 STATS_KIND = 32;            // a counter's kind: 0 health, else ammo

u32 prim_pos() { return mem_read32(mem_read32(DRAW_BUF)) & RAM_MASK; }

struct Open { int src; u32 lo; u32 widget; };
int kind_of(u32 widget) { return mem_read32(widget + STATS_KIND) == 0 ? 0 : 1; }
Open s_open[8];
int s_depth;

struct Span { u32 lo, hi; int src, kind; bool sent; int age; };
std::vector<Span> s_spans;  // of the lists built and not sent yet
int s_views;                // the pods routine ran this many times since the last list went out: views
int s_list_views;           // the same, for the list going out now

// what the list going out held: pods and the counters' icons, for hud_modern.cpp
std::vector<PodPrim> s_pods;
bool s_pods_seen;

} // namespace

void hud_src_enter(int src, u32 a0) {
    if (src == HUD_SRC_ICON) { s_depth = 0; s_views++; } // the outermost: a fresh start, should a return have been missed
    if (src == HUD_SRC_STATS) s_depth = 0;
    if (s_depth >= 8) return;
    s_open[s_depth++] = {src, prim_pos(), a0};
}

void hud_src_leave(int src) {
    if (s_depth <= 0 || s_open[s_depth - 1].src != src) { s_depth = 0; return; } // out of step: nothing recorded
    const Open o = s_open[--s_depth];
    const u32 hi = prim_pos();
    // a counter's icon: the counter's kind (its widget, one level out)
    const int kind = src == HUD_SRC_STATS_ICON && s_depth > 0 && s_open[s_depth - 1].src == HUD_SRC_STATS ? kind_of(s_open[s_depth - 1].widget) : 0;
    if (hi > o.lo && s_spans.size() < 512) s_spans.push_back({o.lo, hi, src, kind, false, 0});
}

// the text a number of the HUD is about to be drawn from: 80091F58's after its sprintf (sp+24 of its frame), or the
// one a counter keeps at +40 (80091E04, before its call to the text routine)
void hud_src_text(u32 str) {
    char t[16] = {};
    for (int i = 0; i < 15; i++) {
        t[i] = (char)mem_read8(str + (u32)i);
        if (!t[i]) break;
    }
    // inside a counter: its widget (80091B3C's a0) says which; else the timer
    int kind = -1;
    for (int i = s_depth - 1; i >= 0; i--)
        if (s_open[i].src == HUD_SRC_STATS) { kind = kind_of(s_open[i].widget); break; }
    hud_modern_text(kind < 0 ? 2 : kind, t);
}

// the list goes out (sched.cpp): which piece each packet is, while it is sent
void hud_src_list_begin() {
    s_list_views = s_views;
    s_views = 0;
    s_pods.clear();
    s_pods_seen = false;
}

int hud_src_packet(u32 addr) {
    if (s_list_views > 1) return HUD_SRC_NONE; // split screen: the game's HUD as it is
    int src = HUD_SRC_NONE;
    u32 best = ~0u;
    for (Span& s : s_spans)
        if (addr >= s.lo && addr < s.hi) {
            s.sent = true;
            if (s.hi - s.lo < best) { best = s.hi - s.lo; src = s.src; g_hud_src_kind = s.kind; } // the innermost
        }
    // hud_style = original: the game's HUD stays, but for its build icon while the build boxes stand in for it
    if (!hud_modern_on()) return src == HUD_SRC_ICON && build_hud_boxes_shown() ? HUD_SRC_ICON : HUD_SRC_NONE;
    if (src == HUD_SRC_PODS) s_pods_seen = true;
    return src;
}

void hud_src_list_end() {
    if (s_pods_seen) hud_modern_pods(s_pods.data(), (int)s_pods.size());
    // spans of this list are done; those of the next one, built meanwhile in the other buffer, wait for it
    std::vector<Span> keep;
    for (Span& s : s_spans) if (!s.sent && ++s.age < 3) keep.push_back(s);
    s_spans.swap(keep);
}

// gpu.cpp: a primitive of the pods, as it would have been drawn
void hud_src_pod_prim(const PodPrim& p) {
    if (s_pods.size() < 256) s_pods.push_back(p);
}
