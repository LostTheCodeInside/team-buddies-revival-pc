// psx.h - internal interfaces between the native runtime modules.
#pragma once
#include "rec.h"
#include <cstdio>
#include <string>
#include <vector>

#ifndef PATH_SEP
#ifdef _WIN32
#define PATH_SEP "\\"
#else
#define PATH_SEP "/"
#endif
#endif
#ifndef _WIN32
#include <strings.h>
#define _stricmp strcasecmp
#define _strnicmp strncasecmp
#endif

// ------------------------------------------------------------------ logging
void plog(const char* fmt, ...);
void log_once(const char* key, const char* fmt, ...);
[[noreturn]] void fatal(const char* fmt, ...);

// ------------------------------------------------------------------ settings (teambuddies.ini)
#include "settings.h"

// ------------------------------------------------------------------ scheduler (CPU-cycle based)
enum EventId { EV_VBLANK, EV_TIMER0, EV_TIMER1, EV_TIMER2, EV_CDROM_CMD, EV_CDROM_READ, EV_CDROM_SEEK, EV_SPU, EV_DMA, EV_CARD, EV_MDEC, EV_SIO, EV_COUNT };
typedef void (*EventFn)(int id);
void sched_init();
void sched_start();
void sched_set(int id, u64 cpu_cycles_from_now, EventFn fn);
void sched_repeat(int id, u64 period_cycles, EventFn fn); // relative to the previous deadline
void sched_cancel(int id);
bool sched_active(int id);
u64 sched_remaining(int id);
u64 cpu_now();             // current time in CPU cycles
void sched_run();

const u64 CPU_HZ = 33868800;
// Video timing, set by the game's display mode (GP1(08h) bit 3, gpu.cpp): NTSC 263 lines of 2152 CPU cycles
// (59.84 Hz, the USA disc), PAL 314 lines of 2168 (49.75 Hz, the European disc).
extern u32 g_cycles_per_line, g_lines_per_frame;
inline u64 cycles_per_frame() { return (u64)g_cycles_per_line * g_lines_per_frame; }

// ------------------------------------------------------------------ interrupts
enum { IRQ_VBLANK, IRQ_GPU, IRQ_CDROM, IRQ_DMA, IRQ_TIMER0, IRQ_TIMER1, IRQ_TIMER2, IRQ_SIO0, IRQ_SIO1, IRQ_SPU, IRQ_PIO };
extern u32 g_istat, g_imask;
void irq_raise(int n);
void irq_update();       // re-evaluates whether an interrupt must be taken
bool irq_take_now(const CPU* c);

// ------------------------------------------------------------------ soft reset
// Restarts the game inside the running process, as if the console were switched off and on again (an online
// session starting or ending: every machine must start from the same state). Requested from the frame loop;
// it takes effect after this vblank, when the next event check throws SoftReset out of the game to main().
struct SoftReset {};
void machine_request_reset();
bool machine_reset_requested();
// the parts the reset puts back to power-on (each X_init above also calls them on a fresh boot)
void mem_reset();
void cpu_reset();
void gpu_power_on();
void sio_reset();
void interp_reset();
void online_view_reset();
void platform_common_reset();

// ------------------------------------------------------------------ memory / io
void mem_init();
u32 hw_read(u32 phys, int size);
void hw_write(u32 phys, u32 v, int size);

// ------------------------------------------------------------------ dma
void dma_init();
u32 dma_read(u32 off);
void dma_write(u32 off, u32 v);
void dma_mdec_ready();

// ------------------------------------------------------------------ timers
void timers_init();
u32 timers_read(u32 off);
void timers_write(u32 off, u32 v);
void timers_vblank(bool start);
void timers_hblank_reset();

// ------------------------------------------------------------------ cpu / dispatch
void cpu_init();
void cpu_run(u32 pc);
RecFn rec_lookup(u32 addr);
std::string rec_loaded_overlays(); // the overlays loaded where they share memory (MNU, ROT, MPLR, GAME), space-separated
void interp_call(CPU* c, u32 pc);
extern int g_exception_depth;

// ------------------------------------------------------------------ bios (HLE kernel)
void bios_init();
void bios_boot(const std::vector<u8>& exe);
void bios_irq_exception(CPU* c);
void bios_vblank();
struct ExceptionReturn {};

// ------------------------------------------------------------------ gte
void gte_init();

