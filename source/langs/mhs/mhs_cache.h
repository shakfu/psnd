/* mhs_cache.h - Where psnd keeps MicroHs's compile caches.
 *
 * One file per program in $XDG_CACHE_HOME/psnd/mhs, or the platform's user
 * cache folder. The standalone mhs-midi programs use .mhscache instead, see
 * mhs_cache_is_cold() in vfs.h.
 */
#ifndef MHS_CACHE_H
#define MHS_CACHE_H

typedef struct {
    char flag[1100]; /* the mhs -C flag, or "" to pass none */
    int preload;     /* pass -pbase -pmusic: the cache has no packages yet */
} MhsCache;

/* Pick the cache for a run. argv holds the user's mhs arguments, from argv[1].
 * If they include a -C flag, it is left to them. */
void mhs_cache_init(MhsCache *cache, int argc, char *const *argv);

#endif /* MHS_CACHE_H */
