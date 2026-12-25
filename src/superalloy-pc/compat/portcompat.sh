#!/bin/bash
# PORTLANDIA universal compatibility primitives (all PortMaster/Pak/Linux CFWs).
# Does not replace system libraries, stop frontends, or alter global symlinks.

portcompat_priv(){
 if [[ $(id -u) == 0 ]];then
  "$@"
 elif command -v sudo >/dev/null 2>&1;then
  sudo -n "$@"
 else
  return 1
 fi
}

portcompat_tmp_dir(){
 local d
 for d in /dev/shm "${TMPDIR:-}" /tmp;do
  if [[ -n $d && -d $d && -w $d ]];then printf '%s\n' "$d";return 0;fi
 done
 printf '/tmp\n'
}

portcompat_dt_has(){
 local needle=$1
 [[ -r /proc/device-tree/compatible ]] && tr '\0' '\n' </proc/device-tree/compatible 2>/dev/null | grep -Fq "$needle"
}

portcompat_sha256_check(){
 local manifest=$1
 [[ -r $manifest ]] || return 1
 if command -v sha256sum >/dev/null 2>&1;then
  sha256sum -c "$manifest" >/dev/null
 elif command -v busybox >/dev/null 2>&1;then
  busybox sha256sum -c "$manifest" >/dev/null
 else
  return 0
 fi
}

portcompat_lock(){
 local fd=$1 wait_sec=${2:-0} i=0 max_ticks
 command -v flock >/dev/null 2>&1 || return 0
 if flock -n "$fd" 2>/dev/null;then return 0;fi
 if (( wait_sec <= 0 ));then return 1;fi
 max_ticks=$(( wait_sec * 5 ))
 while (( i < max_ticks ));do
  sleep 0.2 2>/dev/null || sleep 1
  if flock -n "$fd" 2>/dev/null;then return 0;fi
  i=$(( i + 1 ))
 done
 return 1
}

portcompat_elf_is_arm64(){
 local hdr
 [[ -r $1 ]] || return 1
 hdr=$(dd if="$1" bs=1 count=20 2>/dev/null | od -An -tx1 2>/dev/null | tr -d ' \t\r\n') || return 1
 [[ $hdr == 7f454c460201* && ${hdr:36:4} == b700 ]]
}

portcompat_find_arm32_loader(){
 local candidate
 for candidate in /lib/ld-linux-armhf.so.3 /lib/arm-linux-gnueabihf/ld-linux-armhf.so.3 /usr/lib32/ld-linux-armhf.so.3 /usr/lib/ld-linux-armhf.so.3;do
  if [[ -x $candidate ]];then printf '%s\n' "$candidate";return 0;fi
 done
 return 1
}

portcompat_arm32_libdirs(){
 local d out=()
 for d in /lib/arm-linux-gnueabihf /usr/lib/arm-linux-gnueabihf /usr/lib32 /lib32 /opt/muos/extra/lib /usr/trimui/lib "${PORTLANDIA_CONTROL_DIR:-/nonexistent}/libs.armhf" "${PORTLANDIA_CONTROL_DIR:-/nonexistent}/libs";do
  [[ -d $d ]] && out+=("$d")
 done
 local IFS=:
 printf '%s\n' "${out[*]}"
}

portcompat_canonical_firmware(){
 # Explicit ASCII ranges (some BusyBox tr builds treat [:upper:]/[:alnum:] literally).
 local name
 name=$(printf '%s' "$1" | tr 'ABCDEFGHIJKLMNOPQRSTUVWXYZ' 'abcdefghijklmnopqrstuvwxyz' | tr -cd 'abcdefghijklmnopqrstuvwxyz0123456789')
 case "$name" in
  omni36os*) printf 'Omni36OS\n';;
  darkosre*) printf 'dArkOSRE\n';; darkosen*) printf 'dArkOSEN\n';; darkos*) printf 'dArkOS\n';;
  arkos*|retrooz*|thera*) printf 'ArkOS\n';;
  pan4elec*) printf 'Pan4ELEC\n';;
  knulli*) printf 'knulli\n';; muos*|mustardos*) printf 'muOS\n';; rocknix*) printf 'ROCKNIX\n';;
  amberelec*|351elec*) printf 'AmberELEC\n';; batocera*) printf 'Batocera.linux\n';;
  reglinux*) printf 'REGLinux\n';; crossmix*|trimui*) printf 'TrimUI\n';;
  nextui*|minui*|pakui*) printf 'NextUI\n';;
  spruce*) printf 'spruce\n';; miyoo*) printf 'Miyoo\n';; emuelec*) printf 'EmuELEC\n';;
  plumos*) printf 'plumOS\n';; uos|unofficialos*) printf 'UnofficialOS\n';; jelos*) printf 'JELOS\n';;
  retrodeck*) printf 'RetroDECK\n';; steamos*|bazzite*) printf 'SteamOS\n';;
  stock*|modstock*|anbernic*) printf 'Stock-unknown\n';; *) printf 'Unknown\n';;
 esac
}

