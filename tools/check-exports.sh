#!/usr/bin/env bash
# Static consistency checks that need no toolchain:
#  1. every export in AB_MODULE_EXPORT_LIST (audiobridge_abi.h) is defined AND exported (WUMS_EXPORT_FUNCTION) by the module;
#  2. the module exports nothing that is not in the list;
#  3. every AB_* function declared in the public header is defined in the SDK sources.
# With a built module and powerpc-eabi-nm available, pass the .wms/.elf as $1 to also check the real symbol table.
set -u
HERE="$(cd "$(dirname "$0")/.." && pwd)"
fail=0
abi=$(grep -o 'ABModule_[A-Za-z]*' "$HERE/include/audiobridge/audiobridge_abi.h" | sort -u)
exp=$(grep -o 'WUMS_EXPORT_FUNCTION(ABModule_[A-Za-z]*' "$HERE/module/src/main.cpp" | sed 's/.*(//' | sort -u)
def=$(grep -o '^[A-Za-z_0-9 ]*\bABModule_[A-Za-z]*(' "$HERE/module/src/main.cpp" | grep -o 'ABModule_[A-Za-z]*' | sort -u)
[ "$abi" = "$exp" ] || { echo "MISMATCH between ABI list and WUMS_EXPORT_FUNCTION list:"; diff <(echo "$abi") <(echo "$exp"); fail=1; }
[ "$abi" = "$def" ] || { echo "MISMATCH between ABI list and defined functions:"; diff <(echo "$abi") <(echo "$def"); fail=1; }
pub=$(grep -oE '\bAB_[A-Za-z_]+\(' "$HERE/include/audiobridge/audiobridge.h" | tr -d '(' | grep -vE '^(AB_MAKE_VERSION|AB_VERSION_MAJOR|AB_VERSION_MINOR|AB_Succeeded)$' | sort -u)
for f in $pub; do
  grep -qE "(^|[^A-Za-z_])$f\(" "$HERE/sdk/src/audiobridge_client.cpp" "$HERE/core/ab_util.cpp" || { echo "public function not defined in the SDK: $f"; fail=1; }
done
if [ "${1:-}" != "" ] && command -v powerpc-eabi-nm >/dev/null 2>&1; then
  syms=$(powerpc-eabi-nm "$1" | grep -o 'ABModule_[A-Za-z]*' | sort -u)
  [ "$syms" = "$abi" ] || { echo "symbol table of $1 differs from the ABI list:"; diff <(echo "$abi") <(echo "$syms"); fail=1; }
fi
[ $fail -eq 0 ] && echo "exports consistent: $(echo "$abi" | wc -l) module exports, $(echo "$pub" | wc -l) public functions"
exit $fail
