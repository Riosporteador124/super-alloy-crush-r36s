#!/bin/bash
pc_initial_mapping=${SDL_GAMECONTROLLERCONFIG:-}
[[ ${#pc_initial_mapping} -le 100000 ]] || unset SDL_GAMECONTROLLERCONFIG
unset pc_initial_mapping
export -n sdl_controllerconfig 2>/dev/null || true
export PM_SCRIPTNAME="${PM_SCRIPTNAME:-${0##*/}}"

pc_write_log() {
 local log_dir=$1 phase=$2 rc=$3 out_file=${4:-} inner_log=${5:-}
 local target="$log_dir/log.txt"
 local model os_name mem_line lf latest_dir cand
 model=$(tr -d '\0\r\n' </proc/device-tree/model 2>/dev/null || true)
 os_name=$(grep -m1 '^PRETTY_NAME=' /etc/os-release /usr/lib/os-release 2>/dev/null | cut -d= -f2- | tr -d '"\r' || true)
 [[ -n $os_name ]] || os_name=$(grep -m1 '^NAME=' /etc/os-release /usr/lib/os-release 2>/dev/null | cut -d= -f2- | tr -d '"\r' || true)
 mem_line=$(awk '/^(MemTotal|MemAvailable|SwapTotal|SwapFree):/{printf "%s %s kB | ",$1,$2}' /proc/meminfo 2>/dev/null || true)
 {
  printf '=== PORTLANDIA LOG: %s ===\n' "${PM_SCRIPTNAME:-${0##*/}}"
  printf 'Fecha UTC: %s | Fase: %s | Salida: %s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ 2>/dev/null || true)" "$phase" "$rc"
  printf 'Script: %s\nCarpeta: %s\n' "$0" "$log_dir"
  printf 'Sistema: %s | Modelo: %s | OS: %s | CFW: %s\n' "$(uname -srm 2>/dev/null || true)" "${model:-desconocido}" "${os_name:-desconocido}" "${CFW_NAME:-${PORTLANDIA_FIRMWARE:-auto}}"
  printf 'Entorno: DISPLAY=%s WAYLAND=%s VIDEO=%s AUDIO=%s UID=%s\n' "${DISPLAY:-}" "${WAYLAND_DISPLAY:-}" "${SDL_VIDEODRIVER:-auto}" "${SDL_AUDIODRIVER:-auto}" "$(id -u 2>/dev/null || true)"
  [[ -z $mem_line ]] || printf 'Memoria: %s\n' "$mem_line"
  if [[ -n $out_file && -s $out_file ]]; then
   printf '\n--- Salida lanzador ---\n'
   tail -n 120 "$out_file" 2>/dev/null || cat "$out_file" 2>/dev/null || true
  fi
  if [[ -n $inner_log && -s $inner_log ]]; then
   printf '\n--- Registro interno ---\n'
   tail -n 160 "$inner_log" 2>/dev/null || cat "$inner_log" 2>/dev/null || true
  fi
  for lf in \
   "$log_dir/reports/ports.log" "$log_dir/reports/latest.log" "$log_dir/reports/last-run.log" \
   "$log_dir/reports/instalacion.log" "$log_dir/reports/dependencias.log" \
   "$log_dir/launch.log" "$log_dir/game/launch.log" "$log_dir/installer.log" \
   "$log_dir/gpu.log" "$log_dir/last-run.log" "$log_dir/preparador.log" "$log_dir/runtime-check.log"; do
   if [[ -r $lf && -s $lf ]]; then
    printf '\n--- %s (ultimas 80 lineas) ---\n' "${lf#$log_dir/}"
    tail -n 80 "$lf" 2>/dev/null || true
   fi
  done
  if [[ -d $log_dir/reports ]]; then
   latest_dir=$(ls -1dt "$log_dir"/reports/run-* "$log_dir"/reports/compat-* "$log_dir"/reports/session-* "$log_dir"/reports/probe-* "$log_dir"/reports/firmware-* "$log_dir"/reports/setup-* 2>/dev/null | head -n 1 || true)
   if [[ -n $latest_dir && -d $latest_dir ]]; then
    for cand in launcher.log supervisor.log setup.log display.log dependencies.txt game.log; do
     if [[ -r $latest_dir/$cand && -s $latest_dir/$cand ]]; then
      printf '\n--- %s (ultimas 80 lineas) ---\n' "${latest_dir#$log_dir/}/$cand"
      tail -n 80 "$latest_dir/$cand" 2>/dev/null || true
     fi
    done
   fi
  fi
 } > "$target" 2>/dev/null || true
}

script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd -P) || exit 2
script_real=$0
if command -v readlink >/dev/null 2>&1; then
 script_real=$(readlink -f "$0" 2>/dev/null || printf '%s' "$0")
fi
real_dir=$(CDPATH= cd -- "$(dirname -- "$script_real")" && pwd -P 2>/dev/null || printf '%s' "$script_dir")
parent_dir=$(CDPATH= cd -- "$script_dir/.." && pwd -P 2>/dev/null || true)
grand_dir=$(CDPATH= cd -- "$script_dir/../.." && pwd -P 2>/dev/null || true)
pm_dir=
if [[ -n ${directory:-} ]]; then pm_dir="/${directory#/}"; fi
ports=$script_dir
port=
for base in \
 "$script_dir" "$real_dir" "$parent_dir" "$grand_dir" \
 "$pm_dir" "${HM_PORTS_DIR:-}" "${PORTS_DIR:-}" "${GAMEDIR:-}" "${TEMP_DATA_DIR:-}" "${EMU_DIR:-}" "${SDCARD_PATH:-}" "${ROM_DIR:-}" \
 /roms/ports /roms2/ports /opt/roms/ports \
 /userdata/roms/ports /storage/roms/ports /storage/roms2/ports \
 /mnt/union/ports /mnt/sdcard/ports /mnt/mmc/ports /mnt/usb/ports \
 /mnt/union/ROMS/Ports /mnt/sdcard/ROMS/Ports /mnt/mmc/ROMS/Ports /mnt/usb/ROMS/Ports \
 /mnt/mmc/Roms/PORTS /mnt/sdcard/Roms/PORTS /mnt/mmc/Roms/Ports /mnt/sdcard/Roms/Ports \
 /mnt/SDCARD/Data/ports /mnt/SDCARD/Roms/PORTS /mnt/SDCARD/Roms/Ports /mnt/SDCARD/Ports \
 "/mnt/SDCARD/Roms/PORTS (PORTS)" "/mnt/SDCARD/Roms/Ports (PORTS)" \
 "${HOME:-/tmp}/retrodeck/roms/portmaster" "${HOME:-/tmp}/Ports" "${HOME:-/tmp}/ports"; do
 [[ -n $base ]] || continue
 for candidate in \
  "$base/superalloy-pc" "$base/.ports/superalloy-pc" \
  "$base/ports/superalloy-pc" "$base/ports/.ports/superalloy-pc" \
  "$base/Ports/superalloy-pc" "$base/PORTS/superalloy-pc" \
  "$base/Roms/PORTS/superalloy-pc" "$base/Roms/Ports/superalloy-pc" \
  "$base/ROMS/Ports/superalloy-pc" "$base/ROMS/PORTS/superalloy-pc" \
  "$base/Data/ports/superalloy-pc" "$base/roms/ports/superalloy-pc" "$base/roms/portmaster/superalloy-pc"; do
  if [[ -r "$candidate/adapter.json" && -r "$candidate/launch.sh" ]]; then port=$(CDPATH= cd -- "$candidate" && pwd -P); break 2; fi
 done
 if [[ ${base##*/} == "superalloy-pc" ]] && [[ -r "$base/adapter.json" && -r "$base/launch.sh" ]]; then port=$(CDPATH= cd -- "$base" && pwd -P); break; fi
done
if [[ -z $port ]]; then
 msg='No se encuentra la carpeta superalloy-pc junto al lanzador.'
 printf '%s\n' "$msg" >&2
 _pc_miss=$(mktemp /tmp/portlandia-miss.XXXXXX 2>/dev/null || printf '/tmp/portlandia-miss-%s' "$$")
 printf '%s\n' "$msg" >"$_pc_miss" 2>/dev/null || true
 pc_write_log "$ports" CARPETA_FALTANTE 4 "$_pc_miss" ""
 rm -f -- "$_pc_miss" 2>/dev/null || true
 exit 4
fi

bash_bin=$(command -v bash 2>/dev/null || printf '/bin/bash')
_pc_out=$(mktemp /tmp/portlandia-out.XXXXXX 2>/dev/null || printf '/tmp/portlandia-out-%s' "$$")
_pc_inner=$(mktemp /tmp/portlandia-inner.XXXXXX 2>/dev/null || printf '/tmp/portlandia-inner-%s' "$$")
_pc_child=
rm -f -- "$port/log.txt" 2>/dev/null || true
_pc_sig() {
 if [[ -n $_pc_child ]] && kill -0 "$_pc_child" 2>/dev/null; then
  kill -TERM "$_pc_child" 2>/dev/null || true
  wait "$_pc_child" 2>/dev/null || true
 fi
}
trap '_pc_sig; exit 143' TERM HUP
trap '_pc_sig; exit 130' INT

rc=0
ran_sysd=0
# Only use transient systemd-run handoff on validated RK3326 4.4 systemd CFWs (ArkOS/dArkOS).
if [[ ${PORTLANDIA_SYSTEMD_UNIT:-0} != 1 && $(uname -r) == 4.4.* && -c /dev/mali0 && -r /proc/device-tree/compatible ]] &&
   tr '\0' '\n' </proc/device-tree/compatible 2>/dev/null | grep -Fq 'rockchip,rk3326' &&
   command -v systemctl >/dev/null 2>&1 && command -v systemd-run >/dev/null 2>&1 &&
   systemctl is-active --quiet emulationstation.service 2>/dev/null; then
 run_prefix=()
 can_sysd=1
 if [[ $(id -u) != 0 ]]; then
  if command -v sudo >/dev/null 2>&1 && sudo -n true 2>/dev/null; then run_prefix=(sudo -n); else can_sysd=0; fi
 fi
 if [[ $can_sysd == 1 ]]; then
  service=("${run_prefix[@]}" systemd-run --quiet --collect --wait --unit=portlandia-superalloy-pc \
   --uid="$(id -u)" --gid="$(id -g)" --property=KillMode=control-group \
   --working-directory="$port" --setenv=PORTLANDIA_SYSTEMD_UNIT=1 --setenv=PORTLANDIA_STOP_ES=1)
  for variable in PM_SCRIPTNAME SDL_GAMECONTROLLERCONFIG SDL_GAMECONTROLLERCONFIG_FILE SDL_AUDIODRIVER SDL_VIDEODRIVER XDG_RUNTIME_DIR WAYLAND_DISPLAY DISPLAY EMU_DIR CFW_NAME DISPLAY_WIDTH DISPLAY_HEIGHT LANG LC_ALL LANGUAGE; do
   [[ -n ${!variable+x} ]] || continue
   service+=(--setenv="$variable=${!variable}")
  done
  ran_sysd=1
  "${service[@]}" "$bash_bin" "$port/launch.sh" "$@" >"$_pc_out" 2>&1 &
  _pc_child=$!
  wait "$_pc_child" || rc=$?
  _pc_child=
 fi
fi
if [[ $ran_sysd == 0 ]]; then
 export PORTLANDIA_STOP_ES=0
 "$bash_bin" "$port/launch.sh" "$@" >"$_pc_out" 2>&1 &
 _pc_child=$!
 wait "$_pc_child" || rc=$?
 _pc_child=
fi
if [[ -t 1 && -s $_pc_out ]]; then cat "$_pc_out"; fi
if [[ -s $port/log.txt ]]; then cp -f -- "$port/log.txt" "$_pc_inner" 2>/dev/null || true; fi
pc_write_log "$port" LANZADOR "$rc" "$_pc_out" "$_pc_inner"
rm -f -- "$_pc_out" "$_pc_inner" 2>/dev/null || true
exit "$rc"
