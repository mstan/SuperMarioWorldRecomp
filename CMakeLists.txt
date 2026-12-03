cmake_minimum_required(VERSION 3.24)
project(SuperMarioWorldSNESRecomp LANGUAGES C CXX)
include("${CMAKE_CURRENT_SOURCE_DIR}/snesrecomp/cmake/SnesGame.cmake")
file(GLOB SMW_OVERRIDE_SOURCES CONFIGURE_DEPENDS overrides/*/*.c)
set(SMW_TITLE_SOURCES
    src/main.c
    src/smw_replay.c
    src/smw_00.c
    src/gen_stubs.c
    src/smw_cpu_infra.c
    src/smw_rtl.c
    src/smw_video.c
    src/smw_renderer.c
    src/smw_renderer_hooks.c
    src/smw_spc_player.c
    src/mods/falcon/falcon_locomotion.c
    src/mods/falcon/captain_falcon_foreign.c
    src/mods/falcon/smw_falcon_combat_policy.c
    src/mods/falcon/smw_falcon_combat_apply.c
    src/mods/falcon/falcon_presentation.c
    src/mods/falcon/smw_falcon_audio.c
    src/mods/falcon/smw_falcon_presentation_runtime.c
    src/mods/smw_falcon_plugin.c
    src/mods/smw_widescreen_plugin.c
    src/mods/smw_msu1_plugin.c
    src/mods/smw_coop_plugin.c
    src/mods/coop/coop_session.c
    src/mods/coop/coop_state.c
    src/mods/coop/coop_guest.c
    src/mods/coop/coop_machine.c
    src/mods/coop/coop_runtime.c
    src/mods/coop/coop_storage.c
    src/mods/coop/coop_simulation.c
    src/mods/coop/coop_terrain.c
    src/mods/coop/coop_presentation.c
)
if(SNESRECOMP_ENABLE_LUA)
    list(APPEND SMW_TITLE_SOURCES src/lua_fire_stream.c)
endif()
snesrecomp_add_game(SuperMarioWorldSNESRecomp TIER2
    SOURCES ${SMW_TITLE_SOURCES} ${SMW_OVERRIDE_SOURCES}
    INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}"
    DEFINITIONS SMW_DISABLE_LM=1 SMW_RASTER_TRACK_WRITES=1
    IDENTITY_SOURCES src/main.c src/smw_replay.c)
