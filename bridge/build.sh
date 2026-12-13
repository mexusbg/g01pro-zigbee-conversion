#!/usr/bin/env bash
set -euo pipefail

if [[ $# != 4 ]]; then
    echo "Usage: bash build.sh <sdk-checkout> <output-dir> <maintenance-cert.pem> <maintenance-ipv4>" >&2
    exit 2
fi

here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
sdk=$(realpath -- "$1")
output=$(realpath -m -- "$2")
cert=$(realpath -- "$3")
host=$(python3 -c 'from ipaddress import IPv4Address; import sys; print(IPv4Address(sys.argv[1]))' "$4")
commit=f144bf1b19dc869730ef09fc2515760245a26a97
project=project/realtek_amebaD_va0_example/GCC-RELEASE
ota_source=component/common/example/ota_http
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT

# G01PRO_BRIDGE_HEALTH=1 also builds r17: the single-task bridge with client
# eviction, TCP keepalive, bounded UART writes, radio nRST recovery, a
# liveness-gated hardware watchdog and a read-only status line on TCP 8081.
# r17 recognizes both the upstream bridge and r11 for button rollback. Without the option the script builds r11 only.
# G01PRO_PREVIOUS_HEALTH_OTA=<file> adds a health image that is already
# installed on the hub (for example r15 or r16) to the rollback list.
# Canary options: G01PRO_WATCHDOG_ENFORCE=0 only reports liveness faults,
# G01PRO_RADIO_AUTORESET=0 never pulses the ZS3L reset line.
health=${G01PRO_BRIDGE_HEALTH:-0}

build_sdk() {
    local checkout=$1 core utilities
    for core in project_lp project_hp; do
        utilities="$checkout/$project/$core/asdk/gnu_utility"
        chmod u+x -- "$utilities"/{prepend_header.sh,prepend_ota_header.sh,pad.sh,imgpadl,checksum,image_tool/imagetool.sh,image_tool/EncTool}
        make -C "$checkout/$project/$core" all > "$checkout/$core.log" 2>&1 || {
            tail -n 40 "$checkout/$core.log" >&2
            return 1
        }
    done
}

checkout_sdk() {
    git clone --quiet --shared --no-checkout "$sdk" "$1"
    git -C "$1" checkout --quiet --detach "$commit"
}

# build_bridge <release> <helper-dir> [<prior-OTA> <sha256>]...
build_bridge() {
    local release=$1 helpers=$2
    shift 2
    # The tree name ends up in __FILE__ strings, so r11 keeps the directory name
    # of earlier releases and builds the same image as before.
    local tree="$work/bridge"
    if (( release != 11 )); then
        tree="$work/r$release"
    fi
    echo "Building recovery bridge r$release"
    checkout_sdk "$tree"
    git -C "$tree" apply --recount --ignore-space-change "$here/sdk-button.patch"
    local ota="$tree/$ota_source"
    install -m 0644 "$here/recovery-button.h" "$ota/g01pro-recovery-button.h"
    install -m 0644 "$here/bridge-rollback.h" "$ota/g01pro-bridge-rollback.h"
    install -m 0644 "$helpers/diagnostics.h" "$ota/g01pro-diagnostics.h"
    sed "s/@MAINTENANCE_IP@/$host/" "$helpers/maintenance.h" > "$ota/g01pro-maintenance.h"
    grep -qF "\"$host\"" "$ota/g01pro-maintenance.h"
    sed -i "s/192\.168\.0\.119/$host/" "$ota/example_ota_http.c"
    if (( release >= 13 )); then
        local tcp_bridge="$tree/component/common/example/socket_tcp_trx" option
        install -m 0644 "$helpers/example_socket_tcp_trx_1.c" "$tcp_bridge/example_socket_tcp_trx_1.c"
        for option in G01PRO_WATCHDOG_ENFORCE G01PRO_RADIO_AUTORESET; do
            if [[ ${!option:-1} == 0 ]]; then
                sed -i "s/^#define $option 1\$/#define $option 0/" "$tcp_bridge/example_socket_tcp_trx_1.c"
                grep -q "^#define $option 0\$" "$tcp_bridge/example_socket_tcp_trx_1.c"
            fi
        done
        # The status line reports the release as build=G01Pro-rNN.
        sed -i "s/^#define G01PRO_BRIDGE_RELEASE 0\$/#define G01PRO_BRIDGE_RELEASE $release/" "$tcp_bridge/example_socket_tcp_trx_1.c"
        grep -q "^#define G01PRO_BRIDGE_RELEASE $release\$" "$tcp_bridge/example_socket_tcp_trx_1.c"
        install -m 0644 "$helpers/g01pro-health.h" "$tcp_bridge/g01pro-health.h"
        install -m 0644 "$helpers/g01pro-health.h" "$ota/g01pro-health.h"
    fi
    python3 "$helpers/configure-maintenance.py" "$tree" "$cert" --direct-socket --report-build "$release" --diagnostics
    python3 "$here/verify-ota.py" "$base_hp/OTA_All.bin" "$base_hp/km0_km4_image2.bin" "$ota/g01pro-previous-image.h" "$@"
    build_sdk "$tree"

    local lp="$tree/$project/project_lp/asdk/image" hp="$tree/$project/project_hp/asdk/image"
    cmp "$base_lp/km0_boot_all.bin" "$lp/km0_boot_all.bin"
    cmp "$base_hp/km4_boot_all.bin" "$hp/km4_boot_all.bin"
    python3 "$here/verify-ota.py" "$hp/OTA_All.bin" "$hp/km0_km4_image2.bin"
    if grep -Eq ' [Tt] (g01pro_ble_[[:alnum:]_]+|le_scan_start)$' "$hp/target_img2.map"; then
        echo 'Unexpected Bluetooth scan code in the bridge build' >&2
        return 1
    fi
    if (( release >= 13 )); then
        local symbols=(g01pro_health_task g01pro_session_task g01pro_status_poll dhcp_supplied_address
            g01pro_tcpip_probe_cb g01pro_rssi_task tcpip_callbackmsg_new
            g01pro_wifi_disconnect_cb wifi_disable_powersave wifi_reg_event_handler) symbol
        if [[ ${G01PRO_WATCHDOG_ENFORCE:-1} != 0 ]]; then
            symbols+=(watchdog_init)
        fi
        for symbol in "${symbols[@]}"; do
            if ! grep -Eq " [Tt] $symbol\$" "$hp/target_img2.map"; then
                echo "Missing $symbol in the r$release bridge build" >&2
                return 1
            fi
        done
        if grep -Eq ' [Tt] (tx_thread|rx_thread|uart_send_data)$' "$hp/target_img2.map"; then
            echo 'The old two-thread bridge is still linked' >&2
            return 1
        fi
    fi
}

echo "Building the pinned upstream bridge"
checkout_sdk "$work/base"
build_sdk "$work/base"
base_lp="$work/base/$project/project_lp/asdk/image"
base_hp="$work/base/$project/project_hp/asdk/image"

build_bridge 11 "$here"
r11_lp="$work/bridge/$project/project_lp/asdk/image"
r11_hp="$work/bridge/$project/project_hp/asdk/image"
files=(km0_boot_all.bin km4_boot_all.bin km0_km4_image2.bin G01Pro-WBRG1-r11-OTA_All.bin G01Pro-WBRG1-upstream-OTA_All.bin)

mkdir -p -- "$output"
install -m 0644 "$r11_lp/km0_boot_all.bin" "$r11_hp/km4_boot_all.bin" "$r11_hp/km0_km4_image2.bin" "$output"
install -m 0644 "$r11_hp/OTA_All.bin" "$output/G01Pro-WBRG1-r11-OTA_All.bin"
install -m 0644 "$base_hp/OTA_All.bin" "$output/G01Pro-WBRG1-upstream-OTA_All.bin"

if [[ $health == 1 ]]; then
    previous=("$r11_hp/OTA_All.bin" "$(sha256sum -- "$r11_hp/OTA_All.bin" | cut -d' ' -f1)")
    if [[ -n ${G01PRO_PREVIOUS_HEALTH_OTA:-} ]]; then
        installed=$(realpath -- "$G01PRO_PREVIOUS_HEALTH_OTA")
        previous+=("$installed" "$(sha256sum -- "$installed" | cut -d' ' -f1)")
    fi
    build_bridge 17 "$here/health" "${previous[@]}"
    install -m 0644 "$work/r17/$project/project_hp/asdk/image/OTA_All.bin" "$output/G01Pro-WBRG1-r17-OTA_All.bin"
    files+=(G01Pro-WBRG1-r17-OTA_All.bin)
fi

(cd "$output" && sha256sum -- "${files[@]}" > SHA256SUMS)
cat "$output/SHA256SUMS"
