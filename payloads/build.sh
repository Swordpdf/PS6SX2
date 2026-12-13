#!/bin/bash
# Build the probe / helper payloads (each a standalone ELF for the console's ELF loader, port 9021). Run from WSL / Linux.
#   PS5_PAYLOAD_SDK=<ps5-payload-sdk>  default ~/rps5/toolchain/ps5-payload-sdk
#   LLVM_BIN=<LLVM bin folder>         default ~/rps5/toolchain/LLVM-22.1.8-Linux-X64/bin
# Usage: build.sh [name ...]  (default: every .c here) -> <name>.elf next to the source
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
SDK=${PS5_PAYLOAD_SDK:-$HOME/rps5/toolchain/ps5-payload-sdk}
LLVM_BIN=${LLVM_BIN:-$HOME/rps5/toolchain/LLVM-22.1.8-Linux-X64/bin}
export PATH=$LLVM_BIN:$PATH LLVM_CONFIG=$LLVM_BIN/llvm-config
[ -d "$HOME/rps5/shimlib" ] && export LD_LIBRARY_PATH=$HOME/rps5/shimlib:${LD_LIBRARY_PATH:-}
cd "$HERE"
names=("$@"); [ ${#names[@]} -gt 0 ] || names=($(ls *.c | sed 's/\.c$//'))
for n in "${names[@]}"; do
  "$SDK/bin/prospero-clang" -Wall -Wextra -Werror -O2 -o "$n.elf" "$n.c" 2>&1 | grep -v "no version information" || true
  [ -f "$n.elf" ] && echo "ok  $n.elf" || echo "FAILED $n"
done