portcompat_find_control(){
 local candidate
 for candidate in \
  "${controlfolder:-}" "${PORTMASTER_HOME:-}" "${EMU_DIR:-}" \
  "${XDG_DATA_HOME:-${HOME:-/tmp}/.local/share}/PortMaster" \
  "${HOME:-/tmp}/.local/share/PortMaster" "${HOME:-/tmp}/retrodeck/portmaster" \
  /PortMaster \
  /opt/system/Tools/PortMaster /opt/tools/PortMaster \
  /roms/tools/PortMaster /roms2/tools/PortMaster \
  /roms/ports/PortMaster /roms2/ports/PortMaster /opt/roms/ports/PortMaster \
  /userdata/system/.local/share/PortMaster /userdata/roms/ports/PortMaster \
  /storage/.config/PortMaster /storage/roms/ports/PortMaster /storage/roms2/ports/PortMaster \
  /mnt/mmc/MUOS/PortMaster /mnt/sdcard/MUOS/PortMaster /mnt/union/MUOS/PortMaster /mnt/usb/MUOS/PortMaster \
  /run/muos/storage/PortMaster /opt/muos/PortMaster \
  /mnt/mmc/Roms/PORTS/PortMaster /mnt/sdcard/Roms/PORTS/PortMaster /mnt/vendor/bin/PortMaster /mnt/data/PortMaster \
  /mnt/SDCARD/Apps/PortMaster/PortMaster /mnt/SDCARD/App/PortMaster/PortMaster \
  /mnt/SDCARD/Data/PortMaster /mnt/SDCARD/Tools/PortMaster /mnt/SDCARD/spruce/portmaster \
  /mnt/SDCARD/Emus/tg5040/PORTS.pak/PortMaster /mnt/SDCARD/Emus/tg5040/PortMaster.pak \
  "${SDCARD_PATH:-}/Apps/PortMaster/PortMaster" "${SDCARD_PATH:-}/Tools/PortMaster" \
  /app/share/PortMaster;do
  if [[ -n $candidate && -r "$candidate/control.txt" ]];then printf '%s\n' "$candidate";return 0;fi
 done
 return 1
}

