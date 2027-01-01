/* mhs_cache.c - Where psnd keeps MicroHs's compile caches (see mhs_cache.h) */

#include "mhs_cache.h"
#include "vfs.h"
#include "psnd.h"

#include <dirent.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define CACHE_SUFFIX ".mhscache"
#define CACHE_MAX_AGE (30 * 24 * 60 * 60)
#define CACHE_MAX_BYTES (50LL * 1024 * 1024)

/* Write the cache folder's path to out and create it. Returns 0 on success. */
static int cache_dir(char *out, size_t size) {
    const char *xdg = getenv("XDG_CACHE_HOME");
    const char *home = getenv("HOME");
    int n;
    if (xdg && xdg[0] == '/') {
        n = snprintf(out, size, "%s/psnd/mhs", xdg);
    } else if (home && home[0] == '/') {
#ifdef __APPLE__
        n = snprintf(out, size, "%s/Library/Caches/psnd/mhs", home);
#else
        n = snprintf(out, size, "%s/.cache/psnd/mhs", home);
#endif
    } else {
        return -1;
    }
    if (n < 0 || (size_t)n >= size) return -1;

    /* Private: loading a cache runs the code in it */
    for (char *p = out + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        mkdir(out, 0700);
        *p = '/';
    }
    mkdir(out, 0700);
    struct stat st;
    return stat(out, &st) == 0 && S_ISDIR(st.st_mode) ? 0 : -1;
}

/* FNV-1a, including the terminator so that "a","b" differs from "ab" */
static uint64_t hash_text(uint64_t h, const char *text) {
    do {
        h = (h ^ (unsigned char)*text) * 1099511628211ULL;
    } while (*text++);
    return h;
}

/* Hash what decides the contents: this build, the compiler flags, and the
   program. Returns 0 if the build cannot be identified. */
static uint64_t cache_key(int argc, char *const *argv) {
    char text[PATH_MAX];
    struct stat st;
    if (mhs_exe_path(text, sizeof(text)) != 0 || stat(text, &st) != 0) return 0;

    uint64_t h = hash_text(14695981039346656037ULL, PSND_VERSION);
    snprintf(text, sizeof(text), "%lld %lld", (long long)st.st_mtime, (long long)st.st_size);
    h = hash_text(h, text);

#ifdef MHS_USE_PKG
    /* Relative imports and -i paths depend on it */
    if (getcwd(text, sizeof(text))) h = hash_text(h, text);
#endif

    /* These do not change what is compiled */
    static const char *const ignored[] = {"-r", "-q", "-v", "-l", "-s", "-c", "-z", NULL};
    for (int i = 1; i < argc && strcmp(argv[i], "--") != 0; i++) {
        const char *arg = argv[i];
        if (arg[0] != '-') {
#ifdef MHS_USE_PKG
            h = hash_text(h, realpath(arg, text) ? text : arg);
#endif
            /* Without packages the cache is mostly libraries, which take 9s to
               compile, so all programs share one */
            continue;
        }
        if (strncmp(arg, "-o", 2) == 0 && strncmp(arg, "-opt", 4) != 0) {
            if (arg[2] == '\0') i++;
            continue;
        }
        if (arg[1] == 'e') continue;  /* -e<expression> */
        int j = 0;
        while (ignored[j] && strcmp(arg, ignored[j]) != 0) j++;
        if (!ignored[j]) h = hash_text(h, arg);
    }
    return h ? h : 1;
}

typedef struct {
    char name[64];
    time_t used;
    long long size;
} CacheFile;

static int newest_first(const void *a, const void *b) {
    time_t x = ((const CacheFile *)a)->used, y = ((const CacheFile *)b)->used;
    return (x < y) - (x > y);
}

/* Delete caches unused for 30 days, then the least recently used above 50MB */
static void clean_up(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;

    CacheFile *files = NULL;
    size_t count = 0, room = 0;
    char path[PATH_MAX];
    struct dirent *entry;
    while ((entry = readdir(d)) != NULL) {
        struct stat st;
        /* Also matches temporary files that a killed run left */
        if (!strstr(entry->d_name, CACHE_SUFFIX) ||
            strlen(entry->d_name) >= sizeof(files->name)) continue;
        snprintf(path, sizeof(path), "%s/%s", dir, entry->d_name);
        if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (count == room) {
            room = room ? room * 2 : 32;
            CacheFile *more = realloc(files, room * sizeof(*files));
            if (!more) break;
            files = more;
        }
        strcpy(files[count].name, entry->d_name);
        files[count].used = st.st_mtime;
        files[count].size = (long long)st.st_size;
        count++;
    }
    closedir(d);

    if (count > 0) qsort(files, count, sizeof(*files), newest_first);
    long long total = 0;
    time_t oldest = time(NULL) - CACHE_MAX_AGE;
    for (size_t i = 0; i < count; i++) {
        total += files[i].size;
        if (files[i].used < oldest || total > CACHE_MAX_BYTES) {
            snprintf(path, sizeof(path), "%s/%s", dir, files[i].name);
            unlink(path);
        }
    }
    free(files);
}

void mhs_cache_init(MhsCache *cache, int argc, char *const *argv) {
    cache->flag[0] = '\0';
    cache->preload = 1;

    for (int i = 1; i < argc && strcmp(argv[i], "--") != 0; i++) {
        if (strncmp(argv[i], "-C", 2) == 0) {
            /* psnd does not know what that cache holds. mhs loads packages when
               they are imported, and adds a second copy for each -p. */
            cache->preload = 0;
            return;
        }
    }

    char dir[1024], path[1080];
    uint64_t key = cache_key(argc, argv);
    if (key == 0 || cache_dir(dir, sizeof(dir)) != 0) return;
    snprintf(path, sizeof(path), "%s/%016llx" CACHE_SUFFIX, dir, (unsigned long long)key);

    struct stat st;
    int cold = stat(path, &st) != 0 || st.st_size == 0;
    if (cold) {
        unlink(path);
        clean_up(dir);
    } else {
        utimes(path, NULL);  /* used now: reading alone does not change it */
    }
    cache->preload = cold;

#ifdef MHS_CACHE_REFRESH
    /* patches/0002: mhs saves only when a module changed */
    snprintf(cache->flag, sizeof(cache->flag), "-C%s", path);
#else
    /* Unpatched, -C compresses and writes the cache on every run, ~1.8s */
    snprintf(cache->flag, sizeof(cache->flag), "%s%s", cold ? "-C" : "-CR", path);
#endif
}
