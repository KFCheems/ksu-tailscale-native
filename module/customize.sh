#!/system/bin/sh
SKIPUNZIP=0

BASE=/data/adb/tailscale

ui_print "- Installing Tailscale Native Daemon (ts-keeper + tailscaled)..."

mkdir -p "$BASE/bin" "$BASE/state" "$BASE/run" "$BASE/tmp" "$BASE/home" "$BASE/log" "$BASE/etc"

# Stop existing daemon gracefully before upgrading binaries
if [ -x "$BASE/tailscale-ctl.sh" ]; then
  "$BASE/tailscale-ctl.sh" stop >/dev/null 2>&1 || true
fi

if [ -f "$MODPATH/bin/ts-keeper" ]; then
  cp -f "$MODPATH/bin/ts-keeper" "$BASE/bin/ts-keeper"
  chmod 0755 "$BASE/bin/ts-keeper"
fi
if [ -f "$MODPATH/bin/tailscaled" ]; then
  cp -f "$MODPATH/bin/tailscaled" "$BASE/bin/tailscaled"
  chmod 0755 "$BASE/bin/tailscaled"
fi
if [ -f "$MODPATH/bin/tailscale" ]; then
  cp -f "$MODPATH/bin/tailscale" "$BASE/bin/tailscale"
  chmod 0755 "$BASE/bin/tailscale"
fi

cp -f "$MODPATH/tailscale-ctl.sh" "$BASE/tailscale-ctl.sh"
chmod 0755 "$BASE/tailscale-ctl.sh"

if [ ! -f "$BASE/etc/resolv.conf" ]; then
  cp -f "$MODPATH/system/etc/resolv.conf" "$BASE/etc/resolv.conf"
  chmod 0644 "$BASE/etc/resolv.conf"
fi

# Clean bundled bin/ from module dir to avoid wasting overlay space
rm -rf "$MODPATH/bin"

# Install CLI wrappers into KernelSU / APatch bin or module system/bin
install_wrappers() {
  target_dir="$1"
  mkdir -p "$target_dir"
  cat > "$target_dir/tailscale" << 'WRAP'
#!/system/bin/sh
exec /data/adb/tailscale/bin/tailscale --socket=/data/adb/tailscale/run/tailscaled.sock "$@"
WRAP
  chmod 0755 "$target_dir/tailscale"
  ln -sf "$BASE/tailscale-ctl.sh" "$target_dir/tailscale-ctl"
}

if [ -d /data/adb/ksu/bin ]; then
  install_wrappers /data/adb/ksu/bin
  ui_print "- Installed CLI wrappers to /data/adb/ksu/bin"
elif [ -d /data/adb/ap/bin ]; then
  install_wrappers /data/adb/ap/bin
  ui_print "- Installed CLI wrappers to /data/adb/ap/bin"
else
  install_wrappers "$MODPATH/system/bin"
  ui_print "- Installed CLI wrappers to module system/bin"
fi

set_perm_recursive "$MODPATH" 0 0 0755 0644
chmod 0755 "$MODPATH/service.sh" "$MODPATH/action.sh" "$MODPATH/uninstall.sh"
chcon u:object_r:system_file:s0 "$BASE/bin/ts-keeper" "$BASE/bin/tailscaled" "$BASE/bin/tailscale" 2>/dev/null || true

ui_print "- Done! Reboot to start, then run: su -c 'tailscale up --accept-dns=false'"
ui_print "- Optional: touch /data/adb/tailscale/disable_tuning to disable kernel/ZRAM tuning"
