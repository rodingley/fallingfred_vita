cmake_minimum_required(VERSION 3.10)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Please define VITASDK to point to your SDK path!")
  endif()
endif()

project(fallingfred_vita C)
include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

set(VITA_APP_NAME "Falling Fred")
set(VITA_TITLEID "FRED00001")
set(VITA_VERSION "01.00")
# extended memory mode, as the other so-loader ports use; the content ID is set
# so the Vita registers the game as FRED00001
set(VITA_MKSFOEX_FLAGS "-d ATTRIBUTE2=12 -s CONTENT_ID=EP9000-FRED00001_00-0000000000000000")

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -std=gnu17 -g -Wl,-q -D_GNU_SOURCE -Wall -O2")
set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,--defsym,__sce_headroom=0x2000")

# direct_imports.c: every function Unity and Mono import that the SDK has as
# it is (generated from what your SDK provides)
set(DIRECT_C "${CMAKE_BINARY_DIR}/direct_imports.c")
execute_process(
  COMMAND ${CMAKE_COMMAND} -E env REAL_GL=1 bash "${CMAKE_SOURCE_DIR}/tools/gen_direct.sh"
          "${CMAKE_SOURCE_DIR}/tools/needed_symbols.txt"
          "${CMAKE_SOURCE_DIR}/src/imports.c" "${CMAKE_SOURCE_DIR}/src/posix.c" "${CMAKE_SOURCE_DIR}/src/gl_real.c"
          "${DIRECT_C}"
  RESULT_VARIABLE GEN_RESULT)
if(NOT GEN_RESULT EQUAL 0)
  message(FATAL_ERROR "tools/gen_direct.sh failed (is VITASDK set?)")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${CMAKE_SOURCE_DIR}/src/imports.c" "${CMAKE_SOURCE_DIR}/src/posix.c" "${CMAKE_SOURCE_DIR}/src/gl_real.c"
  "${CMAKE_SOURCE_DIR}/tools/needed_symbols.txt")

file(GLOB ZLIB_SRC "${CMAKE_SOURCE_DIR}/src/zlib/*.c")
set_source_files_properties(${ZLIB_SRC} PROPERTIES COMPILE_FLAGS "-w")

# logs the CPU registers when the game crashes (needs kubridge 0.3 or newer,
# which the port needs anyway)
option(CRASH_HANDLER "log CPU registers on a crash" ON)
set(EXTRA_SRC "")
if(CRASH_HANDLER)
  list(APPEND EXTRA_SRC src/crash.c)
  add_definitions(-DCRASH_HANDLER=1)
endif()
# rodi's own Vita: the extras made from the game's own pictures (HD
# textures, trophies, the manual, from private/extras/, which is not in the
# repository): rodi's own builds use -DOWN_VITA=ON.
option(OWN_VITA "own-Vita extras (HD textures, trophies, manual)" OFF)
if(OWN_VITA)
  add_definitions(-DOWN_VITA=1)
endif()

add_executable(fallingfred.elf
  src/main.c
  src/platform_vita.c
  src/so_util.c
  src/apk.c
  src/stage1.c
  src/imports.c
  src/posix.c
  src/gl_real.c
  src/gfx_vita.c
  src/jni.c
  src/export.c
  src/mods.c
  src/prefs.c
  src/unity.c
  src/opensl_vita.c
  src/overlay.c
  src/png_load.c
  src/hd.c
  src/trophies.c
  src/apkcache.c
  src/apkzip.c
  src/updater.c
  src/update_util.c
  ${DIRECT_C}
  ${ZLIB_SRC}
  ${EXTRA_SRC}
)
target_include_directories(fallingfred.elf PRIVATE src)

