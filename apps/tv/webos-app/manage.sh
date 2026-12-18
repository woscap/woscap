#!/bin/sh
set -eu
umask 077
palm=/media/developer/apps/usr/palm
app_id=org.webosbrew.woscap
app=$palm/applications/$app_id
capture_id=$app_id.service
capture_dir=$palm/services/$capture_id
capture=$capture_dir/woscapd
hook_dir=/var/lib/webosbrew/init.d
hook=$hook_dir/55-woscap
# TVs from 2016 and 2017 have a 32-bit kernel, which cannot run the ARM64 programs.
case "$(uname -m)" in
    armv*) ctl=$app/bin/arm32/woscap-control ;;
    *) ctl=$app/bin/woscap-control ;;
esac
state=$app/.woscap-state
log=/var/lib/webosbrew/woscap-paired.log
# The client URL the TV's pairing address sends a browser to: the published
# site, or the development client on the browser's own computer
# (build/paired/woscap player). Both lists keep every default origin allowed,
# so browsers paired through either keep working; the first one is used.
site_players='["https://woscap.github.io","http://localhost:45830","http://127.0.0.1:45830"]'
local_players='["http://localhost:45830","http://127.0.0.1:45830","https://woscap.github.io"]'

capture_configured() {
    [ -x "$capture" ] || return 1
    # Only libvtcapture checks the Luna role. webOS 4 and older do not have it,
    # and webOS 3 registers no role for a native service.
    [ -e /usr/lib/libvtcapture.so.1 ] || return 0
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
    for pid in $(pidof woscap-control 2>/dev/null); do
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
    [ -z "$(pidof woscap-worker 2>/dev/null)" ] || return 0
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
            printf '{"setupError":"webOS did not register HDMI capture for woscap. Reinstall the woscap package and try again."}\n'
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
        export WOSCAP_CAPTURE_EXECUTABLE="$capture"
        "$ctl" serve "$state" "$app/bin" >>"$log" 2>&1 &
        ;;
    info)
        # The installed package's version, and the running controller's. They
        # differ until an updated controller restarts (when no stream plays).
        app_version=$(sed -n 's/.*"version": *"\([^"]*\)".*/\1/p' "$app/appinfo.json")
        running=
        if [ -S "$state/control.sock" ]; then
            running=$("$ctl" local "$state" version 2>/dev/null |
                sed -n 's/.*"version": *"\([^"]*\)".*/\1/p') || running=
            [ -n "$running" ] || running=older
        fi
        printf '{"app":"%s","controller":"%s"}\n' "$app_version" "$running"
        ;;
    client-url|pair)
        # "client-url" alone prints the allowed player origins; the first is used.
        if [ "$1" = client-url ] && [ -z "${2:-}" ]; then
            if [ -S "$state/control.sock" ]; then
                "$ctl" local "$state" browser-origins
            else
                printf '%s\n' "$site_players"
            fi
            exit 0
        fi
        capture_configured || exit 1
        mkdir -p "$state" "$hook_dir"
        chmod 700 "$state"
        if [ -e "$hook" ] || [ -L "$hook" ]; then
            [ "$(readlink "$hook")" = "$app/startup.sh" ] || exit 1
        else
            ln -s "$app/startup.sh" "$hook"
        fi
        "$ctl" local "$state" computers >/dev/null 2>&1 || "$0" boot
        # Choosing a client URL starts the controller, as pairing does.
        case "$1:${2:-}" in
            pair:) set -- pair ;;
            client-url:site) set -- browser-origins "$site_players" ;;
            client-url:local) set -- browser-origins "$local_players" ;;
            *) exit 2 ;;
        esac
        for attempt in 1 2 3 4 5; do
            if result=$("$ctl" local "$state" "$@" 2>/dev/null); then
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
