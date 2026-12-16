cmake_minimum_required(VERSION 3.20)
project(FireEmblemRecomp VERSION 0.1.0 LANGUAGES C CXX)

set(GBARECOMP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/gbarecomp" CACHE PATH "GBA engine")
include("${GBARECOMP_ROOT}/cmake/GbaGame.cmake")

# symbols/ is importer output (tools/decomp/import-symbols.sh). Reviewed
# execution seeds live in a hand-owned overlay that re-importing never touches.
gbarecomp_add_game(${PROJECT_NAME}
    CONFIG game.toml
    CONFIG_OVERLAYS symbols/AE7E_symbols.toml config/AE7E_reviewed_seeds.toml
    SYMBOLS symbols/imported_symbols.tsv
    DATA_SYMBOLS symbols/imported_data_symbols.tsv
    SOURCES src/fire_emblem.cpp src/fe_view.cpp
    WINDOW_TITLE "Fire Emblem")