target_link_libraries(fallingfred.elf
  vitaGL
  vitashark
  SceShaccCgExt
  mathneon
  taihen_stub
  kubridge_stub
  SceVshBridge_stub
  SceAppMgr_stub
  SceAppUtil_stub
  SceAudio_stub
  SceCtrl_stub
  SceTouch_stub
  SceMotion_stub
  ScePower_stub
  SceDisplay_stub
  SceGxm_stub
  SceShaccCg_stub
  SceSysmodule_stub
  SceKernelModulemgr_stub
  SceKernelDmacMgr_stub
  SceCommonDialog_stub
  SceLibMp4Recorder_stub
  SceNotificationUtil_stub
  SceShellSvc_stub
  SceScreenShot_stub
  SceNpTrophy_stub
  # auto-updater (updater.c): network, HTTPS, the package installer
  SceNet_stub
  SceNetCtl_stub
  SceHttp_stub
  SceSsl_stub
  SceProcessmgr_stub
  ScePromoterUtil_stub
  stdc++
  pthread
  m
)

# ---- the update helper (src/updater_helper.c): a tiny second app the game
# installs and starts to install an update (an app cannot install a new
# version of itself while it runs).  Built like VitaShell's updater app.
# Shipped in the VPK as updater/. ----
add_executable(ff_update_helper.elf src/updater_helper.c)
target_include_directories(ff_update_helper.elf PRIVATE src)
target_link_libraries(ff_update_helper.elf
  SceAppMgr_stub SceSysmodule_stub ScePromoterUtil_stub SceProcessmgr_stub
  SceIofilemgr_stub SceLibKernel_stub SceKernelThreadMgr_stub SceSysmem_stub SceRtc_stub)
find_program(FF_ELF_CREATE vita-elf-create HINTS "$ENV{VITASDK}/bin")
find_program(FF_MAKE_FSELF vita-make-fself HINTS "$ENV{VITASDK}/bin")
find_program(FF_MKSFOEX vita-mksfoex HINTS "$ENV{VITASDK}/bin")
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/updater_eboot.bin
  COMMAND ${FF_ELF_CREATE} $<TARGET_FILE:ff_update_helper.elf> ${CMAKE_BINARY_DIR}/ff_update_helper.velf
  COMMAND ${FF_MAKE_FSELF} ${CMAKE_BINARY_DIR}/ff_update_helper.velf ${CMAKE_BINARY_DIR}/updater_eboot.bin
  DEPENDS ff_update_helper.elf)
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/updater_param.sfo
  COMMAND ${FF_MKSFOEX} -s TITLE_ID=FFUPDATER -s CONTENT_ID=EP9000-FFUPDATER_00-0000000000000000 -s APP_VER=01.00 "Falling Fred Updater" ${CMAKE_BINARY_DIR}/updater_param.sfo
  DEPENDS ${CMAKE_SOURCE_DIR}/CMakeLists.txt)
add_custom_target(ff_update_helper ALL DEPENDS ${CMAKE_BINARY_DIR}/updater_eboot.bin ${CMAKE_BINARY_DIR}/updater_param.sfo)
add_dependencies(fallingfred.elf ff_update_helper)

# the game runs with the same permissions as VitaShell (0x2808000000000000):
# needed to use the Vita's package installer for updates
set(VITA_MAKE_FSELF_FLAGS "${VITA_MAKE_FSELF_FLAGS} -a 0x2808000000000000")
vita_create_self(eboot.bin fallingfred.elf UNSAFE)
# The LiveArea: made from the game's own art by private/tools/make_livearea.py into
# game_art/livearea/; without it the build uses the system's plain LiveArea.
set(LA ${CMAKE_SOURCE_DIR}/game_art/livearea)
if(EXISTS ${LA}/template.xml)
  set(LIVEAREA
    FILE ${LA}/bg.png sce_sys/livearea/contents/bg.png
    FILE ${LA}/startgame.png sce_sys/livearea/contents/startgame.png
    FILE ${LA}/template.xml sce_sys/livearea/contents/template.xml)
  message(STATUS "LiveArea: game_art/livearea")
endif()

