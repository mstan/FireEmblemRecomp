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
#include <cstdio>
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
constexpr u32 kTileConfig = 0x02030A90;   // 0x400 metatiles x {TL, TR, BL, BR}
constexpr u32 kMetatileRows = 0x02032E90; // u16 *rows[h + 1]; value = metatile * 4
constexpr u32 kMapMovement = 0x0202E3E4;  // i8 **, >= 0 reachable
constexpr u32 kMapRange = 0x0202E3E8;     // i8 **, nonzero in attack/staff range
constexpr u32 kMapFog = 0x0202E3EC;       // u8 **, nonzero visible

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
    bool overlay = false;  // BG2 shows the movement/range squares
    u32 cut = 0;
    // Four BG entries per map cell, in the guest's own order {TL, TR, BL, BR}.
    std::vector<u16> terrain, squares;
};

bool enabled = false;   // Widescreen: Fit to screen
bool tracking = false;  // scene model kept for Fit or for frame interpolation
Model latest, shown;
std::uint64_t epoch = ~0ull;
u32 cuts = 0;
int prev_cx = 0, prev_cy = 0, prev_chapter = -1;

// PutMapMetatile (080193E0): config entries plus palette bank 6 (visible) or
// 11 (fogged). PutLimitViewSquare (08019454): blue 0x4280 where the unit can
// move, else red/green 0x5280 in range. The 0x5284 variant only redraws a
// square the native ring already holds; margins draw each square once.
void build_cells(Model& m) {
    const size_t cells = size_t(m.w) * m.h * 4;
    m.terrain.assign(cells, 0);
    m.squares.assign(m.overlay ? cells : 0, 0);
    const u32 fog = rd32(kMapFog), movement = rd32(kMapMovement), range = rd32(kMapRange);
    for (int y = 0; y < m.h; ++y) {
        const u32 row = rd32(kMetatileRows + 4 * y);
        const u32 fog_row = fog ? rd32(fog + 4 * y) : 0;
        const u32 move_row = m.overlay ? rd32(movement + 4 * y) : 0;
        const u32 range_row = m.overlay ? rd32(range + 4 * y) : 0;
        for (int x = 0; x < m.w; ++x) {
            const u32 config = kTileConfig + 2 * (rd16(row + 2 * x) & 0x0FFC);
            const u16 bank = !fog_row || rd8(fog_row + x) ? 0x6000 : 0xB000;
            u16* cell = &m.terrain[(size_t(y) * m.w + x) * 4];
            for (int k = 0; k < 4; ++k) cell[k] = u16(rd16(config + 2 * k) + bank);
            if (!m.overlay) continue;
            u16 square = 0;
            if (move_row && sx8(rd8(move_row + x)) >= 0) square = 0x4280;
            else if (range_row && rd8(range_row + x)) square = 0x5280;
            if (!square) continue;
            u16* s = &m.squares[(size_t(y) * m.w + x) * 4];
            for (int k = 0; k < 4; ++k) s[k] = u16(square + k);
        }
    }
}

void build(Model& m) {
    m.valid = true;
    m.map = live_map();
    m.chapter = int(rd8(kChapter));
    if (!m.map) return;
    m.w = sx16(rd16(kMapSize));
    m.h = sx16(rd16(kMapSize + 2));
    if (m.w < 1 || m.w > 64 || m.h < 1 || m.h > 64) { m.map = false; return; }
    m.overlay = rd8(kBmFlags) & 1;
    // UpdateMapDisplay (080195F0) writes BG3 offset = camera - anchor * 16.
    m.cx = unwrap_near(sx16(rd16(kCamera)), unsigned(sx16(rd16(kAnchor)) * 16) + rd16(kBg3Offset), 512);
    m.cy = unwrap_near(sx16(rd16(kCamera + 2)), unsigned(sx16(rd16(kAnchor + 2)) * 16) + rd16(kBg3Offset + 2), 512);
    // Interpolation never spans a teleport, a chapter load or a restore.
    if (m.chapter != prev_chapter || std::abs(m.cx - prev_cx) > 16 || std::abs(m.cy - prev_cy) > 16) ++cuts;
    prev_chapter = m.chapter;
    prev_cx = m.cx;
    prev_cy = m.cy;
    m.cut = cuts;
    build_cells(m);
}

// Margin samples only; the native 240x160 always comes from guest VRAM.
// Coordinates are native-relative pixels without scroll.
int tile(int bg, int x, int y, u16* entry) {
    const Model& m = shown;
    if (!m.map || bg < 2 || (bg == 2 && !m.overlay)) return gba::kWsTilemapUnavailable;
    const int wx = x + m.cx, wy = y + m.cy;
    // Past the map edge the backdrop (palette 0 colour 0, black on maps) shows.
    if (wx < 0 || wy < 0 || wx >= m.w * 16 || wy >= m.h * 16) return gba::kWsTilemapUnavailable;
    const size_t i = (size_t(wy >> 4) * m.w + (wx >> 4)) * 4 + ((wy >> 3) & 1) * 2 + ((wx >> 3) & 1);
    const u16 v = bg == 3 ? m.terrain[i] : m.squares[i];
    if (!v) return gba::kWsTilemapUnavailable;
    *entry = v;
    return gba::kWsTilemapReplace;
}

// SyncHiOam (080032E0) runs from OnVBlank only after the main loop finished
// a frame, right after the display I/O, BG and palette flushes.
int on_flush(u32, int, ArmCpuState*) {
    if (tracking) build(latest);
    return 0;
}

void activate() {
    const char* aspect = gba_mod_option_value(kPackage, "widescreen", "aspect");
    enabled = aspect && std::strcmp(aspect, "fit") == 0;
    gba_mod_set_adaptive_view_enabled(enabled);
    gba_mod_set_view_width(enabled ? 284 : 0);
    tracking = tracking || enabled;
    gba_mod_set_function_hook_enabled(kFlushHook, tracking);
    std::fprintf(stderr, "[fire-emblem] widescreen=%s motion-scenes=%s\n",
                 enabled ? "fit" : "original", tracking ? "on" : "off");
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
    if (gba::g_ws_tilemap_provider == tile) {
        gba::g_ws_tilemap_provider = nullptr;
        gba::g_ws_authored_margin_layers = 0;
        gba::g_ws_pillarbox = 0;
    }
    gba_mod_set_adaptive_view_enabled(0);
    gba_mod_set_view_width(0);
}

void install(u32, u32) {
    if (!enabled) return;
    gba::g_ws_tilemap_provider = tile;
    gba::g_ws_authored_margin_layers = 1;
    gba::g_ws_pillarbox = !shown.map;
}

void update(const ExtendedViewFrameInfo* frame) {
    if (!tracking || !frame) return;
    if (frame->state_epoch != epoch) {
        // A restore: the last flush belongs to another timeline.
        epoch = frame->state_epoch;
        latest = {};
        ++cuts;
    }
    if (!latest.valid) build(latest);
    shown = latest;
    // The flush latch can be stale when another main loop (battle) took over.
    shown.map = shown.map && live_map();

    if (!enabled) return;
    gba::g_ws_pillarbox = !shown.map;
}

void frame_request(RunOptions::PresentationRequest* request) {
    if (!enabled) return;
    request->native_view = !shown.map;
    request->black_bars = request->native_view;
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
