cmake_minimum_required(VERSION 3.20)
set(PSXRECOMP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/psxrecomp" CACHE PATH
    "Path to psxrecomp")
if(NOT EXISTS "${PSXRECOMP_ROOT}/runtime/runtime.cmake")
    message(FATAL_ERROR
        "PSXRecomp runtime is missing: ${PSXRECOMP_ROOT}/runtime/runtime.cmake\n"
        "This project expects the psxrecomp framework checkout at ${PSXRECOMP_ROOT}.\n"
        "Run: git submodule update --init --recursive\n"
        "If psxrecomp/ is not a submodule, set -DPSXRECOMP_ROOT=<path-to-psxrecomp>.")
endif()

project(BishiBashiSpecialNX LANGUAGES C CXX)

# --- Opt-in product surfaces (OFF by default in the framework) -------------
# Scaffold prompts / flags fill these. Without recomp-ui, PSX_RECOMP_UI is OFF.
# The wizard (WIZARD_CMAKE_BLOCK / ENABLE_SETUP_WIZARD) is the first-run disc
# picker; releases are compiled from the committed generated/ C, so it never
# needs to generate or rebuild anything on a player's machine.
set(PSX_RECOMP_UI OFF CACHE BOOL
    "No recomp-ui submodule in this scaffold" FORCE)
# Full netplay UI — enable after adding recomp-ui + testing:
# if(EXISTS "${PSXRECOMP_ROOT}/lib/recomp-net/CMakeLists.txt")
#     set(PSX_NETPLAY ON CACHE BOOL "…" FORCE)
# endif()
# First-run setup wizard — enable after testing:
# set(PSX_SETUP_WIZARD ON CACHE BOOL "…" FORCE)
# Horizon has no dynamic loader (no libdl); overlays are linked statically.
if(NINTENDO_SWITCH)
    set(CMAKE_DL_LIBS "")
    # devkitPro's Switch.cmake makes Release "-g -O2". Full speed on the
    # console was measured with -O3, as on the other platforms.
    set(CMAKE_C_FLAGS_RELEASE "-O3 -DNDEBUG")
    set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG")
endif()
include("${PSXRECOMP_ROOT}/runtime/runtime.cmake")

# This project's own mod catalog. The FRAMEWORK stages it -- together with its
# builtin psx.* packages -- into <exe-dir>/mods/bundled, and refuses to
# configure if a catalog exists here but is not declared. Never copy it by
# hand: five titles did, and framework 4cc04be3's rename of the staged
# directory broke all five silently (bead beads-eio.3.101).
set(PSX_PRELOADED_MODS "${CMAKE_CURRENT_SOURCE_DIR}/mods/preloaded")
if(NOT IS_DIRECTORY "${PSX_PRELOADED_MODS}")
    set(PSX_PRELOADED_MODS "NONE")
endif()
psxrecomp_add_game_runtime(psx-runtime
    PRELOADED_MODS_DIR "${PSX_PRELOADED_MODS}"
    # ENABLE_NETPLAY_IF_PRESENT
    # NETPLAY_LOBBY_URL "ws://netplay.retcomm.net:8765"
    # ENABLE_SETUP_WIZARD
    WINDOW_TITLE "Bishi Bashi Special"
    DEFAULT_GAME_CONFIG_PATH "game.toml"
    # AOT overlays (BISHI1.EXE + BISHI2.EXE) from aot/overlays.json. Keep it
    # above GEN_FULL_GLOB: a list argument would swallow it as another source.
    GAME_OVERLAY_STATIC_C "${CMAKE_CURRENT_SOURCE_DIR}/generated/overlays_static.c"
    MAX_PLAYERS 5
    # LAUNCHER_BOXART "${CMAKE_CURRENT_SOURCE_DIR}/launcher_assets/img/boxart.tga"
    APP_ICON "${CMAKE_CURRENT_SOURCE_DIR}/assets/psxrecomp.ico"
    # Committed game C (psxrecomp_cli.py generate; git add generated). Release
    # CI configures with -DPSXRECOMP_REQUIRE_GAME_C=ON so a checkout without
    # it fails instead of building a setup host.
    GEN_MARKER "generated/SLES_025.37_dispatch.c"
    GEN_FULL_GLOB "generated/SLES_025.37_full_*.c"
    # CODEGEN_SETUP_SOURCES — add with recomp-ui / wizard later
)

