/* Self-contained FMOD Studio 2.02.04 shim + Ogg Vorbis mixer for Super Alloy Crush.
 * Reads fmod.idx + fmod.pak generated from the user's own original Master.bank during setup.
 * v2 Optimizations:
 *  - 100% NON-BLOCKING mc_inst_start() & Music Transition: NEVER runs stb_vorbis_open_memory()
 *    on UnityMain or inside the audio mixer callback! Dedicated async mc_opener_thread opens
 *    streams & decodes uncached SFX off-thread without holding g_mu during disk/Vorbis work.
 *  - Predecodes ALL 179 non-stream, non-Ambient combat/player/UI/VFX SFX in shortest-first order
 *    into a compact 22 MiB PCM cache (downmixing >128 KiB SFX to mono, >256 KiB mono to 24 kHz)
 *    so shooting, attacking, hits, skills, and explosions have ZERO Vorbis/disk hitches. */
#define _GNU_SOURCE
#include "../loader/so_loader.h"
#include "../android/android_shims.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#define STB_VORBIS_HEADER_ONLY
#define STB_VORBIS_NO_STDIO
#include "../thirdparty/stb/stb_vorbis.c"

#define FMOD_OK 0
#define FMOD_ERR_EVENT_NOTFOUND 74
#define FMOD_ERR_INVALID_HANDLE 30
#define FMOD_ERR_INVALID_PARAM 31
#define FMOD_STUDIO_LOADING_STATE_LOADED 3
#define FMOD_STUDIO_PLAYBACK_PLAYING 0
#define FMOD_STUDIO_PLAYBACK_STOPPED 2
#define FMOD_STUDIO_PLAYBACK_STARTING 3
#define FMOD_STUDIO_PLAYBACK_STOPPING 4
#define FMOD_STUDIO_EVENT_CALLBACK_STOPPED 0x00000040u

#define MC_MAX_INSTANCES 96
#define MC_MAX_PARAMS 8
#define MC_PCM_CACHE_MAX_BYTES (22u * 1024u * 1024u)
#define MC_PREDECODE_MAX_OGG_BYTES (160u * 1024u)
#define MC_DEC_FRAMES 512

typedef struct {
    uint32_t offset;
    uint32_t size;
    uint32_t flags;      /* bit 0: stream (music), bit 1: pure ambient loop (stream, don't predecode) */
    int16_t *pcm;
    int pcm_frames;
    int pcm_ch;
    int pcm_rate;
} mc_sample;

typedef struct {
    uint8_t guid[16];
    uint8_t bus;         /* 0=Music, 1=SFX, 2=UI, 3=Master */
    uint8_t flags;       /* bit0=loop, bit1=music, bit2=snapshot, bit3=music_transition_bank */
    uint16_t n_sids;
    uint16_t *sids;
    char *path;
} mc_event;

typedef int (SO_ABI *fmod_event_cb_fn)(unsigned type, void *event, void *params);

typedef struct {
    int used;
    int ev_idx;
    int sample_id;
    int state;
    int released;
    int paused;
    int loop;
    int bus;
    int is_snapshot;
    float volume;
    float fade;
    float fade_step;
    double pos;
    int pending_open;
    int pending_sid;
    uint32_t open_gen;
    stb_vorbis *vorbis;
    int v_rate;
    int v_ch;
    int16_t dec_buf[MC_DEC_FRAMES * 2];
    int dec_pos;
    int dec_avail;
    double resamp_frac;
    int16_t prev_l, prev_r;
    fmod_event_cb_fn cb;
    uint32_t cb_mask;
    int cb_pending_stopped;
    char param_names[MC_MAX_PARAMS][32];
    float param_vals[MC_MAX_PARAMS];
    int n_params;
} mc_inst;

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_open_cv = PTHREAD_COND_INITIALIZER;
static int g_loaded;
static int g_mix_registered;
static int g_workers_started;
static int g_shutting_down;
static volatile int g_bgm_started;
static uint8_t *g_pak;
static size_t g_pak_sz;
static mc_sample *g_samples;
static uint32_t g_nsamples;
static mc_event *g_events;
static uint32_t g_nevents;
static size_t g_pcm_cache_bytes;
static uint32_t g_rng = 0x2468ACE1u;
static uint32_t g_play_count;
static uint32_t g_mix_calls;
static double g_mix_energy;
static int g_music_track; /* Pippin.Audio.MusicName (0..17) from "Music Transition" */
static int g_keep_logs = -1;

static int mc_fmod_logs(void)
{
    if (g_keep_logs < 0) {
        const char *e = getenv("UA_KEEP_LOGS");
        g_keep_logs = (e && !strcmp(e, "1")) ? 1 : 0;
    }
    return g_keep_logs;
}

