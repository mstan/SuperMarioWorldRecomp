cmake_minimum_required(VERSION 3.24)
project(SuperMarioWorldSNESRecomp LANGUAGES C CXX)
set(SNESRECOMP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/snesrecomp" CACHE PATH "Shared engine checkout")
include("${SNESRECOMP_ROOT}/cmake/SnesGame.cmake")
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
set(SMW_TARGET SuperMarioWorldSNESRecomp)
set(SMW_METADATA "${CMAKE_CURRENT_SOURCE_DIR}/title.json")
set(SMW_DEFINITIONS SMW_DISABLE_LM=1 SMW_RASTER_TRACK_WRITES=1)
if(SNESRECOMP_SELECTED_EXECUTABLE STREQUAL "SuperMarioWorldCoopSNESRecomp")
    if(SNESRECOMP_ENABLE_LUA)
        message(FATAL_ERROR "Lua fire stream and the IPS co-op cartridge cannot be combined")
    endif()
    set(SMW_TARGET SuperMarioWorldCoopSNESRecomp)
    set(SMW_METADATA "${CMAKE_CURRENT_SOURCE_DIR}/title-coop.json")
    list(APPEND SMW_TITLE_SOURCES src/coop_patch.c)
    list(APPEND SMW_DEFINITIONS SMW_COOP_BUILD=1)
endif()
snesrecomp_add_game(${SMW_TARGET} TIER2 METADATA "${SMW_METADATA}"
    SOURCES ${SMW_TITLE_SOURCES} ${SMW_OVERRIDE_SOURCES}
    INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}"
    DEFINITIONS ${SMW_DEFINITIONS}
    IDENTITY_SOURCES src/main.c src/smw_replay.c)
if(SMW_TARGET STREQUAL "SuperMarioWorldCoopSNESRecomp")
    snesrecomp_target_content_packs(${SMW_TARGET})
endif()