# One controller per multitap seat (sideways Joy-Cons on the Switch).
target_sources(psx-runtime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/bbs_input.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/bbs_mods.c")

# The port's menus and updater, part of the deko3d build (the Switch, and the
# PC stand-in). Their picture and music are linked into the program, so an
# update is the one .nro.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" _BBS_VERSION)
string(STRIP "${_BBS_VERSION}" _BBS_VERSION)
set(BBS_UPDATE_REPO "aryajf/bishi-bashi-special-nx" CACHE STRING
    "GitHub repository the Update Game menu reads releases from")
function(bbs_add_menu)
    set(_src "${CMAKE_CURRENT_SOURCE_DIR}/src/bbs_menu.c" "${CMAKE_CURRENT_SOURCE_DIR}/src/bbs_update.c")
    set(_art "${CMAKE_CURRENT_SOURCE_DIR}/assets/menu")
    target_sources(psx-runtime PRIVATE ${_src})
    set_source_files_properties(${_src} PROPERTIES
        COMPILE_DEFINITIONS "BBS_DEKO3D=1;BBS_VERSION=\"${_BBS_VERSION}\";BBS_UPDATE_REPO=\"${BBS_UPDATE_REPO}\""
        INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/switch/deko3d;${PSXRECOMP_ROOT}/runtime/include;${PSXRECOMP_ROOT}/runtime/third_party"
        COMPILE_OPTIONS "-Wa,-I${_art};-Wall")
    set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/src/bbs_menu.c" PROPERTIES
        OBJECT_DEPENDS "${_art}/background.jpg;${_art}/music.mp3")
    target_include_directories(psx-runtime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
endfunction()

# Test only: the Switch's deko3d renderer on a PC, with its GPU library played
# by OpenGL (tests/dk_shim/dk_shim.c).
option(BBS_DEKO3D_SHIM "Run the deko3d renderer on this PC (testing)" OFF)
if(BBS_DEKO3D_SHIM AND NOT NINTENDO_SWITCH)
    set(_dk_out "${CMAKE_CURRENT_BINARY_DIR}/dksh")
    file(MAKE_DIRECTORY "${_dk_out}")
    foreach(_sh geo.vert geo.frag tex.vert tex.frag blit.vert blit.frag pack.frag
                present.vert present.frag ambient.frag)
        string(REPLACE "." "_" _dk_name "${_sh}")
        configure_file("${CMAKE_CURRENT_SOURCE_DIR}/switch/deko3d/${_sh}" "${_dk_out}/${_dk_name}.dksh" COPYONLY)
    endforeach()
    target_sources(psx-runtime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/switch/deko3d/gpu_dk_renderer.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/dk_shim/dk_shim.c")
    file(GLOB _dk_sh "${_dk_out}/*.dksh")
    # Per file, so that switching this on does not rebuild the whole game.
    set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/switch/deko3d/gpu_dk_renderer.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/dk_shim/dk_shim.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/bbs_input.c" "${PSXRECOMP_ROOT}/runtime/src/main.cpp"
        "${PSXRECOMP_ROOT}/runtime/src/gpu_vk_renderer.c"
        PROPERTIES COMPILE_DEFINITIONS "BBS_DEKO3D=1;BBS_DEKO3D_SHIM=1"
        INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/switch/deko3d;${CMAKE_CURRENT_SOURCE_DIR}/tests/dk_shim/include;${PSXRECOMP_ROOT}/runtime/src")
    set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/switch/deko3d/gpu_dk_renderer.c"
        PROPERTIES OBJECT_DEPENDS "${_dk_sh}" COMPILE_OPTIONS "-Wa,-I${_dk_out};-Wall")
    bbs_add_menu()
    target_link_libraries(psx-runtime PRIVATE GL mpg123 curl)
endif()

# Nintendo Switch (devkitPro's Switch.cmake toolchain): Horizon platform layer
# and the .nro. See switch/switch_platform.c for what the wraps are for.
if(NINTENDO_SWITCH)
    target_sources(psx-runtime PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/switch/switch_platform.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/switch/switch_terminate.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/switch/deko3d/gpu_dk_renderer.c")
    # deko3d renderer: shaders through uam, then linked into the program.
    find_program(BBS_UAM uam HINTS "$ENV{DEVKITPRO}/tools/bin" /opt/devkitpro/tools/bin REQUIRED)
    set(_dk_out "${CMAKE_CURRENT_BINARY_DIR}/dksh")
    file(MAKE_DIRECTORY "${_dk_out}")
    set(_dk_shaders "")
    foreach(_sh geo.vert geo.frag tex.vert tex.frag blit.vert blit.frag pack.frag
                present.vert present.frag ambient.frag)
        string(REPLACE "." "_" _dk_name "${_sh}")
        string(REGEX REPLACE ".*\\." "" _dk_stage "${_sh}")
        add_custom_command(OUTPUT "${_dk_out}/${_dk_name}.dksh"
            COMMAND "${BBS_UAM}" -s ${_dk_stage} -o "${_dk_out}/${_dk_name}.dksh"
                    "${CMAKE_CURRENT_SOURCE_DIR}/switch/deko3d/${_sh}"
            DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/switch/deko3d/${_sh}" VERBATIM)
        list(APPEND _dk_shaders "${_dk_out}/${_dk_name}.dksh")
    endforeach()
    set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/switch/deko3d/gpu_dk_renderer.c"
        PROPERTIES OBJECT_DEPENDS "${_dk_shaders}" COMPILE_OPTIONS "-Wa,-I${_dk_out};-Wall")
    target_compile_definitions(psx-runtime PRIVATE BBS_DEKO3D=1)
    target_include_directories(psx-runtime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/switch/deko3d"
        "${PSXRECOMP_ROOT}/runtime/src")
    target_link_options(psx-runtime PRIVATE
        "-Wl,--wrap=main" "-Wl,--wrap=rename" "-Wl,--wrap=getcwd"
        "-Wl,--wrap=pthread_create" "-Wl,--wrap=abort"
        "-Wl,--wrap=SDL_CreateWindow" "-Wl,--wrap=SDL_SetWindowSize"
        "-Wl,--wrap=SDL_EGL_CreateSurface" "-Wl,--wrap=SDL_EGL_DestroySurface")
    # Direct GL calls resolve through libGLESv2's exports (Mesa dispatch).
    bbs_add_menu()
    target_link_libraries(psx-runtime PRIVATE curl mpg123 z GLESv2 glapi drm_nouveau deko3d nx)
    nx_generate_nacp(OUTPUT bishi-bashi-special-nx.nacp
        NAME "Bishi Bashi Special"
        AUTHOR "Javscode"
        VERSION "${_BBS_VERSION}")
    set(_bbs_icon "${CMAKE_CURRENT_SOURCE_DIR}/switch/icon.jpg")
    if(EXISTS "${_bbs_icon}")
        message(STATUS "Switch icon: ${_bbs_icon}")
        set(_bbs_icon_args ICON "${_bbs_icon}")
    else()
        message(STATUS "Switch icon: libnx default")
        set(_bbs_icon_args "")
    endif()
    nx_create_nro(psx-runtime
        OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/bishi-bashi-special-nx.nro"
        NACP bishi-bashi-special-nx.nacp
        ${_bbs_icon_args})
endif()

# Stage runtime configs next to the exe for direct build/ launches. Only copy
# files that exist — never fail POST_BUILD when game_options.toml is absent.
foreach(_PSX_RUNTIME_CONFIG game.toml game_options.toml)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_PSX_RUNTIME_CONFIG}")
        add_custom_command(TARGET psx-runtime POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/${_PSX_RUNTIME_CONFIG}"
                "$<TARGET_FILE_DIR:psx-runtime>/${_PSX_RUNTIME_CONFIG}"
            COMMENT "Staging ${_PSX_RUNTIME_CONFIG}"
            VERBATIM)
    endif()
endforeach()