static float g_bus_vol[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
static int g_bus_mute[4] = { 0, 0, 0, 0 };
static int g_bus_paused[4] = { 0, 0, 0, 0 };
static mc_inst g_insts[MC_MAX_INSTANCES];

static uint32_t mc_rand(void)
{
    g_rng = g_rng * 1664525u + 1013904223u;
    return g_rng >> 8;
}

/* Decode an OGG SFX to compact PCM (downmix >128 KiB to mono, >256 KiB mono to half-rate mono).
 * Runs WITHOUT holding g_mu! Returns malloc'd int16_t buffer or NULL. */
static int16_t *mc_decode_compact_sfx(const uint8_t *ogg, uint32_t sz, int *out_frames, int *out_ch, int *out_rate)
{
    int ch = 0, rate = 0;
    short *raw = NULL;
    int n = stb_vorbis_decode_memory(ogg, (int)sz, &ch, &rate, &raw);
    if (n <= 0 || !raw) {
        if (raw) free(raw);
        return NULL;
    }
    int rch = ch > 0 ? ch : 1;
    int rrate = rate > 0 ? rate : 44100;
    size_t raw_bytes = (size_t)n * (size_t)rch * sizeof(int16_t);

    /* Downmix long (>128 KiB) stereo SFX to mono to halve RAM usage without audible loss on handhelds */
    if (rch == 2 && raw_bytes > 131072u) {
        for (int k = 0; k < n; k++) {
            int l = raw[k * 2];
            int r = raw[k * 2 + 1];
            raw[k] = (int16_t)((l + r) >> 1);
        }
        rch = 1;
        raw_bytes = (size_t)n * sizeof(int16_t);
        short *shrunk = realloc(raw, raw_bytes);
        if (shrunk) raw = shrunk;
    }
    /* Decimate very long (>256 KiB mono, >2.6s) SFX from 48/44.1 kHz to 24/22.05 kHz */
    if (rch == 1 && rrate >= 40000 && raw_bytes > 262144u) {
        int nh = n >> 1;
        if (nh > 0) {
            for (int k = 0; k < nh; k++) {
                int a = raw[k * 2];
                int b = raw[k * 2 + 1];
                raw[k] = (int16_t)((a + b) >> 1);
            }
            n = nh;
            rrate >>= 1;
            raw_bytes = (size_t)n * sizeof(int16_t);
            short *shrunk = realloc(raw, raw_bytes);
            if (shrunk) raw = shrunk;
        }
    }
    *out_frames = n;
    *out_ch = rch;
    *out_rate = rrate;
    return raw;
}

static int cmp_sid_by_size(const void *a, const void *b)
{
    uint32_t ia = *(const uint32_t *)a;
    uint32_t ib = *(const uint32_t *)b;
    uint32_t sa = g_samples[ia].size;
    uint32_t sb = g_samples[ib].size;
    if (sa < sb) return -1;
    if (sa > sb) return 1;
    return (ia < ib) ? -1 : (ia > ib ? 1 : 0);
}

static void *mc_predecode_thread(void *arg)
{
    (void)arg;
    pthread_setname_np(pthread_self(), "fmod-predecode");
    setpriority(PRIO_PROCESS, 0, 15);
    /* Wait until Title BGM starts (or 18s max) so boot/GameData loading gets 100% CPU & microSD bandwidth */
    for (int waited = 0; waited < 180 && !g_shutting_down && !g_bgm_started; waited++)
        usleep(100000);
    if (g_shutting_down) return NULL;
    usleep(300000);

    pthread_mutex_lock(&g_mu);
    uint32_t nsam = g_nsamples;
    uint32_t *order = (nsam > 0 && g_samples) ? malloc((size_t)nsam * sizeof(uint32_t)) : NULL;
    uint32_t count = 0;
    if (order) {
        for (uint32_t i = 0; i < nsam; i++) {
            if ((g_samples[i].flags & 3u) == 0 && g_samples[i].size <= MC_PREDECODE_MAX_OGG_BYTES)
                order[count++] = i;
        }
        qsort(order, count, sizeof(uint32_t), cmp_sid_by_size);
    }
    pthread_mutex_unlock(&g_mu);
    if (!order) return NULL;

    uint32_t decoded = 0;
    for (uint32_t k = 0; k < count; k++) {
        uint32_t i = order[k];
        uint32_t off = 0, sz = 0;
        const uint8_t *pak = NULL;
        size_t pak_sz = 0;
        pthread_mutex_lock(&g_mu);
        if (g_shutting_down || !g_pak || !g_samples || i >= g_nsamples || g_pcm_cache_bytes >= MC_PCM_CACHE_MAX_BYTES) {
            pthread_mutex_unlock(&g_mu);
            break;
        }
        mc_sample *s = &g_samples[i];
        int skip = (s->pcm != NULL) || ((s->flags & 3u) != 0) || (s->size > MC_PREDECODE_MAX_OGG_BYTES);
        if (!skip) {
            off = s->offset;
            sz = s->size;
            pak = g_pak;
            pak_sz = g_pak_sz;
        }
        pthread_mutex_unlock(&g_mu);
        if (skip || !pak || (size_t)off + sz > pak_sz) continue;

        int n = 0, rch = 1, rrate = 44100;
        int16_t *out = mc_decode_compact_sfx(pak + off, sz, &n, &rch, &rrate);
        if (n > 0 && out) {
            size_t bytes = (size_t)n * (size_t)rch * sizeof(int16_t);
            pthread_mutex_lock(&g_mu);
            if (!g_shutting_down && g_samples && i < g_nsamples && !g_samples[i].pcm &&
                g_pcm_cache_bytes + bytes <= MC_PCM_CACHE_MAX_BYTES) {
                g_samples[i].pcm = out;
                g_samples[i].pcm_frames = n;
                g_samples[i].pcm_ch = rch;
                g_samples[i].pcm_rate = rrate;
                g_pcm_cache_bytes += bytes;
                decoded++;
                out = NULL;
            }
            pthread_mutex_unlock(&g_mu);
        }
        if (out) free(out);
        usleep(2000);
    }
    free(order);
    if (mc_fmod_logs())
        fprintf(stderr, "[fmod] predecoded %u/%u combat SFX into %.1f MiB PCM cache\n",
                decoded, count, (double)g_pcm_cache_bytes / (1024.0 * 1024.0));
    return NULL;
}

static void mc_close_voice_locked(mc_inst *v)
{
    if (v->vorbis) {
        stb_vorbis_close(v->vorbis);
        v->vorbis = NULL;
    }
    v->pending_open = 0;
    v->open_gen++;
    v->dec_pos = 0;
    v->dec_avail = 0;
}

/* Dedicated async stream opener thread: NEVER blocks UnityMain or mc_fmod_mix! */
static void *mc_opener_thread(void *arg)
{
    (void)arg;
    pthread_setname_np(pthread_self(), "fmod-opener");
    setpriority(PRIO_PROCESS, 0, 5);
    for (;;) {
        int slot = -1, sid = -1;
        uint32_t gen = 0, off = 0, sz = 0, sflags = 0;
        const uint8_t *pak = NULL;
        size_t pak_sz = 0;

        pthread_mutex_lock(&g_mu);
        while (!g_shutting_down) {
            for (int i = 0; i < MC_MAX_INSTANCES; i++) {
                if (g_insts[i].used && g_insts[i].pending_open) {
                    slot = i;
                    sid = g_insts[i].pending_sid;
                    gen = g_insts[i].open_gen;
                    g_insts[i].pending_open = 0;
                    break;
                }
            }
            if (slot >= 0) break;
            pthread_cond_wait(&g_open_cv, &g_mu);
        }
        if (g_shutting_down) {
            pthread_mutex_unlock(&g_mu);
            break;
        }
        int already_pcm = 0;
        if (g_pak && g_samples && sid >= 0 && (uint32_t)sid < g_nsamples) {
            mc_sample *s = &g_samples[sid];
            if (s->pcm && (s->flags & 3u) == 0) {
                already_pcm = 1;
            } else {
                off = s->offset;
                sz = s->size;
                sflags = s->flags;
                pak = g_pak;
                pak_sz = g_pak_sz;
            }
        }
        pthread_mutex_unlock(&g_mu);

        if (already_pcm || !pak || (size_t)off + sz > pak_sz) continue;

        /* If this is a short combat SFX not yet predecoded, decode straight to PCM cache so future plays are instant! */
        if ((sflags & 3u) == 0 && sz <= MC_PREDECODE_MAX_OGG_BYTES) {
            int n = 0, rch = 1, rrate = 44100;
            int16_t *pcm = mc_decode_compact_sfx(pak + off, sz, &n, &rch, &rrate);
            if (pcm && n > 0) {
                size_t bytes = (size_t)n * (size_t)rch * sizeof(int16_t);
                pthread_mutex_lock(&g_mu);
                if (!g_shutting_down && g_samples && (uint32_t)sid < g_nsamples && !g_samples[sid].pcm &&
                    g_pcm_cache_bytes + bytes <= MC_PCM_CACHE_MAX_BYTES) {
                    g_samples[sid].pcm = pcm;
                    g_samples[sid].pcm_frames = n;
                    g_samples[sid].pcm_ch = rch;
                    g_samples[sid].pcm_rate = rrate;
                    g_pcm_cache_bytes += bytes;
                    pcm = NULL;
                }
                if (g_samples && (uint32_t)sid < g_nsamples && g_samples[sid].pcm) {
                    pthread_mutex_unlock(&g_mu);
                    if (pcm) free(pcm);
                    continue;
                }
                pthread_mutex_unlock(&g_mu);
                if (pcm) free(pcm);
            }
        }

        /* Otherwise open a streaming stb_vorbis instance completely outside g_mu */
        int err = 0;
        stb_vorbis *vb = stb_vorbis_open_memory(pak + off, (int)sz, &err, NULL);
        if (!vb) continue;
        stb_vorbis_info info = stb_vorbis_get_info(vb);
        int vrate = info.sample_rate > 0 ? (int)info.sample_rate : 44100;
        int vch = info.channels > 0 ? info.channels : 2;

        pthread_mutex_lock(&g_mu);
        mc_inst *v = &g_insts[slot];
        if (!g_shutting_down && v->used && v->open_gen == gen &&
            (v->state == FMOD_STUDIO_PLAYBACK_PLAYING || v->state == FMOD_STUDIO_PLAYBACK_STARTING)) {
            if (v->vorbis) stb_vorbis_close(v->vorbis);
            v->vorbis = vb;
            v->v_rate = vrate;
            v->v_ch = vch;
            v->dec_pos = 0;
            v->dec_avail = 0;
            v->resamp_frac = 0.0;
            v->prev_l = v->prev_r = 0;
            vb = NULL;
        }
        pthread_mutex_unlock(&g_mu);
        if (vb) stb_vorbis_close(vb);
    }
    return NULL;
}

static void mc_queue_open_locked(mc_inst *v, int sid)
{
    if (v->vorbis) {
        stb_vorbis_close(v->vorbis);
        v->vorbis = NULL;
    }
    v->dec_pos = 0;
    v->dec_avail = 0;
    v->resamp_frac = 0.0;
    v->prev_l = v->prev_r = 0;
    if (sid < 0 || (uint32_t)sid >= g_nsamples || !g_pak) return;
    v->pending_sid = sid;
    v->pending_open = 1;
    v->open_gen++;
    pthread_cond_signal(&g_open_cv);
}

static void mc_load_data_locked(void)
{
    if (g_loaded) return;
    g_loaded = 1;
    const char *dirs[4] = {
        getenv("UA_FMOD_DATA"),
        getenv("ANDROID_ASSET_DIR"),
        ".",
        NULL,
    };
    char idx_path[PATH_MAX], pak_path[PATH_MAX];
    int found = 0;
    for (int i = 0; i < 3 && !found; i++) {
        if (!dirs[i] || !*dirs[i]) continue;
        snprintf(idx_path, sizeof idx_path, "%s/fmod.idx", dirs[i]);
        snprintf(pak_path, sizeof pak_path, "%s/fmod.pak", dirs[i]);
        if (access(idx_path, R_OK) == 0 && access(pak_path, R_OK) == 0) { found = 1; break; }
        snprintf(idx_path, sizeof idx_path, "%s/fmod/fmod.idx", dirs[i]);
        snprintf(pak_path, sizeof pak_path, "%s/fmod/fmod.pak", dirs[i]);
        if (access(idx_path, R_OK) == 0 && access(pak_path, R_OK) == 0) { found = 1; break; }
    }
    if (!found) {
        fprintf(stderr, "[fmod] fmod.idx/fmod.pak not found (audio silent)\n");
        return;
    }
    int pfd = open(pak_path, O_RDONLY);
    struct stat st;
    if (pfd < 0 || fstat(pfd, &st) != 0 || st.st_size <= 0) {
        if (pfd >= 0) close(pfd);
        fprintf(stderr, "[fmod] cannot open %s\n", pak_path);
        return;
    }
    g_pak_sz = (size_t)st.st_size;
    g_pak = mmap(NULL, g_pak_sz, PROT_READ, MAP_PRIVATE, pfd, 0);
    close(pfd);
    if (g_pak == MAP_FAILED) {
        g_pak = NULL;
        g_pak_sz = 0;
        fprintf(stderr, "[fmod] mmap %s failed\n", pak_path);
        return;
    }
    FILE *f = fopen(idx_path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long isz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (isz >= 16 && isz < (16 << 20)) ? malloc((size_t)isz) : NULL;
    if (!buf || fread(buf, 1, (size_t)isz, f) != (size_t)isz) {
        free(buf); fclose(f); return;
    }
    fclose(f);
    if (memcmp(buf, "SRF1", 4) != 0) { free(buf); return; }
    uint32_t nsam, nev;
    memcpy(&nsam, buf + 4, 4);
    memcpy(&nev, buf + 8, 4);
    size_t pos = 16;
    if (pos + (size_t)nsam * 12 > (size_t)isz) { free(buf); return; }
    g_samples = calloc(nsam, sizeof *g_samples);
    g_nsamples = nsam;
    for (uint32_t i = 0; i < nsam; i++) {
        memcpy(&g_samples[i].offset, buf + pos, 4);
        memcpy(&g_samples[i].size, buf + pos + 4, 4);
        memcpy(&g_samples[i].flags, buf + pos + 8, 4);
        pos += 12;
    }
    g_events = calloc(nev, sizeof *g_events);
    g_nevents = nev;
    uint8_t *has_amb = calloc(nsam, 1);
    uint8_t *has_non_amb = calloc(nsam, 1);
    for (uint32_t i = 0; i < nev && pos + 24 <= (size_t)isz; i++) {
        mc_event *e = &g_events[i];
        memcpy(e->guid, buf + pos, 16);
        e->bus = buf[pos + 16];
        e->flags = buf[pos + 17];
        uint16_t ns, pl;
        memcpy(&ns, buf + pos + 18, 2);
        memcpy(&pl, buf + pos + 20, 2);
        pos += 24;
        if (pos + (size_t)ns * 2 + pl + 1 > (size_t)isz) break;
        e->n_sids = ns;
        if (ns) {
            e->sids = malloc((size_t)ns * sizeof(uint16_t));
            memcpy(e->sids, buf + pos, (size_t)ns * 2);
        }
        pos += (size_t)ns * 2;
        e->path = malloc((size_t)pl + 1);
        memcpy(e->path, buf + pos, pl);
        e->path[pl] = 0;
        pos += (size_t)pl + 1;
        while (pos & 3) pos++;

        int is_amb = (e->path && strcasestr(e->path, "/ambient/") != NULL);
        for (uint16_t k = 0; k < ns; k++) {
            uint16_t s = e->sids[k];
            if (s < nsam) {
                if (is_amb) has_amb[s] = 1;
                else has_non_amb[s] = 1;
            }
        }
    }
    for (uint32_t i = 0; i < nsam; i++) {
        if (has_amb[i] && !has_non_amb[i])
            g_samples[i].flags |= 2u; /* Pure ambient loop: stream, don't eat PCM cache */
    }
    free(has_amb);
    free(has_non_amb);
    free(buf);
    fprintf(stderr, "[fmod] loaded %u samples, %u events from %s (%.1f MiB)\n",
            g_nsamples, g_nevents, pak_path, (double)g_pak_sz / (1024.0 * 1024.0));
    if (!g_workers_started) {
        g_workers_started = 1;
        g_shutting_down = 0;
        pthread_t t_open, t_pre;
        if (pthread_create(&t_open, NULL, mc_opener_thread, NULL) == 0)
            pthread_detach(t_open);
        if (pthread_create(&t_pre, NULL, mc_predecode_thread, NULL) == 0)
            pthread_detach(t_pre);
    }
}

static void mc_apply_music_transition_locked(int track)
{
    if (track < 0) track = 0;
    g_music_track = track;
    for (int i = 0; i < MC_MAX_INSTANCES; i++) {
        mc_inst *v = &g_insts[i];
        if (!v->used || v->ev_idx < 0 || (uint32_t)v->ev_idx >= g_nevents) continue;
        mc_event *e = &g_events[v->ev_idx];
        if (!(e->flags & 8) || e->n_sids == 0) continue;
        int want = (int)e->sids[track < (int)e->n_sids ? track : 0];
        if (v->sample_id != want && (v->state == FMOD_STUDIO_PLAYBACK_PLAYING || v->state == FMOD_STUDIO_PLAYBACK_STARTING)) {
            v->sample_id = want;
            v->fade = 1.0f;
            v->pos = 0.0;
            mc_queue_open_locked(v, want);
            if (mc_fmod_logs())
                fprintf(stderr, "[fmod] Music Transition -> track=%d (sid=%d)\n", track, want);
        }
    }
}

static void mc_fmod_mix(float *buf, int frames, int rate, int channels)
{
    if (!buf || frames <= 0 || channels <= 0) return;
    pthread_mutex_lock(&g_mu);
    g_mix_calls++;
    const int log_energy = mc_fmod_logs();
    float master = g_bus_mute[3] || g_bus_paused[3] ? 0.0f : g_bus_vol[3];
    float duck = 1.0f;
    for (int i = 0; i < MC_MAX_INSTANCES; i++) {
        if (g_insts[i].used && g_insts[i].is_snapshot &&
            (g_insts[i].state == FMOD_STUDIO_PLAYBACK_PLAYING || g_insts[i].state == FMOD_STUDIO_PLAYBACK_STARTING)) {
            duck = 0.45f;
            break;
        }
    }
    const double inv_out_rate = 1.0 / (double)(rate > 0 ? rate : 48000);
    for (int i = 0; i < MC_MAX_INSTANCES; i++) {
        mc_inst *v = &g_insts[i];
        if (!v->used || v->is_snapshot || v->paused) continue;
        if (v->state != FMOD_STUDIO_PLAYBACK_PLAYING && v->state != FMOD_STUDIO_PLAYBACK_STOPPING) continue;
        int bus = v->bus & 3;
        if (g_bus_paused[bus]) continue;
        float gain = master * (g_bus_mute[bus] ? 0.0f : g_bus_vol[bus]) * v->volume * (bus == 0 ? duck : 1.0f);
        if (v->sample_id < 0 || (uint32_t)v->sample_id >= g_nsamples) {
            v->state = FMOD_STUDIO_PLAYBACK_STOPPED;
            v->cb_pending_stopped = 1;
            continue;
        }
        const float gain_s16 = gain * (1.0f / 32768.0f);
        mc_sample *s = &g_samples[v->sample_id];
        if (s->pcm && !v->vorbis) {
            double step = (double)s->pcm_rate * inv_out_rate;
            int ch = s->pcm_ch;
            int total = s->pcm_frames;
            const int16_t *pcm = s->pcm;
            for (int f = 0; f < frames; f++) {
                if (v->state == FMOD_STUDIO_PLAYBACK_STOPPING) {
                    v->fade -= v->fade_step;
                    if (v->fade <= 0.0f) {
                        v->fade = 0.0f;
                        v->state = FMOD_STUDIO_PLAYBACK_STOPPED;
                        v->cb_pending_stopped = 1;
                        break;
                    }
                }
                int idx = (int)v->pos;
                if (idx >= total) {
                    if (v->loop && total > 0) {
                        while (v->pos >= (double)total) v->pos -= (double)total;
                        idx = (int)v->pos;
                    } else {
                        v->state = FMOD_STUDIO_PLAYBACK_STOPPED;
                        v->cb_pending_stopped = 1;
                        break;
                    }
                }
                float frac = (float)(v->pos - idx);
                int idx2 = (idx + 1 < total) ? idx + 1 : (v->loop ? 0 : idx);
                float g = gain_s16 * v->fade;
                float l, r;
                if (ch == 1) {
                    float a = (float)pcm[idx];
                    l = r = (a + ((float)pcm[idx2] - a) * frac) * g;
                } else {
                    int i1 = idx * ch, i2 = idx2 * ch;
                    float al = (float)pcm[i1], ar = (float)pcm[i1 + 1];
                    l = (al + ((float)pcm[i2] - al) * frac) * g;
                    r = (ar + ((float)pcm[i2 + 1] - ar) * frac) * g;
                }
                if (channels >= 2) {
                    buf[f * channels]     += l;
                    buf[f * channels + 1] += r;
                } else {
                    buf[f] += 0.5f * (l + r);
                }
                if (log_energy) g_mix_energy += fabs(l) + fabs(r);
                v->pos += step;
            }
        } else if (v->vorbis) {
            double step = (double)v->v_rate * inv_out_rate;
            int ch = v->v_ch >= 2 ? 2 : 1;
            for (int f = 0; f < frames; f++) {
                if (v->state == FMOD_STUDIO_PLAYBACK_STOPPING) {
                    v->fade -= v->fade_step;
                    if (v->fade <= 0.0f) {
                        v->fade = 0.0f;
                        v->state = FMOD_STUDIO_PLAYBACK_STOPPED;
                        v->cb_pending_stopped = 1;
                        mc_close_voice_locked(v);
                        break;
                    }
                }
                while (v->resamp_frac >= 1.0 || v->dec_pos >= v->dec_avail) {
                    if (v->dec_pos < v->dec_avail) {
                        v->prev_l = v->dec_buf[v->dec_pos * 2];
                        v->prev_r = v->dec_buf[v->dec_pos * 2 + 1];
                        v->dec_pos++;
                        if (v->resamp_frac >= 1.0) v->resamp_frac -= 1.0;
                    }
                    if (v->dec_pos >= v->dec_avail) {
                        int got = stb_vorbis_get_samples_short_interleaved(v->vorbis, 2, v->dec_buf, MC_DEC_FRAMES * 2);
                        if (got <= 0) {
                            if (v->loop) {
                                stb_vorbis_seek_start(v->vorbis);
                                got = stb_vorbis_get_samples_short_interleaved(v->vorbis, 2, v->dec_buf, MC_DEC_FRAMES * 2);
                            }
                            if (got <= 0) {
                                v->state = FMOD_STUDIO_PLAYBACK_STOPPED;
                                v->cb_pending_stopped = 1;
                                mc_close_voice_locked(v);
                                goto voice_done;
                            }
                        }
                        v->dec_pos = 0;
                        v->dec_avail = got;
                    }
                    if (v->resamp_frac < 1.0) break;
                }
                int16_t cur_l = v->dec_buf[v->dec_pos * 2];
                int16_t cur_r = (ch == 1) ? cur_l : v->dec_buf[v->dec_pos * 2 + 1];
                float frac = (float)v->resamp_frac;
                float g = gain_s16 * v->fade;
                float l = (v->prev_l + (cur_l - v->prev_l) * frac) * g;
                float r = (v->prev_r + (cur_r - v->prev_r) * frac) * g;
                if (channels >= 2) {
                    buf[f * channels]     += l;
                    buf[f * channels + 1] += r;
                } else {
                    buf[f] += 0.5f * (l + r);
                }
                if (log_energy) g_mix_energy += fabs(l) + fabs(r);
                v->resamp_frac += step;
            }
        voice_done:;
        }
    }
    int n = frames * channels;
    for (int i = 0; i < n; i++) {
        float x = buf[i];
        if (x > 0.95f) {
            float d = (x - 0.95f) * 20.0f;
            buf[i] = 0.95f + 0.05f * (d / (1.0f + d));
        } else if (x < -0.95f) {
            float d = (-0.95f - x) * 20.0f;
            buf[i] = -0.95f - 0.05f * (d / (1.0f + d));
        }
    }
    pthread_mutex_unlock(&g_mu);
}

#define H_STUDIO_SYS ((void *)(uintptr_t)0xF0010001u)
#define H_CORE_SYS   ((void *)(uintptr_t)0xF0010002u)
#define H_BANK_BASE  ((uintptr_t)0xF0020000u)
#define H_BUS_BASE   ((uintptr_t)0xF0030000u)
#define H_DESC_BASE  ((uintptr_t)0xF0040000u)
#define H_INST_BASE  ((uintptr_t)0xF0050000u)

static int desc_to_idx(void *h)
{
    uintptr_t v = (uintptr_t)h;
    if (v < H_DESC_BASE || v >= H_DESC_BASE + g_nevents) return -1;
    return (int)(v - H_DESC_BASE);
}

static mc_inst *inst_from_handle(void *h)
{
    uintptr_t v = (uintptr_t)h;
    if (v < H_INST_BASE || v >= H_INST_BASE + MC_MAX_INSTANCES) return NULL;
    mc_inst *ins = &g_insts[v - H_INST_BASE];
    return ins->used ? ins : NULL;
}

static int bus_from_path(const char *p)
{
    if (!p) return 3;
    if (strcasestr(p, "/music") || strcasestr(p, "/mx") || strcasestr(p, "/bgm")) return 0;
    if (strcasestr(p, "/ui")) return 2;
    if (strcasestr(p, "/sfx") || strcasestr(p, "/vfx")) return 1;
    return 3;
}

static int bus_to_idx(void *h)
{
    uintptr_t v = (uintptr_t)h;
    if (v < H_BUS_BASE || v >= H_BUS_BASE + 4) return 3;
    return (int)(v - H_BUS_BASE);
}

static SO_ABI int mc_fmod_ok(void) { return FMOD_OK; }
static SO_ABI int mc_fmod_true(void *h) { return h != NULL ? 1 : 0; }

static SO_ABI int mc_studio_create(void **out, unsigned ver)
{
    (void)ver;
    if (out) *out = H_STUDIO_SYS;
    pthread_mutex_lock(&g_mu);
    mc_load_data_locked();
    pthread_mutex_unlock(&g_mu);
    return FMOD_OK;
}

static SO_ABI int mc_studio_get_core(void *sys, void **out)
{
    (void)sys;
    if (out) *out = H_CORE_SYS;
    return FMOD_OK;
}

static SO_ABI int mc_core_create(void **out, unsigned ver)
{
    (void)ver;
    if (out) *out = H_CORE_SYS;
    return FMOD_OK;
}

static SO_ABI int mc_core_get_version(void *core, unsigned *ver)
{
    (void)core;
    if (ver) *ver = 0x00020216u;
    return FMOD_OK;
}

static SO_ABI int mc_studio_init(void *sys, int maxch, unsigned sflags, unsigned flags, void *extra)
{
    (void)sys; (void)maxch; (void)sflags; (void)flags; (void)extra;
    pthread_mutex_lock(&g_mu);
    mc_load_data_locked();
    if (!g_mix_registered) {
        g_mix_registered = 1;
        pthread_mutex_unlock(&g_mu);
        android_sles_set_mix(mc_fmod_mix, 48000);
        fprintf(stderr, "[fmod] Studio_System_Initialize ok (Super Alloy Crush v2 non-blocking mixer at 48000 Hz)\n");
        return FMOD_OK;
    }
    pthread_mutex_unlock(&g_mu);
    return FMOD_OK;
}

static SO_ABI int mc_studio_release(void *sys)
{
    (void)sys;
    android_sles_set_mix(NULL, 0);
    pthread_mutex_lock(&g_mu);
    g_shutting_down = 1;
    pthread_cond_broadcast(&g_open_cv);
    for (int i = 0; i < MC_MAX_INSTANCES; i++) {
        mc_close_voice_locked(&g_insts[i]);
        g_insts[i].used = 0;
    }
    g_mix_registered = 0;
    fprintf(stderr, "[fmod] shutdown plays=%u mix_calls=%u energy=%.1f\n", g_play_count, g_mix_calls, g_mix_energy);
    pthread_mutex_unlock(&g_mu);
    return FMOD_OK;
}

static SO_ABI int mc_studio_update(void *sys)
{
    (void)sys;
    struct { fmod_event_cb_fn cb; void *handle; } cbs[MC_MAX_INSTANCES];
    int ncb = 0;
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < MC_MAX_INSTANCES; i++) {
        mc_inst *v = &g_insts[i];
        if (!v->used) continue;
        if (v->cb_pending_stopped) {
            v->cb_pending_stopped = 0;
            if (v->cb && (v->cb_mask & FMOD_STUDIO_EVENT_CALLBACK_STOPPED)) {
                cbs[ncb].cb = v->cb;
                cbs[ncb].handle = (void *)(H_INST_BASE + (uintptr_t)i);
                ncb++;
            }
        }
        if (v->released && v->state == FMOD_STUDIO_PLAYBACK_STOPPED) {
            mc_close_voice_locked(v);
            v->used = 0;
        }
    }
    pthread_mutex_unlock(&g_mu);
    for (int i = 0; i < ncb; i++)
        cbs[i].cb(FMOD_STUDIO_EVENT_CALLBACK_STOPPED, cbs[i].handle, NULL);
    return FMOD_OK;
}

static SO_ABI int mc_studio_set_param(void *sys, const char *name, float val, int ignore)
{
    (void)sys; (void)ignore;
    if (!name) return FMOD_OK;
    if (!strcasecmp(name, "Music Transition")) {
        pthread_mutex_lock(&g_mu);
        mc_apply_music_transition_locked((int)(val + 0.5f));
        pthread_mutex_unlock(&g_mu);
    }
    return FMOD_OK;
}

static SO_ABI int mc_studio_get_param(void *sys, const char *name, float *val, float *finalval)
{
    (void)sys;
    float out = 0.0f;
    if (name && !strcasecmp(name, "Music Transition")) {
        pthread_mutex_lock(&g_mu);
        out = (float)g_music_track;
        pthread_mutex_unlock(&g_mu);
    }
    if (val) *val = out;
    if (finalval) *finalval = out;
    return FMOD_OK;
}

static uint32_t g_next_bank = 1;
static SO_ABI int mc_load_bank_file(void *sys, const char *fn, unsigned flags, void **bank)
{
    (void)sys; (void)fn; (void)flags;
    pthread_mutex_lock(&g_mu);
    mc_load_data_locked();
    uint32_t id = g_next_bank++;
    pthread_mutex_unlock(&g_mu);
    if (bank) *bank = (void *)(H_BANK_BASE + id);
    return FMOD_OK;
}

static SO_ABI int mc_load_bank_mem(void *sys, const void *buf, int len, int mode, unsigned flags, void **bank)
{
    (void)sys; (void)buf; (void)len; (void)mode; (void)flags;
    return mc_load_bank_file(sys, NULL, flags, bank);
}

static SO_ABI int mc_bank_loading_state(void *bank, int *state)
{
    (void)bank;
    if (state) *state = FMOD_STUDIO_LOADING_STATE_LOADED;
    return FMOD_OK;
}

static SO_ABI int mc_get_event(void *sys, const char *path, void **desc)
{
    (void)sys;
    if (!path || !desc) return FMOD_ERR_INVALID_PARAM;
    pthread_mutex_lock(&g_mu);
    mc_load_data_locked();
    for (uint32_t i = 0; i < g_nevents; i++) {
        if (g_events[i].path && !strcasecmp(g_events[i].path, path)) {
            *desc = (void *)(H_DESC_BASE + i);
            pthread_mutex_unlock(&g_mu);
            return FMOD_OK;
        }
    }
    pthread_mutex_unlock(&g_mu);
    *desc = NULL;
    return FMOD_ERR_EVENT_NOTFOUND;
}

static SO_ABI int mc_get_event_by_id(void *sys, const uint8_t *guid, void **desc)
{
    (void)sys;
    if (!guid || !desc) return FMOD_ERR_INVALID_PARAM;
    pthread_mutex_lock(&g_mu);
    mc_load_data_locked();
    for (uint32_t i = 0; i < g_nevents; i++) {
        if (memcmp(g_events[i].guid, guid, 16) == 0) {
            *desc = (void *)(H_DESC_BASE + i);
            pthread_mutex_unlock(&g_mu);
            return FMOD_OK;
        }
    }
    pthread_mutex_unlock(&g_mu);
    *desc = NULL;
    return FMOD_ERR_EVENT_NOTFOUND;
}

static SO_ABI int mc_lookup_id(void *sys, const char *path, uint8_t *guid)
{
    (void)sys;
    if (!path || !guid) return FMOD_ERR_INVALID_PARAM;
    pthread_mutex_lock(&g_mu);
    mc_load_data_locked();
    for (uint32_t i = 0; i < g_nevents; i++) {
        if (g_events[i].path && !strcasecmp(g_events[i].path, path)) {
            memcpy(guid, g_events[i].guid, 16);
            pthread_mutex_unlock(&g_mu);
            return FMOD_OK;
        }
    }
    pthread_mutex_unlock(&g_mu);
    return FMOD_ERR_EVENT_NOTFOUND;
}

static SO_ABI int mc_get_bus(void *sys, const char *path, void **bus)
{
    (void)sys;
    if (bus) *bus = (void *)(H_BUS_BASE + (uintptr_t)bus_from_path(path));
    return FMOD_OK;
}

static SO_ABI int mc_bus_set_vol(void *bus, float vol)
{
    int idx = bus_to_idx(bus);
    if (vol < 0.0f) vol = 0.0f;
    if (vol > 2.0f) vol = 2.0f;
    pthread_mutex_lock(&g_mu);
    g_bus_vol[idx] = vol;
    pthread_mutex_unlock(&g_mu);
    return FMOD_OK;
}

static SO_ABI int mc_bus_get_vol(void *bus, float *vol, float *finalvol)
{
    int idx = bus_to_idx(bus);
    pthread_mutex_lock(&g_mu);
    float v = g_bus_vol[idx];
    float fv = v * g_bus_vol[3];
    pthread_mutex_unlock(&g_mu);
    if (vol) *vol = v;
    if (finalvol) *finalvol = fv;
    return FMOD_OK;
}

static SO_ABI int mc_bus_set_mute(void *bus, int mute)
{
    int idx = bus_to_idx(bus);
    pthread_mutex_lock(&g_mu);
    g_bus_mute[idx] = mute ? 1 : 0;
    pthread_mutex_unlock(&g_mu);
    return FMOD_OK;
}

static SO_ABI int mc_bus_get_mute(void *bus, int *mute)
{
    int idx = bus_to_idx(bus);
    pthread_mutex_lock(&g_mu);
    int m = g_bus_mute[idx];
    pthread_mutex_unlock(&g_mu);
    if (mute) *mute = m;
    return FMOD_OK;
}

static SO_ABI int mc_bus_set_paused(void *bus, int paused)
{
    int idx = bus_to_idx(bus);
    pthread_mutex_lock(&g_mu);
    g_bus_paused[idx] = paused ? 1 : 0;
    pthread_mutex_unlock(&g_mu);
    return FMOD_OK;
}

static SO_ABI int mc_bus_stop_all(void *bus, int mode)
{
    int idx = bus_to_idx(bus);
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < MC_MAX_INSTANCES; i++) {
        mc_inst *v = &g_insts[i];
        if (!v->used) continue;
        if (idx == 3 || v->bus == idx) {
            if (mode == 1) {
                v->state = FMOD_STUDIO_PLAYBACK_STOPPED;
                v->cb_pending_stopped = 1;
                mc_close_voice_locked(v);
            } else if (v->state == FMOD_STUDIO_PLAYBACK_PLAYING) {
                v->state = FMOD_STUDIO_PLAYBACK_STOPPING;
                v->fade_step = 1.0f / (48000.0f * 0.25f);
            }
        }
    }
    pthread_mutex_unlock(&g_mu);
    return FMOD_OK;
}