// ------------------------------------------------------------------ gpu
void gpu_init();
void gpu_reset();
u32 gpu_read(u32 off);
void gpu_write(u32 off, u32 v);
void gpu_gp0(u32 v);
void gpu_gp1(u32 v);
u32 gpu_read_data();
void gpu_dma_write(const u32* words, int n);
void gpu_vblank();
u16* gpu_vram();
const u16* gpu_vram_shared(); // VRAM from uploads, fills and copies only: the same on every machine of a session
void gpu_vram_write(int x, int y, int w, int h, const u16* data); // outside the GP0 stream, as an upload
struct DisplayInfo {
    int x, y, w, h;      // in VRAM pixels (w is in 24-bit pixels when depth24)
    bool depth24;
    bool enabled;
    bool interlaced;
};
DisplayInfo gpu_display();
extern bool g_gpu_widescreen_hack;
extern int g_gpu_widescreen_q16;
extern bool g_wide2d;                  // widescreen 2D (gpu.cpp): gte.cpp marks the screen positions it projects
extern u64 g_gte_marks[2][1 << 16];    // SXY bitmaps (2048 x 2048): this frame's [g_gte_mark_cur], the last one's
extern u32 g_gte_mark_n[2];
extern int g_gte_mark_cur;
// PGXP (gte.cpp, gpu.cpp): the sub-pixel part of the screen positions RTPS / RTPT produced, by integer position
// (11 + 11 bits; newest wins), with the camera depth. Nothing emulated reads it.
struct PgxpEntry { u32 key, gen; float dx, dy, w; };
extern bool g_pgxp;
extern PgxpEntry g_pgxp_tab[1 << 16];
extern u32 g_gte_frame; // frames shown (gpu.cpp): an entry from this frame or the last one is current
inline u32 pgxp_slot(u32 key) { return (key * 2654435761u) >> 16; }
int render_scale(); // the hardware renderer's multiple: resolution_scale, or what "screen" picks for the window

// ------------------------------------------------------------------ renderer backend
struct Vertex {
    s32 x, y;
    u8 r, g, b;
    u8 u, v;
    float px = 0, py = 0, pw = 1; // PGXP (gpu.cpp): sub-pixel offset of x and y, perspective w (1 = none)
};
struct GpuDrawState {
    u16 texpage;           // GP0(E1) style bits 0-11
    u16 clut;              // x/16 | y<<6
    u8 tex_mask_x, tex_mask_y, tex_off_x, tex_off_y;
    s16 clip_x1, clip_y1, clip_x2, clip_y2;
    bool set_mask, check_mask;
    bool dither;
    s8 icon = -1;          // >= 0: draw from the button-glyph atlas slot instead of VRAM (icons.cpp)
    u8 icon_u = 0, icon_v = 0, icon_w = 0, icon_h = 0; // texel rectangle the glyph replaces
    s16 glyph = -1;        // >= 0: a letter of the game's fonts, drawn from its HD reconstruction (hd_text.cpp)
    float w2k = 1.f, w2c = 0.f; // widescreen 2D (gpu.cpp): a HUD primitive's x drawn at w2c + (x - w2c) * w2k
    float w2ky = 1.f, w2cy = 0.f; // and its y at w2cy + (y - w2cy) * w2ky (hud_scale: smaller, towards its corner)
};
enum PrimFlags { PF_TEXTURED = 1, PF_SEMI = 2, PF_RAW = 4, PF_GOURAUD = 8 };
struct VertexF {             // sub-pixel position, for in-between frames
    float x, y;
    u8 r, g, b;
    u8 u, v;
    float w = 1.f;           // perspective (PGXP), 1 = none
};
struct Renderer {
    virtual ~Renderer() {}
    virtual void triangle(const Vertex* v, int flags, const GpuDrawState& st) = 0;
    virtual void rect(s32 x, s32 y, s32 w, s32 h, u8 r, u8 g, u8 b, u8 u, u8 v, int flags, const GpuDrawState& st, bool flipx, bool flipy) = 0;
    virtual void line(const Vertex& a, const Vertex& b, int flags, const GpuDrawState& st) = 0;
    virtual void fill(int x, int y, int w, int h, u32 color) = 0;
    virtual void vram_write(int x, int y, int w, int h, const u16* data, const GpuDrawState& st) = 0;
    virtual void vram_copy(int sx, int sy, int dx, int dy, int w, int h, const GpuDrawState& st) = 0;
    virtual void vram_read(int x, int y, int w, int h) = 0;   // make CPU copy (gpu_vram) current
    virtual void present(const DisplayInfo& d) = 0;
    virtual void flush() {}
    virtual void next_frame() {} // once per shown vblank, before present() or an in-between frame
    virtual bool wide2d() const { return false; } // draws GpuDrawState::w2k (widescreen 2D)
    // frame interpolation (interp.cpp): redraw a recorded frame into a separate target and show that.
    // VRAM coordinates as usual; nothing here touches emulated VRAM.
    virtual bool interp_supported() const { return false; }
    virtual bool interp_ready(const DisplayInfo& d) { return false; } // target available for this display
    virtual bool interp_begin(const DisplayInfo& d) { return false; } // starts from the displayed buffer's pixels
    virtual void interp_tri(const VertexF* v, int flags, const GpuDrawState& st) {}
    virtual void interp_rect(float x, float y, s32 w, s32 h, u8 r, u8 g, u8 b, u8 u, u8 v, int flags, const GpuDrawState& st, bool flipx, bool flipy) {}
    virtual void interp_line(const VertexF& a, const VertexF& b, int flags, const GpuDrawState& st) {}
    virtual void interp_fill(int x, int y, int w, int h, u32 color) {}
    virtual void interp_present(const DisplayInfo& d, bool pace) {} // pace: then wait for the vblank as present() does
};