# The tilt help's pictures, the PS Vita and the left stick (rodi's universal
# Vita drawing and his stick, in the phone's style): the PS Vita drawn by
# private/tools/make_vita_controls.py into private/art/vita/plain/, the stick
# beside it by private/tools/make_vita_stick.py into private/art/vita/with_stick/,
# then by private/tools/make_vita_tutorial.py into game_art/vita_tutorial/;
# mods.c loads them over the game's phone pictures.
set(VT ${CMAKE_SOURCE_DIR}/game_art/vita_tutorial)
if(EXISTS ${VT}/iPhoneVertical1.png)
  foreach(p iPhoneVertical1 iPhoneVertical2 iPhoneHorizontal1 iPhoneHorizontal2)
    list(APPEND VITA_TUTORIAL FILE ${VT}/${p}.png vita_tutorial/${p}.png)
  endforeach()
  message(STATUS "Tilt help pictures: game_art/vita_tutorial")
endif()

# The LiveArea manual (the book icon): four pages made by private/tools/make_manual.py
# into private/extras/manual/ (How to play, Controls, Game Screen, Replays). They
# hold the game's own pictures, so only in own-Vita builds, like the HD textures.
set(MANUAL "")
file(GLOB MANUAL_PAGES ${CMAKE_SOURCE_DIR}/private/extras/manual/[0-9][0-9][0-9].png)
if(OWN_VITA AND MANUAL_PAGES)
  foreach(p ${MANUAL_PAGES})
    get_filename_component(n ${p} NAME)
    list(APPEND MANUAL FILE ${p} sce_sys/manual/${n})
  endforeach()
  message(STATUS "Manual: private/extras/manual")
elseif(OWN_VITA)
  message(WARNING "no private/extras/manual pages: the build has no manual (run python3 private/tools/make_manual.py)")
endif()

# The credit on the game's start-up screen (src/overlay.c), made by
# private/tools/make_credit.py.
file(READ ${CMAKE_SOURCE_DIR}/src/config.h CONFIG_H)
string(REGEX MATCH "PORT_VERSION \"([^\"]+)\"" _ "${CONFIG_H}")
set(PORT_VERSION "${CMAKE_MATCH_1}")
file(READ ${CMAKE_SOURCE_DIR}/game_art/credit.txt CREDIT_TEXT)
if(NOT CREDIT_TEXT MATCHES "v${PORT_VERSION}\n")
  message(WARNING "game_art/credit.png doesn't say v${PORT_VERSION}: run python3 private/tools/make_credit.py")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${CMAKE_SOURCE_DIR}/src/config.h" "${CMAKE_SOURCE_DIR}/game_art/credit.txt")

# HD textures (src/hd.c): the game's own textures upscaled by private/tools/make_hd.py.
# Made from the game's art, so only in own-Vita builds.
set(HD_PAK "")
if(OWN_VITA AND EXISTS ${CMAKE_SOURCE_DIR}/private/extras/hd.pak)
  set(HD_PAK FILE ${CMAKE_SOURCE_DIR}/private/extras/hd.pak hd.pak)
elseif(OWN_VITA)
  message(WARNING "no private/extras/hd.pak: the build uses the game's own textures (run private/tools/make_hd.py)")
endif()

# Trophies (src/trophies.c): the game's achievements, made into a trophy pack
# by private/tools/make_trophies.py. Its icons are the game's award pictures, so only
# in own-Vita builds. The Vita takes the unsigned pack with NoTrpDrm.
set(TROPHIES "")
if(OWN_VITA AND EXISTS ${CMAKE_SOURCE_DIR}/private/extras/TROPHY.TRP)
  set(TROPHIES FILE ${CMAKE_SOURCE_DIR}/private/extras/TROPHY.TRP sce_sys/trophy/FRED00001_00/TROPHY.TRP)
  message(STATUS "Trophies: private/extras/TROPHY.TRP")
elseif(OWN_VITA)
  message(WARNING "no private/extras/TROPHY.TRP: the build has no trophies (run python3 private/tools/make_trophies.py)")
