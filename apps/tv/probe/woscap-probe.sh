#!/bin/sh
# TV report for docs/tv-capabilities.md: facts about this TV and, with
# --checks, which of woscap's encoders and capture methods work on it.
#
#   woscap-probe [--checks] [--hw-encoder]
#
# Writes the report to stdout. The controller runs it (the "report" operation)
# and keeps its output while it runs, so a section that hangs the TV is named
# in the next report. WOSCAP_PROBE_SKIP lists sections to skip.
#
# Rules: nothing here changes the TV. Without --checks nothing submits GPU
# work, opens a capture device or encodes. With it, each installed encoder and
# capture method runs for a few seconds, as it would for a stream. The TV's own
# hardware encoder never runs (docs/tv-capabilities.md). No serial numbers, MAC or IP addresses, network or device names.
bin=$(cd "$(dirname "$0")" && pwd)
app=$(dirname "$bin")
service=$(dirname "$(dirname "$app")")/services/org.webosbrew.woscap.service
helper=$bin/tv-probe
case "$(uname -m)" in
    armv*) worker=$bin/arm32/woscap-worker ;;
    *) worker=$bin/woscap-worker ;;
esac
hw_encoder=0
checks=0
for option; do
    case $option in
        --hw-encoder) hw_encoder=1 ;;
        --checks) checks=1 ;;
    esac
done

limit() {
    if command -v timeout >/dev/null 2>&1; then timeout "$@"; else shift; "$@"; fi
}

# Runs the helper; says so plainly when this TV cannot run it.
probe() {
    limit 30 "$helper" "$@"
    status=$?
    [ "$status" -eq 0 ] || printf 'tv-probe %s: exit %s\n' "$1" "$status"
}

value() { # label file
    [ -r "$2" ] && printf '%s: %s\n' "$1" "$(tr '\0\n' '  ' < "$2" | sed 's/ *$//')"
}

luna() { # method json
    limit 10 luna-send -n 1 -w 5000 "luna://$1" "$2" 2>&1 | head -c 4000
    echo
}

run() { # section function
    printf '\n[%s]\n' "$1"
    case " $WOSCAP_PROBE_SKIP " in
        *" $1 "*)
            echo "status: skipped: an earlier run did not finish this section"
            return
            ;;
    esac
    # The header reaches the disk first, so a hang or reboot names this section.
    sync
    "$2"
    echo "status: done"
    sync
}

identity() {
    luna com.webos.service.tv.systemproperty/getSystemInfo \
        '{"keys":["modelName","firmwareVersion","sdkVersion","boardType","otaId"]}'
    value device_tree_compatible /proc/device-tree/compatible
    value device_tree_model /proc/device-tree/model
    printf 'kernel: %s\n' "$(uname -r -m)"
    printf 'kernel_build: %s\n' "$(uname -v)"
    grep -E '^(NAME|VERSION|VERSION_ID|BUILD_ID)=' /etc/os-release 2>/dev/null
    [ -r /var/run/nyx/os_info.json ] && grep -oE '"(webos_[a-z_]*|core_os_[a-z_]*)" *: *"[^"]*"' /var/run/nyx/os_info.json
}

