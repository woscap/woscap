#!/bin/sh
# Runs on the TV, uploaded by tv-deploy.sh. Modes:
#   deploy    replace runtime binaries from the upload, keeping a backup
#   rollback  restore a backup made by deploy
#   install   install the uploaded IPK with appInstallService, then restart
#             the controller (the installer leaves the old one running)
#   restart   restart the controller so it runs the installed binary
# Every mode takes the capture lock, refuses while a stream is active, and
# leaves the controller running.
set -eu

mode=$1
stage=$2
backup_id=$3
tv=${4:-TV_IP}
base=${stage%/*}
palm=/media/developer/apps/usr/palm
app=$palm/applications/org.webosbrew.woscap
service=$palm/services/org.webosbrew.woscap.service
ctl=$app/bin/woscap-control
state=$app/.woscap-state
app_id=org.webosbrew.woscap
lock=/var/lib/webosbrew/woscap/.capture-test.lock
recovery=/var/lib/webosbrew/woscap/.capture-recovery.lock

destination() {
    case "$1" in
        bin/woscap-control|bin/woscap-worker|bin/x264-1440p|bin/jpeg-1440p|bin/gpu-shared|bin/pyro-shared|bin/pyro-1440p)
            printf '%s/%s\n' "$app" "$1" ;;
        service/woscapd|service/capture-1440p.so)
            printf '%s/%s\n' "$service" "${1#service/}" ;;
        *) echo "Unexpected woscap file: $1" >&2; return 1 ;;
    esac
}

runtime_pid() {
    for proc in /proc/[0-9]*; do
        executable=$(readlink "$proc/exe" 2>/dev/null) || continue
        case "$executable" in
            "$1"|"$1 (deleted)")
                command=$(tr '\000' '\n' < "$proc/cmdline" 2>/dev/null | sed -n '2p')
                if [ "$command" = "$2" ]; then
                    printf '%s\n' "${proc##*/}"
                    return 0
                fi ;;
        esac
    done
    return 1
}

stop_controller() {
    if ! pid=$(runtime_pid "$ctl" serve); then return 0; fi
    kill -TERM "$pid" 2>/dev/null || return 1
    for attempt in 1 2 3 4 5 6; do
        if ! runtime_pid "$ctl" serve >/dev/null; then return 0; fi
        sleep 1
    done
    echo "The woscap controller did not stop." >&2
    return 1
}

start_controller() {
    "$app/manage.sh" boot || return 1
    for attempt in 1 2 3 4 5 6; do
        if "$ctl" local "$state" computers >/dev/null 2>&1 && runtime_pid "$ctl" serve >/dev/null; then
            return 0
        fi
        sleep 1
    done
    echo "The woscap controller did not start. See /var/lib/webosbrew/woscap-paired.log on the TV." >&2
    return 1
}

apply_snapshot() {
    snapshot=$1
    while IFS= read -r relative; do
        path=$(destination "$relative") || return 1
        source=$snapshot/files/$relative
        if [ -f "$source" ]; then
            next=$(mktemp "${path%/*}/.woscap-update.XXXXXX") || return 1
            if ! cp -p "$source" "$next" || ! mv -f "$next" "$path"; then
                rm -f "$next"
                return 1
            fi
        elif [ -f "$snapshot/absent/$relative" ]; then
            rm -f "$path" || return 1
        else
            echo "Missing backup entry for $relative." >&2
            return 1
        fi
    done < "$snapshot/paths"
}

installed_version() {
    sed -n 's/.*"version":"\([^"]*\)".*/\1/p' "$palm/packages/$app_id/packageinfo.json" 2>/dev/null
}

# Files in the app or service directory that the installed package does not
# own, such as binaries added by deploy. Reported before an install because
# the installer may refuse to overwrite files it does not own.
unowned_files() {
    owned=/media/developer/apps/var/lib/opkg/info/$app_id.list
    [ -f "$owned" ] || return 0
    find "$app" "$service" -type f ! -path "$state/*" 2>/dev/null | while IFS= read -r path; do
        awk -v p="${path#/media/developer/apps}" '$1 == p { found = 1 } END { exit !found }' "$owned" ||
            printf '  %s\n' "$path"
    done
}