// ------------------------------------------------------------------ frame interpolation (interp.cpp)
extern bool g_interp_on;     // recording primitives (frame_rate above the game's own)
extern u32 g_gpu_packet;     // RAM address of the DMA packet being drawn (0 = written directly)
void interp_rec_poly(const Vertex* v, int n, int flags, const GpuDrawState& st);
void interp_rec_rect(s32 x, s32 y, s32 w, s32 h, u32 color, u8 u, u8 v, int flags, const GpuDrawState& st, bool flipx, bool flipy);
void interp_rec_line(const Vertex& a, const Vertex& b, int flags, const GpuDrawState& st);
void interp_rec_fill(int x, int y, int w, int h, u32 color);
void interp_flip(const DisplayInfo& d);    // the game showed a new frame (display start changed)
bool interp_present(const DisplayInfo& d);  // at vblank: true if an in-between frame was shown
Renderer* renderer_create_software(u16* vram);
Renderer* renderer_create_d3d11(u16* vram);   // Windows (gpu_d3d11.cpp)
Renderer* renderer_create_sdlgpu(u16* vram);  // SDL3 GPU: Vulkan on Linux (sdl/gpu_sdlgpu.cpp)
Renderer* renderer_create_hardware(u16* vram); // the platform's GPU renderer when renderer = hardware, else nullptr

// ------------------------------------------------------------------ cdrom
bool cd_open(const std::string& cue);
void cd_init();
u8 cd_read(u32 off);
void cd_write(u32 off, u8 v);
u32 cd_dma_read();
void cd_dma_read_block(u8* dst, u32 bytes);
bool cd_read_raw_sector(u32 lba, u8* out2352);
bool cd_find_file(const char* name, u32& lba, u32& size);
std::vector<u8> cd_read_file(const char* name);
void cd_get_audio(s16* out, int frames);   // CD-DA / XA output at 44.1 kHz, stereo
// an upload as the renderer should draw it (Four Fords' loading picture in place of Quarry's, else data itself)
const u16* extra_loading(int x, int y, int w, int h, const u16* data);

// ------------------------------------------------------------------ spu
void spu_init();
u16 spu_read(u32 off);
void spu_write(u32 off, u16 v);
void spu_dma_write(const u8* src, u32 bytes);
void spu_dma_read(u8* dst, u32 bytes);
void spu_tick(int samples);

// ------------------------------------------------------------------ mdec
void mdec_init();
u32 mdec_read(u32 off);
void mdec_write(u32 off, u32 v);
void mdec_dma_in(const u32* words, int n);
void mdec_dma_out(u32* words, int n);
bool mdec_out_ready();

// ------------------------------------------------------------------ pads / memory cards
enum PadButton {
    PAD_SELECT = 0x0001, PAD_L3 = 0x0002, PAD_R3 = 0x0004, PAD_START = 0x0008,
    PAD_UP = 0x0010, PAD_RIGHT = 0x0020, PAD_DOWN = 0x0040, PAD_LEFT = 0x0080,
    PAD_L2 = 0x0100, PAD_R2 = 0x0200, PAD_L1 = 0x0400, PAD_R1 = 0x0800,
    PAD_TRIANGLE = 0x1000, PAD_CIRCLE = 0x2000, PAD_CROSS = 0x4000, PAD_SQUARE = 0x8000,
};
struct PadState {
    bool connected;
    u16 buttons;        // 1 = pressed
    u8 lx, ly, rx, ry;
    u8 motor_small, motor_big; // rumble requested by the game
};
extern PadState g_pads[8];   // players 1-4: port 1 (a pad, or the multitap's slots); 5-8: a second multitap in port 2 (g_six)
// While the online screens steer the game's menus (online_menu.cpp), the game's pad reads get these buttons with
// the sticks centred in place of g_pads; frames counts down once an online frame.
struct PadOverride { int frames; u16 buttons[8]; };
extern PadOverride g_pad_override;
// more than four players (six.cpp): on in an online session of 5 or 6; port 2 then holds a second multitap
extern bool g_six;
void six_session(int players);   // at the machine reset that starts (its players) or ends (0) an online session
int six_colour(u32 used, int want, int dir); // the team colour nearest to want, going dir (1, -1), that is not in the
                                 // mask: one TEAM SELECT offers (0 to 8 without 3); -1: none left
