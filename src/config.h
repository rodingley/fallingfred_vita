#ifndef CONFIG_H
#define CONFIG_H

/* the port's version: the auto-updater (updater.c) offers a GitHub release
 * whose tag (e.g. "v1.1") is newer than this.  Keep VITA_VERSION in
 * CMakeLists.txt in step ("01.00" = 1.0). */
#define PORT_VERSION "1.0"
#define PORT_TITLE_ID "FRED00001" /* = VITA_TITLEID in CMakeLists.txt */
#define UPDATE_REPO "rodingley/fallingfred_vita" /* where the releases are */
/* the VPK of each release, committed in the repository at that release's tag
 * (the Vita cannot reach GitHub's release file servers, only api.github.com) */
#define UPDATE_VPK_PATH "release/fallingfred.vpk"

/* Where the user puts the game on the Vita: only the original APK */
#define DATA_PATH "ux0:data/fallingfred"
#define APK_PATH DATA_PATH "/fallingfred.apk"
#define LIB_PATH DATA_PATH "/lib" /* libmono.so, libunity.so: unpacked from the APK on first start */
#define LOG_PATH DATA_PATH "/log.txt"

/* What the game sees: ordinary Android paths (imports.c maps them to DATA_PATH) */
#define GAME_PACKAGE "com.dedalord.fallingfred"
#define ANDROID_APK "/data/app/" GAME_PACKAGE "-1.apk"
#define ANDROID_DATA "/data/data/" GAME_PACKAGE
#define ANDROID_SDCARD "/sdcard/Android/data/" GAME_PACKAGE

/* the screen Unity draws to */
#define SCREEN_W 960
#define SCREEN_H 544

/* Fixed load addresses, 16 MB apart; libmono first (libunity needs it) */
#define NUM_GAME_LIBS 2
#define LOAD_ADDR_MONO 0x98000000
#define LOAD_ADDR_UNITY 0x99000000

#endif
