#!/usr/bin/env bash
set -euo pipefail

if [[ $# != 4 ]]; then
    echo "Usage: bash build.sh <8.0.1.0|9.1.2> <sdk-dir> <arm-gcc-dir> <output.gbl>" >&2
    exit 2
fi

version=$1
sdk=$(realpath "$2")
compiler=$(realpath "$3")
output=$(realpath -m "$4")
source_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
part=EFR32MG21A020F768IM32

case "$version" in
    8.0.1.0)
        sdk_version=2024.6.1
        project_file=protocol/zigbee/app/ncp/sample-app/ncp-uart-hw/ncp-uart-hw.slcp
        gcc_version=12.2.1
        ;;
    9.1.2)
        sdk_version=2026.6.2
        project_file=zigbee_app/ncp/zigbee_ncp_uart_hw/zigbee_ncp_uart_hw.slcp
        gcc_version=14.2.1
        ;;
    *) echo "Unsupported build target $version" >&2; exit 2 ;;
esac

actual_gcc=$("$compiler/bin/arm-none-eabi-gcc" -dumpfullversion)
if [[ $actual_gcc != "$gcc_version" ]]; then
    echo "EmberZNet $version requires GCC $gcc_version for this build, found $actual_gcc" >&2
    exit 2
fi
declared_sdk=$(awk '$1 == "sdk_version:" {gsub(/"/, "", $2); print $2; exit}' "$sdk/simplicity_sdk.slcs")
if [[ $declared_sdk != "$sdk_version" ]]; then
    echo "EmberZNet $version requires Simplicity SDK $sdk_version, found $declared_sdk" >&2
    exit 2
fi

work_dir=$(mktemp -d "${TMPDIR:-/tmp}/g01pro-zs3l-${version}.XXXXXXXX")
trap 'rm -rf -- "$work_dir"' EXIT
project_dir="$work_dir/project"
project=$(basename "$project_file" .slcp)
echo "Building in $work_dir"

slc signature trust --sdk "$sdk"
slc generate --sdk "$sdk" --with "$part" --project-file "$sdk/$project_file" \
    --new-project --copy-proj-sources --toolchain toolchain_gcc --output-type makefile \
    --destination "$project_dir"
python3 "$source_dir/configure-board.py" "$project_dir"
make -C "$project_dir" -f "$project.Makefile" -j"${BUILD_JOBS:-4}" release ARM_GCC_DIR="$compiler"

elf="$project_dir/build/release/$project.out"
"$compiler/bin/arm-none-eabi-nm" "$elf" > "$work_dir/symbols.txt"
grep -Eq '^00004000 [[:alpha:]] __Vectors$' "$work_dir/symbols.txt"
grep -Eq '^000b6000 [[:alpha:]] __nvm3Base$' "$work_dir/symbols.txt"
grep -Eq '^000be000 [[:alpha:]] linker_nvm_end$' "$work_dir/symbols.txt"

export QT_QPA_PLATFORM=offscreen
gbl="$work_dir/$(basename "$output")"
commander gbl create "$gbl" --app "$project_dir/build/release/$project.s37" --device "$part"
python3 "$source_dir/verify-gbl.py" "$gbl"
install -D -m 0644 "$gbl" "$output"
sha256sum "$output"