extern int g_six_pick[2];        // the colours players 5 and 6 picked on the team screen (-1: none yet)
u32 sio_read(u32 off);
void sio_write(u32 off, u32 v);
void card_init(const std::string& root, const std::string& legacy_dir); // savedata root; folder of old cardN.mcd
void card_vblank(); // writes saves back once the game has stopped writing
void card_flush();  // at exit and at a soft reset: every save written (waits for the I/O thread)
void card_quit();   // closing the window: card_flush without a card the game wrote in the last few frames
bool card_read_frame(int slot, int frame, u8* out128);
bool card_write_frame(int slot, int frame, const u8* in128);
bool card_present(int slot);

// ------------------------------------------------------------------ platform
bool platform_init();
void platform_shutdown();
bool platform_pump();                // false when the user closed the window
int platform_refresh_hz();            // the monitor the window is on
double platform_refresh_exact();    // the same, not rounded; 0 when the game has no window on a screen
double platform_pace_ratio();       // this much faster than the game's own rate: following the screen, or online
bool platform_follows_screen();     // offline with vsync: the game runs at the screen's rate (pace_hz)
void platform_present_unlocked(int fps, bool (*draw)(double frac)); // frames between vblanks, then pacing (interp.cpp)
void platform_frame_pace();
void platform_pace_shift(int us);
u64 platform_idle_us();              // microseconds the pacing and the presents waited since the last call (netplay)
void platform_audio_push(const s16* stereo, int frames);
int platform_audio_queued();         // frames waiting to be played
void* platform_hwnd();
void platform_get_window_size(int& w, int& h);
void platform_toggle_fullscreen();
void platform_present_image(const u32* rgba, int w, int h, int stride, bool enabled); // a CPU-made picture (software renderer, 24-bit movies)
// a 24-bit movie frame from the hardware renderer: platform_present_image, or with fmv_filter = sharp deblocked,
// scaled and sharpened on the GPU to its size in the window (present.hlsl)
void platform_present_movie(const u32* rgba, int w, int h, int stride, bool enabled);
void platform_hold_frame();           // a frame that is not shown: the window keeps its picture
void platform_show_window();          // a window created hidden (--background) comes up, in front
void platform_hide_window();          // and goes away again (between battles: the launcher shows)
// the launcher's ONLINE page (launcher_link.cpp): --background (no window and no sound until the match begins) and
// --control PORT (the waiting room's state to the launcher, its commands back)
void launcher_link_start(int argc, char** argv);
bool launcher_background();
void launcher_link_tick();            // every frame, game thread
bool launcher_solo_battle();          // the launcher's battle against the computer is on (--solo)
void launcher_link_input();           // every frame, before netplay_sync: the host's next battle in its own input
void launcher_link_bye(const char* why); // a session ended: why, for the launcher to say when it shows again
void platform_reshow(bool shot);      // the last picture again with the chips as they are now (a wait: no frame, no
                                      // pacing, not counted); shot: saved as a screenshot (test harness)
void platform_loading_sound(const s16* stereo, int frames); // fast loading: never through audible sound
bool platform_loading_frame();        // the frame that begins now is part of a load (the same on every machine online)
void platform_loading_reset();        // an online session begins: no load is under way
bool platform_loading_hold();         // fast loading: this frame is not shown (the loading screen is, 30 times a second)
void platform_restart_hide();         // the soft reset that ends a session, and with skip_intro the start of the
                                      // program, run unseen, unpaced and silent...
void platform_restart_shown();        // ...up to HOME or its ONLINE screen (online_menu.cpp), then the game shows again
bool platform_restart_hidden();       // this frame is on that way (gpu.cpp: the window keeps its last picture)
u64 gpu_flips();                      // frames the game has shown so far (its display start moved)
bool gpu_frame_flat();                // widescreen 2D: the frame shown has no 3D (shown at 4:3)
// hud_style = modern (hud_modern.cpp): a 2D primitive of a HUD group, as gpu.cpp's widescreen 2D pass holds it
bool hud_modern_on();
// hud_style = modern (hud_source.cpp): which of the battle HUD's pieces the packet going to the GPU is (HUD_SRC_*, rec.h),
// set by sched.cpp around each packet of a list; gpu.cpp leaves such a primitive out (the pods' it passes on)
extern int g_hud_src, g_hud_src_kind; // g_hud_src_kind: a counter's, 0 health, 1 ammo
void hud_src_list_begin();
int hud_src_packet(u32 addr);
void hud_src_list_end();
// the buddies' pods at the top right, as the game builds them (a polygon, n 3 or 4, the PS1's vertex order, or a
// sprite turned into one; VRAM pixels and texels)
struct PodPrim {
    GpuDrawState ds;
    int flags, n;
    s32 x[4], y[4];
    int u[4], v[4];
    u8 r, g, b;
};
void hud_src_pod_prim(const PodPrim& p);
// hud_modern.cpp: the pods of the list that went out, drawn crisp at the top right of the picture
void hud_modern_pods(const PodPrim* p, int n);
// hud_modern.cpp: the text of a counter as the game formatted it: 0 health, 1 ammo, 2 the match timer
void hud_modern_text(int which, const char* text);
// a counter's icon as the game drew it (32 x 32 texels from its texture page), 0 health, 1 ammo
void hud_modern_icon(int which, const GpuDrawState& ds, int u0, int v0);
// build_hud.cpp: its boxes are shown (gpu.cpp leaves the game's build icon out, left of the pods); where the game's
// icon was drawn (or the redrawn pods' top left), fractions of the picture
bool build_hud_boxes_shown();
void build_hud_anchor(float x0, float y0, float y1);
// the margin the modern HUD keeps from the picture's edges, in VRAM pixels of a drawing area w x h (false: none yet);
// gpu.cpp moves the game's other HUD pieces (the radar, the buddies' pods) to it
bool hud_modern_margin(int area_w, int area_h, float& mx, float& my);
// the last frame shown had the battle HUD (health or ammo): hud_scale and the margins apply only then, not to menus
bool hud_battle();
void hud_modern_frame();              // a frame was shown: what its HUD groups said becomes what is drawn
void fps_game_frame();                // the game flipped to a new frame (FPS counter)
extern Renderer* g_renderer;
extern std::string g_base_dir;
extern std::string g_log_path; // where plog writes: empty is teambuddies.log next to the game (TB_LOG: another)
extern std::string g_ini_path; // teambuddies.ini, or TB_INI (test harness)

