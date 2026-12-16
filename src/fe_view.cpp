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
#include <climits>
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
constexpr u32 kProcPlayerPhase = 0x08B93374;
constexpr u32 kPlayerPhaseIdle = 0x0801C235; // +0x0C while waiting for input
constexpr u32 kProcTerrainWindow = 0x08CC2C00;
constexpr u32 kProcUnitWindow = 0x08CC2C60;  // minimug
constexpr u32 kProcGoalWindow = 0x08CC2D38;
constexpr u32 kProcBurstWindow = 0x08CC2CE8; // placed beside the cursor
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
constexpr u32 kBg3Tilemap = 0x02024460;   // gBg3Tm, 32x32 entries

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
// loop with no event backdrop and no world map. While events hold the display
// (lock_display) the map counts only if BG3 still shows it (see build).
// The corner windows (terrain, unit, goal) are the only BG0/BG1 content while
// the player phase waits for input with no cursor-placed window open.
struct Scene { bool map = false, hud = false, locked = false; };
Scene classify() {
    Scene s;
    if (rd32(kMainFunc) != kOnMain) return s;
    bool bm = false, backdrop = false, world = false, idle = false, corner = false, burst = false;
    for (u32 i = 0; i < 0x40; ++i) {
        const u32 proc = kProcs + i * 0x6C, script = rd32(proc);
        if (script == kProcBmMain) bm = true;
        else if (script == kProcEvent && sx8(rd8(proc + 0x4C)) != -1) backdrop = true;
        else if (script == kProcWorldMap) world = true;
        else if (script == kProcPlayerPhase) idle = rd32(proc + 0x0C) == kPlayerPhaseIdle;
        else if (script == kProcTerrainWindow || script == kProcUnitWindow || script == kProcGoalWindow) corner = true;
        else if (script == kProcBurstWindow) burst = true;
    }
    s.map = bm && !backdrop && !world;
    s.locked = rd8(kLockDisplay) != 0;
    s.hud = s.map && !s.locked && idle && corner && !burst;
    return s;
}
bool live_map() { return classify().map; }