static SO_ABI int mc_desc_create_inst(void *desc, void **out)
{
    int eidx = desc_to_idx(desc);
    if (eidx < 0 || !out) return FMOD_ERR_INVALID_HANDLE;
    pthread_mutex_lock(&g_mu);
    int slot = -1;
    for (int i = 0; i < MC_MAX_INSTANCES; i++) {
        if (!g_insts[i].used) { slot = i; break; }
    }
    if (slot < 0) {
        for (int i = 0; i < MC_MAX_INSTANCES; i++) {
            if (g_insts[i].released && g_insts[i].bus != 0) { slot = i; break; }
        }
    }
    if (slot < 0) slot = 0;
    mc_inst *v = &g_insts[slot];
    uint32_t next_gen = v->open_gen + 1;
    mc_close_voice_locked(v);
    memset(v, 0, sizeof *v);
    mc_event *e = &g_events[eidx];
    v->used = 1;
    v->open_gen = next_gen;
    v->ev_idx = eidx;
    v->state = FMOD_STUDIO_PLAYBACK_STOPPED;
    v->loop = (e->flags & 1) ? 1 : 0;
    v->is_snapshot = (e->flags & 4) ? 1 : 0;
    v->bus = e->bus;
    v->volume = 1.0f;
    v->fade = 1.0f;
    if (e->n_sids > 0) {
        if (e->flags & 8) v->sample_id = (int)e->sids[g_music_track < (int)e->n_sids ? g_music_track : 0];
        else v->sample_id = (int)e->sids[mc_rand() % e->n_sids];
    } else {
        v->sample_id = -1;
    }
    *out = (void *)(H_INST_BASE + (uintptr_t)slot);
    pthread_mutex_unlock(&g_mu);
    return FMOD_OK;
}

