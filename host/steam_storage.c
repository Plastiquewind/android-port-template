/* ISteamRemoteStorage for the fake Steam (steam.c): a game may keep its saves and profile
 * in Steam Cloud storage, which the fake answered with "no file" and "write failed", so nothing persisted. Here
 * each Remote Storage file is a file in userdata/SteamCloud (Steam's userdata/<id>/<app id>/remote on a PC, whose
 * files can be copied in as they are). Writes go to a temporary file and are renamed into place. */
#define _GNU_SOURCE
#include "host.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#define QUOTA_BYTES (100u << 20)

static int storage_path(uint32_t name_va, char *out, size_t size)
{
    if (!name_va || !void_vm_readable(name_va, 1)) return 0;
    char name[260];
    size_t n = 0;
    for (; n + 1 < sizeof name; ++n) {
        if (!void_vm_readable(name_va + (uint32_t)n, 1)) return 0;
        char c = (char)MEM8(name_va + (uint32_t)n);
        if (!c) break;
        /* One flat folder: separators and anything unusual become '_', and no name starts with a dot. */
        name[n] = (c == '/' || c == '\\' || c == ':' || (unsigned char)c < 32 || (n == 0 && c == '.')) ? '_' : c;
    }
    name[n] = 0;
    if (!n) return 0;
    char dir[1100];
    snprintf(dir, sizeof dir, "%s/SteamCloud", void_data_dir());
    if (mkdir(dir, 0775) && errno != EEXIST) return 0;
    return snprintf(out, size, "%s/%s", dir, name) < (int)size;
}

/* The sorted file names of the folder (malloc'd array of malloc'd names); *count gets their number. */
static char **storage_list(int *count)
{
    char dir[1100];
    snprintf(dir, sizeof dir, "%s/SteamCloud", void_data_dir());
    *count = 0;
    DIR *d = opendir(dir);
    if (!d) return NULL;
    char **names = NULL;
    int cap = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' || strstr(e->d_name, ".tmp-")) continue;
        if (*count == cap) { cap = cap ? cap * 2 : 16; names = (char **)realloc(names, (size_t)cap * sizeof *names); }
        names[(*count)++] = strdup(e->d_name);
    }
    closedir(d);
    for (int i = 1; i < *count; ++i)
        for (int j = i; j > 0 && strcmp(names[j - 1], names[j]) > 0; --j) { char *t = names[j]; names[j] = names[j - 1]; names[j - 1] = t; }
    return names;
}

static void storage_free(char **names, int count)
{
    for (int i = 0; i < count; ++i) free(names[i]);
    free(names);
}

/* steam.c's steam_answer hands ISteamRemoteStorage004 here: 1 when answered (eax, edx set). args is the first
 * argument on the guest stack. */
int steam_storage_answer(const char *m, uint32_t args, uint32_t *eax, uint32_t *edx)
{
    char path[1400];
    struct stat st;
    if (!strcmp(m, "FileWrite")) {
        uint32_t data = MEM32(args + 4);
        int32_t size = (int32_t)MEM32(args + 8);
        *eax = 0;
        if (size < 0 || (size && !void_vm_readable(data, (uint32_t)size)) || !storage_path(MEM32(args), path, sizeof path)) return 1;
        char temporary[1500];
        snprintf(temporary, sizeof temporary, "%s.tmp-%d", path, (int)getpid());
        int fd = open(temporary, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0664);
        if (fd < 0) return 1;
        ssize_t written = size ? write(fd, GPTR(data), (size_t)size) : 0;
        int ok = written == size && fsync(fd) == 0;
        ok &= close(fd) == 0;
        if (ok && rename(temporary, path) == 0) *eax = 1;
        else unlink(temporary);
        void_log("[steam] RemoteStorage FileWrite %s: %d bytes%s", path, size, *eax ? "" : " FAILED");
        return 1;
    }
    if (!strcmp(m, "FileRead")) {
        uint32_t data = MEM32(args + 4);
        int32_t size = (int32_t)MEM32(args + 8);
        *eax = 0;
        if (size <= 0 || !void_vm_writable(data, (uint32_t)size) || !storage_path(MEM32(args), path, sizeof path)) return 1;
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) return 1;
        ssize_t got = read(fd, GPTR(data), (size_t)size);
        close(fd);
        *eax = got > 0 ? (uint32_t)got : 0;
        return 1;
    }
    if (!strcmp(m, "FileForget")) { *eax = 1; return 1; }
    if (!strcmp(m, "FileDelete")) {
        *eax = storage_path(MEM32(args), path, sizeof path) && unlink(path) == 0;
        return 1;
    }
    if (!strcmp(m, "FileExists") || !strcmp(m, "FilePersisted")) {
        *eax = storage_path(MEM32(args), path, sizeof path) && stat(path, &st) == 0;
        return 1;
    }
    if (!strcmp(m, "GetFileSize")) {
        *eax = storage_path(MEM32(args), path, sizeof path) && stat(path, &st) == 0 ? (uint32_t)st.st_size : 0;
        return 1;
    }
    if (!strcmp(m, "GetFileTimestamp")) {
        uint64_t t = storage_path(MEM32(args), path, sizeof path) && stat(path, &st) == 0 ? (uint64_t)st.st_mtime : 0;
        *eax = (uint32_t)t;
        *edx = (uint32_t)(t >> 32);
        return 1;
    }
    if (!strcmp(m, "GetFileCount")) {
        int count;
        storage_free(storage_list(&count), count);
        *eax = (uint32_t)count;
        return 1;
    }
    if (!strcmp(m, "GetFileNameAndSize")) {
        int count, index = (int)MEM32(args);
        uint32_t size_out = MEM32(args + 4);
        char **names = storage_list(&count);
        *eax = 0;
        if (index >= 0 && index < count) {
            /* The guest keeps the pointer: one guest copy per distinct name, kept for the process. */
            static char *known[64];
            static uint32_t known_va[64];
            int k = 0;
            while (k < 64 && known[k] && strcmp(known[k], names[index])) ++k;
            if (k < 64 && !known[k]) { known[k] = strdup(names[index]); known_va[k] = void_gstrdup(names[index]); }
            *eax = k < 64 ? known_va[k] : void_gstrdup(names[index]);
            snprintf(path, sizeof path, "%s/SteamCloud/%s", void_data_dir(), names[index]);
            if (size_out && void_vm_writable(size_out, 4)) MEM32(size_out) = stat(path, &st) == 0 ? (uint32_t)st.st_size : 0;
        }
        storage_free(names, count);
        return 1;
    }
    if (!strcmp(m, "GetQuota")) {
        int count;
        char **names = storage_list(&count);
        uint64_t used = 0;
        for (int i = 0; i < count; ++i) {
            snprintf(path, sizeof path, "%s/SteamCloud/%s", void_data_dir(), names[i]);
            if (stat(path, &st) == 0) used += (uint64_t)st.st_size;
        }
        storage_free(names, count);
        if (MEM32(args) && void_vm_writable(MEM32(args), 4)) MEM32(MEM32(args)) = QUOTA_BYTES;
        if (MEM32(args + 4) && void_vm_writable(MEM32(args + 4), 4))
            MEM32(MEM32(args + 4)) = used < QUOTA_BYTES ? QUOTA_BYTES - (uint32_t)used : 0;
        *eax = 1;
        return 1;
    }
    if (!strcmp(m, "IsCloudEnabledForAccount") || !strcmp(m, "IsCloudEnabledForApp")) { *eax = 1; return 1; }
    return 0;
}
