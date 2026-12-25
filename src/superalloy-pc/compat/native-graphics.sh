#!/bin/bash
# Match EGL, GLES and GBM to the installed RK3326 Mali 4.4 driver for this launch.
# Mainline Panfrost/Mesa (5.x/6.x), desktop, and other SoCs keep their firmware graphics
# and append firmware-only PortMaster/TrimUI/muOS library directories when present.
if [[ -z ${DISPLAY:-} && -z ${WAYLAND_DISPLAY:-} && $(uname -r) == 4.4.* && -c /dev/mali0 && -r /proc/device-tree/compatible ]] &&
   tr '\0' '\n' </proc/device-tree/compatible 2>/dev/null | grep -Fq 'rockchip,rk3326'; then
    mali=
    for candidate in /usr/lib/aarch64-linux-gnu/libMali.so /usr/lib64/libMali.so /usr/lib/libMali.so; do
        [[ -r $candidate ]] || continue
        if command -v readlink >/dev/null 2>&1; then
            candidate=$(readlink -f "$candidate" 2>/dev/null || printf '%s' "$candidate")
        fi
        hdr=$(dd if="$candidate" bs=1 count=20 2>/dev/null | od -An -tx1 2>/dev/null | tr -d ' \t\r\n') || continue
        [[ $hdr == 7f454c460201* && ${hdr:36:4} == b700 ]] || continue
        mali=$candidate
        break
    done
    if [[ -n $mali ]]; then
        firmware_graphics_dir=$(mktemp -d /tmp/portlandia-graphics.XXXXXXXX)
        graphics=$firmware_graphics_dir
        for name in libEGL.so.1 libGLESv2.so.2 libgbm.so.1 libMali.so; do
            rm -f "$graphics/$name"
            ln -s "$mali" "$graphics/$name"
        done
        export LD_LIBRARY_PATH="$graphics${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
        export SDL_VIDEO_EGL_DRIVER="$mali" SDL_VIDEO_GL_DRIVER="$mali"
        printf 'PORTLANDIA_GRAPHICS=firmware-mali driver=%s abi=aarch64\n' "$mali"
    fi
    unset mali candidate hdr graphics name
else
    fw_extra=()
    for d in /opt/muos/extra/lib /usr/trimui/lib "${PORTLANDIA_CONTROL_DIR:-/nonexistent}/libs.aarch64" "${PORTLANDIA_CONTROL_DIR:-/nonexistent}/libs"; do
        [[ -d $d ]] && fw_extra+=("$d")
    done
    if (( ${#fw_extra[@]} > 0 )); then
        fw_joined=$(IFS=:; echo "${fw_extra[*]}")
        export LD_LIBRARY_PATH="${LD_LIBRARY_PATH:+${LD_LIBRARY_PATH}:}${fw_joined}"
    fi
    unset fw_extra fw_joined d
fi