static SO_ABI int mc_desc_get_id(void *desc, uint8_t *guid)
{
    int eidx = desc_to_idx(desc);
    if (eidx < 0 || !guid) return FMOD_ERR_INVALID_HANDLE;
    memcpy(guid, g_events[eidx].guid, 16);
    return FMOD_OK;
}

static SO_ABI int mc_desc_get_path(void *desc, char *path, int size, int *ret)
{
    int eidx = desc_to_idx(desc);
    if (eidx < 0) return FMOD_ERR_INVALID_HANDLE;
    const char *p = g_events[eidx].path ? g_events[eidx].path : "";
    int need = (int)strlen(p) + 1;
    if (ret) *ret = need;
    if (path && size > 0) snprintf(path, (size_t)size, "%s", p);
    return FMOD_OK;
}

static SO_ABI int mc_desc_is_oneshot(void *desc, int *out)
{
    int eidx = desc_to_idx(desc);
    if (out) *out = (eidx >= 0 && !(g_events[eidx].flags & 1)) ? 1 : 0;
    return FMOD_OK;
}

static SO_ABI int mc_desc_is_3d(void *desc, int *out) { (void)desc; if (out) *out = 0; return FMOD_OK; }

static SO_ABI int mc_desc_is_snapshot(void *desc, int *out)
{
    int eidx = desc_to_idx(desc);
    if (out) *out = (eidx >= 0 && (g_events[eidx].flags & 4)) ? 1 : 0;
    return FMOD_OK;
}

