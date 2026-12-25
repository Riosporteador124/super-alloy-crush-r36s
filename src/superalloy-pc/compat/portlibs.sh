#!/bin/bash
# Source before starting a game or a helper. The selected command preserves its PID.
portlibs_probe() {
    local listing
    listing=$(LC_ALL=C LD_PRELOAD= "$1" --library-path "$2" --list "$3" 2>&1) || {
        printf '%s\n' "$listing" >&2
        return 1
    }
    if [[ $listing == *'not found'* || $listing == *'undefined symbol'* ]]; then
        printf '%s\n' "$listing" >&2
        return 1
    fi
}

portlibs_select() {
    local root=$1 program=$2 system_path=${3-${LD_LIBRARY_PATH:-}}
    local private="$root/compat/portlibs" loader soname bundled
    PORTLIBS_RUN=()
    if [[ -f $private/ld-linux-armhf.so.3 ]]; then
        soname=ld-linux-armhf.so.3
    else
        soname=ld-linux-aarch64.so.1
    fi
    if [[ -x /lib/$soname ]] && portlibs_probe "/lib/$soname" "$system_path" "$program" 2>/dev/null; then
        PORTLIBS_RUN=("$program")
        return 0
    fi
    loader="$private/$soname"
    bundled="$private"
    if [[ ! -f $loader ]]; then
        loader="$root/runtime/$soname"
        bundled="$bundled:$root/runtime/lib"
    fi
    [[ -x $loader ]] || LD_PRELOAD= chmod u+x "$loader" 2>/dev/null || return 1
    bundled="$bundled${system_path:+:$system_path}"
    portlibs_probe "$loader" "$bundled" "$program" || return 1
    PORTLIBS_RUN=("$loader" --library-path "$bundled" "$program")
    printf '[portlibs] %s usa las bibliotecas incluidas en el port.\n' "${program##*/}" >&2
}

if [[ ${BASH_SOURCE[0]} == "$0" ]]; then
    root=${1:?port directory required}
    program=${2:?executable required}
    shift 2
    portlibs_select "$root" "$program" || exit 4
    exec "${PORTLIBS_RUN[@]}" "$@"
fi
