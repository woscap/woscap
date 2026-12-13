#!/bin/sh
set -eu
umask 077
palm=/media/developer/apps/usr/palm
app_id=org.webosbrew.tvstream4k
app=$palm/applications/$app_id
capture_id=$app_id.service
capture_dir=$palm/services/$capture_id
capture=$capture_dir/tv-stream-capture
hook_dir=/var/lib/webosbrew/init.d
hook=$hook_dir/55-tv-stream
ctl=$app/bin/tv-stream-control
state=$app/.tv-stream-state
log=/var/lib/webosbrew/tv-stream-paired.log

capture_configured() {
    [ -x "$capture" ] || return 1
    for luna in /var/luna-service2-dev /var/luna-service2; do
        role=$luna/roles.d/$capture_id.service.json
        if [ -f "$luna/services.d/$capture_id.service" ] &&
           grep -Fq "\"$capture\"" "$role" 2>/dev/null &&
           grep -Fq '"com.webos.rm.client.*"' "$role" 2>/dev/null; then
            return 0
        fi
    done
    return 1
}

# Prints the PID of a controller whose binary an update replaced. Updated
# controllers restart themselves; this catches ones from before that change.
replaced_controller() {
    for pid in $(pidof tv-stream-control 2>/dev/null); do
        [ "$(readlink "/proc/$pid/exe" 2>/dev/null)" = "$ctl (deleted)" ] || continue
        [ "$(tr '\000' '\n' < "/proc/$pid/cmdline" 2>/dev/null | sed -n 2p)" = serve ] || continue
        printf '%s\n' "$pid"
        return 0
    done
    return 1
}

restart_replaced_controller() {
    [ -d "$state" ] || return 0
    pid=$(replaced_controller) || return 0
    # Never interrupt a stream; the next app launch tries again.
    [ -z "$(pidof tv-stream-worker 2>/dev/null)" ] || return 0
    printf 'Restarting the controller after an app update.\n' >>"$log"
    kill -TERM "$pid" 2>/dev/null || return 0
    for attempt in 1 2 3 4 5 6; do
        [ -d "/proc/$pid" ] || break
        sleep 1
    done
    "$0" boot
}

[ -x "$ctl" ] || exit 1
case "${1:-}" in
    setup)
        restart_replaced_controller >/dev/null 2>&1 || :
        if capture_configured; then
            printf '{}\n'
        else
            printf '{"setupError":"webOS did not register HDMI capture for TV Stream. Reinstall the TV Stream package and try again."}\n'
        fi
        ;;
    interfaces)
        "$ctl" interfaces
        ;;
    boot)
        [ -d "$state" ] || exit 0
        exec </dev/null
        # Keep a single small diagnostic file. The controller locks its state.
        if [ -f "$log" ] && [ "$(wc -c < "$log")" -gt 1048576 ]; then
            mv -f "$log" "$log.previous"
        fi
        if ! capture_configured; then
            printf 'The installed capture executable or its Luna role is missing.\n' >>"$log"
            exit 1
        fi
        export TVSTREAM_CAPTURE_EXECUTABLE="$capture"
        "$ctl" serve "$state" "$app/bin" >>"$log" 2>&1 &
        ;;
    pair)
        capture_configured || exit 1
        mkdir -p "$state" "$hook_dir"
        chmod 700 "$state"
        if [ -e "$hook" ] || [ -L "$hook" ]; then
            [ "$(readlink "$hook")" = "$app/startup.sh" ] || exit 1
        else
            ln -s "$app/startup.sh" "$hook"
        fi
        "$ctl" local "$state" computers >/dev/null 2>&1 || "$0" boot
        for attempt in 1 2 3 4 5; do
            if result=$("$ctl" local "$state" "$1" 2>/dev/null); then
                printf '%s\n' "$result"
                exit 0
            fi
            sleep 1
        done
        exit 1
        ;;
    pair-cancel)
        if [ ! -S "$state/control.sock" ]; then
            printf '{}\n'
        else
            "$ctl" local "$state" pair-cancel
        fi
        ;;
    computers)
        if [ ! -S "$state/control.sock" ]; then
            printf '{}\n'
        else
            "$ctl" local "$state" computers
        fi
        ;;
    forget)
        case "${2:-}" in *[!0-9a-f]*|"") exit 2 ;; esac
        [ "${#2}" -eq 64 ] || exit 2
        "$ctl" local "$state" forget "$2"
        ;;
    browsers)
        if [ ! -S "$state/control.sock" ]; then
            printf '{}\n'
        else
            "$ctl" local "$state" browsers
        fi
        ;;
    browser-forget)
        case "${2:-}" in *[!0-9a-f]*|"") exit 2 ;; esac
        [ "${#2}" -eq 64 ] || exit 2
        "$ctl" local "$state" browser-forget "$2"
        ;;
    *) exit 2 ;;
esac