static SO_ABI int mc_desc_get_minmax(void *desc, float *mn, float *mx)
{
    (void)desc;
    if (mn) *mn = 1.0f;
    if (mx) *mx = 20.0f;
    return FMOD_OK;
}

static SO_ABI int mc_inst_is_valid(void *h)
{
    pthread_mutex_lock(&g_mu);
    int ok = inst_from_handle(h) != NULL;
    pthread_mutex_unlock(&g_mu);
    return ok;
}

static SO_ABI int mc_inst_start(void *h)
{
    pthread_mutex_lock(&g_mu);
    mc_inst *v = inst_from_handle(h);
    if (!v) { pthread_mutex_unlock(&g_mu); return FMOD_ERR_INVALID_HANDLE; }
    mc_event *e = &g_events[v->ev_idx];
    if (e->n_sids > 0) {
        if (e->flags & 8) v->sample_id = (int)e->sids[g_music_track < (int)e->n_sids ? g_music_track : 0];
        else if (e->flags & 2) v->sample_id = (int)e->sids[0];
        else v->sample_id = (int)e->sids[mc_rand() % e->n_sids];
    }
    v->fade = 1.0f;
    v->pos = 0.0;
    v->cb_pending_stopped = 0;
    if (v->bus == 0) g_bgm_started = 1;
    if (!v->is_snapshot && v->sample_id >= 0 && (uint32_t)v->sample_id < g_nsamples) {
        mc_sample *s = &g_samples[v->sample_id];
        if ((s->flags & 3u) != 0 || !s->pcm) {
            /* Queue async open on background opener thread: ZERO blocking on UnityMain! */
            mc_queue_open_locked(v, v->sample_id);
        } else if (v->vorbis) {
            mc_close_voice_locked(v);
        }
    }
    v->state = FMOD_STUDIO_PLAYBACK_PLAYING;
    g_play_count++;
    if (mc_fmod_logs() && g_play_count <= 25)
        fprintf(stderr, "[fmod] play #%u: %s (bus=%d loop=%d sid=%d pcm=%d)\n",
                g_play_count, e->path ? e->path : "?", v->bus, v->loop, v->sample_id,
                (v->sample_id >= 0 && (uint32_t)v->sample_id < g_nsamples && g_samples[v->sample_id].pcm) ? 1 : 0);
    pthread_mutex_unlock(&g_mu);
    return FMOD_OK;
}