environment() {
    printf 'uid: %s\n' "$(id -u)"
    printf 'app_version: %s\n' "$(sed -n 's/.*"version" *: *"\([^"]*\)".*/\1/p' "$app/appinfo.json")"
    [ -d /media/developer/apps/usr/palm/applications/org.webosbrew.hbchannel ] &&
        echo "homebrew_channel: yes" || echo "homebrew_channel: no"
    [ -e /var/lib/webosbrew/init.d/55-woscap ] && echo "boot_hook: yes" || echo "boot_hook: no"
    role=no
    for luna_dir in /var/luna-service2-dev /var/luna-service2; do
        file=$luna_dir/roles.d/org.webosbrew.woscap.service.service.json
        grep -Fq '"com.webos.rm.client.*"' "$file" 2>/dev/null && role=yes
    done
    echo "capture_luna_role: $role"
    printf 'dynamic_loaders:'
    for loader in /lib/ld-*.so* /lib64/ld-*.so*; do [ -e "$loader" ] && printf ' %s' "$loader"; done
    echo
    probe elf /usr/lib/libmali.so /usr/lib/libvtcapture.so.1 /usr/lib/libdile_vt.so /usr/lib/libhalgal.so.1 \
        /usr/bin/luna-send "$bin/woscap-control" "$bin/gpu-shared" "$service/woscapd" 2>&1 |
        grep -v ': missing$'
    echo "installed_files:"
    for file in "$bin"/* "$bin"/arm32/* "$service"/*; do
        [ -f "$file" ] && printf '  %s %s\n' "$(md5sum < "$file" | cut -c1-32)" "${file##*/}"
    done
}

cpu() {
    printf 'cpus: %s\n' "$(grep -c '^processor' /proc/cpuinfo)"
    grep -viE 'serial' /proc/cpuinfo | grep -E '^(model name|Features|CPU implementer|CPU architecture|CPU variant|CPU part|CPU revision|Hardware)' |
        sort | uniq -c | sed 's/^ *//'
    for midr in /sys/devices/system/cpu/cpu*/regs/identification/midr_el1; do
        [ -r "$midr" ] && printf '%s: %s\n' "${midr#/sys/devices/system/cpu/}" "$(cat "$midr")"
    done
    for policy in /sys/devices/system/cpu/cpufreq/policy*; do
        [ -d "$policy" ] || continue
        printf '%s: cpus=%s governor=%s max=%s frequencies=%s\n' "${policy##*/}" \
            "$(cat "$policy/related_cpus" 2>/dev/null)" "$(cat "$policy/scaling_governor" 2>/dev/null)" \
            "$(cat "$policy/cpuinfo_max_freq" 2>/dev/null)" \
            "$(cat "$policy/scaling_available_frequencies" 2>/dev/null | sed 's/ *$//')"
    done
    grep -E '^(MemTotal|MemAvailable|SwapTotal):' /proc/meminfo
}

gpu() {
    ls -ld /dev/mali* /dev/dri/* 2>/dev/null | sed 's/  */ /g'
    for device in /sys/class/misc/mali*/device; do
        [ -d "$device" ] || continue
        echo "sysfs: $(cd "$device" && pwd -P)"
        for name in gpuinfo core_mask core_availability_policy power_policy dvfs_period; do
            value "  $name" "$device/$name"
        done
    done
    value kbase_module_version /sys/module/mali_kbase/version
    dmesg 2>/dev/null | grep -iE 'mali|kbase' | grep -iE 'ddk|version|r[0-9]+p[0-9]+' | head -n 5
    for devfreq in /sys/class/devfreq/*; do
        [ -d "$devfreq" ] || continue
        printf 'devfreq %s: governor=%s current=%s available=%s\n' "${devfreq##*/}" \
            "$(cat "$devfreq/governor" 2>/dev/null)" "$(cat "$devfreq/cur_freq" 2>/dev/null)" \
            "$(cat "$devfreq/available_frequencies" 2>/dev/null | sed 's/ *$//')"
    done
    ls -l /usr/lib/libmali* /usr/lib/libvulkan* /usr/lib/libEGL* /usr/lib/libGLESv2* 2>/dev/null |
        awk '{ print $5, $9, $10, $11 }'
    for icd in /etc/vulkan/icd.d/*.json /usr/share/vulkan/icd.d/*.json; do
        [ -r "$icd" ] && printf '%s: %s\n' "$icd" "$(tr -d '\n' < "$icd" | tr -s ' ')"
    done
}

vulkan() {
    if [ -e /usr/lib/libmali.so ]; then
        probe vulkan /usr/lib/libmali.so
    else
        echo "library: /usr/lib/libmali.so missing"
    fi
}

capture() {
    for file in /usr/lib/libvtcapture.so* /usr/lib/libdile_vt.so* /usr/lib/libhalgal.so* /usr/lib/libgm.so*; do
        [ -f "$file" ] && printf '%s: %s bytes md5 %s\n' "$file" "$(wc -c < "$file")" "$(md5sum < "$file" | cut -c1-32)"
    done
    # Names from sysfs only: no video device is opened here.
    for node in /sys/class/video4linux/*; do
        [ -r "$node/name" ] && printf '%s: %s\n' "${node##*/}" "$(cat "$node/name")"
    done
    luna com.webos.service.videooutput/getStatus '{}'
}

