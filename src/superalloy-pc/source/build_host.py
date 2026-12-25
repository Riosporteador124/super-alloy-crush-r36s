"""Cross-build Super Alloy Crush ARMv7/glibc 2.30 Unity host (`superalloy-host`) via Zig."""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import shutil
import subprocess
import zipfile
from elftools.elf.elffile import ELFFile

TOOLS = Path(__file__).resolve().parent
PROJECT = TOOLS.parent
WORKSPACE = Path(os.environ.get("PORTLANDIA_ROOT", str(PROJECT.parent)))
NEON = WORKSPACE / "NeonInferno_ArkOS"
MUMMY_RUNTIME = WORKSPACE / "MummyDemastered_ArkOS/work/host-build/runtime"
FIRMWARE = WORKSPACE / "NeverAlone_ArkOS/native32/sysroot/usr"
FALLBACK_INCLUDE = WORKSPACE / "IronMeat_Opt/host-r36-build/include"
ZIG = WORKSPACE / "PorteadorUniversal/datos/toolchains/zig-0.13.0/zig-windows-x86_64-0.13.0/zig.exe"
TARGET = ["-target", "arm-linux-gnueabihf.2.30", "-mcpu=cortex_a7"]

BUILD = Path(os.environ.get("SA_HOST_BUILD_DIR", str(PROJECT / "work/host-r36")))
SOURCE = BUILD / "runtime"
GLES = SOURCE / "thirdparty/libhybris/hybris/include"
OBJ = BUILD / "objects"
OUT = Path(os.environ.get("SA_HOST_OUT", str(PROJECT / "bin/superalloy-host")))

MODULES = {
    "host": (
        "ua_host input pointer osk frames framerate gcbudget quality glhooks hitches prof "
        "threads futex gltrace glopt glmemo gpuidle glpass glrename glrec glrec_fg msaafix "
        "display display_sdl fbdev steamstub plugins plugstubs wwise desktopenv mono64 unityhooks "
        "wwplay wwplay_vorbis superalloy_fps superalloy_fmod"
    ),
    "android": (
        "log_shim native_window asset_manager looper_input_sensor choreographer "
        "ndk_newer opensles media_ndk egl_glue shim_tables"
    ),
    "jni": (
        "fakejni unityplayer up_android up_input up_softinput up_media up_tls up_fmod "
        "up_http up_unity6 up_legacy"
    ),
    "loader": "so_loader softfp fastclock hybris_compat",
    "media": (
        "um_format um_extractor um_webm um_mp4 um_codec um_surface um_vpx um_audio "
        "um_h264 um_ffmpeg um_stubs um_compat"
    ),
}
HYBRIS_MODULES = (
    "common/sysconf common/hooks_shm common/logging common/strlcpy common/strlcat "
    "common/legacy_properties/properties common/legacy_properties/cache "
    "common/legacy_properties/runtime_cache properties/hybris_properties"
)


def replace_exact(path: Path, before: str, after: str) -> None:
    text = path.read_text(encoding="utf-8")
    if text.count(before) != 1:
        raise ValueError(f"Unexpected layout in {path.name}: {before!r}")
    path.write_text(text.replace(before, after), encoding="utf-8", newline="\n")