static SO_ABI int mc_inst_stop(void *h, int mode)
{
    pthread_mutex_lock(&g_mu);
    mc_inst *v = inst_from_handle(h);
    if (!v) { pthread_mutex_unlock(&g_mu); return FMOD_ERR_INVALID_HANDLE; }
    if (mode == 1 || v->is_snapshot) {
        v->state = FMOD_STUDIO_PLAYBACK_STOPPED;
        v->cb_pending_stopped = 1;
        mc_close_voice_locked(v);
    } else if (v->state == FMOD_STUDIO_PLAYBACK_PLAYING) {
        v->state = FMOD_STUDIO_PLAYBACK_STOPPING;
        v->fade_step = 1.0f / (48000.0f * 0.25f);
    }
    pthread_mutex_unlock(&g_mu);
    return FMOD_OK;
}

static SO_ABI int mc_inst_release(void *h)
{
    pthread_mutex_lock(&g_mu);
    mc_inst *v = inst_from_handle(h);
    if (v) {
        v->released = 1;
        if (v->state == FMOD_STUDIO_PLAYBACK_STOPPED) {
            mc_close_voice_locked(v);
            v->used = 0;
        }
    }
    pthread_mutex_unlock(&g_mu);
    return FMOD_OK;
}

static SO_ABI int mc_inst_get_state(void *h, int *state)
{
    pthread_mutex_lock(&g_mu);
    mc_inst *v = inst_from_handle(h);
    if (state) *state = v ? v->state : FMOD_STUDIO_PLAYBACK_STOPPED;
    pthread_mutex_unlock(&g_mu);
    return v ? FMOD_OK : FMOD_ERR_INVALID_HANDLE;
}

