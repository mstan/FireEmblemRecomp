#include "game_entry.h"

namespace gbarecomp {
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
}
}

GameEntry game_entry() {
    return {configure_fire_emblem};
}
} // namespace gbarecomp