portcompat_detect(){
 local os_text os_low title dimension mode_line status_file mode_file
 PORTLANDIA_CONTROL_DIR=$(portcompat_find_control || true)
 PORTLANDIA_FIRMWARE=$(portcompat_canonical_firmware "${CFW_NAME:-Unknown}")
 if [[ $PORTLANDIA_FIRMWARE == Unknown ]];then
  os_text=$(cat /etc/os-release /usr/lib/os-release 2>/dev/null || true)
  os_low=$(printf '%s' "$os_text" | tr 'ABCDEFGHIJKLMNOPQRSTUVWXYZ' 'abcdefghijklmnopqrstuvwxyz')
  if [[ -f /app/bin/retrodeck || -f /app/bin/retrodeck.sh || ${FLATPAK_ID:-} == net.retrodeck.retrodeck ]];then PORTLANDIA_FIRMWARE=RetroDECK
  elif [[ -f /etc/rocknix-release || -f /storage/.config/rocknix || $os_low == *rocknix* ]];then PORTLANDIA_FIRMWARE=ROCKNIX
  elif [[ -d /opt/muos || $os_low == *mustardos* || $os_low == *muos* ]];then PORTLANDIA_FIRMWARE=muOS
  elif [[ -f /usr/share/knulli/knulli.version || -f /etc/knulli.version || -f /boot/boot/knulli.board || -f /boot/knulli.board || $os_low == *knulli* ]];then PORTLANDIA_FIRMWARE=knulli
  elif [[ -d /storage/plumos || -f /etc/plumos-release || $os_low == *plumos* ]];then PORTLANDIA_FIRMWARE=plumOS
  elif [[ $os_low == *pan4elec* ]];then PORTLANDIA_FIRMWARE=Pan4ELEC
  elif [[ -f /etc/amber_version || -f /etc/amberelec_version || $os_low == *amberelec* || $os_low == *351elec* ]];then PORTLANDIA_FIRMWARE=AmberELEC
  elif [[ $os_low == *emuelec* ]];then PORTLANDIA_FIRMWARE=EmuELEC
  elif [[ -f /etc/jelos-release || -f /storage/.config/jelos || $os_low == *jelos* ]];then PORTLANDIA_FIRMWARE=JELOS
  elif [[ -f /usr/share/batocera/batocera.version || $os_low == *batocera* ]];then PORTLANDIA_FIRMWARE=Batocera.linux
  elif [[ $os_low == *reglinux* ]];then PORTLANDIA_FIRMWARE=REGLinux
  elif [[ $os_low == *unofficialos* ]];then PORTLANDIA_FIRMWARE=UnofficialOS
  elif [[ -f /tmp/spruce_device_info.env || -d /mnt/SDCARD/spruce ]];then PORTLANDIA_FIRMWARE=spruce
  elif [[ -f /usr/share/plymouth/themes/text.plymouth ]];then
   title=$(grep -i -m1 'title=' /usr/share/plymouth/themes/text.plymouth 2>/dev/null || true)
   PORTLANDIA_FIRMWARE=$(portcompat_canonical_firmware "${title#*=}")
  elif [[ -f /etc/darkos_version ]];then
   title=$(cat /etc/darkos_version 2>/dev/null || true)
   PORTLANDIA_FIRMWARE=$(portcompat_canonical_firmware "${title:-dArkOS}")
   [[ $PORTLANDIA_FIRMWARE != Unknown ]] || PORTLANDIA_FIRMWARE=dArkOS
  elif [[ -f /etc/arkos_version || -f /etc/retrooz_version ]];then PORTLANDIA_FIRMWARE=ArkOS
  elif [[ -d /mnt/SDCARD/Apps/PortMaster/PortMaster || -d /usr/trimui ]];then PORTLANDIA_FIRMWARE=TrimUI
  elif [[ -d /mnt/vendor/bin ]];then PORTLANDIA_FIRMWARE=Stock-unknown
  fi
 fi
 PORTLANDIA_KERNEL_ARCH=$(uname -m)
 PORTLANDIA_VIDEO=${SDL_VIDEODRIVER:-auto}
 if [[ $PORTLANDIA_VIDEO == auto && -n ${WAYLAND_DISPLAY:-} && -n ${XDG_RUNTIME_DIR:-} && -S $XDG_RUNTIME_DIR/$WAYLAND_DISPLAY ]];then PORTLANDIA_VIDEO=wayland;fi
 PORTLANDIA_AUDIO=${SDL_AUDIODRIVER:-auto}
 PORTLANDIA_PHYSICAL_W=${DISPLAY_WIDTH:-unknown};PORTLANDIA_PHYSICAL_H=${DISPLAY_HEIGHT:-unknown}
 if [[ ! $PORTLANDIA_PHYSICAL_W =~ ^[0-9]+$ || ! $PORTLANDIA_PHYSICAL_H =~ ^[0-9]+$ ]];then
  PORTLANDIA_PHYSICAL_W=unknown;PORTLANDIA_PHYSICAL_H=unknown
 fi
 if [[ $PORTLANDIA_PHYSICAL_W == unknown && -r /sys/class/graphics/fb0/modes ]];then
  mode_line=$(head -n 1 /sys/class/graphics/fb0/modes 2>/dev/null || true)
  if [[ $mode_line =~ ([0-9]+)x([0-9]+) ]] && (( BASH_REMATCH[1] >= 320 && BASH_REMATCH[2] >= 240 ));then
   PORTLANDIA_PHYSICAL_W=${BASH_REMATCH[1]};PORTLANDIA_PHYSICAL_H=${BASH_REMATCH[2]}
  fi
 fi
 if [[ $PORTLANDIA_PHYSICAL_W == unknown && -r /sys/class/graphics/fb0/virtual_size ]];then
  dimension=$(cat /sys/class/graphics/fb0/virtual_size 2>/dev/null || true)
  if [[ $dimension =~ ^([0-9]+),([0-9]+)$ ]] && (( BASH_REMATCH[1] >= 320 && BASH_REMATCH[2] >= 240 ));then
   PORTLANDIA_PHYSICAL_W=${BASH_REMATCH[1]};PORTLANDIA_PHYSICAL_H=${BASH_REMATCH[2]}
  fi
 fi
 if [[ $PORTLANDIA_PHYSICAL_W == unknown ]];then
  for status_file in /sys/class/drm/card*-*/status;do
   [[ -r $status_file ]] || continue
   if [[ $(cat "$status_file" 2>/dev/null || true) == connected ]];then
    mode_file="${status_file%/status}/modes"
    mode_line=$(head -n 1 "$mode_file" 2>/dev/null || true)
    if [[ $mode_line =~ ^([0-9]+)x([0-9]+) ]] && (( BASH_REMATCH[1] >= 320 && BASH_REMATCH[2] >= 240 ));then
     PORTLANDIA_PHYSICAL_W=${BASH_REMATCH[1]};PORTLANDIA_PHYSICAL_H=${BASH_REMATCH[2]}
     break
    fi
   fi
  done
 fi
 export PORTLANDIA_CONTROL_DIR PORTLANDIA_FIRMWARE PORTLANDIA_KERNEL_ARCH PORTLANDIA_VIDEO PORTLANDIA_AUDIO PORTLANDIA_PHYSICAL_W PORTLANDIA_PHYSICAL_H
}