def setup() -> None:
    if BUILD.exists():
        shutil.rmtree(BUILD)
    OBJ.mkdir(parents=True, exist_ok=True)
    for directory in (*MODULES, "mono64", "thirdparty/stb"):
        shutil.copytree(
            MUMMY_RUNTIME / directory,
            SOURCE / directory,
            dirs_exist_ok=True,
            ignore=shutil.ignore_patterns("out", "test", "docker", "*.o"),
        )
    for obsolete in ("host/mummy_input.h", "host/publish_input.inc", "host/neon_fps.c"):
        p = SOURCE / obsolete
        if p.exists():
            p.unlink()

    hybris = (SOURCE / "thirdparty/libhybris").resolve()
    with zipfile.ZipFile(NEON / "work/libhybris-source.zip") as archive:
        for entry in archive.infolist():
            if entry.is_dir():
                continue
            dst = hybris.joinpath(*Path(entry.filename).parts[1:]).resolve()
            if not dst.is_relative_to(hybris):
                raise ValueError(f"Invalid archive path: {entry.filename}")
            dst.parent.mkdir(parents=True, exist_ok=True)
            with archive.open(entry) as src, dst.open("wb") as out:
                shutil.copyfileobj(src, out)

    # 1. ARMv7 stability patches (bionic mutex unlock + LDRD SIGILL recovery + 4 MiB APK block cache + UA_STATE_DIR)
    shutil.copyfile(TOOLS / "apk_cache.inc", SOURCE / "loader/apk_cache.inc")
    hc = SOURCE / "loader/hybris_compat.c"
    hsrc = hc.read_text(encoding="utf-8")
    start = hsrc.index("static int bionic_mutex_unlock(void *m)")
    end = hsrc.index("static int bionic_mutex_timedlock", start)
    unlock_c = (NEON / "tools/android_mutex_unlock.c").read_text(encoding="utf-8")
    hsrc = hsrc[:start] + unlock_c + "\n" + hsrc[end:]
    entry = "static int bionic_sigaction(int sig,"
    call = "int r = sigaction(sig, act ? &ga : NULL, old ? &go : NULL);"
    compat = (NEON / "tools/arm_load_compat.c").read_text(encoding="utf-8")
    hsrc = hsrc.replace(call, call.replace("= sigaction", "= neon_sigaction")).replace(entry, compat + "\n" + entry)
    hsrc = hsrc.replace(
        '#include "armtimer.h"',
        '#include "armtimer.h"\n#include "apk_cache.inc"',
        1,
    )
    hsrc = hsrc.replace(
        "return fgets(dst, n, _get_actual_fp(fp));",
        "return bionic_apk_fgets(dst, n, fp);",
        1,
    ).replace(
        "return fread(buf, size, count, _get_actual_fp(fp));",
        "return bionic_apk_fread(buf, size, count, fp);",
        1,
    ).replace(
        "return fwrite(buf, size, count, _get_actual_fp(fp));",
        "return bionic_apk_fwrite(buf, size, count, fp);",
        1,
    ).replace(
        '    { "__fread_chk", (void *)bionic_fread_chk }, { "__fwrite_chk", (void *)bionic_fwrite_chk },',
        '    { "__fread_chk", (void *)bionic_fread_chk }, { "__fwrite_chk", (void *)bionic_fwrite_chk },\n'
        '    { "fopen", (void *)bionic_apk_fopen }, { "fopen64", (void *)bionic_apk_fopen },\n'
        '    { "fclose", (void *)bionic_apk_fclose }, { "fread", (void *)bionic_apk_fread },\n'
        '    { "fread_unlocked", (void *)bionic_apk_fread }, { "fwrite", (void *)bionic_apk_fwrite },\n'
        '    { "fwrite_unlocked", (void *)bionic_apk_fwrite }, { "fseek", (void *)bionic_apk_fseek },\n'
        '    { "fseeko", (void *)bionic_apk_fseeko }, { "fseeko64", (void *)bionic_apk_fseeko64 },\n'
        '    { "ftell", (void *)bionic_apk_ftell }, { "ftello", (void *)bionic_apk_ftello },\n'
        '    { "ftello64", (void *)bionic_apk_ftello64 }, { "feof", (void *)bionic_apk_feof },\n'
        '    { "feof_unlocked", (void *)bionic_apk_feof }, { "ferror", (void *)bionic_apk_ferror },\n'
        '    { "ferror_unlocked", (void *)bionic_apk_ferror }, { "clearerr", (void *)bionic_apk_clearerr },\n'
        '    { "clearerr_unlocked", (void *)bionic_apk_clearerr }, { "fgetc", (void *)bionic_apk_fgetc },\n'
        '    { "fgetc_unlocked", (void *)bionic_apk_fgetc }, { "getc", (void *)bionic_apk_fgetc },\n'
        '    { "getc_unlocked", (void *)bionic_apk_fgetc }, { "ungetc", (void *)bionic_apk_ungetc },\n'
        '    { "fgets", (void *)bionic_apk_fgets }, { "fgets_unlocked", (void *)bionic_apk_fgets },\n'
        '    { "setvbuf", (void *)bionic_apk_setvbuf }, { "setbuf", (void *)bionic_apk_setbuf },\n'
        '    { "fileno", (void *)bionic_apk_fileno }, { "fileno_unlocked", (void *)bionic_apk_fileno },\n'
        '    { "rewind", (void *)bionic_apk_rewind },',
        1,
    )
    hc.write_text(hsrc, encoding="utf-8", newline="\n")

    ua = SOURCE / "host/ua_host.c"
    replace_exact(
        ua,
        '    snprintf(data, sizeof data, "%s/data", root);',
        '    const char *state = getenv("UA_STATE_NAME");\n'
        '    if (!state || !*state || strspn(state, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") != strlen(state))\n'
        '        state = "data";\n'
        '    const char *state_dir = getenv("UA_STATE_DIR");\n'
        '    if (state_dir && state_dir[0] == \'/\' && strlen(state_dir) < sizeof data)\n'
        '        snprintf(data, sizeof data, "%s", state_dir);\n'
        '    else\n'
        '        snprintf(data, sizeof data, "%s/%s", root, state);',
    )
    replace_exact(
        ua,
        "int main(int argc, char **argv)",
        "void neon_arm_module_loaded(so_module *module);\n"
        "static void sa_on_load(so_module *module) {\n"
        "    unityhooks_on_load(module);\n"
        "    neon_arm_module_loaded(module);\n"
        "}\n\nint main(int argc, char **argv)",
    )
    replace_exact(ua, "so_set_load_hook(unityhooks_on_load);", "so_set_load_hook(sa_on_load);")

    # 2. Export framerate cap so FPS overlay distinguishes measured FPS vs configured cap
    replace_exact(
        SOURCE / "host/framerate.h",
        "void framerate_frame(void *user);",
        "void framerate_frame(void *user);\nint framerate_active_cap(void);",
    )
    replace_exact(
        SOURCE / "host/framerate.c",
        "void framerate_frame(void *user)\n{\n    (void)user;\n    if (g_mode != M_ANDROID) apply();\n}",
        "void framerate_frame(void *user)\n{\n    (void)user;\n    if (g_mode != M_ANDROID) apply();\n}\n\n"
        "int framerate_active_cap(void)\n{\n    if (g_mode == M_ANDROID) return g_game > 0 ? g_game : 60;\n    return effective();\n}",
    )

    # 3. Super Alloy Crush FPS overlay (starts hidden, R3 toggle), input snapshot, and built-in FMOD Vorbis engine
    shutil.copyfile(TOOLS / "superalloy_fps.c", SOURCE / "host/superalloy_fps.c")
    shutil.copyfile(TOOLS / "superalloy_fmod.c", SOURCE / "host/superalloy_fmod.c")
    shutil.copyfile(TOOLS / "superalloy_input.h", SOURCE / "host/superalloy_input.h")
    shutil.copyfile(TOOLS / "superalloy_input.inc", SOURCE / "host/superalloy_input.inc")

    replace_exact(
        SOURCE / "host/plugins.c",
        '    if (!strcmp(id, "eos")) return plugstub_eos;\n    return NULL;',
        '    if (!strcmp(id, "eos")) return plugstub_eos;\n'
        '    extern const so_shim *superalloy_fmod_table(void);\n'
        '    if (!strcmp(id, "fmod")) return superalloy_fmod_table();\n'
        '    return NULL;',
    )
    replace_exact(
        SOURCE / "loader/so_loader.c",
        "    } else if (h->kind == H_FAKE) {\n"
        "        int found = 0;\n"
        "        if (h->table) p = table_lookup(h->table, symbol, &found);\n"
        "        if (!found) shims_lookup(symbol, &p);\n"
        "    }",
        "    } else if (h->kind == H_FAKE) {\n"
        "        extern void *superalloy_fmod_fallback(const char *sym);\n"
        "        int found = 0;\n"
        "        if (h->table) p = table_lookup(h->table, symbol, &found);\n"
        "        if (!found) shims_lookup(symbol, &p);\n"
        "        if (!p) p = superalloy_fmod_fallback(symbol);\n"
        "    }",
    )

    frames = SOURCE / "host/frames.c"
    replace_exact(
        frames,
        "void neon_fps_draw(int width, int height);\nvoid neon_fps_complete(void);",
        "void superalloy_fps_draw(int width, int height);\nvoid superalloy_fps_complete(void);",
    )
    replace_exact(
        frames,
        "    int w = g_width, h = g_height, rfb = 0, pbo = 0, align = 4;",
        "    int w = g_width, h = g_height, rfb = 0, pbo = 0, align = 4;\n"
        "    display_physical_size(&w, &h);",
    )
    replace_exact(
        frames,
        "    neon_fps_draw(g_width, g_height);",
        "    { int fw = g_width, fh = g_height; display_physical_size(&fw, &fh); superalloy_fps_draw(fw, fh); }",
    )
    replace_exact(frames, "    if (ok) neon_fps_complete();", "    if (ok) superalloy_fps_complete();")

    # 3b. Console-adaptive borderless fullscreen (UA_ASPECT=fill, default) & optional 16:9 letterbox (UA_ASPECT=16:9)
    disp_h = SOURCE / "host/display.h"
    replace_exact(
        disp_h,
        "void display_gpu_scale(int rw, int rh, int dw, int dh);\nvoid display_present_scaled(void);",
        "void display_gpu_scale(int rw, int rh, int dw, int dh);\n"
        "void display_gpu_scale_rect(int rw, int rh, int dw, int dh, int dx, int dy, int dstw, int dsth);\n"
        "void display_present_scaled(void);\n"
        "int display_physical_size(int *dw, int *dh);",
    )
    disp_c = SOURCE / "host/display.c"
    replace_exact(disp_c, "#include <stdlib.h>", "#include <math.h>\n#include <stdlib.h>")
    replace_exact(
        disp_c,
        "#define GL_COLOR_WRITEMASK 0x0C23\n#define GL_COLOR_BUFFER_BIT 0x4000\nstatic struct {\n"
        "    void (*GetIntegerv)(unsigned, int *);\n"
        "    void (*GetBooleanv)(unsigned, unsigned char *);\n"
        "    unsigned char (*IsEnabled)(unsigned);\n"
        "    void (*Enable)(unsigned), (*Disable)(unsigned);\n"
        "    void (*ColorMask)(unsigned char, unsigned char, unsigned char, unsigned char);",
        "#define GL_COLOR_CLEAR_VALUE 0x0C22\n#define GL_COLOR_WRITEMASK 0x0C23\n#define GL_COLOR_BUFFER_BIT 0x4000\n"
        "#define GL_COLOR 0x1800\n#define GL_DEPTH 0x1801\n#define GL_STENCIL 0x1802\nstatic struct {\n"
        "    void (*GetIntegerv)(unsigned, int *);\n"
        "    void (*GetBooleanv)(unsigned, unsigned char *);\n"
        "    void (*GetFloatv)(unsigned, float *);\n"
        "    unsigned char (*IsEnabled)(unsigned);\n"
        "    void (*Enable)(unsigned), (*Disable)(unsigned);\n"
        "    void (*ColorMask)(unsigned char, unsigned char, unsigned char, unsigned char);\n"
        "    void (*ClearColor)(float, float, float, float);\n"
        "    void (*Clear)(unsigned);",
    )
    replace_exact(
        disp_c,
        "static int g_srw, g_srh, g_sdw, g_sdh;          // set: display_gpu_scale\n"
        "static unsigned g_sfbo;\n"
        "static int g_sstate;                            // 0 not set up, 1 on, -1 failed (frames stay unscaled)\n\n"
        "void display_gpu_scale(int rw, int rh, int dw, int dh) { g_srw = rw; g_srh = rh; g_sdw = dw; g_sdh = dh; }",
        "static int g_srw, g_srh, g_sdw, g_sdh, g_sdx, g_sdy, g_sdw_dst, g_sdh_dst;\n"
        "static unsigned g_sfbo;\n"
        "static int g_sstate;                            // 0 not set up, 1 on, -1 failed (frames stay unscaled)\n"
        "static void (*g_invalidate_fb)(unsigned, int, const unsigned *);\n\n"
        "void display_gpu_scale_rect(int rw, int rh, int dw, int dh, int dx, int dy, int dstw, int dsth)\n"
        "{ g_srw = rw; g_srh = rh; g_sdw = dw; g_sdh = dh; g_sdx = dx; g_sdy = dy; g_sdw_dst = dstw; g_sdh_dst = dsth; }\n"
        "void display_gpu_scale(int rw, int rh, int dw, int dh) { display_gpu_scale_rect(rw, rh, dw, dh, 0, 0, dw, dh); }\n"
        "int display_physical_size(int *dw, int *dh)\n"
        "{ if (g_sdw <= 0 || g_sdh <= 0) return 0; if (dw) *dw = g_sdw; if (dh) *dh = g_sdh; return 1; }",
    )
    replace_exact(
        disp_c,
        "    L(GetIntegerv); L(GetBooleanv); L(IsEnabled); L(Enable); L(Disable); L(ColorMask); L(GenTextures);",
        "    L(GetIntegerv); L(GetBooleanv); L(GetFloatv); L(IsEnabled); L(Enable); L(Disable); L(ColorMask); L(ClearColor); L(Clear); L(GenTextures);\n"
        "    *(void **)&g_invalidate_fb = h ? dlsym(h, \"glInvalidateFramebuffer\") : NULL;\n"
        "    if (!g_invalidate_fb && gpa) *(void **)&g_invalidate_fb = gpa(\"glInvalidateFramebuffer\");",
    )
    replace_exact(
        disp_c,
        "    int rfb = 0, dfb = 0;\n"
        "    unsigned char mask[4];\n"
        "    G.GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &rfb);\n"
        "    G.GetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &dfb);\n"
        "    G.GetBooleanv(GL_COLOR_WRITEMASK, mask);\n"
        "    unsigned char sc = G.IsEnabled(GL_SCISSOR_TEST), rd = G.IsEnabled(GL_RASTERIZER_DISCARD);\n"
        "    if (sc) G.Disable(GL_SCISSOR_TEST);\n"
        "    if (rd) G.Disable(GL_RASTERIZER_DISCARD);\n"
        "    G.ColorMask(1, 1, 1, 1);\n"
        "    G.BindFramebuffer(GL_READ_FRAMEBUFFER, 0);\n"
        "    G.BindFramebuffer(GL_DRAW_FRAMEBUFFER, g_sfbo);\n"
        "    G.BlitFramebuffer(0, 0, g_srw, g_srh, 0, 0, g_srw, g_srh, GL_COLOR_BUFFER_BIT, GL_NEAREST);\n"
        "    G.BindFramebuffer(GL_READ_FRAMEBUFFER, g_sfbo);\n"
        "    G.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);\n"
        "    G.BlitFramebuffer(0, 0, g_srw, g_srh, 0, 0, g_sdw, g_sdh, GL_COLOR_BUFFER_BIT, GL_LINEAR);\n"
        "    G.BindFramebuffer(GL_READ_FRAMEBUFFER, (unsigned)rfb);\n"
        "    G.BindFramebuffer(GL_DRAW_FRAMEBUFFER, (unsigned)dfb);\n"
        "    G.ColorMask(mask[0], mask[1], mask[2], mask[3]);",
        "    int rfb = 0, dfb = 0;\n"
        "    unsigned char mask[4];\n"
        "    float cc[4] = {0.f, 0.f, 0.f, 1.f};\n"
        "    int need_clear = (g_sdx != 0 || g_sdy != 0 || g_sdw_dst != g_sdw || g_sdh_dst != g_sdh);\n"
        "    G.GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &rfb);\n"
        "    G.GetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &dfb);\n"
        "    G.GetBooleanv(GL_COLOR_WRITEMASK, mask);\n"
        "    if (need_clear) G.GetFloatv(GL_COLOR_CLEAR_VALUE, cc);\n"
        "    unsigned char sc = G.IsEnabled(GL_SCISSOR_TEST), rd = G.IsEnabled(GL_RASTERIZER_DISCARD);\n"
        "    if (sc) G.Disable(GL_SCISSOR_TEST);\n"
        "    if (rd) G.Disable(GL_RASTERIZER_DISCARD);\n"
        "    G.ColorMask(1, 1, 1, 1);\n"
        "    G.BindFramebuffer(GL_READ_FRAMEBUFFER, 0);\n"
        "    G.BindFramebuffer(GL_DRAW_FRAMEBUFFER, g_sfbo);\n"
        "    G.BlitFramebuffer(0, 0, g_srw, g_srh, 0, 0, g_srw, g_srh, GL_COLOR_BUFFER_BIT, GL_NEAREST);\n"
        "    G.BindFramebuffer(GL_READ_FRAMEBUFFER, g_sfbo);\n"
        "    G.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);\n"
        "    if (g_invalidate_fb) {\n"
        "        static const unsigned inv[3] = { GL_COLOR, GL_DEPTH, GL_STENCIL };\n"
        "        g_invalidate_fb(GL_DRAW_FRAMEBUFFER, 3, inv);\n"
        "    }\n"
        "    if (need_clear) {\n"
        "        G.ClearColor(0.f, 0.f, 0.f, 1.f);\n"
        "        G.Clear(GL_COLOR_BUFFER_BIT);\n"
        "    }\n"
        "    unsigned filt = (g_srw == g_sdw_dst && g_srh == g_sdh_dst) ? GL_NEAREST : GL_LINEAR;\n"
        "    G.BlitFramebuffer(0, 0, g_srw, g_srh, g_sdx, g_sdy, g_sdx + g_sdw_dst, g_sdy + g_sdh_dst, GL_COLOR_BUFFER_BIT, filt);\n"
        "    if (need_clear) G.ClearColor(cc[0], cc[1], cc[2], cc[3]);\n"
        "    G.BindFramebuffer(GL_READ_FRAMEBUFFER, (unsigned)rfb);\n"
        "    G.BindFramebuffer(GL_DRAW_FRAMEBUFFER, (unsigned)dfb);\n"
        "    G.ColorMask(mask[0], mask[1], mask[2], mask[3]);",
    )
    replace_exact(
        disp_c,
        "    int w, h, pw, ph;\n"
        "    if (fbdev_render_size(&w, &h)) android_window_set_size(w, h);\n"
        "    else if (fbdev_gpu_render_size(&w, &h, &pw, &ph)) {",
        "    int w, h, pw, ph;\n"
        "    const char *ua_asp = getenv(\"UA_ASPECT\");\n"
        "    ANativeWindow *win0 = android_window_get();\n"
        "    int fw = ANativeWindow_getWidth(win0), fh = ANativeWindow_getHeight(win0), fasp = 0;\n"
        "    if (ua_asp && !strcmp(ua_asp, \"16:9\") && fw > 0 && fh > 0) {\n"
        "        int dst_w = fw, dst_h = fh;\n"
        "        if (fw * 9 > fh * 16) { dst_w = ((fh * 16 + 4) / 9) & ~1; if (dst_w > fw) dst_w = fw & ~1; }\n"
        "        else if (fw * 9 < fh * 16) { dst_h = ((fw * 9 + 8) / 16) & ~1; if (dst_h > fh) dst_h = fh & ~1; }\n"
        "        if (dst_w != fw || dst_h != fh) {\n"
        "            static struct { unsigned short w, h; } fpanel;\n"
        "            fpanel.w = (unsigned short)fw; fpanel.h = (unsigned short)fh;\n"
        "            android_window_set_size(dst_w, dst_h);\n"
        "            android_window_set_native(&fpanel);\n"
        "            egl_glue_set_report_size(dst_w, dst_h);\n"
        "            display_gpu_scale_rect(dst_w, dst_h, fw, fh, (fw - dst_w) / 2, (fh - dst_h) / 2, dst_w, dst_h);\n"
        "            fasp = 1;\n"
        "        }\n"
        "    } else if ((!ua_asp || !*ua_asp || !strcmp(ua_asp, \"fill\")) && fw > 0 && fh > 0) {\n"
        "        /* Preserve panel aspect ratio (0 black bars, 0 distortion) within handheld pixel budget (~230.4k px). */\n"
        "        double px = (double)fw * (double)fh;\n"
        "        int rw = fw & ~1, rh = fh & ~1;\n"
        "        if (px > 230400.0) {\n"
        "            double sc = sqrt(230400.0 / px);\n"
        "            rw = ((int)(fw * sc + 1.0)) & ~1;\n"
        "            rh = ((int)(fh * sc + 1.0)) & ~1;\n"
        "            if (rw > fw) rw = fw & ~1;\n"
        "            if (rh > fh) rh = fh & ~1;\n"
        "        }\n"
        "        if (rw >= 320 && rh >= 240 && (rw != fw || rh != fh)) {\n"
        "            static struct { unsigned short w, h; } fpanel;\n"
        "            fpanel.w = (unsigned short)fw; fpanel.h = (unsigned short)fh;\n"
        "            android_window_set_size(rw, rh);\n"
        "            android_window_set_native(&fpanel);\n"
        "            egl_glue_set_report_size(rw, rh);\n"
        "            display_gpu_scale_rect(rw, rh, fw, fh, 0, 0, fw, fh);\n"
        "            fasp = 1;\n"
        "        }\n"
        "    }\n"
        "    if (fasp) {}\n"
        "    else if (fbdev_render_size(&w, &h)) android_window_set_size(w, h);\n"
        "    else if (fbdev_gpu_render_size(&w, &h, &pw, &ph)) {",
    )
    disp_sdl = SOURCE / "host/display_sdl.c"
    replace_exact(disp_sdl, "#include <stdlib.h>", "#include <math.h>\n#include <stdlib.h>")
    replace_exact(
        disp_sdl,
        "    if (fbdev_pick_render_size(dw, dh, getenv(\"UA_RENDER_SIZE\"), getenv(\"UA_RENDER_SCALE\"), getenv(\"UA_RENDER_RAM\"),\n"
        "                               mem_total_kb(), &g_rw, &g_rh)) {\n"
        "        if (tries[t].major < 3) {\n"
        "            fprintf(stderr, \"[display] UA_RENDER_SIZE / UA_RENDER_SCALE: a GLES 2 window, no scaled copy: %dx%d\\n\", dw, dh);\n"
        "            g_rw = g_rh = 0;\n"
        "        } else {\n"
        "            fprintf(stderr, \"[display] render size %dx%d (%d %% of %dx%d's pixels): the GPU scales it to the window\\n\",\n"
        "                    g_rw, g_rh, (int)(100.0 * g_rw * g_rh / ((double)dw * dh) + 0.5), dw, dh);\n"
        "            display_gpu_scale(g_rw, g_rh, dw, dh);\n"
        "        }\n"
        "    }",
        "    const char *ua_asp = getenv(\"UA_ASPECT\");\n"
        "    int asp_done = 0;\n"
        "    if (ua_asp && !strcmp(ua_asp, \"16:9\") && tries[t].major >= 3 && dw > 0 && dh > 0) {\n"
        "        int vw = dw, vh = dh;\n"
        "        const char *sim = getenv(\"UA_SIM_PANEL\");\n"
        "        int sw_sim = 0, sh_sim = 0;\n"
        "        if (sim && sscanf(sim, \"%dx%d\", &sw_sim, &sh_sim) == 2 && sw_sim > 0 && sh_sim > 0 && sw_sim <= dw && sh_sim <= dh) {\n"
        "            vw = sw_sim; vh = sh_sim;\n"
        "        }\n"
        "        int dst_w = vw, dst_h = vh;\n"
        "        if (vw * 9 > vh * 16) { dst_w = ((vh * 16 + 4) / 9) & ~1; if (dst_w > vw) dst_w = vw & ~1; }\n"
        "        else if (vw * 9 < vh * 16) { dst_h = ((vw * 9 + 8) / 16) & ~1; if (dst_h > vh) dst_h = vh & ~1; }\n"
        "        if (dst_w != dw || dst_h != dh) {\n"
        "            int dst_x = (dw - dst_w) / 2, dst_y = (dh - dst_h) / 2;\n"
        "            g_rw = dst_w; g_rh = dst_h;\n"
        "            fprintf(stderr, \"[display] UA_ASPECT=16:9: render %dx%d -> %dx%d+%d+%d on %dx%d panel (1:1 letterbox)\\n\",\n"
        "                    g_rw, g_rh, dst_w, dst_h, dst_x, dst_y, dw, dh);\n"
        "            display_gpu_scale_rect(g_rw, g_rh, dw, dh, dst_x, dst_y, dst_w, dst_h);\n"
        "            asp_done = 1;\n"
        "        }\n"
        "    } else if ((!ua_asp || !*ua_asp || !strcmp(ua_asp, \"fill\")) && tries[t].major >= 3 && dw > 0 && dh > 0 &&\n"
        "               !getenv(\"UA_RENDER_SIZE\") && !getenv(\"UA_RENDER_SCALE\")) {\n"
        "        /* Console-adaptive borderless fullscreen: match exact panel aspect ratio (0 black bars, 0 distortion)\n"
        "         * within pixel budget (<=230.4k px on <=1.5 GiB RAM: 480x480 on 720x720, 554x416 on 640x480, 640x360 on 1280x720;\n"
        "         * <=921.6k px on >1.5 GiB RAM). Optional UA_SIM_PANEL=WxH simulates another console panel during testing. */\n"
        "        int vw = dw, vh = dh;\n"
        "        const char *sim = getenv(\"UA_SIM_PANEL\");\n"
        "        int sw_sim = 0, sh_sim = 0;\n"
        "        if (sim && sscanf(sim, \"%dx%d\", &sw_sim, &sh_sim) == 2 && sw_sim > 0 && sh_sim > 0 && sw_sim <= dw && sh_sim <= dh) {\n"
        "            vw = sw_sim; vh = sh_sim;\n"
        "        }\n"
        "        long mem_kb = mem_total_kb();\n"
        "        double budget = (mem_kb > 0 && mem_kb <= 1572864L) ? 230400.0 : 921600.0;\n"
        "        double px = (double)vw * (double)vh;\n"
        "        int rw = vw & ~1, rh = vh & ~1;\n"
        "        if (px > budget) {\n"
        "            double sc = sqrt(budget / px);\n"
        "            rw = ((int)(vw * sc + 1.0)) & ~1;\n"
        "            rh = ((int)(vh * sc + 1.0)) & ~1;\n"
        "            if (rw > vw) rw = vw & ~1;\n"
        "            if (rh > vh) rh = vh & ~1;\n"
        "        }\n"
        "        if (rw >= 320 && rh >= 240 && (rw != dw || rh != dh || vw != dw || vh != dh)) {\n"
        "            int dst_x = (dw - vw) / 2, dst_y = (dh - vh) / 2;\n"
        "            g_rw = rw; g_rh = rh;\n"
        "            fprintf(stderr, \"[display] UA_ASPECT=fill: render %dx%d -> %dx%d+%d+%d on %dx%d panel (native aspect, 0 black bars, mem=%ldkB)\\n\",\n"
        "                    g_rw, g_rh, vw, vh, dst_x, dst_y, dw, dh, mem_kb);\n"
        "            display_gpu_scale_rect(g_rw, g_rh, dw, dh, dst_x, dst_y, vw, vh);\n"
        "            asp_done = 1;\n"
        "        }\n"
        "    }\n"
        "    if (!asp_done && fbdev_pick_render_size(dw, dh, getenv(\"UA_RENDER_SIZE\"), getenv(\"UA_RENDER_SCALE\"), getenv(\"UA_RENDER_RAM\"),\n"
        "                               mem_total_kb(), &g_rw, &g_rh)) {\n"
        "        if (tries[t].major < 3) {\n"
        "            fprintf(stderr, \"[display] UA_RENDER_SIZE / UA_RENDER_SCALE: a GLES 2 window, no scaled copy: %dx%d\\n\", dw, dh);\n"
        "            g_rw = g_rh = 0;\n"
        "        } else {\n"
        "            fprintf(stderr, \"[display] render size %dx%d (%d %% of %dx%d's pixels): the GPU scales it to the window\\n\",\n"
        "                    g_rw, g_rh, (int)(100.0 * g_rw * g_rh / ((double)dw * dh) + 0.5), dw, dh);\n"
        "            display_gpu_scale(g_rw, g_rh, dw, dh);\n"
        "        }\n"
        "    }",
    )

    inp = SOURCE / "host/input.c"
    replace_exact(inp, '#include "mummy_input.h"', '#include "superalloy_input.h"')
    replace_exact(inp, "    uint32_t mummy_script_buttons;", "    uint32_t sa_script_buttons;")
    replace_exact(inp, "static uint32_t mummy_button(int key);", "static uint32_t sa_button(int key);\nvoid superalloy_fps_toggle(void);")
    replace_exact(
        inp,
        "            if (p->down) sp->mummy_script_buttons |= mummy_button(p->key);\n"
        "            else sp->mummy_script_buttons &= ~mummy_button(p->key);",
        "            if (p->down) sp->sa_script_buttons |= sa_button(p->key);\n"
        "            else sp->sa_script_buttons &= ~sa_button(p->key);",
    )
    replace_exact(inp, "void neon_fps_toggle(void);", "void superalloy_fps_toggle(void);")
    replace_exact(
        inp,
        '        { "l2", UP_KEYCODE_BUTTON_L2 }, { "r2", UP_KEYCODE_BUTTON_R2 }, { "start", UP_KEYCODE_BUTTON_START },\n'
        '        { "select", UP_KEYCODE_BUTTON_SELECT } };',
        '        { "l2", UP_KEYCODE_BUTTON_L2 }, { "r2", UP_KEYCODE_BUTTON_R2 }, { "start", UP_KEYCODE_BUTTON_START },\n'
        '        { "select", UP_KEYCODE_BUTTON_SELECT }, { "r3", UP_KEYCODE_BUTTON_THUMBR } };',
    )
    replace_exact(
        inp,
        "        if (p->key)\n        {\n            if (p->down) sp->sa_script_buttons |= sa_button(p->key);\n            else sp->sa_script_buttons &= ~sa_button(p->key);",
        "        if (p->key == UP_KEYCODE_BUTTON_THUMBR)\n        {\n            if (p->down) superalloy_fps_toggle();\n        }\n        else if (p->key)\n        {\n            if (p->down) sp->sa_script_buttons |= sa_button(p->key);\n            else sp->sa_script_buttons &= ~sa_button(p->key);",
    )
    replace_exact(
        inp,
        "                if (e.type == SDL_CONTROLLERBUTTONDOWN) neon_fps_toggle();",
        "                if (e.type == SDL_CONTROLLERBUTTONDOWN) superalloy_fps_toggle();",
    )
    replace_exact(inp, '#include "publish_input.inc"', '#include "superalloy_input.inc"')
    replace_exact(inp, "    mummy_publish_input();", "    mc_publish_input();")

    # 4. Firmware headers + link stubs (glibc 2.30 via Zig)
    inc_root = (FIRMWARE / "include") if (FIRMWARE / "include/SDL2").is_dir() else FALLBACK_INCLUDE
    shutil.copytree(inc_root / "SDL2", BUILD / "include/SDL2", dirs_exist_ok=True)
    real_cfg = FIRMWARE / "include/arm-linux-gnueabihf/SDL2/_real_SDL_config.h"
    if real_cfg.is_file():
        shutil.copy2(real_cfg, BUILD / "include/SDL2/_real_SDL_config.h")
    for name in ("zlib.h", "zconf.h"):
        shutil.copy2(inc_root / name, BUILD / "include" / name)
    (BUILD / "glibc-compat.h").write_text(
        "#include <stddef.h>\n#include <stdarg.h>\n"
        "extern int __vsprintf_chk(char *, int, size_t, const char *, va_list);\n"
        "extern int __vsnprintf_chk(char *, int, int, size_t, const char *, va_list);\n",
        encoding="ascii",
    )

    ref_elf = WORKSPACE / "IronMeat_ArkOS/pc-work/ua_host"
    if not ref_elf.is_file():
        ref_elf = OUT
    with ref_elf.open("rb") as f:
        elf = ELFFile(f)
        syms = [s.name for s in elf.get_section_by_name(".dynsym").iter_symbols() if s["st_shndx"] == "SHN_UNDEF"]
    for soname, names in [
        ("libSDL2-2.0.so.0", [s for s in syms if s.startswith("SDL_")]),
        ("libz.so.1", [s for s in syms if s in (
            "crc32", "adler32", "inflate", "inflateInit_", "inflateInit2_", "inflateEnd",
            "uncompress", "compress", "compress2", "compressBound", "deflate", "deflateInit_", "deflateInit2_", "deflateEnd"
        )]),
        ("libgcc_s.so.1", [
            "__aeabi_l2d", "__aeabi_ldivmod", "__aeabi_d2lz", "__aeabi_uldivmod", "__aeabi_ul2d", "__aeabi_l2f",
            "__gnu_Unwind_Find_exidx", "_Unwind_Backtrace", "_Unwind_GetIP", "_Unwind_Resume",
        ]),
    ]:
        src = BUILD / (soname + ".c")
        src.write_text("\n".join("void " + s + "(void) {}" for s in names) + "\n", encoding="ascii")
        subprocess.run([str(ZIG), "cc", *TARGET, "-shared", "-fPIC", "-Wl,-soname," + soname, str(src), "-o", str(BUILD / soname)], check=True)


