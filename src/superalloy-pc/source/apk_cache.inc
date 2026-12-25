/* Fast 4 MiB userspace 2-way LRU block cache for read-only .apk/.obb/.bundle FILE* streams.
 * Eliminates tens of thousands of glibc fseek->lseek64+read syscalls inside libunity.so.
 * Included into loader/hybris_compat.c (uses _get_actual_fp and bionic_off_t from hooks.c). */
#ifndef UA_APK_CACHE_INC
#define UA_APK_CACHE_INC

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define APK_MAX_FILES    32
#define APK_MAX_FDS      8
#define APK_BLK_SHIFT    13          /* 8 KiB blocks: low read-amplification on random Unity asset seeks */
#define APK_BLK_SIZE     (1u << APK_BLK_SHIFT)
#define APK_NUM_SETS     256         /* 256 sets x 2 ways x 8 KiB = 4 MiB total (512 independent slots) */
#define APK_NUM_WAYS     2
#define APK_DIRECT_MIN   (32u * 1024u)

typedef struct {
    int fd;
    dev_t dev;
    ino_t ino;
    int64_t size;
    int refs;
} ApkSharedFd;

typedef struct {
    int in_use;
    int fd_idx;
    int64_t pos;
    int64_t size;
    int eof;
    int err;
    int unget_c; /* -1 if empty */
} ApkFile;

typedef struct {
    int fd_idx;
    uint32_t blk_no;
    uint32_t lru_tick;
    uint32_t valid_len;
    int valid;
} ApkSlotTag;

static pthread_mutex_t g_apk_mu = PTHREAD_MUTEX_INITIALIZER;
static ApkSharedFd g_apk_fds[APK_MAX_FDS];
static ApkFile g_apk_files[APK_MAX_FILES];
static ApkSlotTag g_apk_tags[APK_NUM_SETS][APK_NUM_WAYS];
static uint8_t *g_apk_pool;
static uint32_t g_apk_tick;
static int g_apk_enabled = -1;
static unsigned long long g_apk_hits, g_apk_misses, g_apk_direct, g_apk_seeks;
static int g_apk_atexit_reg;

static void apk_cache_atexit(void)
{
    const char *k = getenv("UA_KEEP_LOGS");
    if (k && !strcmp(k, "1") && (g_apk_hits || g_apk_misses || g_apk_seeks)) {
        fprintf(stderr, "[apk-cache] hits=%llu misses=%llu direct=%llu seeks=%llu\n",
                g_apk_hits, g_apk_misses, g_apk_direct, g_apk_seeks);
    }
}

static inline int apk_is_enabled(void)
{
    if (g_apk_enabled < 0) {
        const char *e = getenv("UA_APK_CACHE");
        g_apk_enabled = (e && !strcmp(e, "0")) ? 0 : 1;
    }
    return g_apk_enabled;
}

static inline ApkFile *apk_from_fp(FILE *fp)
{
    uintptr_t a = (uintptr_t)fp;
    uintptr_t base = (uintptr_t)g_apk_files;
    if (a < base || a >= base + sizeof g_apk_files) return NULL;
    if (((a - base) % sizeof(ApkFile)) != 0) return NULL;
    ApkFile *af = (ApkFile *)fp;
    return af->in_use ? af : NULL;
}

static int apk_wants_cache(const char *path, const char *mode)
{
    if (!apk_is_enabled() || !path || !mode) return 0;
    if (mode[0] != 'r') return 0;
    for (const char *m = mode + 1; *m; m++) {
        if (*m == '+' || *m == 'w' || *m == 'a') return 0;
    }
    size_t len = strlen(path);
    if (len < 5) return 0;
    const char *dot = strrchr(path, '.');
    if (!dot) return 0;
    if (strcasecmp(dot, ".apk") == 0) return 1;
    if (strcasecmp(dot, ".obb") == 0) return 1;
    if (strcasecmp(dot, ".bundle") == 0) return 1;
    return 0;
}

