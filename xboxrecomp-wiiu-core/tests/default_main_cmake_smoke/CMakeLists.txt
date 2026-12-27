add_library(game_recomp STATIC ../default_main_smoke/program.c)
target_include_directories(game_recomp PRIVATE "${XBOXRECOMP_DIR}/src/apu")