endif()

# every build names its trophy list, so a trophy pack the player puts in the
# app (ux0:app/FRED00001/sce_sys/trophy/FRED00001_00/TROPHY.TRP) works; ATTRIBUTE 0 shows
# the LiveArea's trophy section (the 0x8000 vita-mksfoex puts in by default hides it)
set(VITA_MKSFOEX_FLAGS "${VITA_MKSFOEX_FLAGS} -d ATTRIBUTE=0 -s NP_COMMUNICATION_ID=FRED00001_00")

vita_create_vpk(fallingfred.vpk ${VITA_TITLEID} eboot.bin
  VERSION ${VITA_VERSION}
  NAME "${VITA_APP_NAME}"
  FILE ${CMAKE_SOURCE_DIR}/sce_sys/icon0.png sce_sys/icon0.png
  FILE ${CMAKE_SOURCE_DIR}/game_art/credit.png credit.png
  FILE ${CMAKE_BINARY_DIR}/updater_eboot.bin updater/eboot.bin
  FILE ${CMAKE_BINARY_DIR}/updater_param.sfo updater/param.sfo
  ${HD_PAK}
  ${LIVEAREA}
  ${VITA_TUTORIAL}
  ${MANUAL}
  ${TROPHIES}
)

# make send: the new eboot.bin into the installed app (ux0:app/FRED00001) over
# VitaShell's FTP (press SELECT in VitaShell first); make log: the log, crash
# dumps and new screenshots into build/.
# Once: make send_vpk (then install ux0:VPK/fallingfred.vpk in VitaShell) and
# make send_apk (your APK to ux0:data/fallingfred/fallingfred.apk).
# Set the Vita's IP once with: cmake -DVITA_IP=<the IP VitaShell shows> ..
set(VITA_IP "" CACHE STRING "The PS Vita's IP, as VitaShell's FTP screen shows it")
file(GLOB APK_GUESS "${CMAKE_SOURCE_DIR}/*.apk")
list(LENGTH APK_GUESS APK_COUNT)
if(APK_COUNT GREATER 0)
  list(GET APK_GUESS 0 APK_DEFAULT)
else()
  set(APK_DEFAULT "")
endif()
set(APK "${APK_DEFAULT}" CACHE FILEPATH "Your Falling Fred 1.0.16 APK")
if(VITA_IP)
  add_custom_target(send
    COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target all
    COMMAND sh ${CMAKE_SOURCE_DIR}/tools/send_file.sh ${VITA_IP} ux0:/app/${VITA_TITLEID} ${CMAKE_BINARY_DIR}/eboot.bin
    # the same build into ux0:VPK too, so installing that VPK never puts an older build back
    COMMAND sh ${CMAKE_SOURCE_DIR}/tools/send_file.sh ${VITA_IP} ux0:/VPK ${CMAKE_BINARY_DIR}/fallingfred.vpk
    COMMAND ${CMAKE_COMMAND} -E echo "Sent ${VITA_VERSION} to the game and ux0:VPK. Start Falling Fred on the Vita, no need to install.")
  add_custom_target(send_vpk
    COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target all
    COMMAND sh ${CMAKE_SOURCE_DIR}/tools/send_file.sh ${VITA_IP} ux0:/VPK ${CMAKE_BINARY_DIR}/fallingfred.vpk
    COMMAND ${CMAKE_COMMAND} -E echo "Sent. Install ux0:VPK/fallingfred.vpk in VitaShell.")
  add_custom_target(send_apk
    COMMAND curl --fail -sS --ftp-create-dirs -T "${APK}" ftp://${VITA_IP}:1337/ux0:/data/fallingfred/fallingfred.apk
    COMMAND ${CMAKE_COMMAND} -E echo "Sent the APK.")
  add_custom_target(log
    COMMAND sh ${CMAKE_SOURCE_DIR}/tools/fetch_log.sh ${VITA_IP} ${CMAKE_BINARY_DIR})
endif()