install_package() {
    # Install from /tmp, where earlier manual installs succeeded.
    ipk=/tmp/woscap-install.ipk
    cp "$incoming/package.ipk" "$ipk"
    chmod 644 "$ipk"
    want=$(cat "$incoming/version")
    before=$(installed_version)
    log=$base/last-install.log
    messages=$(wc -l < /var/log/messages 2>/dev/null || echo 0)
    printf 'Installed version: %s. Installing %s.\n' "${before:-none}" "$want"
    stray=$(unowned_files)
    [ -z "$stray" ] || printf 'Files not owned by the installed package:\n%s\n' "$stray"
    # luna-send prints nothing unless its output is a terminal: script gives
    # it one and copies the replies into the log as they arrive.
    request="{\"id\":\"$app_id\",\"ipkUrl\":\"$ipk\",\"subscribe\":true}"
    script -q -c "luna-send -w 240000 -n 200 luna://com.webos.appInstallService/dev/install '$request'" \
        /dev/null > "$log" 2>&1 &
    installer=$!
    result=timeout
    for second in $(seq 1 240); do
        replies=$(tr -d ' \r' < "$log")
        case "$replies" in
            *'"state":"installed"'*) result=installed; break ;;
            *'"returnValue":false'*|*'"state":"'*[Ff]ail*|*'"errorText":"'[!\"]*) result=failed; break ;;
        esac
        # Some firmware ends the subscription without an installed state.
        if ! kill -0 "$installer" 2>/dev/null; then
            [ "$(installed_version)" = "$want" ] && result=installed || result=failed
            break
        fi
        sleep 1
    done
    kill "$installer" 2>/dev/null || :
    wait "$installer" 2>/dev/null || :
    rm -f "$ipk"
    # The package database can trail the final reply by a moment.
    if [ "$result" = installed ]; then
        for second in 1 2 3 4 5 6 7 8 9 10; do
            [ "$(installed_version)" != "$want" ] || break
            sleep 1
        done
    fi
    after=$(installed_version)
    if [ "$result" = installed ] && [ "$after" = "$want" ]; then
        printf 'Installed %s (was %s).\n' "$after" "${before:-none}"
        return 0
    fi
    printf 'The installer did not install %s (result: %s, installed version: %s).\n' \
        "$want" "$result" "${after:-none}" >&2
    printf 'Installer replies (%s):\n' "$log" >&2
    tr -d '\r' < "$log" | grep -E 'error|Error|fail|Fail|"state"' | tail -n 6 >&2 || :
    printf 'System log since the install started:\n' >&2
    tail -n "+$((messages + 1))" /var/log/messages 2>/dev/null |
        grep -E 'appinstalld|opkg|ipkg|IPKG' | grep -v 'statusValue' | tail -n 20 >&2 || :
    return 1
}

# A first install (or one never paired) has no controller to stop or restart:
# install the package and leave pairing to the TV app.
fresh=false
if [ "$mode" = install ] && { [ ! -x "$ctl" ] || [ ! -d "$state" ]; }; then
    fresh=true
else
    [ -x "$ctl" ] && [ -d "$state" ] && [ -x "$app/manage.sh" ] || {
        echo "Install and pair woscap on this TV first." >&2
        exit 1
    }
    [ "$("$app/manage.sh" setup)" = '{}' ] || {
        echo "The installed woscap capture service is missing its Luna role." >&2
        exit 1
    }
fi
case "$mode" in
    rollback) incoming=$base/$backup_id ;;
    deploy|install|restart) incoming=$stage ;;
    *) echo "Unknown mode $mode." >&2; exit 2 ;;
esac
case "$mode" in
    deploy|rollback)
        [ -s "$incoming/paths" ] || { echo "No deployment files or backup found." >&2; exit 1; } ;;
    install)
        [ -s "$incoming/package.ipk" ] && [ -s "$incoming/version" ] ||
            { echo "No package uploaded." >&2; exit 1; } ;;
esac