// The state the guest flushed to the display at its last frame-ready VBlank.
struct Model {
    bool valid = false;
    bool map = false;
    int chapter = 0;
    int w = 0, h = 0;      // tiles
    int cx = 0, cy = 0;    // displayed camera, pixels
    bool overlay = false;  // BG2 shows the movement/range squares
    bool hud = false;      // BG0/BG1 hold only the corner windows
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

// Talk over the map, camera pans and other locked event scenes keep the map
// on BG3; backdrops, the status screen and other full-screen scenes replace
// it. Compare the guest's BG3 buffer with the model over the native view.
bool bg3_shows_map(const Model& m) {
    const int hofs = int(rd16(kBg3Offset)), vofs = int(rd16(kBg3Offset + 2));
    int inside = 0, match = 0;
    for (int ty = 0; ty < 20; ty += 3) {
        for (int tx = 0; tx < 30; tx += 3) {
            const int sx = tx * 8 + 4, sy = ty * 8 + 4;
            const int wx = sx + m.cx, wy = sy + m.cy;
            if (wx < 0 || wy < 0 || wx >= m.w * 16 || wy >= m.h * 16) continue;
            const u32 ring = (((sy + vofs) & 255) >> 3) * 32 + (((sx + hofs) & 255) >> 3);
            const size_t i = (size_t(wy >> 4) * m.w + (wx >> 4)) * 4 + ((wy >> 3) & 1) * 2 + ((wx >> 3) & 1);
            ++inside;
            match += rd16(kBg3Tilemap + 2 * ring) == m.terrain[i];
        }
    }
    return inside > 0 && match * 10 >= inside * 9;
}

void build(Model& m) {
    m.valid = true;
    const Scene scene = classify();
    m.map = scene.map;
    m.hud = scene.hud;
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
    if (scene.locked) m.map = bg3_shows_map(m);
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

// ---- Map sprites in the margins --------------------------------------------
//
// OAM can only hold 9 bits of X and 8 bits of Y, so every producer masks its
// coordinates. The guest's own culls are widened to the view (in display code
// only), the signed position each sprite was submitted with is recorded, and
// the OAM attribute hooks recover it per OAM slot.
constexpr auto kPutSpriteHook = "fire-emblem.fit.put-sprite";
constexpr auto kPutSpriteExtHook = "fire-emblem.fit.put-sprite-ext";
constexpr auto kPutOamHook = "fire-emblem.fit.put-oam";
constexpr auto kRectHook = "fire-emblem.fit.rect-on-screen";
constexpr auto kMuHook = "fire-emblem.fit.mu-display";
constexpr u32 kOamShadow = 0x03002930;   // gOam
constexpr u32 kOamHiPut = 0x03002F34;    // gOamHiPutIt
constexpr u32 kOamHiStart = 0x03000018;  // SyncHiOam source (gOam + Lo count)
constexpr u32 kSpriteAlloc = 0x03004190; // next free gSpriteList node
constexpr u32 kSpritePool = 0x02029C8C;  // gSpriteList, 0x80 x 0x10

struct Range { u32 begin, end; };
bool within(u32 pc, Range r) { return pc >= r.begin && pc < r.end; }
// World-space producers. PutUnitSprite* (also MU), PutMapCursor and the
// movement arrow reach PutSprite; PutUnitSpritesOam (SMS), the chapter-goal
// marker and the status icons call PutOamHiRam directly.
constexpr Range kUnitSprites{0x080260B4, 0x08026568};
constexpr Range kMapCursor{0x0801596C, 0x08015A5C};
constexpr Range kPathArrow{0x08030250, 0x0803030C};
// The moving unit: func_0806D148 masks GetMuDisplayPosition's result to
// 9/8 bits before handing it to func_08026308, which only it calls.
constexpr Range kMuSprite{0x08026308, 0x080263A0};
constexpr Range kSms{0x08025910, 0x08025A9C};
constexpr Range kGoalMarker{0x08025A9C, 0x08025B54};
constexpr Range kUnitIcons{0x08025B54, 0x08025F8C};
constexpr Range kLayerOam{0x08006A64, 0x08006A94};  // PutSpriteLayerOam
// Corner-window code (terrain, unit and goal windows): its sprites, such as
// the unit window's HP digits (func_08084FB4), move with their window.
constexpr Range kMapWindows{0x08084858, 0x08086700};

// Unsigned window tests `adds rT,#lo; ...; cmp rT,limit; bls/bhi` in the
// producers above (G:/Temp re: cullscan.py). The temporary is dead after the
// branch, so the add can carry the decision: 0 passes, 0x80000000 fails.
struct Cull { u32 pc; bool x; u8 reg; int lo, hi; };
constexpr Cull kCulls[] = {
    {0x0802593A, true , 1, -16, 240}, {0x08025948, false, 0, -32, 160}, // PutUnitSpritesOam
    {0x08025B06, true , 1, -16, 240}, {0x08025B12, false, 0, -16, 160}, // chapter goal marker
    {0x08025C74, true , 1, -16, 240}, {0x08025C84, false, 0, -16, 160}, // PutUnitSpriteIconsOam
    {0x08025CC8, true , 1, -16, 240}, {0x08025CD8, false, 0, -16, 160},
    {0x08025D1C, true , 0, -16, 240}, {0x08025D2A, false, 0, -16, 160},
    {0x08025D6C, true , 1, -16, 240}, {0x08025D7A, false, 0, -16, 160},
    {0x08025DD6, true , 1, -16, 240}, {0x08025DE2, false, 0, -16, 160},
    {0x08025E2A, true , 1, -16, 240}, {0x08025E38, false, 0, -16, 160},
    {0x08025EC6, true , 1, -16, 240}, {0x08025ED2, false, 0, -16, 160},
    {0x08025F2C, true , 1, -16, 240}, {0x08025F38, false, 0, -16, 160},
    {0x080260D6, true , 1, -16, 240}, {0x080260E2, false, 0, -32, 160}, // PutUnitSprite* family
    {0x080261C2, true , 1, -16, 240}, {0x080261CE, false, 0, -32, 160},
    {0x08026270, true , 1, -16, 240}, {0x0802627C, false, 0, -32, 160},
    {0x08026330, true , 1, -16, 240}, {0x0802633C, false, 0, -32, 160},
    {0x080263C4, true , 1, -16, 240}, {0x080263D0, false, 0, -32, 160},
    {0x080264A0, true , 1, -16, 240}, {0x080264AC, false, 0, -32, 160},
};

struct Margins { int l = 0, r = 0, t = 0, b = 0; };
Margins view;
bool widen = false;          // margins exist and the shown scene is a chapter map

struct Place { int x = 0, y = 0; bool world = false, window = false; };
std::array<Place, 128> node_place{};   // by gSpriteList node, this main-loop frame
std::array<Place, 128> oam_pending{}, oam_shown{};
Place submitted;             // last position a direct producer's cull accepted
struct { int x = 0, y = 0; } mu;  // signed position of the moving unit being drawn
int cull_x = 0;
int margin_used = 0, margin_budget = 0;  // admissions this frame, allowed next
int margin_entries = 0;                     // OAM entries spent on margin sprites
int sprite_flushes = 0;                     // flushes recorded since the last clear
// A restore can land mid-frame, so the first flush may carry OAM written
// before it; only the second one is fully attributed.
bool sprites_known() { return sprite_flushes >= 2; }

bool native_x(int x) { return x >= -16 && x <= 240; }
bool admit(bool native) {
    if (native) return true;
    if (margin_used >= margin_budget) return false;  // margin sprites go first
    ++margin_used;
    return true;
}
u32 decide(u32 value, bool pass) { return pass ? 0u - value : 0x80000000u - value; }

int cull(u32 pc, u32, u32* out) {
    if (!widen) return 0;
    for (const Cull& c : kCulls) {
        if (c.pc != pc) continue;
        int v = int(g_cpu.R[c.reg]);
        // func_08026308's arguments lost their sign; recover them exactly.
        if (c.pc == 0x08026330) v = unwrap_near(mu.x - 8, u32(v), 512);
        if (c.pc == 0x0802633C) v = unwrap_near(mu.y - 16, u32(v), 256);
        if (c.x) {
            cull_x = v;
            *out = decide(u32(v), v >= c.lo - view.l && v <= c.hi + view.r);
            return 1;
        }
        const bool inside = v >= c.lo - view.t && v <= c.hi + view.b;
        const bool pass = inside && admit(native_x(cull_x) && v >= c.lo && v <= c.hi);
        if (pass) submitted = {cull_x, v, true};
        *out = decide(u32(v), pass);
        return 1;
    }
    // GetMuDisplayPosition (0806CFFC) bounds for the moving unit; the
    // PutUnitSprite* cull it feeds still decides.
    switch (pc) {
    case 0x0806D100: *out = 0x10 + view.l; return 1;                   // x >= -16
    case 0x0806D10E: *out = (0x100 + view.r + 1) / 2; return 1;        // x <= 2 * imm
    case 0x0806D11E: *out = 0x10 + view.t; return 1;                   // y >= -16
    case 0x0806D12C: *out = 0xB0 + view.b; return 1;                   // y <= 0xB0
    default: return 0;
    }
}

int sprite_node(u32 address) {
    if (address < kSpritePool || address >= kSpritePool + 0x80 * 0x10) return -1;
    return int((address - kSpritePool) >> 4);
}

// PutSprite (080069F4): r1/r2 are the signed screen position before masking.
int on_put_sprite(u32, int, ArmCpuState* cpu) {
    const int node = sprite_node(rd32(kSpriteAlloc));
    if (node >= 0) {
        const u32 caller = cpu->R[14] & ~1u;
        const bool world = within(caller, kUnitSprites) || within(caller, kMapCursor) || within(caller, kPathArrow);
        Place p{int(cpu->R[1]), int(cpu->R[2]), world, within(caller, kMapWindows)};
        if (within(caller, kMuSprite)) {
            p.x = unwrap_near(mu.x, cpu->R[1], 512);
            p.y = unwrap_near(mu.y, cpu->R[2], 256);
        }
        node_place[node] = p;
    }
    return 0;
}

// func_0806D148 (moving-unit display), entry: the position its
// GetMuDisplayPosition call computes, before masking.
int on_mu_display(u32, int, ArmCpuState* cpu) {
    const u32 p = cpu->R[0];
    const int x = (sx16(rd16(p + 0x4C)) + sx16(rd16(p + 0x50))) >> 4;
    const int y = (sx16(rd16(p + 0x4E)) + sx16(rd16(p + 0x52))) >> 4;
    if (rd8(p + 0x3F) == 6) mu = {x, y};  // screen-space mode
    else mu = {x - sx16(rd16(kCamera)) + 8, y - sx16(rd16(kCamera + 2)) + 16};
    return 0;
}

// PutSpriteExt (08006A34) receives premasked coordinates; the PutUnitSprite*
// caller's cull still holds the signed ones.
int on_put_sprite_ext(u32, int, ArmCpuState* cpu) {
    const int node = sprite_node(rd32(kSpriteAlloc));
    if (node >= 0) node_place[node] = within(cpu->R[14] & ~1u, kUnitSprites) ? submitted : Place{};
    return 0;
}

// PutOamHiRam (08004388): every Hi OAM write. Attribute the slots it fills.
int on_put_oam(u32, int, ArmCpuState* cpu) {
    const u32 put = rd32(kOamHiPut);
    if (put < kOamShadow || put > kOamShadow + 0x400 || (put & 7)) return 0;
    const int start = int((put - kOamShadow) >> 3), count = int(rd16(cpu->R[2]));
    // PutOamHi has no bound check. Only margin sprites can push the frame
    // past 128 entries; skip such a write rather than overrun gOam.
    if (margin_used && start + count > 128) {
        cpu->R[15] = cpu->R[14] & ~1u;
        return 1;
    }
    const u32 caller = cpu->R[14] & ~1u;
    Place place;
    if (within(caller, kLayerOam)) {
        const int node = sprite_node(cpu->R[4]);
        if (node >= 0) place = node_place[node];
    } else if (within(caller, kSms) || within(caller, kGoalMarker) || within(caller, kUnitIcons)) {
        place = submitted;
    } else if (within(caller, kMapWindows)) {
        place = {int(cpu->R[0] & 0x1FF), int(cpu->R[1] & 0xFF), false, true};
    }
    for (int i = std::max(start, 0); i < std::min(start + count, 128); ++i) oam_pending[i] = place;
    if (place.world && !(native_x(place.x) && place.y >= -32 && place.y <= 160)) margin_entries += count;
    return 0;
}

// DrawPathArrow's only on-screen test (0803020C), signed bounds against the
// camera with register operands. Replaced while the view has margins.
int on_rect_on_screen(u32, int, ArmCpuState* cpu) {
    if (!widen) return 0;
    const int x = sx16(cpu->R[0]) - sx16(rd16(kCamera)), y = sx16(cpu->R[1]) - sx16(rd16(kCamera + 2));
    const int w = int(cpu->R[2] & 0xFF), h = int(cpu->R[3] & 0xFF);
    const bool inside = y > -h - view.t && y <= 0x9F + view.b && x > -w - view.l && x <= 0xEF + view.r;
    const bool native = y > -h && y <= 0x9F && x > -w && x <= 0xEF;
    cpu->R[0] = inside && admit(native);
    cpu->R[15] = cpu->R[14] & ~1u;
    return 1;
}

void flush_sprites() {
    oam_shown = oam_pending;
    ++sprite_flushes;
    oam_pending.fill(Place{});
    const u32 start = rd32(kOamHiStart), put = rd32(kOamHiPut);
    const int lo = start >= kOamShadow && start <= kOamShadow + 0x400 ? int(start - kOamShadow) >> 3 : 0;
    const int used = put >= start && put <= kOamShadow + 0x400 ? int(put - start) >> 3 : 0;
    // Room for the margins next frame: what the native view did not use this
    // frame, less a reserve for UI that may open. Counted in sprites; most
    // map sprites take one OAM entry, the cursor four.
    margin_budget = std::max(0, 128 - lo - std::max(0, used - margin_entries) - 16);
    margin_used = margin_entries = 0;
}

constexpr int kObjWidth[3][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}};
int obj_x(int index, u16 a0, u16 a1, u16, int* x) {
    if (!shown.map || index < 0 || index >= 128) return 0;
    const Place& p = oam_shown[size_t(index)];
    const int raw = a1 & 511;
    if (p.window && shown.hud) {
        const int sx = raw >= 256 ? raw - 512 : raw;
        *x = sx + ((p.x >= 256 ? p.x - 512 : p.x) < 120 ? -view.l : view.r);
        return 1;
    }
    if (p.world) {
        *x = unwrap_near(p.x, unsigned(raw), 512);
        return 1;
    }
    // Screen-space sprites keep their hardware placement, but ones parked
    // entirely outside the native view stay hidden.
    const int shape = std::min(a0 >> 14, 2);
    const int w = kObjWidth[shape][a1 >> 14] << ((a0 & 0x300) == 0x300 ? 1 : 0);
    const int sx = raw >= 256 ? raw - 512 : raw;
    if (sx + w <= 0 || sx >= 240) { *x = -4096; return 1; }
    return 0;
}
int obj_y(int index, u16 a0, u16, u16, int* y) {
    if (!shown.map || index < 0 || index >= 128) return 0;
    const Place& p = oam_shown[size_t(index)];
    if (p.window && shown.hud) {
        const int raw = a0 & 255, sy = raw >= 192 ? raw - 256 : raw;
        *y = sy + ((p.y >= 192 ? p.y - 256 : p.y) < 80 ? -view.t : view.b);
        return 1;
    }
    if (!p.world) return 0;  // native rows only
    *y = unwrap_near(p.y, a0 & 255u, 256);
    return 1;
}

void clear_sprites() {
    sprite_flushes = 0;
    node_place.fill(Place{});
    oam_pending.fill(Place{});
    oam_shown.fill(Place{});
    submitted = {};
    margin_used = margin_budget = margin_entries = 0;
}
// Corner windows: each quadrant of BG0/BG1 moves with its view corner. The
// windows never cross the native centre lines; the gap between the moved
// halves is empty and shows the map beneath.
int split(int v, int half, int before, int after) {
    if (v < half - before) return v + before;
    if (v >= half + after) return v - after;
    return INT32_MIN;
}
int hud(int, int x, int y, int* sx, int* sy) {
    if (!shown.hud) return 0;
    const int ox = split(x, 120, view.l, view.r), oy = split(y, 80, view.t, view.b);
    if (ox == INT32_MIN || oy == INT32_MIN) return -1;
    if (ox == x && oy == y) return 0;
    *sx = ox;
    *sy = oy;
    return 1;
}

// SyncHiOam (080032E0) runs from OnVBlank only after the main loop finished
// a frame, right after the display I/O, BG and palette flushes.
int on_flush(u32, int, ArmCpuState*) {
    if (tracking) build(latest);
    if (enabled) flush_sprites();
    return 0;
}

void enable_sprite_hooks(bool on) {
    for (const char* id : {kPutSpriteHook, kPutSpriteExtHook, kPutOamHook, kRectHook, kMuHook})
        gba_mod_set_function_hook_enabled(id, on);
}

void activate() {
    const char* aspect = gba_mod_option_value(kPackage, "widescreen", "aspect");
    enabled = aspect && std::strcmp(aspect, "fit") == 0;
    gba_mod_set_adaptive_view_enabled(enabled);
    gba_mod_set_view_width(enabled ? 284 : 0);
    tracking = tracking || enabled;
    gba_mod_set_function_hook_enabled(kFlushHook, tracking);
    enable_sprite_hooks(enabled);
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
    widen = false;
    clear_sprites();
    if (g_runtime_thumb_alu_imm_override == cull) g_runtime_thumb_alu_imm_override = nullptr;
    if (gba::g_ws_tilemap_provider == tile) {
        gba::g_ws_tilemap_provider = nullptr;
        gba::g_ws_obj_attr_x_provider = nullptr;
        gba::g_ws_obj_attr_y_provider = nullptr;
        gba::g_ws_bg_xy_provider = nullptr;
        gba::g_ws_bg_xy_provider_layers = 0xF;
        gba::g_ws_authored_margin_layers = 0;
        gba::g_ws_pillarbox = 0;
    }
    gba_mod_set_adaptive_view_enabled(0);
    gba_mod_set_view_width(0);
}

void install(u32, u32) {
    if (!enabled) return;
    g_runtime_thumb_alu_imm_override = cull;
    gba::g_ws_tilemap_provider = tile;
    gba::g_ws_obj_attr_x_provider = obj_x;
    gba::g_ws_obj_attr_y_provider = obj_y;
    gba::g_ws_bg_xy_provider = hud;
    gba::g_ws_bg_xy_provider_layers = 0x3;
    gba::g_ws_authored_margin_layers = 1;
    gba::g_ws_pillarbox = !shown.map;
}

void update(const ExtendedViewFrameInfo* frame) {
    if (!tracking || !frame) return;
    if (frame->state_epoch != epoch) {
        // A restore: the last flush belongs to another timeline.
        epoch = frame->state_epoch;
        latest = {};
        clear_sprites();
        ++cuts;
    }
    if (!latest.valid) build(latest);
    shown = latest;
    // The flush latch can be stale when another main loop (battle) took over.
    shown.map = shown.map && live_map();
    // After a restore the window sprites are unattributed until the next
    // flush; keep the windows native for that frame so digits stay attached.
    shown.hud = shown.hud && shown.map && (sprites_known() || !enabled);

    if (!enabled) return;
    // Activation passes clear the providers; the runtime calls the init hook
    // only once per process, so a re-enabled package installs them here.
    if (gba::g_ws_tilemap_provider != tile) install(0, 0);
    gba::g_ws_pillarbox = !shown.map;
    view = {int(frame->extra_left), int(frame->extra_right), int(frame->extra_top), int(frame->extra_bottom)};
    widen = shown.map && (view.l | view.r | view.t | view.b) != 0;
}

void frame_request(RunOptions::PresentationRequest* request) {
    if (!enabled) return;
    request->native_view = !shown.map;
    request->black_bars = request->native_view;
}

GBA_MOD_CONSTRUCTOR(register_fire_emblem_view) {
    gba_mod_register_function_entry_plugin(kFlushHook, 0x080032E0u, 1, on_flush);
    gba_mod_register_function_entry_plugin(kPutSpriteHook, 0x080069F4u, 1, on_put_sprite);
    gba_mod_register_function_entry_plugin(kPutSpriteExtHook, 0x08006A34u, 1, on_put_sprite_ext);
    gba_mod_register_function_entry_plugin(kPutOamHook, 0x08004388u, 1, on_put_oam);
    gba_mod_register_function_entry_plugin(kRectHook, 0x0803020Cu, 1, on_rect_on_screen);
    gba_mod_register_function_entry_plugin(kMuHook, 0x0806D148u, 1, on_mu_display);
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
