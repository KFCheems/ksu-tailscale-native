#!/system/bin/sh
/data/adb/tailscale/tailscale-ctl.sh stop 2>/dev/null || true
rm -f /data/adb/ksu/bin/tailscale /data/adb/ksu/bin/tailscale-ctl
rm -f /data/adb/ap/bin/tailscale /data/adb/ap/bin/tailscale-ctl
