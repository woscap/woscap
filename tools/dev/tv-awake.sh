#!/usr/bin/env bash
# Keep the TV running with its panel off for development.
# tv-awake.sh on|off|screen-on|status [root@TV]
#   on         disable the idle and no-signal power-off, then blank the panel
#   off        restore the saved settings and turn the panel on
#   screen-on  turn the panel on; leave the power-off settings disabled
set -euo pipefail
action=${1:-status}
target=${2:-root@192.168.1.166}
case $action in on|off|screen-on|status) ;; *) sed -n '2,7p' "$0"; exit 2 ;; esac
# Saved values stay on the TV, so any PC can restore them after a reboot.
ssh -o BatchMode=yes -o ConnectTimeout=8 -- "$target" "sh -s $action" <<'REMOTE'
saved=/var/lib/webosbrew/tv-awake.saved
settings=luna://com.webos.settingsservice
power=luna://com.webos.service.tvpower/power
call() { timeout 8 luna-send -n 1 "$1" "$2" </dev/null 2>&1; }
need() {
  reply=$(call "$1" "$2")
  echo "$reply" | grep -Eq '"returnValue": *true' || { echo "Failed: $1: $reply" >&2; exit 1; }
}
value() {
  call $settings/getSystemSettings "{\"category\":\"time\",\"keys\":[\"$1\"]}" | sed -n "s/.*\"$1\": *\"\([a-z]*\)\".*/\1/p"
}
put() { need $settings/setSystemSettings "{\"category\":\"time\",\"settings\":{\"autoOff15Min\":\"$1\",\"noSignalAutoOff\":\"$2\"}}"; }
case $1 in
  on)
    if [ ! -s $saved ]; then
      a=$(value autoOff15Min); b=$(value noSignalAutoOff)
      [ -n "$a" ] && [ -n "$b" ] || { echo "Cannot read current settings" >&2; exit 1; }
      echo "$a $b" > $saved || exit 1
    fi
    put off off
    need $power/turnOffScreen '{}' ;;
  off)
    if [ -s $saved ]; then
      read -r a b < $saved
      put "$a" "$b"
      rm -f $saved
    fi
    need $power/turnOnScreen '{}' ;;
  screen-on) need $power/turnOnScreen '{}' ;;
esac
sleep 2
echo "autoOff15Min=$(value autoOff15Min) noSignalAutoOff=$(value noSignalAutoOff)"
[ ! -s $saved ] || echo "saved: $(cat $saved)"
call $power/getPowerState '{}'
REMOTE