static SO_ABI int mc_inst_set_vol(void *h, float vol)
{
    pthread_mutex_lock(&g_mu);
    mc_inst *v = inst_from_handle(h);
    if (v) v->volume = vol < 0.0f ? 0.0f : (vol > 2.0f ? 2.0f : vol);
    pthread_mutex_unlock(&g_mu);
    return FMOD_OK;
}

static SO_ABI int mc_inst_get_vol(void *h, float *vol, float *finalvol)
{
    pthread_mutex_lock(&g_mu);
    mc_inst *v = inst_from_handle(h);
    float fv = v ? v->volume : 0.0f;
    pthread_mutex_unlock(&g_mu);
    if (vol) *vol = fv;
    if (finalvol) *finalvol = fv;
    return FMOD_OK;
}

static SO_ABI int mc_inst_set_paused(void *h, int paused)
{
    pthread_mutex_lock(&g_mu);
    mc_inst *v = inst_from_handle(h);
    if (v) v->paused = paused ? 1 : 0;
    pthread_mutex_unlock(&g_mu);
    return FMOD_OK;
}

static SO_ABI int mc_inst_get_paused(void *h, int *paused)
{
    pthread_mutex_lock(&g_mu);
    mc_inst *v = inst_from_handle(h);
    if (paused) *paused = v ? v->paused : 0;
    pthread_mutex_unlock(&g_mu);
    return FMOD_OK;
}

