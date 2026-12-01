/* ARM64 command-line bring-up; the guest instructions are compiled ahead of time. */
#define _GNU_SOURCE
#include "host.h"
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

int void_modules_start(void);
void void_files_std_init(void);
extern void void_crash_exit(uint32_t code);
extern void void_site_cache_init(void);
#ifdef VOID_FUNCTION_COVERAGE
extern int void_function_coverage_start(const char *userdata);
#endif

void void_process_exit(uint32_t code, int run_detach)
{
    if (run_detach) void_modules_detach_all(1);
    void_log("[host] process exit %u", code);
    void_log_flush();
    void_crash_exit(code);
    _exit((int)code);
}

int void_host_main(const char *game, const char *data, int selftest)
{
    setvbuf(stderr, NULL, _IONBF, 0);
    void_install_fault_handlers();
    if (mkdir(data, 0775) && errno != EEXIST) {
        fprintf(stderr, "cannot create userdata %s: %s\n", data, strerror(errno));
        return 66;
    }
    char log_path[1024];
    if (snprintf(log_path, sizeof log_path, "%s/" PORT_LOG_FILE, data) >= (int)sizeof log_path) return 64;
    void_log_open(log_path);
#ifdef VOID_FUNCTION_COVERAGE
    if (!void_function_coverage_start(data)) return 69;
#endif
    void_log("[host] ARM64 static host (" PORT_GAME_NAME "): game=%s data=%s", game, data);
    if (!void_guest_reserve()) return 65;
    void_threads_init();
    void_dispatch_init();
    if (!void_files_init(game, data)) return 66;
    void_files_port_texts();
    void_files_std_init();
    if (!void_modules_init(NULL)) return 67;
    void_site_cache_init();
    void_machine_enter();
    if (!void_modules_start()) return 68;
    uint32_t base = void_module_exe_base();
    uint32_t entry = base + MEM32(base + MEM32(base + 0x3C) + 0x28);
    if (!void_dispatch_find(entry)) void_lift_trap(entry, "PE entry has no statically compiled function");
    if (selftest) {
        uint32_t block = void_galloc(32);
        if (!block || !void_vm_writable(block, 32)) void_fatal("guest heap selftest failed");
        MEM32(block) = 0x12345678u;
        if (MEM32(block) != 0x12345678u) void_fatal("guest memory selftest failed");
        void_gfree(block);
        void_log("[selftest] PE binding, DLL/TLS startup, guest heap and static entry lookup PASS; game entry not executed");
        void_machine_leave();
        return 0;
    }
    void_log("[host] starting lifted " PORT_GAME_EXE " at %08X", entry);
    uint32_t result = void_call_guest(entry, 0, NULL, 1);
    void_log("[host] " PORT_GAME_EXE " entry returned %08X", result);
    void_machine_leave();
    return (int)result;
}

#ifndef PORT_ANDROID_APP
/* The command-line build has no window: DXVK (android/dxvk/bridge.cpp) gets none. */
void *void_dxvk_native_window(void) { return NULL; }

int main(int argc, char **argv)
{
    const char *game = PORT_GAME_STORAGE "/game", *data = PORT_GAME_STORAGE "/userdata";
    int selftest = 0;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--game") && i + 1 < argc) game = argv[++i];
        else if (!strcmp(argv[i], "--data") && i + 1 < argc) data = argv[++i];
        else if (!strcmp(argv[i], "--selftest")) selftest = 1;
        else if (!strcmp(argv[i], "-v")) void_verbose = 1;
        else { fprintf(stderr, "unknown or incomplete option %s\n", argv[i]); return 64; }
    }
    int code = void_host_main(game, data, selftest);
    void_process_exit((uint32_t)code, 0);
}
#endif