// ------------------------------------------------------------------ icons (button prompts follow the input device)
void icons_frame_start(u64 frame);
bool gpu_tracing(); // inside a TB_GPU_TRACE frame
void icons_trace(const char* kind, s32 x, s32 y, s32 w, s32 h, int u0, int v0, int u1, int v1, int flags, const GpuDrawState& st);
enum InputDevice { DEV_PLAYSTATION, DEV_XBOX, DEV_KEYBOARD };
extern InputDevice g_input_device;   // last device the player used (platform layer)
enum IconId { ICON_NONE = -1, ICON_CROSS, ICON_CIRCLE, ICON_SQUARE, ICON_TRIANGLE, ICON_START, ICON_SELECT,
              ICON_L1, ICON_R1, ICON_L2, ICON_R2, ICON_COUNT };
IconId icons_lookup(const GpuDrawState& st, int u0, int v0, int w, int h);
void icons_vram_changed();
void icon_atlas_build();
const u32* icon_atlas_pixels(int& w, int& h); // premultiplied BGRA, nullptr if unavailable
int icon_slot(InputDevice dev, IconId id);    // atlas slot, -1 = keep the game's own icon
u16 icon_sample_555(int slot, int u, int v, int w, int h);
void icons_apply(GpuDrawState& ds, int u0, int v0, int w, int h); // sets ds.icon when the texels are a prompt
// ------------------------------------------------------------------ HD text (hd_text.cpp)
// Pixel Operator Bold (hd_text.cpp, pixel_font.inc, licenses/PixelOperator.txt): a glyph's rows of bits (bit 0 the
// leftmost pixel); row PIXEL_TOP is the baseline row (capitals and digits are PIXEL_CAP rows tall, up to it), the two
// rows after it hang below
const int PIXEL_TOP = 12, PIXEL_ROWS = PIXEL_TOP + 3, PIXEL_CAP = 9;
struct PixelGlyph { u8 code, w; u16 rows[PIXEL_ROWS]; };
const PixelGlyph* pixel_glyph(u8 code); // nullptr: the font has no such letter
const int HD_TEXT_K = 12;   // reconstruction pixels per texel
const int HD_TEXT_PAD = 1;  // texels of border around a letter's reconstruction
const int HD_TEXT_MAX_W = 32, HD_TEXT_MAX_H = 24; // largest letter sprite, texels
struct HdGlyph {
    u8 w, h;                // texels
    u8 lo, hi;              // palette entries of the dark rim (coverage 0) and of the letter (coverage 1)
    u8 style;               // 0 anti-aliased letter (an even rim is drawn), 1 / 2 drawn outline 1 / 2 texels wide (kept)
    u8 code = 0;            // the character (glyph_hashes.inc), 0: not known
    u8 font = 0;            // the game's font, 0-6: A B C D E H I
    // font = pixel: the letter is drawn as its Pixel Operator Bold glyph (hd_text_pixel) in a sprite of its own, vw x vh
    // texels (0: the game's letter), whose font pixels are vp quarter texels tall and vp * vsq wide (vsq 2 in 640-wide
    // modes, where a texel is half as wide as tall); its baseline row ends PIXEL_TOP + 2 font pixels below the sprite's top
    u8 vw = 0, vh = 0, vp = 0, vsq = 0;
    u8 vadv = 0;            // the font's advance, font pixels (spacing included)
    u8 fill, f0, f1;        // fill = 1: a gradient letter (font E) whose inside is drawn from palette entries f0..f1
    std::vector<u8> idx;    // w*h palette indices
    u16 pal[16];
};
void hd_text_apply(GpuDrawState& ds, int u0, int v0, int w, int h); // sets ds.glyph when the texels are a letter
void hd_text_vram_changed();
const HdGlyph* hd_text_glyph(int id);
// input of the GPU reconstruction: fw x fh pairs (opacity, coverage 0 rim .. 255 letter), rows pitch pairs apart
void hd_text_source(const HdGlyph& g, u8* rgba, int pitch, int& fw, int& fh);
// font = pixel: the letter's atlas cell (cw x ch pixels, as ps_glyph writes it) in Pixel Operator Bold; false = no such letter
bool hd_text_pixel(const HdGlyph& g, u32* rgba, int cw, int ch);
// font = pixel: letter code drawn like letter from (same font, size and colours) though the game never drew it; -1 none
int hd_text_synth(int from, u8 code);
// the shown language (online on the European disc: the player's own while the match runs in English): a line of the
// game's English text (its letters, no spaces) in that language, or nullptr (not a line of the text, or not on)
const std::string* hd_text_translate(const std::string& letters);
std::vector<std::string> cd_text_lines(int lang); // cdrom.cpp: the European disc's text in that language, 281 lines
// font = pixel: the width of a space in a line of font f's letters, font pixels
const int PIXEL_SPACE = 4;
bool gamepad_init();
void gamepad_shutdown();
int gamepad_poll(int first_player); // returns the InputDevice family used this frame, or -1
int gamepad_first_family();
const std::vector<u8>& card_image(int slot);
void card_replace(int slot, const u8* data128k);
bool card_borrowed(); // this run plays on the host's cards (an online client): what it saves is not kept

