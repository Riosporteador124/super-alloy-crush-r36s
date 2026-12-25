#!/bin/bash
set -euo pipefail
port=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd -P)
cd -- "$port"
mkdir -p reports saves/state saves/config
exec 9>"/tmp/portlandia-session-${port##*/}.lock"
if command -v flock >/dev/null 2>&1; then flock -n 9 2>/dev/null || exit 0; fi
exec > reports/ports.log 2>&1
[[ $(uname -m) == aarch64 ]] || { echo 'Este adaptador requiere Linux AArch64.'; exit 4; }
source "$port/compat/portcompat.sh"
portcompat_detect
portcompat_load_control N
portcompat_controls /opt/inttools/gamecontrollerdb.txt
portcompat_apply_backends
firmware_graphics_dir=
restore=0
child=
clock_guard=
clocks_active=0
mem_active=0

_sa_priv() {
    if [[ $(id -u) == 0 ]]; then "$@"
    elif declare -F portcompat_priv >/dev/null 2>&1; then portcompat_priv "$@"
    elif command -v sudo >/dev/null 2>&1; then sudo -n "$@"
    else return 1; fi
}

if [[ ${SA_MEMORY_RESERVE:-1} == 1 && -r $port/memory-reserve.sh ]]; then
    source "$port/memory-reserve.sh"
fi

cleanup() {
    local rc=$?
    trap - EXIT INT TERM HUP
    if [[ -n $child ]] && kill -0 "$child" 2>/dev/null; then
        kill -TERM "$child" 2>/dev/null || true
        wait "$child" 2>/dev/null || true
    fi
    if [[ -n $clock_guard ]]; then
        _sa_priv kill "$clock_guard" 2>/dev/null || true
        wait "$clock_guard" 2>/dev/null || true
    fi
    if [[ $clocks_active == 1 && -r $port/port_clocks.py ]] && command -v python3 >/dev/null 2>&1; then
        _sa_priv python3 "$port/port_clocks.py" restore "$port/reports" >/dev/null 2>&1 || true
    fi
    if [[ $mem_active == 1 ]] && declare -F fanatico_memory_stop >/dev/null 2>&1; then
        fanatico_memory_stop >/dev/null 2>&1 || true
    fi
    if [[ $firmware_graphics_dir == /tmp/portlandia-graphics.* ]]; then
        rm -f -- "$firmware_graphics_dir/libEGL.so.1" "$firmware_graphics_dir/libGLESv2.so.2" \
            "$firmware_graphics_dir/libgbm.so.1" "$firmware_graphics_dir/libMali.so"
        rmdir -- "$firmware_graphics_dir" 2>/dev/null || true
    fi
    exec 9>&- 2>/dev/null || true
    portcompat_finish || true
    [[ $restore != 1 ]] || _sa_priv systemctl --no-block start emulationstation.service || true
    exit "$rc"
}
trap cleanup EXIT
trap 'exit 143' INT TERM HUP

if command -v systemctl >/dev/null && systemctl is-active --quiet emulationstation.service; then
    _sa_priv systemctl stop emulationstation.service
    restore=1
    sleep 0.5
fi
sa_egl_driver=${SDL_VIDEO_EGL_DRIVER:-}
sa_gl_driver=${SDL_VIDEO_GL_DRIVER:-}
unset LD_PRELOAD LD_LIBRARY_PATH PYTHONHOME PYTHONPATH
if [[ -r $port/compat/native-graphics.sh ]]; then source "$port/compat/native-graphics.sh"; fi
if [[ -r $port/preflight.sh ]]; then source "$port/preflight.sh"; fi
export PYTHONDONTWRITEBYTECODE=1 PYTHONUNBUFFERED=1
[[ ! -r /etc/ssl/certs/ca-certificates.crt ]] || export SSL_CERT_FILE=/etc/ssl/certs/ca-certificates.crt

python="$port/console-preparer/python/bin/python3.12"
loader="$port/runtime/ld-linux-aarch64.so.1"
run_python() {
    PYTHONHOME="$port/console-preparer/python" PYTHONPATH="$port:$port/console-preparer/python/lib/python3.12/site-packages" \
        "$loader" --library-path "$port/console-preparer/python/lib:$port/runtime/lib" "$python" -B -s "$port/preparar.py" --root "$port" "$@"
}

# Fast ready check (pure bash ~0.05s -> system python3 -> bundled python3.12)
sa_is_ready() {
    if [[ ${DANI_FORCE_PREP_CHECK:-0} != 1 && -s $port/game/installed.json && -s $port/tools/inputs.json && -s $port/game/superalloy.apk && -s $port/game/fmod/fmod.pak && ! -e $port/.cleanup-pending && ! -d $port/.preparacion ]]; then
        local want_rec
        want_rec=$(grep -m1 '"recipe"' "$port/tools/inputs.json" 2>/dev/null | sed 's/.*"recipe"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/' || true)
        if [[ -n $want_rec ]] && grep -Fq "\"$want_rec\"" "$port/game/installed.json" 2>/dev/null; then
            return 0
        fi
    fi
    if command -v python3 >/dev/null 2>&1; then
        PYTHONPATH="$port" PYTHONDONTWRITEBYTECODE=1 python3 -B -s "$port/preparar.py" --root "$port" --check >/dev/null 2>&1 && return 0
    fi
    run_python --check
}