# A stream cut off by a reboot or crash leaves its lock behind. Remove it only
# when its recorded owner is gone, by the same rule as clearStaleCaptureLock in
# apps/tv/stream/media.go. A lock without an owner may be in the middle of being taken.
clear_stale_lock() {
    [ -f "$lock/owner" ] || return 0
    owner=$(cat "$lock/owner") || return 0
    case "$owner" in *' '*) ;; *) return 0 ;; esac
    owner_pid=${owner%% *}
    owner_start=${owner#* }
    case "$owner_pid" in ''|*[!0-9]*) return 0 ;; esac
    case "$owner_start" in ''|*[!0-9]*) return 0 ;; esac
    if [ -d "/proc/$owner_pid" ]; then
        now_start=$(sed 's/^.*) //' "/proc/$owner_pid/stat" | awk '{print $20}') || return 0
        [ -n "$now_start" ] && [ "$now_start" != "$owner_start" ] || return 0
    fi
    [ "$(cat "$lock/owner" 2>/dev/null)" = "$owner" ] || return 0
    echo "Clearing a capture lock left by a process that is gone (PID $owner_pid)."
    rm -f "$lock/owner" "$lock/stage"
    rmdir "$lock" || :
}

mkdir -p "${lock%/*}"
clear_stale_lock
if [ -d "$recovery" ] || ! mkdir "$lock" 2>/dev/null; then
    echo "Capture is busy. Stop the active stream before updating." >&2
    exit 1
fi

restore=false
cleanup() {
    result=$?
    trap - EXIT
    trap '' HUP INT TERM
    if "$restore"; then
        echo "Update failed. Restoring the previous binaries from ${saved##*/}." >&2
        if ! stop_controller || ! apply_snapshot "$saved" || ! start_controller; then
            echo "Automatic rollback did not finish. The backup is at $saved." >&2
        fi
    fi
    rm -f "$lock/owner"
    rmdir "$lock"
    exit "$result"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
start=$(sed 's/^.*) //' "/proc/$$/stat" | awk '{print $20}')
printf '%s %s\n' "$$" "$start" > "$lock/owner"
[ ! -d "$recovery" ] || { echo "Capture recovery is active." >&2; exit 1; }
if runtime_pid "$app/bin/woscap-worker" worker >/dev/null; then
    echo "A paired stream is starting or stopping. Wait for it to finish." >&2
    exit 1
fi

if [ "$mode" = restart ]; then
    stop_controller
    start_controller
    echo "The woscap controller restarted."
    exit 0
fi
if [ "$mode" = install ]; then
    if ! install_package; then
        "$fresh" || runtime_pid "$ctl" serve >/dev/null || start_controller || :
        exit 1
    fi
    if "$fresh"; then
        [ "$("$app/manage.sh" setup)" = '{}' ] || {
            echo "Installed, but webOS did not register the capture service's Luna role." >&2
            exit 1
        }
        printf 'woscap %s is installed. Open woscap on the TV and choose Pair a device.\n' \
            "$(installed_version)"
        exit 0
    fi
    if [ -f "$incoming/no-restart" ]; then
        echo "Left the controller running, as an installer would."
        exit 0
    fi
    # The installer replaced the files but not the running controller.
    stop_controller
    start_controller
    printf 'woscap %s is running. Deploy backups made before this install hold older builds.\n' \
        "$(installed_version)"
    exit 0
fi

saved=$(mktemp -d "$base/backup.XXXXXX")
mkdir "$saved/files"
while IFS= read -r relative; do
    path=$(destination "$relative")
    if [ -L "$path" ] || { [ -e "$path" ] && [ ! -f "$path" ]; }; then
        echo "Cannot replace $path. Expected a regular file." >&2
        exit 1
    fi
    if [ "$mode" = deploy ]; then
        source=$incoming/files/$relative
        if [ ! -s "$source" ] || [ -L "$source" ]; then
            echo "Missing or invalid upload for $relative." >&2
            exit 1
        fi
        chown 0:0 "$source"
    elif [ ! -f "$incoming/files/$relative" ] && [ ! -f "$incoming/absent/$relative" ]; then
        echo "Missing backup entry for $relative." >&2
        exit 1
    fi
    if [ -f "$path" ]; then
        mkdir -p "$saved/files/${relative%/*}"
        cp -p "$path" "$saved/files/$relative"
    else
        mkdir -p "$saved/absent/${relative%/*}"
        : > "$saved/absent/$relative"
    fi
done < "$incoming/paths"
cp "$incoming/paths" "$saved/paths"
printf 'Backup ID: %s\n' "${saved##*/}"

stop_controller
restore=true
apply_snapshot "$incoming"
start_controller
restore=false
printf 'woscap is ready. To undo this update:\n  tools/dev/tv.sh rollback %s %s\n' "$tv" "${saved##*/}"