portcompat_is_r36_validated(){
 local img_hash
 [[ $(uname -r) == 4.4.* && -c /dev/mali0 ]] || return 1
 portcompat_dt_has 'rockchip,rk3326' || return 1
 case "${PORTLANDIA_FIRMWARE:-Unknown}" in
  ArkOS|dArkOS|dArkOSRE|dArkOSEN) return 0;;
  Omni36OS)
   if [[ -r /boot/Image ]] && command -v sha256sum >/dev/null 2>&1;then
    img_hash=$(sha256sum /boot/Image 2>/dev/null | cut -d' ' -f1)
    [[ $img_hash == 3bb62352a06f7e1d9118070d22bcb8c88cd472dda98521b6769b2dc28e438f34 ]] && return 0
   fi
  ;;
 esac
 return 1
}

portcompat_load_control(){
 # Safely source PortMaster control.txt + non-destructive mod_<CFW>.txt + get_controls.
 # Never sources mod_dArkOS*/mod_ArkOS* (which rewrite global /usr/lib symlinks).
 local is_32bit=${1:-N} saved_pwd=$PWD had_e=0 had_u=0 had_pf=0
 local prior_video=${SDL_VIDEODRIVER:-} prior_audio=${SDL_AUDIODRIVER:-}
 local prior_map=${SDL_GAMECONTROLLERCONFIG:-} prior_map_file=${SDL_GAMECONTROLLERCONFIG_FILE:-}
 local prior_home=${HOME:-}
 local had_pyhome=0 prior_pyhome= had_pypath=0 prior_pypath=
 local pc_cfw mod_cand
 if [[ -n ${PYTHONHOME+x} ]];then had_pyhome=1; prior_pyhome=$PYTHONHOME;fi
 if [[ -n ${PYTHONPATH+x} ]];then had_pypath=1; prior_pypath=$PYTHONPATH;fi
 if [[ ${#prior_map} -gt 100000 ]];then prior_map=; unset SDL_GAMECONTROLLERCONFIG;fi
 [[ -n ${PORTLANDIA_CONTROL_DIR:-} ]] || portcompat_detect
 if [[ -d /opt/python/bin && ":$PATH:" != *":/opt/python/bin:"* ]];then export PATH="/opt/python/bin:$PATH";fi
 if [[ -n ${PORTLANDIA_CONTROL_DIR:-} && -r $PORTLANDIA_CONTROL_DIR/control.txt ]];then
  controlfolder=$PORTLANDIA_CONTROL_DIR
  export controlfolder
  case $- in *e*) had_e=1;; esac
  case $- in *u*) had_u=1;; esac
  if set -o 2>/dev/null | grep -Eq 'pipefail[[:space:]]+on$';then had_pf=1;fi
  set +e +u
  set +o pipefail 2>/dev/null || true
  unset PYTHONHOME PYTHONPATH
  source "$controlfolder/control.txt"
  export PORT_32BIT="$is_32bit"
  pc_cfw=$(portcompat_canonical_firmware "${CFW_NAME:-${PORTLANDIA_FIRMWARE:-Unknown}}")
  case "$pc_cfw" in
   Batocera.linux)
    for mod_cand in "$controlfolder/mod_Batocera.txt" "$controlfolder/mod_Batocera.linux.txt";do
     if [[ -r $mod_cand ]];then source "$mod_cand"; break; fi
    done
   ;;
   muOS|knulli|ROCKNIX|TrimUI|REGLinux|AmberELEC|JELOS|UnofficialOS|Pan4ELEC|EmuELEC|spruce|Miyoo|plumOS|RetroDECK)
    for mod_cand in "$controlfolder/mod_${CFW_NAME:-}.txt" "$controlfolder/mod_${pc_cfw}.txt";do
     if [[ -r $mod_cand ]];then source "$mod_cand"; break; fi
    done
   ;;
  esac
  if declare -F get_controls >/dev/null 2>&1;then get_controls;fi
  if [[ ${#SDL_GAMECONTROLLERCONFIG} -gt 100000 ]];then unset SDL_GAMECONTROLLERCONFIG;fi
  if [[ ${#sdl_controllerconfig} -gt 100000 ]];then sdl_controllerconfig="";fi
  export -n sdl_controllerconfig 2>/dev/null || true
  cd -- "$saved_pwd" 2>/dev/null || true
  if [[ $had_pyhome == 1 ]];then export PYTHONHOME="$prior_pyhome";fi
  if [[ $had_pypath == 1 ]];then export PYTHONPATH="$prior_pypath";fi
  if [[ -n $prior_home && ( $prior_home == "$saved_pwd" || $prior_home == "$saved_pwd/"* ) ]];then export HOME="$prior_home";fi
  if [[ $had_pf == 1 ]];then set -o pipefail 2>/dev/null || true;fi
  if [[ $had_u == 1 ]];then set -u;fi
  if [[ $had_e == 1 ]];then set -e;fi
 fi
 [[ -z $prior_video ]] || export SDL_VIDEODRIVER="$prior_video"
 [[ -z $prior_audio ]] || export SDL_AUDIODRIVER="$prior_audio"
 [[ -z $prior_map ]] || export SDL_GAMECONTROLLERCONFIG="$prior_map"
 [[ -z $prior_map_file ]] || export SDL_GAMECONTROLLERCONFIG_FILE="$prior_map_file"
 portcompat_detect
}

portcompat_controls(){
 local local_db=${1:-} override=${2:-} pc_existing=${SDL_GAMECONTROLLERCONFIG:-} pc_mapping=${sdl_controllerconfig:-}
 if [[ ${#pc_existing} -gt 100000 ]];then unset SDL_GAMECONTROLLERCONFIG;fi
 export -n sdl_controllerconfig 2>/dev/null || true
 if [[ -n $override && -r $override ]];then
  if [[ $(wc -c <"$override") -lt 100000 ]];then export SDL_GAMECONTROLLERCONFIG="$(cat "$override")"
  else unset SDL_GAMECONTROLLERCONFIG;export SDL_GAMECONTROLLERCONFIG_FILE="$override";fi
  return 0
 fi
 if [[ -n $pc_mapping && ${#pc_mapping} -lt 100000 ]];then export SDL_GAMECONTROLLERCONFIG="$pc_mapping";fi
 if [[ -n ${SDL_GAMECONTROLLERCONFIG_FILE:-} && -r $SDL_GAMECONTROLLERCONFIG_FILE ]];then return 0;fi
 if [[ -n ${PORTLANDIA_CONTROL_DIR:-} && -r $PORTLANDIA_CONTROL_DIR/gamecontrollerdb.txt ]];then
  export SDL_GAMECONTROLLERCONFIG_FILE="$PORTLANDIA_CONTROL_DIR/gamecontrollerdb.txt"
 elif [[ -n $local_db && -r $local_db ]];then export SDL_GAMECONTROLLERCONFIG_FILE="$local_db";fi
}

portcompat_before_exec(){
 local executable=$1 name path had_e=0 had_u=0 had_pf=0
 name=$(basename -- "$executable")
 case $- in *e*) had_e=1;; esac
 case $- in *u*) had_u=1;; esac
 if set -o 2>/dev/null | grep -Eq 'pipefail[[:space:]]+on$';then had_pf=1;fi
 set +e +u
 set +o pipefail 2>/dev/null || true
 if declare -F pm_platform_helper >/dev/null 2>&1;then
  pm_platform_helper "$executable" || true
 else
  if declare -F pm_message_close >/dev/null 2>&1;then pm_message_close || true;fi
  if [[ -n ${PM_PIPE:-} && -p $PM_PIPE && ! -L $PM_PIPE ]] && declare -F PortMasterDialogExit >/dev/null 2>&1;then
   PortMasterDialogExit || true
  fi
  if [[ ${PORTLANDIA_FIRMWARE:-Unknown} == ROCKNIX && -x /usr/bin/portmaster_sway_fullscreen.sh ]];then
   /usr/bin/portmaster_sway_fullscreen.sh "$name" || true
  elif [[ ${PORTLANDIA_FIRMWARE:-Unknown} == muOS ]];then
   for path in /run/muos/system/foreground_process /opt/muos/config/system/foreground_process;do
    [[ ! -w $path ]] || printf '%s' "$name" >"$path" 2>/dev/null || true
   done
  fi
 fi
 if [[ $had_pf == 1 ]];then set -o pipefail 2>/dev/null || true;fi
 if [[ $had_u == 1 ]];then set -u;fi
 if [[ $had_e == 1 ]];then set -e;fi
 return 0
}

portcompat_finish(){
 local had_e=0 had_u=0 had_pf=0
 if declare -F pm_finish >/dev/null 2>&1;then
  case $- in *e*) had_e=1;; esac
  case $- in *u*) had_u=1;; esac
  if set -o 2>/dev/null | grep -Eq 'pipefail[[:space:]]+on$';then had_pf=1;fi
  set +e +u
  set +o pipefail 2>/dev/null || true
  pm_finish || true
  if [[ $had_pf == 1 ]];then set -o pipefail 2>/dev/null || true;fi
  if [[ $had_u == 1 ]];then set -u;fi
  if [[ $had_e == 1 ]];then set -e;fi
 fi
}

portcompat_apply_backends(){
 if [[ ${PORTLANDIA_VIDEO:-auto} == auto ]];then unset SDL_VIDEODRIVER;else export SDL_VIDEODRIVER="$PORTLANDIA_VIDEO";fi
 if [[ ${PORTLANDIA_AUDIO:-auto} == auto ]];then unset SDL_AUDIODRIVER;else export SDL_AUDIODRIVER="$PORTLANDIA_AUDIO";fi
}

portcompat_write_context(){
 local target=$1 key
 : >"$target" || return 1
 for key in PORTLANDIA_CONTROL_DIR PORTLANDIA_FIRMWARE PORTLANDIA_KERNEL_ARCH PORTLANDIA_VIDEO PORTLANDIA_AUDIO PORTLANDIA_PHYSICAL_W PORTLANDIA_PHYSICAL_H SDL_GAMECONTROLLERCONFIG SDL_GAMECONTROLLERCONFIG_FILE;do
  if [[ -n ${!key+x} ]];then printf 'export %s=%q\n' "$key" "${!key}" >>"$target";fi
 done
}

portcompat_report(){
 printf 'firmware=%s\nvideo=%s\naudio=%s\ncontrols=%s\n' "${PORTLANDIA_FIRMWARE:-Unknown}" "${PORTLANDIA_VIDEO:-auto}" "${PORTLANDIA_AUDIO:-auto}" "${PORTLANDIA_CONTROL_DIR:-not-found}"
 printf 'gpu_policy=firmware-driver unless an exact bundled-driver profile was tested\n'
 printf 'compatibility_status=universal-firmware-ready (needs per-device validation)\n'
}