if ! sa_is_ready; then
    status="$port/reports/install.status"
    export DANI_PREP_STATUS="$status"
    printf '1\nCOMPROBANDO ARCHIVOS ORIGINALES\nSELECT Y START PARA CANCELAR\n0\n' > "$status"
    sha256sum -c preparador.sha256 >/dev/null || exit 4
    PYTHONHOME="$port/console-preparer/python" PYTHONPATH="$port:$port/console-preparer/python/lib/python3.12/site-packages" \
        "$loader" --library-path "$port/console-preparer/python/lib:$port/runtime/lib" "$python" -B -s "$port/preparar.py" --root "$port" \
        > "$port/reports/instalacion.log" 2>&1 9>&- &
    child=$!
    if ! port_progress "$status" "$child" 'Super Alloy Crush' 9>&-; then
        kill -TERM "$child" 2>/dev/null || true
        wait "$child" 2>/dev/null || true
        child=
        exit 2
    fi
    wait "$child" || { child=; exit 2; }
    child=
    run_python --check || exit 4
fi
unset PYTHONHOME PYTHONPATH DANI_PREP_STATUS
ulimit -c 0
arm_libs=$(portcompat_arm32_libdirs)

export UA_DISPLAY=sdl UA_SDK_INT=22 UA_FPS="${UA_FPS:-0}" UA_FRAME_RATE=desktop
export UA_SWAP_INTERVAL="${UA_SWAP_INTERVAL:-1}" UA_ASPECT="${UA_ASPECT:-fill}" UA_GL_MEMO=0 UA_GL_DSCLEAR=0 UA_THREAD_PRIORITY=1
export UA_PAD_NAME='Microsoft X-Box 360 pad' UA_KEEP_LOGS="${UA_KEEP_LOGS:-0}"
export UA_FMOD_DATA="$port/game/fmod"
export SDL_GAMECONTROLLER_USE_BUTTON_LABELS=0
export XDG_CONFIG_HOME="$port/saves/config"
export UA_STATE_DIR="$port/saves/state"
export MALLOC_ARENA_MAX=2
unset UA_KEYMAP UA_RENDER_SCALE UA_RENDER_SIZE UA_INPUT_SCRIPT UA_SIM_PANEL
if [[ $(uname -r) == 4.4.* && -z ${ANDROID_SLES_OUTPUT:-} ]] && command -v aplay >/dev/null; then
    export ANDROID_SLES_OUTPUT=pipe
    export ANDROID_SLES_PIPE_CMD='aplay -q -t raw -f S16_LE -r 48000 -c 2 --buffer-time=85333 --period-time=21333 - || exec aplay -q -D plughw:0,0 -t raw -f S16_LE -r 48000 -c 2 --buffer-time=85333 --period-time=21333 -'
fi

# Universal clocks (1248 MHz CPU / 400 MHz GPU / 666 MHz DDR on RK3326) + 82C thermal guard
if [[ ${SA_CLOCKS:-1} == 1 && -r $port/port_clocks.py ]] && command -v python3 >/dev/null 2>&1; then
    _sa_priv python3 "$port/port_clocks.py" start >"$port/reports/clocks-setup.log" 2>&1 9>&- 12>&- && clocks_active=1 || true
fi
# 1 GiB LZ4 ZRAM reserve on low-RAM (<1.5 GiB) handhelds (protects Unity RSS on <=1.5 GiB devices)
if [[ ${SA_MEMORY_RESERVE:-1} == 1 ]] && declare -F fanatico_memory_start >/dev/null 2>&1; then
    fanatico_memory_start 9>&- >"$port/reports/memory-setup.log" 2>&1 && mem_active=1 || true
fi

source "$port/compat/portlibs.sh" || exit 4
portlibs_select "$port" "$port/superalloy-host" "$port/game/lib${arm_libs:+:$arm_libs}" || exit 4
portcompat_before_exec "$port/superalloy-host" || true
cd -- "$port/game"
if [[ -n $firmware_graphics_dir ]]; then
    if [[ -n $sa_egl_driver ]]; then export SDL_VIDEO_EGL_DRIVER="$sa_egl_driver"; else unset SDL_VIDEO_EGL_DRIVER; fi
    if [[ -n $sa_gl_driver ]]; then export SDL_VIDEO_GL_DRIVER="$sa_gl_driver"; else unset SDL_VIDEO_GL_DRIVER; fi
fi
HOME="$port/saves" LD_LIBRARY_PATH="$port/game/lib${arm_libs:+:$arm_libs}" "${PORTLIBS_RUN[@]}" "$port/game" 9>&- 12>&- &
child=$!
if [[ $clocks_active == 1 && -r $port/port_clocks.py ]] && command -v python3 >/dev/null 2>&1; then
    _sa_priv python3 "$port/port_clocks.py" guard "$child" >>"$port/reports/clocks-setup.log" 2>&1 9>&- 12>&- &
    clock_guard=$!
fi
result=0
wait "$child" || result=$?
child=
printf 'SUPERALLOY_EXIT=%s\n' "$result"
exit "$result"
