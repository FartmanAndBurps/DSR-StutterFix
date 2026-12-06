#!/usr/bin/env bash
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
output=${1:-"$root/build"}
mkdir -p -- "$output"

# Preserve the PE link timestamp of the validated binary.
SOURCE_DATE_EPOCH=1796511265 "${CXX:-x86_64-w64-mingw32-clang++}" \
    -std=c++17 -O2 -Wall -Wextra -Werror -fms-extensions \
    -ffunction-sections -fdata-sections -static -shared -Wl,--gc-sections \
    -DFPSU_DIAGNOSTICS=1 -I"$root/src/common" -I"$root/src/dsr" \
    "$root/src/dsr/standalone_relationship.cpp" \
    "$root/src/dsr/relationshipdiag.cpp" \
    "$root/src/common/log.cpp" \
    -o "$output/DSR-RelationshipFix.asi"

(cd -- "$output" && sha256sum --check "$root/ASI.sha256")
