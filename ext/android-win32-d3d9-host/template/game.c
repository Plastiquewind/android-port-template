/* game.c for a new game: the definitions port_game.h declares. Copy beside port_game.h and fill in. */
#include <stddef.h>
#include <stdint.h>
#include "port_game.h"

/* System DLLs the game imports that the host answers without a file (besides the host's own list in pe.c). */
const char *const port_game_pseudo_dlls[] = { "" };
const size_t port_game_pseudo_dll_count = 0;

/* Imports of one DLL answered by another, e.g. {"msvcr80.dll", "msvcr90.dll"}. */
const port_dll_alias port_game_dll_aliases[] = { {"", ""} };
const size_t port_game_dll_alias_count = 0;

/* Registry values the game reads, e.g. its installation directory: {"HKLM\\Software\\Vendor\\Game",
 * "InstallDir", 1 (REG_SZ), 0, PORT_GAME_ROOT}; and every key that exists, parents included. */
const port_reg_value port_game_registry[] = { {"", "", 0, 0, ""} };
const size_t port_game_registry_count = 0;
const char *const port_game_registry_keys[] = { "" };
const size_t port_game_registry_key_count = 0;

/* "key=" lines of the installation's UTF-16 text files to serve changed, e.g. PC-only prompts. */
const port_text port_game_texts[] = { {"", "", ""} };
const size_t port_game_text_count = 0;

/* The game thread, once a frame: poll the game's state here if the port needs it. */
void port_game_frame(void) {}

/* PORT_STATE_* bits; the touch pad shows in PORT_STATE_GAMEPLAY. Without a way to tell, report gameplay. */
int port_game_state(void) { return PORT_STATE_GAMEPLAY; }

/* 1 to make CreateFile of an existing file report it missing (leaf name), e.g. unskippable startup movies. */
int port_game_hidden_file(const char *leaf) { (void)leaf; return 0; }

/* The GLES renderer's shader pairs to prelink while a map loads (FNV-1a 64 of the vertex and pixel bytecode,
 * (D3DCOLOR input mask << 8) | alpha-test variant); none until collected from devices (shader_pairs.py). */
const uint64_t d3d_shipped_pairs[][3] = { {0, 0, 0} };
const uint32_t d3d_shipped_pair_count = 0;
