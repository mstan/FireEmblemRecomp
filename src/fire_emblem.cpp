#include "game_entry.h"

namespace gbarecomp {
void configure_fire_emblem_view(RunOptions&);
std::uint32_t fire_emblem_motion_scene(const std::uint8_t*);
namespace {
void configure_fire_emblem(RunOptions& game, bool) {
    game.builtin_game_name = "Fire Emblem";
    game.builtin_rom_sha1 = "c735fdbb9e8abe19e0c6a44708df19acc962e204";
    game.builtin_rom_crc32 = 0x2a524221u;
    game.bios_free_supported = true;
    game.enable_rom_archives = true;
    game.mod_game_id = "fire-emblem-us";
    game.launcher_region = "USA";
    game.launcher_native_save_bytes = 32768;
    game.launcher_expose_widescreen = false;
    configure_fire_emblem_view(game);
    game.motion_scene = fire_emblem_motion_scene;
    game.motion_backgrounds = 0xC; // BG3 terrain and BG2 range; BG0/BG1 hold windows and text.
}
}

GameEntry game_entry() {
    return {configure_fire_emblem};
}
} // namespace gbarecomp
