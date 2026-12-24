cmake_minimum_required(VERSION 3.20)
project(punisher-port C CXX)

# ccache, when installed: the generated code is large and mostly unchanged between builds.
find_program(CCACHE_PROGRAM ccache)
if(CCACHE_PROGRAM)
    set(CMAKE_C_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
    set(CMAKE_CXX_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

# The recompiled code is generated from the user's own copy of the game.
set(PUN_EXE "${CMAKE_SOURCE_DIR}/gamedata/pc/pun.exe" CACHE FILEPATH "Path to the retail pun.exe")
if(NOT EXISTS "${PUN_EXE}")
    message(FATAL_ERROR "pun.exe not found at ${PUN_EXE}; pass -DPUN_EXE=/path/to/pun.exe")
endif()

# The port's version: the one place it is set. Vita releases are tagged v<this> on
# PUN_UPDATE_REPO (docs/VITA_RELEASE.md); the update check installs a release only when
# its version is higher, so raise it for every release. major.minor.patch, each 0-9 for
# minor and patch (the Vita's APP_VER is NN.NN: 0.1.0 -> 00.10, 1.2.3 -> 01.23).
set(PUN_PORT_VERSION "0.5.0")
set(PUN_UPDATE_REPO "HenryKun55/punisher-vita" CACHE STRING "GitHub owner/repo whose releases the Vita update check reads")
if(NOT PUN_PORT_VERSION MATCHES "^([0-9]+)\\.([0-9])\\.([0-9])$")
    message(FATAL_ERROR "PUN_PORT_VERSION must be major.minor.patch with one-digit minor and patch")
endif()
math(EXPR PUN_VERSION_MAJOR "${CMAKE_MATCH_1}")
if(PUN_VERSION_MAJOR LESS 10)
    set(PUN_VERSION_MAJOR "0${PUN_VERSION_MAJOR}")
endif()
set(PUN_APP_VER "${PUN_VERSION_MAJOR}.${CMAKE_MATCH_2}${CMAKE_MATCH_3}")

if(DEFINED VITA_ELF_CREATE)
    # PlayStation Vita (vitasdk toolchain file).
    set(VITA TRUE)
    include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)
    set(VITA_TITLEID "PUNR00001" CACHE STRING "Vita title id")
    # ATTRIBUTE2=12: the extended memory mode (about 109 MiB more main memory). The
    # game's 160 MiB of guest memory, the host side and vitaGL do not fit without it.
    set(VITA_MKSFOEX_FLAGS "${VITA_MKSFOEX_FLAGS} -d ATTRIBUTE2=12")
    set(VITA_VERSION "${PUN_APP_VER}")
    add_compile_definitions(__vita__)
    add_compile_options(-mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -fno-short-enums
                        -ffunction-sections -fdata-sections -fno-pic -fno-pie)
    add_link_options(-Wl,-q -Wl,--gc-sections -static -fno-short-enums -Wl,--no-warn-mismatch -Wl,-z,noexecstack)
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(GEN_DIR "${CMAKE_BINARY_DIR}/gen")
file(GLOB RECOMP_TOOLS "${CMAKE_SOURCE_DIR}/tools/recomp/*.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${RECOMP_TOOLS} "${PUN_EXE}")
# Diagnostic entry probes (hex guest addresses), e.g. -DPUN_PROBES="497620 4E7960".
set(PUN_PROBES "" CACHE STRING "Guest functions to instrument with rt_probe")
# Stack slots in C locals (tools/recomp/locals.py): "all" or hex function addresses.
# Default: the three collision tree walkers (difftest exact; -1.0 ms at 240 MHz in
# mission 4's fight). "" turns it off.
set(PUN_RECOMP_LOCALS "55a470 589cd0 57eca0" CACHE STRING "Functions whose stack slots become C locals")

message(STATUS "Recompiling ${PUN_EXE}")
execute_process(
    COMMAND ${CMAKE_COMMAND} -E env "PUN_PROBES=${PUN_PROBES}" "PUN_RECOMP_LOCALS=${PUN_RECOMP_LOCALS}"
            "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/recomp/gen.py" "${PUN_EXE}" "${GEN_DIR}"
    RESULT_VARIABLE GEN_RESULT
    OUTPUT_VARIABLE GEN_OUTPUT)
if(NOT GEN_RESULT EQUAL 0)
    message(FATAL_ERROR "recompiler failed:\n${GEN_OUTPUT}")
endif()
message(STATUS "${GEN_OUTPUT}")

file(STRINGS "${GEN_DIR}/files.txt" GEN_FILES)
list(TRANSFORM GEN_FILES PREPEND "${GEN_DIR}/")

add_library(pun_recomp STATIC ${GEN_FILES})
target_include_directories(pun_recomp PUBLIC runtime/include "${GEN_DIR}")
# Guest code relies on x86 semantics: wrapping signed arithmetic, type punning
# and signed char. Without these, GCC (Vita) and clang (macOS) optimize the
# recompiled code differently.
# -O2 by default; -Os makes a smaller eboot (the generated code is most of it).
set(PUN_RECOMP_OPT "-O2" CACHE STRING "Optimization flag of the generated code")
target_compile_options(pun_recomp PRIVATE -Wall -Wextra ${PUN_RECOMP_OPT} -fwrapv -fno-strict-aliasing -fsigned-char
                       -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable)
# Generated-code variants (see runtime/include/recomp.h). PUN_X87_FLOAT trades x87
# exactness for speed; PUN_X87_CHECK verifies the static x87 stack analysis.
option(PUN_X87_FLOAT "Single-precision x87 registers in generated code (faster, inexact)" OFF)
option(PUN_X87_CHECK "Check statically derived x87 stack effects at run time" OFF)
if(PUN_X87_FLOAT)
    target_compile_definitions(pun_recomp PRIVATE PUN_X87_FLOAT)
endif()
if(PUN_X87_CHECK)
    target_compile_definitions(pun_recomp PRIVATE PUN_X87_CHECK)
endif()

file(GLOB RUNTIME_SOURCES CONFIGURE_DEPENDS runtime/src/*.c)
file(GLOB SHIM_SOURCES CONFIGURE_DEPENDS shim/src/*.c)

# The port's menu art (tools/make_menu_art.py: button glyphs, the Vita diagram,
# icons, the Oswald font), drawn at build time into a C file.
set(PUN_MENU_ART "${CMAKE_BINARY_DIR}/menu_art_data.c")
add_custom_command(OUTPUT "${PUN_MENU_ART}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/make_menu_art.py" "${PUN_MENU_ART}"
    DEPENDS "${CMAKE_SOURCE_DIR}/tools/make_menu_art.py" "${CMAKE_SOURCE_DIR}/platform/vita/fonts/Oswald.ttf"
    COMMENT "Drawing the menu art (Pillow)")

add_executable(punisher ${RUNTIME_SOURCES} ${SHIM_SOURCES} "${PUN_MENU_ART}")
target_include_directories(punisher PRIVATE runtime/include shim/include "${GEN_DIR}")
target_compile_options(punisher PRIVATE -Wall -Wextra -fwrapv -fno-strict-aliasing -fsigned-char)
target_compile_definitions(punisher PRIVATE PUN_PORT_VERSION="${PUN_PORT_VERSION}")
# The port's Brazilian Portuguese text (shim/src/lang.c): lang/ beside the executable
# (app0:lang/ in the vpk).
# Also lang/textures: our text over the game's textures with story text in pt-BR
# (texture_files.c, drawn by tools/lang/make_textures.py).
file(GLOB PUN_LANG_TEXTURES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/data/lang/textures/*.png")
add_custom_target(pun_lang ALL
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/data/lang/pt_br.txt"
            "${CMAKE_BINARY_DIR}/lang/pt_br.txt"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/lang/textures"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${PUN_LANG_TEXTURES} "${CMAKE_BINARY_DIR}/lang/textures/")
add_dependencies(punisher pun_lang)
# Generic check of the native functions (runtime/src/difftest.c): both versions run
# on the same state and are compared. Diagnostic build (no PUN_PROFILE / PUN_WATCH).
option(PUN_DIFFTEST "Compare every native function with its recompiled code" OFF)
if(PUN_DIFFTEST)
    target_compile_definitions(pun_recomp PUBLIC PUN_DIFFTEST)
    target_compile_definitions(punisher PRIVATE PUN_DIFFTEST)
endif()

# Sampling profiler (runtime/src/profile.c). No cost when OFF.
option(PUN_PROFILE "Build with the sampling profiler" OFF)
if(PUN_PROFILE)
    target_compile_definitions(pun_recomp PUBLIC PUN_PROFILE)
    target_compile_definitions(punisher PRIVATE PUN_PROFILE)
    # Call counts of every generated function (calls.txt beside the profile).
    option(PUN_CALLCOUNT "Count the calls of every generated function" OFF)
    if(PUN_CALLCOUNT)
        target_compile_definitions(pun_recomp PUBLIC PUN_CALLCOUNT)
        target_compile_definitions(punisher PRIVATE PUN_CALLCOUNT)
    endif()
    # Store watch (runtime/include/recomp.h RT_WATCH): who writes a watched range.
    option(PUN_WATCH "Report the guest functions storing into a watched range" OFF)
    if(PUN_WATCH)
        target_compile_definitions(pun_recomp PUBLIC PUN_WATCH)
        target_compile_definitions(punisher PRIVATE PUN_WATCH)
    endif()
endif()

if(VITA)
    target_include_directories(punisher PRIVATE "$ENV{VITASDK}/arm-vita-eabi/include/SDL2")
    # Hot code layout (tools/recomp/hot.py): the most called generated functions first.
    # A gap after the code segment, whatever the code size (platform/vita/sce_gap.ld).
    target_link_options(punisher PRIVATE "-Wl,-T,${CMAKE_SOURCE_DIR}/platform/vita/sce_gap.ld")
    set_property(TARGET punisher APPEND PROPERTY LINK_DEPENDS "${CMAKE_SOURCE_DIR}/platform/vita/sce_gap.ld")
    option(PUN_HOT_ORDER "Place the hot generated functions together (tools/recomp/hot_order.ld)" ON)
    set(PUN_HOT_ORDER_FILE "${CMAKE_SOURCE_DIR}/tools/recomp/hot_order.ld")
    if(PUN_HOT_ORDER AND EXISTS "${PUN_HOT_ORDER_FILE}")
        target_link_options(punisher PRIVATE "-Wl,--section-ordering-file,${PUN_HOT_ORDER_FILE}")
        set_property(TARGET punisher APPEND PROPERTY LINK_DEPENDS "${PUN_HOT_ORDER_FILE}")
    endif()
    set(PUN_VITAGL_DIR "${CMAKE_SOURCE_DIR}/deps/vita" CACHE PATH "Prefix of the private vitaGL build")
    if(EXISTS "${PUN_VITAGL_DIR}/lib/libvitaGL.a")
        message(STATUS "Using the private vitaGL in ${PUN_VITAGL_DIR}")
        target_include_directories(punisher BEFORE PRIVATE "${PUN_VITAGL_DIR}/include")
        set(PUN_VITAGL_LIB "${PUN_VITAGL_DIR}/lib/libvitaGL.a")
    else()
        message(STATUS "Private vitaGL not built: using the SDK's (tools/build_vitagl_vita.sh)")
        set(PUN_VITAGL_LIB vitaGL)
    endif()
    # Bink movies (shim/src/bink.c): the minimal FFmpeg of tools/build_ffmpeg_vita.sh.
    if(EXISTS "${PUN_VITAGL_DIR}/lib/libavformat.a")
        message(STATUS "Using the Vita FFmpeg in ${PUN_VITAGL_DIR}: Bink movies with picture and sound")
        target_include_directories(punisher PRIVATE "${PUN_VITAGL_DIR}/include")
        target_compile_definitions(punisher PRIVATE PUN_HAVE_FFMPEG)
        set(PUN_FFMPEG_LIBS "${PUN_VITAGL_DIR}/lib/libavformat.a" "${PUN_VITAGL_DIR}/lib/libavcodec.a"
                            "${PUN_VITAGL_DIR}/lib/libavutil.a")
    else()
        message(WARNING "Vita FFmpeg not built (tools/build_ffmpeg_vita.sh): Bink movies black and silent")
        set(PUN_FFMPEG_LIBS "")
    endif()
    target_link_libraries(punisher PRIVATE pun_recomp ${PUN_FFMPEG_LIBS}
        SDL2 ${PUN_VITAGL_LIB} vitashark SceShaccCgExt mathneon taihen_stub
        SceShaccCg_stub SceKernelDmacMgr_stub SceCtrl_stub SceTouch_stub SceHid_stub SceMotion_stub
        SceAudio_stub SceAudioIn_stub SceDisplay_stub SceGxm_stub SceCommonDialog_stub SceSysmodule_stub
        ScePower_stub SceAppMgr_stub SceAppUtil_stub SceIme_stub SceLibKernel_stub SceProcessmgr_stub
        SceNet_stub SceNetCtl_stub SceIofilemgr_stub
        curl ssl crypto png z zstd stdc++ pthread m c)
    # Host allocation trace (runtime/src/memory.c): bytes live per call site in the log.
    option(PUN_MEMTRACE "Vita: trace host allocations per call site (diagnostic)" OFF)
    if(PUN_MEMTRACE)
        target_compile_definitions(punisher PRIVATE PUN_MEMTRACE)
        target_link_options(punisher PRIVATE -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc
                            -Wl,--wrap=memalign -Wl,--wrap=posix_memalign -Wl,--wrap=free
                            -Wl,--wrap=gpu_alloc_mapped_aligned_for_cpu -Wl,--wrap=vgl_reserve_data_pool)
    else()
        # Failed allocations in the log, with their size and caller (runtime/src/memory.c).
        target_link_options(punisher PRIVATE -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc
                            -Wl,--wrap=memalign -Wl,--wrap=posix_memalign)
    endif()
    # The kernel semaphores counted (shim/src/vita_sema.c, in the update check's log).
    target_link_options(punisher PRIVATE -Wl,--wrap=sceKernelCreateSema -Wl,--wrap=sceKernelDeleteSema)
    # The update check (shim/src/vita_update.c) and its start-up screen (vita_bootui.c).
    target_compile_definitions(punisher PRIVATE PUN_UPDATE_REPO="${PUN_UPDATE_REPO}")
    # The LiveArea pictures (pic0.png is also the boot picture) come from the key art in gamedata/art
    # (or the game's own logo), so they are made here instead of being kept in the repo.
    get_filename_component(PUN_GAME_DIR "${PUN_EXE}" DIRECTORY)
    set(PUN_SCE_SYS "${CMAKE_BINARY_DIR}/sce_sys")
    file(COPY "${CMAKE_SOURCE_DIR}/platform/vita/sce_sys/" DESTINATION "${PUN_SCE_SYS}")
    execute_process(
        # No version on the LiveArea: an update from the game doesn't replace sce_sys,
        # so it would go stale (the boot screen shows the running version).
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/make_vita_livearea.py" "${PUN_GAME_DIR}" "${PUN_SCE_SYS}"
        RESULT_VARIABLE PUN_LIVEAREA_RESULT)
    if(NOT PUN_LIVEAREA_RESULT EQUAL 0)
        message(FATAL_ERROR "tools/make_vita_livearea.py failed (it needs Pillow: pip install Pillow)")
    endif()
    # The port's art (docs/VITA_ART.md): platform/vita/art_local, git-ignored (made from the user's own
    # pictures by tools/art/make_variants.py), replaces the pictures above, and its splash/ is the animated
    # boot splash (shim/src/vita_splash.c); without it the boot picture is the still pic0.png.
    set(PUN_ART_LOCAL "${CMAKE_SOURCE_DIR}/platform/vita/art_local")
    set(PUN_SPLASH_FILES "")
    if(EXISTS "${PUN_ART_LOCAL}/sce_sys/icon0.png")
        message(STATUS "VPK: LiveArea pictures from ${PUN_ART_LOCAL}/sce_sys")
        file(COPY "${PUN_ART_LOCAL}/sce_sys/" DESTINATION "${PUN_SCE_SYS}")
    else()
        message(STATUS "VPK: no platform/vita/art_local: LiveArea pictures from tools/make_vita_livearea.py")
    endif()
    if(EXISTS "${PUN_ART_LOCAL}/splash/logo.png")
        message(STATUS "VPK: animated boot splash from ${PUN_ART_LOCAL}/splash")
        # the logo, and the opening's other layers when there (vita_splash.c: each optional); its
        # first picture is sce_sys/pic0.png itself, so it starts from what the system shows
        foreach(pic logo bg_blur1 bg_blur2 logo_blur blood blood_time)
            if(EXISTS "${PUN_ART_LOCAL}/splash/${pic}.png")
                list(APPEND PUN_SPLASH_FILES "${PUN_ART_LOCAL}/splash/${pic}.png" splash/${pic}.png)
            endif()
        endforeach()
    endif()
    file(GLOB_RECURSE PUN_ART_LOCAL_FILES "${PUN_ART_LOCAL}/*.png")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${PUN_ART_LOCAL_FILES})
    # The start-up screen's fonts (Oswald, OFL).
    set(PUN_BOOT_FONTS "${CMAKE_BINARY_DIR}/vita_font")
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/make_vita_boot_font.py" "${PUN_BOOT_FONTS}"
        RESULT_VARIABLE PUN_FONT_RESULT)
    if(NOT PUN_FONT_RESULT EQUAL 0)
        message(FATAL_ERROR "tools/make_vita_boot_font.py failed (it needs Pillow: pip install Pillow)")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/tools/make_vita_livearea.py"
        "${CMAKE_SOURCE_DIR}/tools/make_vita_boot_font.py" "${CMAKE_SOURCE_DIR}/platform/vita/fonts/Oswald.ttf")

    # updater.bin: puts a downloaded release in place of the game's files
    # (platform/vita/updater). A separate program, so the game is closed while its files
    # are replaced; unsafe, as only unsafe homebrew may write to ux0:app.
    set(PUN_UPDATER_DIR "${CMAKE_SOURCE_DIR}/platform/vita/updater")
    add_executable(pun_updater "${PUN_UPDATER_DIR}/updater.c" "${PUN_UPDATER_DIR}/debugScreen.c")
    target_compile_options(pun_updater PRIVATE -Wall -Wextra)
    target_link_libraries(pun_updater PRIVATE png z m
        SceDisplay_stub SceCtrl_stub SceAppMgr_stub ScePower_stub SceLibKernel_stub
        SceKernelThreadMgr_stub SceIofilemgr_stub SceProcessmgr_stub)
    vita_create_self(updater.bin pun_updater UNSAFE)

    vita_create_self(eboot.bin punisher UNSAFE)
    set(PUN_LANG_TEXTURE_FILES)
    foreach(t ${PUN_LANG_TEXTURES})
        get_filename_component(tn "${t}" NAME)
        list(APPEND PUN_LANG_TEXTURE_FILES "${t}" "lang/textures/${tn}")
    endforeach()
    # The ffp programs compiled beforehand (tools/qa/vita_shaders.sh pack): vitaGL reads them
    # from app0:shaders when ux0:data/punisher/shaders has none; the folders are named by the
    # hash of the shaders' source (v29-<key>), so a vitaGL that changed them never reads these.
    file(GLOB_RECURSE PUN_SHADER_GXP RELATIVE "${CMAKE_SOURCE_DIR}/platform/vita/shaders" CONFIGURE_DEPENDS
         "${CMAKE_SOURCE_DIR}/platform/vita/shaders/*.gxp")
    set(PUN_SHADER_FILES "")
    foreach(g ${PUN_SHADER_GXP})
        list(APPEND PUN_SHADER_FILES "${CMAKE_SOURCE_DIR}/platform/vita/shaders/${g}" "shaders/${g}")
    endforeach()
    list(LENGTH PUN_SHADER_GXP PUN_SHADER_N)
    message(STATUS "VPK: ${PUN_SHADER_N} precompiled ffp programs")
    vita_create_vpk(punisher.vpk ${VITA_TITLEID} eboot.bin
        VERSION ${VITA_VERSION}
        NAME "The Punisher"
        FILE ${PUN_SCE_SYS} sce_sys
             "${CMAKE_BINARY_DIR}/updater.bin.out" updater.bin
             # CA certificates for the update check's HTTPS (curl.se/ca, MPL 2.0)
             "${PUN_UPDATER_DIR}/cacert.pem" cacert.pem
             "${CMAKE_SOURCE_DIR}/data/lang/pt_br.txt" lang/pt_br.txt
             ${PUN_LANG_TEXTURE_FILES}
             ${PUN_SHADER_FILES}
             "${PUN_BOOT_FONTS}/boot.font" font/boot.font
             "${PUN_BOOT_FONTS}/boot_small.font" font/boot_small.font
             "${CMAKE_SOURCE_DIR}/platform/vita/fonts/OFL.txt" font/Oswald-OFL.txt
             # the boot screen's "what's new" (vita_bootui.c), once per version
             "${CMAKE_SOURCE_DIR}/platform/vita/notes/whatsnew.txt" notes/whatsnew.txt
             ${PUN_SPLASH_FILES})
else()
    find_package(SDL2 REQUIRED)
    find_package(OpenGL REQUIRED)
    target_link_libraries(punisher PRIVATE pun_recomp SDL2::SDL2 OpenGL::GL z m)
    # The F10 settings overlay (shim/src/overlay.cpp) on Dear ImGui (third_party/imgui, MIT).
    set(IMGUI_DIR "${CMAKE_SOURCE_DIR}/third_party/imgui")
    target_sources(punisher PRIVATE shim/src/overlay.cpp shim/src/post_aa.cpp "${IMGUI_DIR}/imgui.cpp" "${IMGUI_DIR}/imgui_draw.cpp"
        "${IMGUI_DIR}/imgui_tables.cpp" "${IMGUI_DIR}/imgui_widgets.cpp" "${IMGUI_DIR}/backends/imgui_impl_opengl2.cpp")
    target_include_directories(punisher PRIVATE "${IMGUI_DIR}")
    target_compile_definitions(punisher PRIVATE PUN_OVERLAY)
    set_source_files_properties("${IMGUI_DIR}/imgui.cpp" "${IMGUI_DIR}/imgui_draw.cpp" "${IMGUI_DIR}/imgui_tables.cpp"
        "${IMGUI_DIR}/imgui_widgets.cpp" "${IMGUI_DIR}/backends/imgui_impl_opengl2.cpp" PROPERTIES COMPILE_OPTIONS "-w")
    set_source_files_properties(shim/src/overlay.cpp shim/src/post_aa.cpp PROPERTIES COMPILE_OPTIONS "-std=c++17")
    # Bink movies (shim/src/bink.c): FFmpeg's bink demuxer and decoders (brew install ffmpeg).
    # Without it the movies run black and silent.
    find_package(PkgConfig)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(FFMPEG IMPORTED_TARGET libavformat libavcodec libavutil)
    endif()
    if(FFMPEG_FOUND)
        message(STATUS "FFmpeg ${FFMPEG_libavcodec_VERSION}: Bink movies with picture and sound")
        target_link_libraries(punisher PRIVATE PkgConfig::FFMPEG)
        target_compile_definitions(punisher PRIVATE PUN_HAVE_FFMPEG)
    else()
        message(WARNING "FFmpeg not found (pkg-config libavformat libavcodec): Bink movies black and silent")
    endif()
    if(APPLE)
        target_link_libraries(punisher PRIVATE "-framework CoreFoundation")
    else()
        target_link_libraries(punisher PRIVATE pthread)
    endif()
endif()