def compile_one(job):
    module, path, extra = job
    compiler = "c++" if path.suffix == ".cpp" else "cc"
    output = OBJ / (module + "_" + path.stem + ".o")
    flags = [
        "-O3", "-g0", "-fPIC", "-D_FILE_OFFSET_BITS=64",
        "-I" + str(SOURCE / "jni/include"), "-I" + str(SOURCE / "jni"),
        "-I" + str(BUILD / "include"), "-I" + str(BUILD / "include/SDL2"), "-I" + str(GLES),
        *extra,
    ]
    if path.suffix != ".S":
        flags += ["-include", str(BUILD / "glibc-compat.h")]
    proc = subprocess.run([str(ZIG), compiler, *TARGET, *flags, "-c", str(path), "-o", str(output)], text=True, errors="replace", capture_output=True)
    output.with_suffix(".log").write_text(proc.stdout + proc.stderr, encoding="utf-8")
    return output, proc.returncode


def main() -> int:
    setup()
    hybris = SOURCE / "thirdparty/libhybris/hybris"
    hybris_flags = [
        "-D_GNU_SOURCE", "-D_LARGEFILE64_SOURCE", "-w",
        "-I" + str(SOURCE / "loader/hybris"), "-I" + str(hybris / "include"), "-I" + str(hybris / "common"),
    ]
    jobs = []
    for module, names in MODULES.items():
        for name in names.split():
            flags = {"hybris_compat": hybris_flags, "wwplay_vorbis": ["-O3", "-ffast-math", "-w"], "superalloy_fmod": ["-O3", "-w"]}.get(name, [])
            if module == "media":
                flags = [*flags, "-DUM_HAVE_MP4"]
            jobs.append((module, SOURCE / module / (name + ".c"), flags))
    jobs += [("hybris", hybris / (name + ".c"), hybris_flags) for name in HYBRIS_MODULES.split()]
    jobs += [
        ("hybris", hybris / "common/dso_handle_counters.cpp", hybris_flags),
        ("loader", SOURCE / "loader/bionic_setjmp.S", []),
        ("host", SOURCE / "host/wwise_tramp.S", []),
    ]
    with ThreadPoolExecutor(max_workers=6) as pool:
        results = list(pool.map(compile_one, jobs))
    failures = [p for p, rc in results if rc]
    if failures:
        for p in failures[:5]:
            print(f"=== FAILED {p.name} ===\n" + p.with_suffix(".log").read_text(encoding="utf-8")[-2000:])
        return 1
    OUT.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(
        [str(ZIG), "c++", *TARGET, "-o", str(OUT), *(str(p) for p, _ in results),
         "-rdynamic", "-Wl,-u,__gnu_Unwind_Find_exidx", "-L" + str(BUILD),
         "-l:libSDL2-2.0.so.0", "-l:libz.so.1", "-Wl,--no-as-needed", "-l:libgcc_s.so.1", "-Wl,--as-needed",
         "-ldl", "-lpthread", "-lm", "-lrt"],
        check=True,
    )
    with OUT.open("rb") as f:
        elf = ELFFile(f)
        versions = elf.get_section_by_name(".gnu.version_r")
        reqs = sorted({a.name for _, aux in versions.iter_versions() for a in aux})
        bad = [v for v in reqs if v.startswith("GLIBC_") and tuple(map(int, v[6:].split("."))) > (2, 30)]
        if bad:
            raise ValueError(f"Unexpected glibc requirements > 2.30: {bad}")
    print(f"Built {OUT} ({OUT.stat().st_size:,} bytes), glibc_reqs={reqs}", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
