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

echo "Building the pinned upstream bridge"
checkout_sdk "$work/base"
build_sdk "$work/base"
base_lp="$work/base/$project/project_lp/asdk/image"
base_hp="$work/base/$project/project_hp/asdk/image"

echo "Building recovery bridge r11"
checkout_sdk "$work/bridge"
git -C "$work/bridge" apply --recount --ignore-space-change "$here/sdk-button.patch"
ota="$work/bridge/$ota_source"
install -m 0644 "$here/recovery-button.h" "$ota/g01pro-recovery-button.h"
install -m 0644 "$here/bridge-rollback.h" "$ota/g01pro-bridge-rollback.h"
install -m 0644 "$here/diagnostics.h" "$ota/g01pro-diagnostics.h"
sed "s/@MAINTENANCE_IP@/$host/" "$here/maintenance.h" > "$ota/g01pro-maintenance.h"
sed -i "s/192\.168\.0\.119/$host/" "$ota/example_ota_http.c"
python3 "$here/configure-maintenance.py" "$work/bridge" "$cert" --direct-socket --report-build 11 --diagnostics
python3 "$here/verify-ota.py" "$base_hp/OTA_All.bin" "$base_hp/km0_km4_image2.bin" "$ota/g01pro-previous-image.h"
build_sdk "$work/bridge"

bridge_lp="$work/bridge/$project/project_lp/asdk/image"
bridge_hp="$work/bridge/$project/project_hp/asdk/image"
cmp "$base_lp/km0_boot_all.bin" "$bridge_lp/km0_boot_all.bin"
cmp "$base_hp/km4_boot_all.bin" "$bridge_hp/km4_boot_all.bin"
python3 "$here/verify-ota.py" "$bridge_hp/OTA_All.bin" "$bridge_hp/km0_km4_image2.bin"
if grep -Eq ' [Tt] (g01pro_ble_[[:alnum:]_]+|le_scan_start)$' "$bridge_hp/target_img2.map"; then
    echo 'Unexpected Bluetooth scan code in the bridge build' >&2
    exit 1
fi

mkdir -p -- "$output"
install -m 0644 "$bridge_lp/km0_boot_all.bin" "$bridge_hp/km4_boot_all.bin" "$bridge_hp/km0_km4_image2.bin" "$output"
install -m 0644 "$bridge_hp/OTA_All.bin" "$output/G01Pro-WBRG1-r11-OTA_All.bin"
install -m 0644 "$base_hp/OTA_All.bin" "$output/G01Pro-WBRG1-upstream-OTA_All.bin"
(cd "$output" && sha256sum -- km0_boot_all.bin km4_boot_all.bin km0_km4_image2.bin G01Pro-WBRG1-{r11,upstream}-OTA_All.bin > SHA256SUMS)
cat "$output/SHA256SUMS"