// ------------------------------------------------------------------ online play (netplay.cpp)
bool netplay_start(int argc, char** argv, const std::vector<u8>& exe); // --host / --join ...: opens the waiting room (true)
void netplay_ids(const std::vector<u8>& exe, u64& build, u64& disc); // what the server's room list matches (--online-ids)
// the battle a session starts with (the launcher's ONLINE page: the host picks it before START, every game gets it
// with START): BATTLE SELECT's rows as the game keeps them (online_menu.cpp BS_*); on = 0: picked in BATTLE SELECT
struct BattleSetup { u8 on = 0, type = 0, map = 0, limit = 1, toys = 0; };
// --battle-now (online_menu.cpp): from the start straight into a battle against computer teams, as the launcher's
// Quick battle asks: map = BATTLE SELECT's map, or map_id a custom level's id (cdrom.cpp); type 0-3 (Death Match,
// Bomb Ball, Domination, Capture), -1 the first the map has; cpus 1-3, -1 as many as the map holds
struct QuickBattle { bool on = false; int map = 0, type = -1, cpus = -1, limit = 1, toys = 0; std::string map_id; };
extern QuickBattle g_quick;
bool quick_battle_args(int argc, char** argv); // true when the command line asks for one (g_quick set)
int cd_pack_file_by_id(const std::string& id);   // BATTLE SELECT's file of the custom level with this id, -1 none
std::string cd_pack_id(u32 file);              // the custom level's id at a BATTLE SELECT file, "" none
int cd_map_pictures(const std::string& dir);    // --map-pictures: each map from above, as PNGs
int cd_editor_data(const std::string& dir);     // --editor-data: the disc's files the level editor reads
void netplay_set_battle(const BattleSetup& b); // this machine's choice for a room it hosts (before START)
BattleSetup netplay_battle();                  // the session's
// the host's rules for an online match, the same on every machine (they come with START): radar 0 = none, 1 = the map
// and every team's base, no one else's units (the default), 2 = everything the game draws on it; stats: the player
// list shows the others' health and buddies too (default: only this machine's own). Drawing only.
// referee: the host asks the match server to be the input referee (only the host's counts; not sent to the others)
struct MatchRules { u8 radar = 1, stats = 0, referee = 0; };
void netplay_set_rules(const MatchRules& r); // this machine's choice for a room it hosts (before START)
MatchRules netplay_rules();                  // the session's (offline: the defaults)
bool launcher_battle_fits(const BattleSetup& b, int players); // launcher_link.cpp: at START, for the room as it is
BattleSetup netplay_battle_pick();             // this machine's choice (the solo room's battle, the host's next one)
BattleSetup netplay_room_battle();             // a client in a waiting room: the host's choice so far
bool netplay_active();
// the ping chip (display only): this machine's round trip to each other player of the session, in ms (-1 not
// known: no answer yet, or an older build), renewed about once a second. via: 0 direct, 1 through the host,
// 2 through the server's relay. stall: this machine just waited for that player's input. there: a line on the
// chip (not for a player whose build never answered the ping). Any thread.
struct PingInfo {
    int players = 0, me = 0;
    int ms[6] = {-1, -1, -1, -1, -1, -1};
    u8 via[6] = {};
    bool stall[6] = {}, there[6] = {};
};
PingInfo netplay_pings();
// the player list (display only): every player of the session in player order, with the nickname it chose
// (teambuddies.ini nickname; "Player N" when it chose none: named false) and this machine's round trip to it as the
// ping chip has it (ms -1: not known, and always for this machine's own player without a referee; with the match
// server as input referee: each player's round trip to the server, this machine's own too). host: player 1, who
// made the room; out: it left or lost its connection (renewed with the pings, about once a second). count 0: no
// session. Any thread.
struct NetPlayer {
    char name[16] = {};
    bool named = false, me = false, host = false, out = false, stall = false;
    int ms = -1;
    u8 via = 0; // as PingInfo's
};
struct NetPlayers {
    int count = 0, me = 0;
    bool referee = false;
    NetPlayer p[6];
};
NetPlayers netplay_players();
bool netplay_rushing();       // a frame run to catch up with the input referee: unpaced
double netplay_ref_hz();      // the input referee's clock in Hz (its tick), 0 without one: online pacing
bool online_battle_running(); // online_pause.cpp: an online battle runs (from the game's state: alike everywhere)
bool netplay_warping();       // a session's first frames: run unseen, unpaced and silent up to BATTLE SELECT
void netplay_log_stats();     // log_level 2, with the speed line: the waits for the other players' inputs
void netplay_machine_reset(); // during the soft reset: a session starting gets its settings, cards and inputs
// the waiting room (the game keeps running; everyone in: the game restarts into the session)
// online custom levels (cdrom.cpp): the package at a BATTLE SELECT file (0 none), whether this machine has one, its
// file, and the session's (or, end, all of them again) at the machine reset; the session's at this file
u64 cd_pack_hash(u32 file);
bool cd_has_pack(u64 hash);
bool cd_pack_file(u64 hash, std::vector<u8>& out);
void cd_session_pack(u64 hash, std::vector<u8>&& got, bool end);
u32 cd_session_pack_file();
bool cd_pack_info(u32 file, u32& base, u32& modes, std::string& name);