audio() {
    cat /proc/asound/cards /proc/asound/pcm 2>/dev/null
}

network() {
    for interface in /sys/class/net/*; do
        name=${interface##*/}
        [ "$name" = lo ] && continue
        printf '%s: state=%s speed=%s wireless=%s\n' "$name" "$(cat "$interface/operstate" 2>/dev/null)" \
            "$(cat "$interface/speed" 2>/dev/null)" "$([ -d "$interface/wireless" ] || [ -e "$interface/phy80211" ] && echo yes || echo no)"
    done
}

hw_encoder() {
    echo "note: advertised by the drivers, not verified. Nothing was encoded."
    if command -v gst-inspect-1.0 >/dev/null 2>&1; then
        elements=$(GST_REGISTRY_UPDATE=no limit 20 gst-inspect-1.0 2>/dev/null | grep -iE 'enc[^a-z]|encoder' |
            sed -n 's/^[^:]*: *\([^:]*\):.*/\1/p' | head -n 20)
        for element in $elements; do
            echo "gstreamer $element:"
            GST_REGISTRY_UPDATE=no limit 10 gst-inspect-1.0 "$element" 2>/dev/null |
                sed -n '/Pad Templates/,/Element Flags/p' | grep -vE '^\s*$|Element Flags' | head -n 40 | sed 's/^/  /'
        done
    else
        echo "gstreamer: gst-inspect-1.0 missing"
    fi
    [ -e /usr/lib/libomx_core.so ] && probe omx /usr/lib/libomx_core.so
    probe v4l2
}

# Each check is its own section, so one that hangs the TV is named and then
# skipped. The last line a check prints is its result.
check() { # section label worker-check
    result="not checked: an earlier run did not finish this check"
    checked=$3
    run "$1" run_check
    summary="$summary$2: $result
"
}

run_check() {
    if [ "$checked" = h264-gpu ]; then
        # The shaders give a wrong picture, without any error, on a GPU that
        # lacks these features, so never start them there.
        driver=
        [ -e /usr/lib/libmali.so ] &&
            driver=$(limit 30 "$helper" vulkan /usr/lib/libmali.so 2>/dev/null | sed -n 's/^ *gpu_h264: //p' | head -n 1)
        case $driver in
            "requirements met"*) ;;
            "") result="unsupported: no usable Vulkan driver" ;;
            *) result=$driver ;;
        esac
        case $result in unsupported*) echo "result: $result"; return ;; esac
    fi
    output=$(WOSCAP_CAPTURE_EXECUTABLE="${WOSCAP_CAPTURE_EXECUTABLE:-$service/woscapd}" \
        limit 40 "$worker" check "$bin" "$checked" 2>&1)
    printf '%s\n' "$output"
    result=$(printf '%s\n' "$output" | sed -n 's/^result: //p' | tail -n 1)
    [ -n "$result" ] || result="failed: the check ended without a result"
}

print_summary() {
    printf '%s' "$summary"
}

echo "woscap-report 1"
printf 'created: %s\n' "$(date -u '+%Y-%m-%d %H:%M:%S UTC')"
printf 'level: probe%s%s\n' "$([ "$checks" = 1 ] && echo ', checks')" "$([ "$hw_encoder" = 1 ] && echo ', hardware encoder')"
run identity identity
run environment environment
run cpu cpu
run gpu gpu
run vulkan vulkan
run capture capture
run audio audio
run network network
[ "$hw_encoder" = 1 ] && run hw-encoder hw_encoder
if [ "$checks" = 1 ]; then
    summary=
    check check-hdmi-capture "HDMI capture" hdmi
    check check-ui-capture "TV interface capture" ui
    check check-jpeg-tiles "JPEG tiles 1080p60" jpeg-tiles
    check check-mjpeg "MJPEG 1080p60" mjpeg
    check check-h264-software "H.264 1080p60 (CPU)" h264-software
    # Last: the only check that uses the GPU.
    check check-h264-gpu "H.264 1080p60 (GPU)" h264-gpu
    run summary print_summary
fi
printf '\n[end]\n'
