// Fit-to-screen presentation for Fire Emblem (USA, AE7E rev 0).
//
// Chapter maps extend into wide and tall windows from the game's own RAM;
// every other scene keeps the original 240x160 composition with black bars.
// Everything here is presentation: the guest's camera, culling outcomes for
// the native view, AI, RNG and events are unchanged.
#include "runtime.h"
#include "runtime_bus_bridge.h"
#include "gba_bus.h"
#include "gba_ppu.h"
#include "mod_runtime.h"
#include "mod_function_hooks.h"
#include "runtime_arm.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace gbarecomp {
namespace {
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;

constexpr auto kPackage = "fire-emblem.field";
constexpr auto kPlugin = "fire-emblem.fit";
constexpr auto kFlushHook = "fire-emblem.fit.flush";

// Guest addresses (fe7_us names where they exist).
constexpr u32 kMainFunc = 0x02024C70;     // gMainFunc
constexpr u32 kOnMain = 0x0801529D;       // map, events, menus, world map, title
constexpr u32 kProcs = 0x02024E28;        // gProcs, 0x40 x 0x6C
constexpr u32 kProcBmMain = 0x08B92AF8;   // chapter map alive
constexpr u32 kProcEvent = 0x08B90D88;    // +0x4C backdrop id, -1 = live map
constexpr u32 kProcWorldMap = 0x08CE76E8;
constexpr u32 kLockDisplay = 0x0202BBBA;  // gBmStatus.lock_display
constexpr u32 kBmFlags = 0x0202BBBC;      // bit 0: movement/range overlay on BG2
constexpr u32 kCamera = 0x0202BBC4;       // i16 x, y
constexpr u32 kAnchor = 0x0202BBDC;       // i16 x, y metatiles: base of the BG3 ring
constexpr u32 kChapter = 0x0202BC06;      // gPlayStatus.chapter
constexpr u32 kMapSize = 0x0202E3D8;      // i16 w, h tiles
constexpr u32 kBg3Offset = 0x03002898;    // gDispIo BG3 HOFS/VOFS shadow

// Guest memory, read only.
const u8* span(u32 a, u32 n) {
    auto* bus = active_bus();
    if (!bus) return nullptr;
    switch (a >> 24) {
    case 2: a &= 0xFFFFFF; return a + n <= 0x40000 ? bus->ewram_ptr() + a : nullptr;
    case 3: a &= 0xFFFFFF; return a + n <= 0x8000 ? bus->iwram_ptr() + a : nullptr;
    case 8: case 9:
        a -= 0x08000000;
        return bus->rom_ptr() && a + n <= bus->rom_size() ? bus->rom_ptr() + a : nullptr;
    default: return nullptr;
    }
}
u32 rd8(u32 a) { const u8* p = span(a, 1); return p ? p[0] : 0; }
u32 rd16(u32 a) { const u8* p = span(a, 2); return p ? p[0] | p[1] << 8 : 0; }
u32 rd32(u32 a) { const u8* p = span(a, 4); return p ? p[0] | p[1] << 8 | p[2] << 16 | u32(p[3]) << 24 : 0; }
int sx16(u32 v) { return int((v & 0xFFFF) ^ 0x8000) - 0x8000; }
int sx8(u32 v) { return int((v & 0xFF) ^ 0x80) - 0x80; }
int unwrap_near(int center, unsigned raw, unsigned period) {
    return center + int((raw - unsigned(center) + period / 2) & (period - 1)) - int(period / 2);
}

// Scene classification. A live chapter map is BmMain under the ordinary main
// loop, with no full-screen display lock, no event backdrop and no world map.
bool live_map() {
    if (rd32(kMainFunc) != kOnMain) return false;
    bool bm = false, backdrop = false, world = false;
    for (u32 i = 0; i < 0x40; ++i) {
        const u32 proc = kProcs + i * 0x6C, script = rd32(proc);
        if (script == kProcBmMain) bm = true;
        else if (script == kProcEvent && sx8(rd8(proc + 0x4C)) != -1) backdrop = true;
        else if (script == kProcWorldMap) world = true;
    }
    return bm && !rd8(kLockDisplay) && !backdrop && !world;
}

// The state the guest flushed to the display at its last frame-ready VBlank.
struct Model {
    bool valid = false;
    bool map = false;
    int chapter = 0;
    int w = 0, h = 0;      // tiles
    int cx = 0, cy = 0;    // displayed camera, pixels
    u32 cut = 0;
};

bool enabled = false;   // Widescreen: Fit to screen
bool tracking = false;  // scene model kept for Fit or for frame interpolation
Model latest, shown;
std::uint64_t epoch = ~0ull;
u32 cuts = 0;
int prev_cx = 0, prev_cy = 0, prev_chapter = -1;

Model build() {
    Model m;
    m.valid = true;
    m.map = live_map();
    m.chapter = int(rd8(kChapter));
    if (!m.map) return m;
    m.w = sx16(rd16(kMapSize));
    m.h = sx16(rd16(kMapSize + 2));
    if (m.w < 1 || m.w > 64 || m.h < 1 || m.h > 64) { m.map = false; return m; }
    // UpdateMapDisplay (080195F0) writes BG3 offset = camera - anchor * 16.
    m.cx = unwrap_near(sx16(rd16(kCamera)), unsigned(sx16(rd16(kAnchor)) * 16) + rd16(kBg3Offset), 512);
    m.cy = unwrap_near(sx16(rd16(kCamera + 2)), unsigned(sx16(rd16(kAnchor + 2)) * 16) + rd16(kBg3Offset + 2), 512);
    // Interpolation never spans a teleport, a chapter load or a restore.
    if (m.chapter != prev_chapter || std::abs(m.cx - prev_cx) > 16 || std::abs(m.cy - prev_cy) > 16) ++cuts;
    prev_chapter = m.chapter;
    prev_cx = m.cx;
    prev_cy = m.cy;
    m.cut = cuts;
    return m;
}

// SyncHiOam (080032E0) runs from OnVBlank only after the main loop finished
// a frame, right after the display I/O, BG and palette flushes.
int on_flush(u32, int, ArmCpuState*) {
    if (tracking) latest = build();
    return 0;
}

void activate() {
    const char* aspect = gba_mod_option_value(kPackage, "widescreen", "aspect");
    enabled = aspect && std::strcmp(aspect, "fit") == 0;
    gba_mod_set_adaptive_view_enabled(enabled);
    gba_mod_set_view_width(enabled ? 284 : 0);
    tracking = tracking || enabled;
    gba_mod_set_function_hook_enabled(kFlushHook, tracking);
}

// Runs on every activation pass, before the enabled features' plugins.
void reset() {
    enabled = false;
    // The motion package has no plugin of its own; its option is null while
    // the feature is off.
    tracking = gba_mod_option_value("gbarecomp.feature.motion", "frame-rate", "rate") != nullptr;
    gba_mod_set_function_hook_enabled(kFlushHook, tracking);
    latest = shown = {};
    epoch = ~0ull;
    if (gba::g_ws_pillarbox && !gba::g_ws_tilemap_provider) gba::g_ws_pillarbox = 0;
    gba_mod_set_adaptive_view_enabled(0);
    gba_mod_set_view_width(0);
}

void install(u32, u32) {
    if (!enabled) return;
    gba::g_ws_pillarbox = 1;
}

void update(const ExtendedViewFrameInfo* frame) {
    if (!tracking || !frame) return;
    if (frame->state_epoch != epoch) {
        // A restore: the last flush belongs to another timeline.
        epoch = frame->state_epoch;
        latest = {};
        ++cuts;
    }
    if (!latest.valid) latest = build();
    shown = latest;
    // The flush latch can be stale when another main loop (battle) took over.
    shown.map = shown.map && live_map();
    if (!enabled) return;
    gba::g_ws_pillarbox = 1;
}

void frame_request(RunOptions::PresentationRequest* request) {
    if (!enabled) return;
    request->native_view = true;
    request->black_bars = true;
}

GBA_MOD_CONSTRUCTOR(register_fire_emblem_view) {
    gba_mod_register_function_entry_plugin(kFlushHook, 0x080032E0u, 1, on_flush);
}
}  // namespace

// Stable key while two adjacent frames of the live chapter map may blend.
std::uint32_t fire_emblem_motion_scene(const std::uint8_t*) {
    if (!tracking || !shown.map) return 0;
    return 0x10000u | (u32(shown.chapter & 0xFF) << 8) | (shown.cut & 0xFF);
}

void configure_fire_emblem_view(RunOptions& game) {
    gba_mod_register_reset_callback(reset);
    gba_mod_register_activation_plugin(kPlugin, activate);
    game.mod_owns_adaptive_view = true;
    game.max_view_width = game.max_resize_view_width = 569;
    game.max_resize_view_height = 854;
    game.resize_driven_view = game.freely_resizable_window = true;
    game.launcher_expose_adaptive_view = false;
    game.launcher_expose_widescreen = false;
    game.extended_view_init = install;
    game.extended_view_frame = update;
    game.presentation_request = frame_request;
}
}  // namespace gbarecomp