enum LobbyStage { LOBBY_OFF, LOBBY_SEARCHING, LOBBY_CONNECTING, LOBBY_CARDS, LOBBY_WAITING, LOBBY_STARTING, LOBBY_LEAVING, LOBBY_FAILED,
                  LOBBY_MAP };   // LOBBY_MAP: a client gets the host's custom level (percent)
enum LobbySlot { LOBBY_SLOT_EMPTY, LOBBY_SLOT_JOINING, LOBBY_SLOT_IN, LOBBY_SLOT_READY };
struct LobbyInfo {
    LobbyStage stage = LOBBY_OFF;
    bool host = false, quick = false; // this machine hosts; Quick Match
    std::string code, address, error; // room code; the host's address; why it failed
    std::string note;                   // a private room without the matchmaking server: why there is no room code
    int count = 0, me = 0, percent = 0; // players in; this machine's slot (-1 not yet); the host's cards received
    int slots = 4;                      // how many players the room takes
    int ping[6] = {-1, -1, -1, -1, -1, -1}; // ms, -1 unknown
    int slot[6] = {};                   // LobbySlot
    std::string name[6];                // nicknames ("" = none chosen, or not known yet)
    bool can_start = false;             // the host may press START
};
LobbyInfo netplay_lobby();     // a copy, any time
void netplay_lobby_start();    // the host: START
bool netplay_emote(int what);  // quick chat 1..4 (GG, WAIT, GO, THANKS); false: not in a room or a session
bool netplay_chat(const char* text); // typed chat (printable ASCII, up to 80); false: not in a room or a session
// what was said in the room or the session (typed and quick chat, this machine's too), oldest first, for the launcher:
// "PLAYER KIND HEX" (player 0..5, kind 0 typed / 1 quick, the text in hex); false: nothing new
bool netplay_chat_take(std::string& line);
void netplay_lobby_leave();    // BACK: leave the waiting room (or dismiss its error)
bool netplay_leave(const char* reason = ""); // leave the session: the game restarts offline (reason: what the
                                             // others are told, "" = this player left); false: nothing to leave
