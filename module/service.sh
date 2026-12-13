#!/system/bin/sh
# Wait for boot completed
i=0
while [ "$(getprop sys.boot_completed)" != "1" ]; do
  sleep 2
  i=$((i + 1))
  [ $i -gt 90 ] && break
done
sleep 3

# Optional: safely upgrade zram0 algorithm to zstd at early boot (only when swap usage is low)
upgrade_zram_zstd() {
  [ -f /data/adb/tailscale/disable_tuning ] && return 0
  Z=/sys/block/zram0
  [ -w "$Z/comp_algorithm" ] || return 0
  grep -q '\[zstd\]' "$Z/comp_algorithm" 2>/dev/null && return 0
  grep -q 'zstd' "$Z/comp_algorithm" 2>/dev/null || return 0

  avail_kb=$(awk '/^MemAvailable:/ {print $2}' /proc/meminfo 2>/dev/null)
  used_kb=$(awk '$1 == "/dev/block/zram0" {print $4}' /proc/swaps 2>/dev/null)
  [ -z "$used_kb" ] && used_kb=0
  [ -z "$avail_kb" ] && return 0

  # Safety guard: only switch if MemAvailable > 4GB and zram0 used < 1GB
  if [ "$avail_kb" -gt 4194304 ] && [ "$used_kb" -lt 1048576 ]; then
    orig_size=$(cat "$Z/disksize" 2>/dev/null)
    [ -z "$orig_size" ] || [ "$orig_size" -eq 0 ] && orig_size=8589934592
    if /system/bin/swapoff /dev/block/zram0 2>/dev/null; then
      echo 1 > "$Z/reset" 2>/dev/null
      echo zstd > "$Z/comp_algorithm" 2>/dev/null || echo lz4 > "$Z/comp_algorithm" 2>/dev/null
      echo "$orig_size" > "$Z/disksize" 2>/dev/null
      /system/bin/mkswap /dev/block/zram0 >/dev/null 2>&1
      /system/bin/swapon -p 32758 /dev/block/zram0 >/dev/null 2>&1
    fi
  fi
}

upgrade_zram_zstd
/data/adb/tailscale/tailscale-ctl.sh start >/dev/null 2>&1