static int apk_acquire_fd_locked(const char *path, int64_t *out_size)
{
    struct stat64 st;
    if (stat64(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) return -1;
    for (int i = 0; i < APK_MAX_FDS; i++) {
        if (g_apk_fds[i].refs > 0 && g_apk_fds[i].dev == st.st_dev && g_apk_fds[i].ino == st.st_ino) {
            g_apk_fds[i].refs++;
            *out_size = g_apk_fds[i].size;
            return i;
        }
    }
    int slot = -1;
    for (int i = 0; i < APK_MAX_FDS; i++) {
        if (g_apk_fds[i].refs == 0) { slot = i; break; }
    }
    if (slot < 0) return -1;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    if (!g_apk_pool) {
        g_apk_pool = malloc((size_t)APK_NUM_SETS * APK_NUM_WAYS * APK_BLK_SIZE);
        if (!g_apk_pool) { close(fd); return -1; }
        memset(g_apk_tags, 0, sizeof g_apk_tags);
    }
    if (!g_apk_atexit_reg) {
        g_apk_atexit_reg = 1;
        atexit(apk_cache_atexit);
    }
    g_apk_fds[slot].fd = fd;
    g_apk_fds[slot].dev = st.st_dev;
    g_apk_fds[slot].ino = st.st_ino;
    g_apk_fds[slot].size = (int64_t)st.st_size;
    g_apk_fds[slot].refs = 1;
    /* Invalidate any stale cache lines that belonged to this fd_idx */
    for (int s = 0; s < APK_NUM_SETS; s++) {
        for (int w = 0; w < APK_NUM_WAYS; w++) {
            if (g_apk_tags[s][w].valid && g_apk_tags[s][w].fd_idx == slot)
                g_apk_tags[s][w].valid = 0;
        }
    }
    *out_size = (int64_t)st.st_size;
    return slot;
}

static void apk_release_fd_locked(int idx)
{
    if (idx < 0 || idx >= APK_MAX_FDS || g_apk_fds[idx].refs <= 0) return;
    if (--g_apk_fds[idx].refs == 0) {
        close(g_apk_fds[idx].fd);
        g_apk_fds[idx].fd = -1;
        for (int s = 0; s < APK_NUM_SETS; s++) {
            for (int w = 0; w < APK_NUM_WAYS; w++) {
                if (g_apk_tags[s][w].valid && g_apk_tags[s][w].fd_idx == idx)
                    g_apk_tags[s][w].valid = 0;
            }
        }
    }
}

static ssize_t pread_full(int fd, uint8_t *dst, size_t count, int64_t off)
{
    size_t got = 0;
    while (got < count) {
        ssize_t r = pread64(fd, dst + got, count - got, (off64_t)(off + (int64_t)got));
        if (r < 0) {
            if (errno == EINTR) continue;
            return got > 0 ? (ssize_t)got : -1;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    return (ssize_t)got;
}

static size_t apk_read_bytes(ApkFile *af, uint8_t *dst, size_t want)
{
    size_t done = 0;
    if (want == 0) return 0;
    if (af->unget_c >= 0) {
        dst[0] = (uint8_t)af->unget_c;
        af->unget_c = -1;
        done = 1;
        if (done == want) return 1;
    }
    if (af->pos >= af->size) {
        af->eof = 1;
        return done;
    }
    int64_t avail = af->size - af->pos;
    size_t todo = want - done;
    if ((int64_t)todo > avail) {
        todo = (size_t)avail;
        af->eof = 1;
    }
    int fd_idx = af->fd_idx;
    int fd = g_apk_fds[fd_idx].fd;

    /* Large contiguous reads bypass the 32 KiB metadata cache directly via pread64 */
    if (todo >= APK_DIRECT_MIN) {
        ssize_t r = pread_full(fd, dst + done, todo, af->pos);
        if (r > 0) {
            af->pos += r;
            done += (size_t)r;
            g_apk_direct++;
        } else if (r < 0) {
            af->err = 1;
        }
        return done;
    }

    while (todo > 0) {
        uint32_t blk_no = (uint32_t)((uint64_t)af->pos >> APK_BLK_SHIFT);
        uint32_t blk_off = (uint32_t)((uint64_t)af->pos & (APK_BLK_SIZE - 1u));
        uint32_t set = (((uint32_t)fd_idx * 2654435761u) ^ blk_no) & (APK_NUM_SETS - 1u);
        size_t chunk = APK_BLK_SIZE - blk_off;
        if (chunk > todo) chunk = todo;

        pthread_mutex_lock(&g_apk_mu);
        int hit = -1;
        for (int w = 0; w < APK_NUM_WAYS; w++) {
            ApkSlotTag *t = &g_apk_tags[set][w];
            if (t->valid && t->fd_idx == fd_idx && t->blk_no == blk_no) {
                hit = w;
                t->lru_tick = ++g_apk_tick;
                break;
            }
        }
        if (hit >= 0) {
            size_t slot_idx = (size_t)set * APK_NUM_WAYS + (size_t)hit;
            uint32_t vlen = g_apk_tags[set][hit].valid_len;
            size_t can = (blk_off < vlen) ? (size_t)(vlen - blk_off) : 0;
            if (can > chunk) can = chunk;
            if (can > 0)
                memcpy(dst + done, g_apk_pool + slot_idx * APK_BLK_SIZE + blk_off, can);
            g_apk_hits++;
            pthread_mutex_unlock(&g_apk_mu);
            if (can == 0) { af->eof = 1; break; }
            af->pos += (int64_t)can;
            done += can;
            todo -= can;
            continue;
        }
        g_apk_misses++;
        pthread_mutex_unlock(&g_apk_mu);

        /* Miss: read 32 KiB block OUTSIDE the cache mutex so other threads stay unblocked */
        uint8_t tmp[APK_BLK_SIZE];
        int64_t file_off = (int64_t)((uint64_t)blk_no << APK_BLK_SHIFT);
        ssize_t got = pread_full(fd, tmp, APK_BLK_SIZE, file_off);
        if (got <= 0) {
            if (got < 0) af->err = 1;
            else af->eof = 1;
            break;
        }

        pthread_mutex_lock(&g_apk_mu);
        int victim = 0;
        if (!g_apk_tags[set][0].valid) victim = 0;
        else if (!g_apk_tags[set][1].valid) victim = 1;
        else victim = (g_apk_tags[set][0].lru_tick <= g_apk_tags[set][1].lru_tick) ? 0 : 1;
        size_t slot_idx = (size_t)set * APK_NUM_WAYS + (size_t)victim;
        memcpy(g_apk_pool + slot_idx * APK_BLK_SIZE, tmp, (size_t)got);
        g_apk_tags[set][victim].fd_idx = fd_idx;
        g_apk_tags[set][victim].blk_no = blk_no;
        g_apk_tags[set][victim].valid_len = (uint32_t)got;
        g_apk_tags[set][victim].lru_tick = ++g_apk_tick;
        g_apk_tags[set][victim].valid = 1;
        pthread_mutex_unlock(&g_apk_mu);

        size_t can = (blk_off < (uint32_t)got) ? (size_t)((uint32_t)got - blk_off) : 0;
        if (can > chunk) can = chunk;
        if (can == 0) { af->eof = 1; break; }
        memcpy(dst + done, tmp + blk_off, can);
        af->pos += (int64_t)can;
        done += can;
        todo -= can;
    }
    return done;
}

static int apk_seek64(ApkFile *af, int64_t offset, int whence)
{
    int64_t target;
    switch (whence) {
    case SEEK_SET: target = offset; break;
    case SEEK_CUR: target = af->pos + offset - (af->unget_c >= 0 ? 1 : 0); break;
    case SEEK_END: target = af->size + offset; break;
    default: errno = EINVAL; return -1;
    }
    if (target < 0) { errno = EINVAL; return -1; }
    af->pos = target;
    af->eof = 0;
    af->unget_c = -1;
    g_apk_seeks++;
    return 0;
}

/* ---- bionic stdio wrappers (ours[] priority before libhybris hooks_common[]) ---- */

static FILE *bionic_apk_fopen(const char *path, const char *mode)
{
    if (apk_wants_cache(path, mode)) {
        pthread_mutex_lock(&g_apk_mu);
        int fslot = -1;
        for (int i = 0; i < APK_MAX_FILES; i++) {
            if (!g_apk_files[i].in_use) { fslot = i; break; }
        }
        if (fslot >= 0) {
            int64_t sz = 0;
            int fd_idx = apk_acquire_fd_locked(path, &sz);
            if (fd_idx >= 0) {
                ApkFile *af = &g_apk_files[fslot];
                af->in_use = 1;
                af->fd_idx = fd_idx;
                af->pos = 0;
                af->size = sz;
                af->eof = 0;
                af->err = 0;
                af->unget_c = -1;
                pthread_mutex_unlock(&g_apk_mu);
                return (FILE *)af;
            }
        }
        pthread_mutex_unlock(&g_apk_mu);
    }
    return fopen(path, mode);
}

static int bionic_apk_fclose(FILE *fp)
{
    ApkFile *af = apk_from_fp(fp);
    if (af) {
        pthread_mutex_lock(&g_apk_mu);
        int fd_idx = af->fd_idx;
        af->in_use = 0;
        apk_release_fd_locked(fd_idx);
        pthread_mutex_unlock(&g_apk_mu);
        return 0;
    }
    return fclose(_get_actual_fp(fp));
}

static size_t bionic_apk_fread(void *ptr, size_t size, size_t nmemb, FILE *fp)
{
    ApkFile *af = apk_from_fp(fp);
    if (af) {
        if (size == 0 || nmemb == 0) return 0;
        size_t total = 0;
        if (__builtin_mul_overflow(size, nmemb, &total)) { af->err = 1; return 0; }
        size_t got = apk_read_bytes(af, (uint8_t *)ptr, total);
        return got / size;
    }
    return fread(ptr, size, nmemb, _get_actual_fp(fp));
}

static size_t bionic_apk_fwrite(const void *ptr, size_t size, size_t nmemb, FILE *fp)
{
    ApkFile *af = apk_from_fp(fp);
    if (af) { af->err = 1; errno = EBADF; return 0; }
    return fwrite(ptr, size, nmemb, _get_actual_fp(fp));
}

static int bionic_apk_fseek(FILE *fp, long offset, int whence)
{
    ApkFile *af = apk_from_fp(fp);
    if (af) return apk_seek64(af, (int64_t)offset, whence);
    return fseek(_get_actual_fp(fp), offset, whence);
}

static int bionic_apk_fseeko(FILE *fp, bionic_off_t offset, int whence)
{
    ApkFile *af = apk_from_fp(fp);
    if (af) return apk_seek64(af, (int64_t)offset, whence);
    return fseeko(_get_actual_fp(fp), offset, whence);
}

static int bionic_apk_fseeko64(FILE *fp, off64_t offset, int whence)
{
    ApkFile *af = apk_from_fp(fp);
    if (af) return apk_seek64(af, (int64_t)offset, whence);
    return fseeko64(_get_actual_fp(fp), offset, whence);
}

static long bionic_apk_ftell(FILE *fp)
{
    ApkFile *af = apk_from_fp(fp);
    if (af) return (long)(af->pos - (af->unget_c >= 0 ? 1 : 0));
    return ftell(_get_actual_fp(fp));
}

static bionic_off_t bionic_apk_ftello(FILE *fp)
{
    ApkFile *af = apk_from_fp(fp);
    if (af) return (bionic_off_t)(af->pos - (af->unget_c >= 0 ? 1 : 0));
    return ftello(_get_actual_fp(fp));
}

static off64_t bionic_apk_ftello64(FILE *fp)
{
    ApkFile *af = apk_from_fp(fp);
    if (af) return (off64_t)(af->pos - (af->unget_c >= 0 ? 1 : 0));
    return ftello64(_get_actual_fp(fp));
}

static int bionic_apk_feof(FILE *fp)
{
    ApkFile *af = apk_from_fp(fp);
    if (af) return af->eof;
    return feof(_get_actual_fp(fp));
}

static int bionic_apk_ferror(FILE *fp)
{
    ApkFile *af = apk_from_fp(fp);
    if (af) return af->err;
    return ferror(_get_actual_fp(fp));
}

static void bionic_apk_clearerr(FILE *fp)
{
    ApkFile *af = apk_from_fp(fp);
    if (af) { af->eof = 0; af->err = 0; return; }
    clearerr(_get_actual_fp(fp));
}

static int bionic_apk_fgetc(FILE *fp)
{
    ApkFile *af = apk_from_fp(fp);
    if (af) {
        uint8_t c = 0;
        return apk_read_bytes(af, &c, 1) == 1 ? (int)c : EOF;
    }
    return fgetc(_get_actual_fp(fp));
}

static int bionic_apk_ungetc(int c, FILE *fp)
{
    ApkFile *af = apk_from_fp(fp);
    if (af) {
        if (c == EOF) return EOF;
        af->unget_c = c & 0xFF;
        af->eof = 0;
        return af->unget_c;
    }
    return ungetc(c, _get_actual_fp(fp));
}

static char *bionic_apk_fgets(char *s, int n, FILE *fp)
{
    ApkFile *af = apk_from_fp(fp);
    if (af) {
        if (!s || n <= 0) return NULL;
        int i = 0;
        while (i < n - 1) {
            uint8_t c = 0;
            if (apk_read_bytes(af, &c, 1) != 1) break;
            s[i++] = (char)c;
            if (c == '\n') break;
        }
        if (i == 0) return NULL;
        s[i] = 0;
        return s;
    }
    return fgets(s, n, _get_actual_fp(fp));
}

static int bionic_apk_setvbuf(FILE *fp, char *buf, int mode, size_t size)
{
    if (apk_from_fp(fp)) return 0;
    return setvbuf(_get_actual_fp(fp), buf, mode, size);
}

static void bionic_apk_setbuf(FILE *fp, char *buf)
{
    if (apk_from_fp(fp)) return;
    setbuf(_get_actual_fp(fp), buf);
}

static int bionic_apk_fileno(FILE *fp)
{
    ApkFile *af = apk_from_fp(fp);
    if (af) return g_apk_fds[af->fd_idx].fd;
    return fileno(_get_actual_fp(fp));
}

static void bionic_apk_rewind(FILE *fp)
{
    ApkFile *af = apk_from_fp(fp);
    if (af) { af->pos = 0; af->eof = 0; af->err = 0; af->unget_c = -1; return; }
    rewind(_get_actual_fp(fp));
}

#endif