bool netplay_needs_leave();    // a session (or what it left: its settings, the host's cards) is on
bool netplay_lobby_held();     // a waiting room from the command line is open: the test scripts wait for the session
// Discord Rich Presence (discord.cpp)
void discord_start();     // once, after the settings are read
void discord_tick();      // every vblank, on the game thread
void netplay_sync();      // at every frame boundary, after local input was read into g_pads[0]
void netplay_shutdown();  // tell the peer, restore local settings
int netplay_local_slot(); // player index of this machine (0 when offline; a match whose session ended keeps it)
u32 netplay_frame();      // the session's lockstep frame, the same on every machine at the same point of the game (0 offline)
bool netplay_ghosts();    // a match whose session ended goes on, or is being loaded, with the other players' pads idle
bool netplay_player_gone(int slot); // that player left the online session or lost the connection: its pad stays neutral
// online: one full-screen view per machine (online_view.cpp)
extern bool g_view_filter;       // this match runs with all views full screen: the other players' are left out
extern bool g_gpu_skip_draw;     // GP0 commands keep setting state, but draw nothing
extern bool g_gpu_flat2d;        // polygons being sent are the port's own 2D drawing: no PGXP, never the 3D world's,
                                 // still on in-between frames
void view_match_step();          // rt_call: the match loop is about to run its next step
void view_build_begin(u32 view); // rt_call: around the two functions that build a view's primitives
void view_build_end();
bool view_list_begin();          // dma_run, a GPU list: true = ask view_packet() for each packet
bool view_packet(u32 addr, u32* words, u32 n); // true = another player's view, do not draw; may move shared ones
void view_list_end();
void view_menu_hide(u32 lo, u32 hi); // the online menus: these primitives are another player's dialog, not drawn here
void view_menu_clear();              // the flip's DrawOTag, before its own: earlier ones (a list never sent) dropped
void platform_set_title(const char* text);
bool platform_pump_messages(); // window messages only; false once the user closed the window
void platform_watchdog_alive(); // the game thread waits on purpose (netplay's lockstep wait): the hang watchdog keeps quiet
void netplay_dialog();     // F9
// Quick Match, host, or join (address = a room code, or name or IP, optionally :port): opens the waiting room
// (netplay.cpp); nullptr = opened, else why not (also in netplay_lobby().error)
enum OnlineMode { ONLINE_QUICK, ONLINE_HOST, ONLINE_JOIN, ONLINE_LISTED }; // LISTED: a room the room list shows
const char* online_start(OnlineMode mode, const std::string& address);
// the arguments for that session (as on the command line); false: why not
bool online_args(OnlineMode mode, const std::string& address, std::vector<std::string>& args, std::string& why);
// ONLINE > ROOM LIST: the matchmaking server's listed rooms this game could join, asked every 2 s while on
enum RoomListState { ROOMS_ASKING, ROOMS_OK, ROOMS_NO_ANSWER, ROOMS_NO_SERVER };
struct ListedRoomInfo {
    std::string code;
    int players = 0;
};
struct RoomListInfo {
    RoomListState state = ROOMS_ASKING;
    std::vector<ListedRoomInfo> rooms; // the fullest first
    int total = 0;                     // listed rooms there are (more than rooms: not all fit)
};
void netplay_room_list(bool on); // starts or stops asking (cheap to call every frame)
RoomListInfo netplay_rooms();    // the last answer, any time
// the ONLINE box of the main menu and its screen (online_menu.cpp)
void online_menu_frame(CPU* c);             // rt_call: DrawOTag of the flip (ra 0x8001C204), the frame's list linked
bool online_menu_typing();                  // the host address is being typed: the keyboard does not play the pad
void online_menu_char(u32 ch, bool repeat); // a typed character (8 backspace, 13 enter, 27 escape, 22 paste)
std::string platform_clipboard_text();      // the clipboard's text (pasted into the host address); "" if none
void online_menu_test_input(int frame);     // TB_TEXT (test harness)
// in a session: BATTLE SELECT (player 1 picks, NEXT), then TEAM SELECT as the waiting room (colours, ready, start)
void online_flow_pre(CPU* c);               // rt_call: before the menus' frame (f_MNU_800C35B4)
void online_flow_post(CPU* c);              // and after it
void online_flow_reset();                   // the machine was reset
bool online_flow_idle();                    // not in the menus it runs (the boot, the title, a battle)
bool online_flow_at_battle();               // BATTLE SELECT was reached
bool online_flow_party();                   // in BATTLE SELECT or TEAM SELECT of a session (not starting the battle)
int online_team_player(int team, int players); // the player of a battle's team (-1: none), players in the session
bool online_team_cpu(int team);             // one of the screen's teams that the flow made a computer team
bool online_bots();                         // the host has the computer teams on (TEAM SELECT's SQUARE)
int online_player_view(int player);         // the view of a session's player in this battle
void online_series_menus();                 // online_view.cpp: the menus run in a session (a battle's result is due)
const int FLOW_PLAYERS = 6;                 // players of a session at most
// the reason in the bye of every machine that leaves because player 1 disbanded the party
inline constexpr const char* PARTY_CLOSED = "the host disbanded the party";
void online_menu_reopen(const char* note);  // after the coming soft reset, HOME opens the ONLINE screen with this line
                                            // (nullptr: there is no soft reset after all)
bool online_menu_reopen_pending();          // it will
