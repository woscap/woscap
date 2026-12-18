#!/usr/bin/env bash
# Exercise an already running, disposable Beanjar guest. IPK must be visible
# to the Beanjar container. Logs contain no pairing words or credentials.
set -euo pipefail
if [[ $# != 4 ]]; then
    echo "Usage: $0 CONTAINER GUEST IPK_IN_CONTAINER|'-' RESULT_DIRECTORY" >&2
    exit 2
fi
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
container=$1 guest=$2 ipk=$3 output=$4
app=/media/developer/apps/usr/palm/applications/org.webosbrew.woscap
service=/media/developer/apps/usr/palm/services/org.webosbrew.woscap.service
mkdir -p "$output"
beanjar=(podman exec -i)
if [[ -n ${WOSCAP_BEANJAR_ARES_DIR:-} ]]; then
    beanjar+=(-e "PATH=$WOSCAP_BEANJAR_ARES_DIR:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin")
fi
beanjar+=("$container" beanjar)
stage() {
    local label=$1 code=0
    shift
    "$@" >"$output/$label.log" 2>&1 || code=$?
    printf '%s\t%s\n' "$label" "$code" | tee -a "$output/stages.tsv"
    return "$code"
}
guest_shell() { "${beanjar[@]}" shell -T "$guest" -- "$@"; }
upload() {
    # $1 is evaluated by the guest shell.
    # shellcheck disable=SC2016
    podman exec "$container" cat "$1" |
        guest_shell sh -c 'cat >"$1" && chmod "$2" "$1"' sh "$2" "$3"
}
install_luna() {
    local directory path replies result=0
    directory=$(guest_shell mktemp -d /tmp/woscap-matrix.XXXXXX) || return
    path=$directory/woscap.ipk
    guest_shell chmod 755 "$directory" || return
    upload "$ipk" "$path" 644 || result=$?
    if (( ! result )); then
        # A file and a poll: webOS 5 prints nothing with luna-send's own -w timeout.
        # The guest's shell expands these variables.
        # shellcheck disable=SC2016
        replies=$(guest_shell sh -c '
            luna-send -n 100 luna://com.webos.appInstallService/dev/install \
                "{\"id\":\"org.webosbrew.woscap\",\"ipkUrl\":\"$1\",\"subscribe\":true}" >"$1.log" 2>&1 &
            sender=$! tries=0
            until grep -qE "\"state\":\"installed\"|\"errorCode\"|\"returnValue\": *false" "$1.log" || [ "$tries" -ge 90 ]; do
                sleep 1
                tries=$((tries + 1))
            done
            kill "$sender" 2>/dev/null
            cat "$1.log"
            rm -f "$1.log"' sh "$path") || :
        printf '%s\n' "$replies"
        [[ $replies == *'"state":"installed"'* ]] || result=1
    fi
    guest_shell rm -f "$path" || :
    guest_shell rmdir "$directory" || :
    return "$result"
}
firmware_symbols() {
    local path
    path=$(guest_shell mktemp /tmp/woscap-matrix-probe.XXXXXX) || return
    local result=0
    upload "$WOSCAP_BEANJAR_PROBE" "$path" 700 || result=$?
    if (( ! result )); then
        timeout 20 "${beanjar[@]}" shell -T "$guest" -- "$path" || result=$?
    fi
    guest_shell rm -f "$path" || :
    return "$result"
}
printf 'stage\texit_status\n' >"$output/stages.tsv"
stage beanjar "${beanjar[@]}" --version
if [[ $ipk != - ]]; then
    stage package-hash podman exec "$container" sha256sum "$ipk"
fi
stage identity "${beanjar[@]}" list --local
stage kernel guest_shell uname -rm
if [[ -n ${WOSCAP_BEANJAR_PROBE:-} ]]; then
    stage firmware-symbols firmware_symbols || :
fi
if [[ $ipk == - ]]; then
    stage inventory timeout 25 "${beanjar[@]}" shell -T "$guest" -- sh -s <"$here/guest-probe.sh"
    exit
fi
installed=0
if [[ ${WOSCAP_BEANJAR_INSTALLED:-0} == 1 ]]; then
    stage installed-controller guest_shell sha256sum "$app/bin/woscap-control"
    installed=1
elif [[ ${WOSCAP_BEANJAR_INSTALL_METHOD:-ares} == luna ]]; then
    if stage install install_luna; then installed=1; fi
elif stage install timeout 90 "${beanjar[@]}" ares-install -d "$guest" "$ipk"; then
    installed=1
fi
stage inventory timeout 25 "${beanjar[@]}" shell -T "$guest" -- sh -s <"$here/guest-probe.sh"
if (( ! installed )); then
    exit 1
fi
if [[ ${WOSCAP_BEANJAR_INSTALL_METHOD:-ares} == luna ]]; then
    stage launch guest_shell luna-send -n 1 -w 10000 luna://com.webos.applicationManager/launch \
        '{"id":"org.webosbrew.woscap"}' || :
else
    stage launch timeout 30 "${beanjar[@]}" ares-launch -d "$guest" org.webosbrew.woscap || :
fi
stage luna-role guest_shell "$app/manage.sh" setup || :
for check in ui mjpeg jpeg-tiles; do
    stage "$check" timeout 45 "${beanjar[@]}" shell -T "$guest" -- env \
        WOSCAP_CAPTURE_EXECUTABLE="$service/woscapd" "$app/bin/woscap-worker" check "$app/bin" "$check" || :
done
