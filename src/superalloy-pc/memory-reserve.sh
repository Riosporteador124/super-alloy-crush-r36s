#!/bin/bash
# Universal optional >=1 GiB compressed zram reserve & low-RAM VM policy (< 1.5 GiB).
# Always applies page-cluster=0 / swappiness=100 / vfs_cache_pressure=40 even when
# firmware pre-mounts zram0, and hot-adds a secondary zramN when SwapTotal < 900 MiB
# (e.g. dArkOSen 255 MiB / dArkOSRE 446 MiB). Restores all kernel state cleanly on exit.
FANATICO_ZRAM_OWNED=0
FANATICO_ZRAM_DEV=
FANATICO_ZRAM_HOTADDED=0
FANATICO_VM_OWNED=0

_pvz_find_sbin() {
 local cmd=$1
 for p in "/sbin/$cmd" "/usr/sbin/$cmd" "/bin/$cmd" "/usr/bin/$cmd" "$(command -v "$cmd" 2>/dev/null || true)"; do
  [[ -n $p && -x $p ]] && { printf '%s\n' "$p"; return 0; }
 done
 return 1
}

_pvz_priv() {
 if [[ $(id -u) == 0 ]]; then "$@"
 elif command -v sudo >/dev/null 2>&1; then sudo -n "$@"
 else return 1; fi
}

fanatico_memory_policy() {
 local key value
 for key in swappiness page-cluster vfs_cache_pressure min_free_kbytes; do
  [ -r "/proc/sys/vm/$key" ] || continue
  [ -f "/tmp/fanatico-$key-original" ] || cat "/proc/sys/vm/$key" > "/tmp/fanatico-$key-original" 2>/dev/null || true
  case "$key" in
   swappiness) value=100 ;;
   page-cluster) value=0 ;;
   vfs_cache_pressure) value=40 ;;
   min_free_kbytes) value=16384 ;;
  esac
  if printf '%s\n' "$value" | _pvz_priv tee "/proc/sys/vm/$key" >/dev/null 2>&1; then
   FANATICO_VM_OWNED=1
  fi
 done
 if [ "$FANATICO_VM_OWNED" = 1 ]; then
  echo '[superalloy/memory] VM policy active: swappiness=100 page-cluster=0 vfs_cache_pressure=40'
 fi
}

_pvz_setup_zram_dev() {
 local dev_name=$1 bytes=$2 mkswap_bin=$3 swapon_bin=$4
 local sys="/sys/block/$dev_name" dev="/dev/$dev_name" algorithm=
 [ -r "$sys/disksize" ] || return 1
 grep -q "^$dev " /proc/swaps 2>/dev/null && return 1
 grep -q "^$dev " /proc/mounts 2>/dev/null && return 1
 if [ "$(cat "$sys/disksize" 2>/dev/null || echo 1)" != 0 ]; then
  printf '1\n' | _pvz_priv tee "$sys/reset" >/dev/null 2>&1 || true
 fi
 [ "$(cat "$sys/disksize" 2>/dev/null || echo 1)" = 0 ] || return 1
 for cand in lz4 lzo zstd deflate; do
  if grep -qw "$cand" "$sys/comp_algorithm" 2>/dev/null; then algorithm=$cand; break; fi
 done
 [ -n "$algorithm" ] && printf '%s\n' "$algorithm" | _pvz_priv tee "$sys/comp_algorithm" >/dev/null 2>&1 || true
 printf '%s\n' "$bytes" | _pvz_priv tee "$sys/disksize" >/dev/null 2>&1 || return 1
 _pvz_priv "$mkswap_bin" "$dev" >/dev/null 2>&1 || { printf '1\n' | _pvz_priv tee "$sys/reset" >/dev/null 2>&1 || true; return 1; }
 _pvz_priv "$swapon_bin" -p 100 "$dev" >/dev/null 2>&1 || { printf '1\n' | _pvz_priv tee "$sys/reset" >/dev/null 2>&1 || true; return 1; }
 FANATICO_ZRAM_OWNED=1
 FANATICO_ZRAM_DEV="$dev_name"
 printf '%s\n' "$dev_name" > /tmp/fanatico-zram-owned 2>/dev/null || true
 echo "[superalloy/memory] $dev enabled ($((bytes / 1048576)) MiB logical ${algorithm:-default})"
 return 0
}

