#pragma once

#ifdef __cplusplus
extern "C" {
#endif
/* Command line for launchers and scripts, on top of the shared host's:
 *   --game <path>        the ROM, checked before anything opens. A file this
 *   --game=<path>        build can't run ends with SMW_EXIT_WRONG_ROM and why.
 *   --smash64-rom=<path> the Super Smash Bros. ROM and the MSU-1 music pack the
 *   --msu1=<path>        Mods screen asks for. They stand in for that screen's
 *                        choice and are checked there; neither turns a mod on.
 *
 * RECOMPLAUNCHER_DATA names the folder an external launcher keeps this game's
 * files in. When it is an absolute path, settings, saves, key bindings, mod
 * choices and caches live there instead of beside the executable, and the
 * shipped mod packages are copied in. Relative paths in the command line then
 * start from that folder too, except the paths above.
 *
 * With none of these, nothing here changes what the game does. */
enum { SMW_EXIT_WRONG_ROM = 20, SMW_EXIT_NO_DATA_FOLDER = 21 };

/* Rewrites the arguments into the ones the shared host knows. Returns 0 to go
 * on, or the exit code to end with. */
int SmwLauncherPrepare(int *argc, char ***argv, const char *sha256_hex, const char *display_name);
/* Hands --smash64-rom / --msu1 to the mods. Call once the catalog is loaded. */
void SmwLauncherApplyModFiles(void);
/* Before the host restarts itself: the next process finds the program again. */
void SmwLauncherShutdown(void);
#ifdef __cplusplus
}
#endif