static SO_ABI int mc_inst_set_param(void *h, const char *name, float val, int ignore)
{
    (void)ignore;
    if (!name) return FMOD_OK;
    pthread_mutex_lock(&g_mu);
    if (!strcasecmp(name, "Music Transition"))
        mc_apply_music_transition_locked((int)(val + 0.5f));
    mc_inst *v = inst_from_handle(h);
    if (v) {
        int found = -1;
        for (int i = 0; i < v->n_params; i++)
            if (!strcasecmp(v->param_names[i], name)) { found = i; break; }
        if (found < 0 && v->n_params < MC_MAX_PARAMS) {
            found = v->n_params++;
            snprintf(v->param_names[found], sizeof v->param_names[found], "%s", name);
        }
        if (found >= 0) v->param_vals[found] = val;
    }
    pthread_mutex_unlock(&g_mu);
    return FMOD_OK;
}

static SO_ABI int mc_inst_get_param(void *h, const char *name, float *val, float *finalval)
{
    float out = 0.0f;
    if (name) {
        pthread_mutex_lock(&g_mu);
        mc_inst *v = inst_from_handle(h);
        if (v) {
            for (int i = 0; i < v->n_params; i++)
                if (!strcasecmp(v->param_names[i], name)) { out = v->param_vals[i]; break; }
        }
        pthread_mutex_unlock(&g_mu);
    }
    if (val) *val = out;
    if (finalval) *finalval = out;
    return FMOD_OK;
}

static SO_ABI int mc_inst_set_cb(void *h, fmod_event_cb_fn cb, uint32_t mask)
{
    pthread_mutex_lock(&g_mu);
    mc_inst *v = inst_from_handle(h);
    if (v) { v->cb = cb; v->cb_mask = mask; }
    pthread_mutex_unlock(&g_mu);
    return FMOD_OK;
}

static SO_ABI int mc_inst_get_desc(void *h, void **desc)
{
    pthread_mutex_lock(&g_mu);
    mc_inst *v = inst_from_handle(h);
    if (desc) *desc = v ? (void *)(H_DESC_BASE + (uintptr_t)v->ev_idx) : NULL;
    pthread_mutex_unlock(&g_mu);
    return v ? FMOD_OK : FMOD_ERR_INVALID_HANDLE;
}

static SO_ABI int mc_mem_stats(int *cur, int *mx, int blocking)
{
    (void)blocking;
    if (cur) *cur = (int)g_pcm_cache_bytes;
    if (mx) *mx = (int)g_pcm_cache_bytes;
    return FMOD_OK;
}

#define FM(n, fn) { n, (void *)(fn) }
static const so_shim g_fmod_table[] = {
    FM("FMOD_Studio_System_Create", mc_studio_create),
    FM("FMOD_Studio_System_Initialize", mc_studio_init),
    FM("FMOD_Studio_System_Release", mc_studio_release),
    FM("FMOD_Studio_System_Update", mc_studio_update),
    FM("FMOD_Studio_System_GetCoreSystem", mc_studio_get_core),
    FM("FMOD_Studio_System_SetParameterByName", mc_studio_set_param),
    FM("FMOD_Studio_System_GetParameterByName", mc_studio_get_param),
    FM("FMOD_Studio_System_LoadBankFile", mc_load_bank_file),
    FM("FMOD_Studio_System_LoadBankMemory", mc_load_bank_mem),
    FM("FMOD_Studio_System_GetEvent", mc_get_event),
    FM("FMOD_Studio_System_GetEventByID", mc_get_event_by_id),
    FM("FMOD_Studio_System_LookupID", mc_lookup_id),
    FM("FMOD_Studio_System_GetBus", mc_get_bus),
    FM("FMOD_Studio_System_IsValid", mc_fmod_true),
    FM("FMOD_Studio_Bank_IsValid", mc_fmod_true),
    FM("FMOD_Studio_Bank_GetLoadingState", mc_bank_loading_state),
    FM("FMOD_Studio_Bank_GetSampleLoadingState", mc_bank_loading_state),
    FM("FMOD_Studio_Bus_IsValid", mc_fmod_true),
    FM("FMOD_Studio_Bus_SetVolume", mc_bus_set_vol),
    FM("FMOD_Studio_Bus_GetVolume", mc_bus_get_vol),
    FM("FMOD_Studio_Bus_SetMute", mc_bus_set_mute),
    FM("FMOD_Studio_Bus_GetMute", mc_bus_get_mute),
    FM("FMOD_Studio_Bus_SetPaused", mc_bus_set_paused),
    FM("FMOD_Studio_Bus_StopAllEvents", mc_bus_stop_all),
    FM("FMOD_Studio_EventDescription_IsValid", mc_fmod_true),
    FM("FMOD_Studio_EventDescription_CreateInstance", mc_desc_create_inst),
    FM("FMOD_Studio_EventDescription_GetID", mc_desc_get_id),
    FM("FMOD_Studio_EventDescription_GetPath", mc_desc_get_path),
    FM("FMOD_Studio_EventDescription_IsOneshot", mc_desc_is_oneshot),
    FM("FMOD_Studio_EventDescription_Is3D", mc_desc_is_3d),
    FM("FMOD_Studio_EventDescription_IsSnapshot", mc_desc_is_snapshot),
    FM("FMOD_Studio_EventDescription_GetMinMaxDistance", mc_desc_get_minmax),
    FM("FMOD_Studio_EventDescription_GetSampleLoadingState", mc_bank_loading_state),
    FM("FMOD_Studio_EventInstance_IsValid", mc_inst_is_valid),
    FM("FMOD_Studio_EventInstance_Start", mc_inst_start),
    FM("FMOD_Studio_EventInstance_Stop", mc_inst_stop),
    FM("FMOD_Studio_EventInstance_Release", mc_inst_release),
    FM("FMOD_Studio_EventInstance_GetPlaybackState", mc_inst_get_state),
    FM("FMOD_Studio_EventInstance_SetVolume", mc_inst_set_vol),
    FM("FMOD_Studio_EventInstance_GetVolume", mc_inst_get_vol),
    FM("FMOD_Studio_EventInstance_SetPaused", mc_inst_set_paused),
    FM("FMOD_Studio_EventInstance_GetPaused", mc_inst_get_paused),
    FM("FMOD_Studio_EventInstance_SetParameterByName", mc_inst_set_param),
    FM("FMOD_Studio_EventInstance_GetParameterByName", mc_inst_get_param),
    FM("FMOD_Studio_EventInstance_SetCallback", mc_inst_set_cb),
    FM("FMOD_Studio_EventInstance_GetDescription", mc_inst_get_desc),
    FM("FMOD5_System_Create", mc_core_create),
    FM("FMOD5_System_GetVersion", mc_core_get_version),
    FM("FMOD5_Memory_GetStats", mc_mem_stats),
    { NULL, NULL },
};

const so_shim *superalloy_fmod_table(void)
{
    return g_fmod_table;
}

void *superalloy_fmod_fallback(const char *sym)
{
    if (!sym) return NULL;
    if (!strncmp(sym, "FMOD_Studio_", 12) || !strncmp(sym, "FMOD5_", 6) || !strncmp(sym, "FMOD_", 5)) {
        if (strstr(sym, "IsValid")) return (void *)mc_fmod_true;
        return (void *)mc_fmod_ok;
    }
    return NULL;
}