fanatico_memory_start() {
 local mem_kb swap_kb
 mem_kb=$(awk '/^MemTotal:/{print $2}' /proc/meminfo 2>/dev/null || echo 0)
 swap_kb=$(awk '/^SwapTotal:/{print $2}' /proc/meminfo 2>/dev/null || echo 0)
 if [ "${mem_kb:-0}" -ge 1572864 ]; then
  return 0
 fi
 exec 12>/tmp/fanatico-memory.lock || return 0
 if command -v flock >/dev/null 2>&1; then flock -n 12 2>/dev/null || return 0; fi

 # Always tune low-RAM ZRAM VM policy even when firmware owns zram0!
 fanatico_memory_policy

 # Top up swap to >= 1 GiB logical compressed ZRAM so Super Alloy Crush never exhausts swap.
 if [ "${swap_kb:-0}" -ge 921600 ]; then
  return 0
 fi
 local mkswap_bin swapon_bin
 mkswap_bin=$(_pvz_find_sbin mkswap) || return 0
 swapon_bin=$(_pvz_find_sbin swapon) || return 0

 if ! grep -q '^/dev/zram0 ' /proc/swaps 2>/dev/null && [ -r /sys/block/zram0/disksize ]; then
  _pvz_setup_zram_dev zram0 1073741824 "$mkswap_bin" "$swapon_bin" && return 0
 fi

 # Firmware already owns a smaller zram0 (e.g. 255-446 MiB): hot-add secondary zramN.
 if [ -r /sys/class/zram-control/hot_add ]; then
  local want_mb=$(( 1024 - (${swap_kb:-0} / 1024) ))
  [ "$want_mb" -lt 512 ] && want_mb=512
  [ "$want_mb" -gt 768 ] && want_mb=768
  local new_id
  new_id=$(_pvz_priv cat /sys/class/zram-control/hot_add 2>/dev/null | tr -dc '0-9' || true)
  if [ -n "$new_id" ] && [ -r "/sys/block/zram${new_id}/disksize" ]; then
   if _pvz_setup_zram_dev "zram${new_id}" $(( want_mb * 1048576 )) "$mkswap_bin" "$swapon_bin"; then
    FANATICO_ZRAM_HOTADDED=1
    printf '%s\n' "$new_id" > /tmp/fanatico-zram-hotadd 2>/dev/null || true
    return 0
   fi
   [ -w /sys/class/zram-control/hot_remove ] && printf '%s\n' "$new_id" | _pvz_priv tee /sys/class/zram-control/hot_remove >/dev/null 2>&1 || true
  fi
 fi
 return 0
}

fanatico_memory_stop() {
 local swapoff_bin key original
 if [ "$FANATICO_VM_OWNED" = 1 ]; then
  for key in swappiness page-cluster vfs_cache_pressure min_free_kbytes; do
   if [ -f "/tmp/fanatico-$key-original" ]; then
    original=$(cat "/tmp/fanatico-$key-original" 2>/dev/null || true)
    case "$original" in ''|*[!0-9]*) ;; *) printf '%s\n' "$original" | _pvz_priv tee "/proc/sys/vm/$key" >/dev/null 2>&1 || true ;; esac
    rm -f -- "/tmp/fanatico-$key-original"
   fi
  done
  FANATICO_VM_OWNED=0
 fi
 if [ "$FANATICO_ZRAM_OWNED" = 1 ] && [ -n "$FANATICO_ZRAM_DEV" ]; then
  swapoff_bin=$(_pvz_find_sbin swapoff || true)
  if [[ -n $swapoff_bin ]] && _pvz_priv "$swapoff_bin" "/dev/$FANATICO_ZRAM_DEV" 2>/dev/null; then
   printf '1\n' | _pvz_priv tee "/sys/block/$FANATICO_ZRAM_DEV/reset" >/dev/null 2>&1 || true
   if [ "$FANATICO_ZRAM_HOTADDED" = 1 ]; then
    local hid="${FANATICO_ZRAM_DEV#zram}"
    printf '%s\n' "$hid" | _pvz_priv tee /sys/class/zram-control/hot_remove >/dev/null 2>&1 || true
    rm -f -- /tmp/fanatico-zram-hotadd
   fi
   rm -f -- /tmp/fanatico-zram-owned
   echo "[superalloy/memory] Compressed reserve /dev/$FANATICO_ZRAM_DEV released"
  else
   echo "[superalloy/memory] Compressed reserve /dev/$FANATICO_ZRAM_DEV remains active (swapoff busy)"
  fi
  FANATICO_ZRAM_OWNED=0
 fi
 exec 12>&- 2>/dev/null || true
}
