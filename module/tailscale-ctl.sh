#!/system/bin/sh
BASE=/data/adb/tailscale
KEEPER=$BASE/bin/ts-keeper
BIN_TS=$BASE/bin/tailscale
SOCK=$BASE/run/tailscaled.sock
KEEPER_PID=$BASE/run/keeper.pid
TSD_PID=$BASE/run/tailscaled.pid
LOG=$BASE/log/tailscaled.log

is_keeper_running() {
  if [ -f "$KEEPER_PID" ]; then
    p=$(cat "$KEEPER_PID" 2>/dev/null)
    [ -n "$p" ] && kill -0 "$p" 2>/dev/null && return 0
  fi
  return 1
}

is_tsd_running() {
  if [ -f "$TSD_PID" ]; then
    p=$(cat "$TSD_PID" 2>/dev/null)
    [ -n "$p" ] && kill -0 "$p" 2>/dev/null && return 0
  fi
  return 1
}

cmd_start() {
  if is_keeper_running && is_tsd_running; then
    echo "ts-keeper + tailscaled already running (keeper=$(cat "$KEEPER_PID"), tsd=$(cat "$TSD_PID"))"
    return 0
  fi
  cmd_stop >/dev/null 2>&1 || true
  nohup "$KEEPER" >/dev/null 2>&1 &
  i=0
  while [ $i -lt 20 ]; do
    [ -S "$SOCK" ] && break
    sleep 0.25
    i=$((i + 1))
  done
  if [ -S "$SOCK" ]; then
    echo "started: ts-keeper (pid=$(cat "$KEEPER_PID" 2>/dev/null)), tailscaled (pid=$(cat "$TSD_PID" 2>/dev/null))"
  else
    echo "started, waiting for socket... check $LOG"
  fi
}

cmd_stop() {
  if [ -f "$KEEPER_PID" ]; then
    kp=$(cat "$KEEPER_PID" 2>/dev/null)
    [ -n "$kp" ] && kill "$kp" 2>/dev/null || true
    sleep 0.5
    [ -n "$kp" ] && kill -9 "$kp" 2>/dev/null || true
    rm -f "$KEEPER_PID"
  fi
  pkill -f "$BASE/bin/tailscaled" 2>/dev/null || true
  rm -f "$TSD_PID" "$SOCK"
  echo "stopped"
}

cmd_status() {
  if is_keeper_running && is_tsd_running; then
    echo "daemon: RUNNING (keeper=$(cat "$KEEPER_PID"), tsd=$(cat "$TSD_PID"))"
    "$BIN_TS" --socket="$SOCK" status 2>&1
  else
    echo "daemon: STOPPED"
  fi
}

case "$1" in
  start) cmd_start ;;
  stop) cmd_stop ;;
  restart) cmd_stop; sleep 0.5; cmd_start ;;
  status) cmd_status ;;
  log) tail -n "${2:-50}" "$LOG" ;;
  *)
    echo "Usage: $0 {start|stop|restart|status|log [lines]}"
    exit 1
    ;;
esac
