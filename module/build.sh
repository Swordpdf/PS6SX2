#!/bin/bash
# Build the game side: the ps5-mvfg module with the in-game console code (tvcard.inc) and the GS bundle linked in,
# plus its one-launch ELF (mvfg120.elf). Run from WSL / Linux.
#   PS5_MVFG=<ps5-mvfg checkout at 50e9470 with ps5-mvfg-50e9470.patch applied and tvcard.inc in native/m3b3/>
#   PS5SX2=<PS5SX2 checkout>          default ~/ps2wt/ps6core (gs-plugin/build.sh made ps2gs.o there)
#   LOSSLESS_DLL=<your Lossless.dll>  default <ps5-mvfg>/Lossless.dll (the module build needs one; never commit it)
#   OUT_DIR=<folder>                  default <this repo>/builds/module
# The module build stages its files at fixed /tmp paths, so it runs in a private /tmp (unprivileged user + mount
# namespace). Output: mvfg120.elf (send to the ELF loader, port 9021, then start the game) and mod-pie.elf (the exact
# module build tools/mkgsplugin.py resolves the GS plugin against).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
TREE=${PS5_MVFG:?set PS5_MVFG to the patched ps5-mvfg checkout}
W=${PS5SX2:-$HOME/ps2wt/ps6core}
DEST=${OUT_DIR:-$HERE/../builds/module}
# for a worktree: the main checkout (where Lossless.dll lives)
REPO="$( (git -C "$TREE" rev-parse --path-format=absolute --git-common-dir 2>/dev/null || true) | sed 's|/\.git$||')"
[ -n "$REPO" ] && [ -d "$REPO" ] || REPO="$TREE"
[ -f "$TREE/native/m3b3/tvcard.inc" ] || { echo "copy module/tvcard.inc to $TREE/native/m3b3/ first"; exit 1; }
unset OUT
export EXTRA_LIBS=$W/ps5/coreorbis/ps2gs/ps2gs.o ALLOW_BIG_MODULE=1
[ -f "$EXTRA_LIBS" ] || { echo "no $EXTRA_LIBS: run gs-plugin/build.sh first"; exit 1; }
# the GS's own slice of GPU memory (tvcard.inc): wrap the driver's mapping calls, expose the pool counters
export LLD_EXTRA='--wrap=ps5vk_direct_mapping_create --wrap=ps5vk_direct_mapping_create_device --wrap=ps5vk_direct_mapping_destroy --wrap=mmap --wrap=munmap --wrap=abort'
export DRV_OBJCOPY_EXTRA='--globalize-symbol=g_ps5_pool_used --globalize-symbol=g_ps5_pool_bytes'
export LOSSLESS_DLL=${LOSSLESS_DLL:-$REPO/Lossless.dll}
[ -f "$LOSSLESS_DLL" ] || { echo "no Lossless.dll at $LOSSLESS_DLL (set LOSSLESS_DLL)"; exit 1; }
L=$HOME/rps5/toolchain/LLVM-22.1.8-Linux-X64/bin
[ -d "$L" ] && export PATH=$L:$PATH LLVM_CONFIG=$L/llvm-config
[ -d "$HOME/rps5/shimlib" ] && export LD_LIBRARY_PATH=$HOME/rps5/shimlib:${LD_LIBRARY_PATH:-}
PRIV=$(mktemp -d "$HOME/.ps6sx2-tmp.XXXXXX")
trap 'rm -rf "$PRIV"' EXIT
mkdir -p "$PRIV/g6mod" "$DEST"
[ -x /tmp/g6mod/ps5-native-tool ] && cp /tmp/g6mod/ps5-native-tool "$PRIV/g6mod/"
echo "module build: tree $TREE ($(git -C "$TREE" rev-parse --short HEAD 2>/dev/null || echo '?')), private /tmp $PRIV"
# inside the namespace whoami says root; the tester build scrubs $(whoami) from its paths, so a shim keeps the real name
mkdir -p "$PRIV/.shim"; printf '#!/bin/sh\necho %s\n' "$(whoami)" > "$PRIV/.shim/whoami"; chmod +x "$PRIV/.shim/whoami"
unshare -rm bash -c '
  set -euo pipefail
  mount --bind "$0" /tmp
  export PATH=/tmp/.shim:$PATH
  cd "$1"
  [ -x /tmp/g6mod/ps5-native-tool ] || g++ -O2 -std=c++20 native/tool/*.cpp -lz -o /tmp/g6mod/ps5-native-tool
  echo "== module"
  G6_MULTIGEN=1 G6_INLINE=1 G6_MVFG=1 bash native/m3b3/build-m3b3c.sh > /tmp/mod.log 2>&1 ||
    { grep -m12 -E "error" /tmp/mod.log; tail -5 /tmp/mod.log; exit 1; }
  echo "== one-launch ELF"
  VARIANT=120 TESTER=1 bash native/one/build.sh 2>&1 | grep -v "no version information" | tail -1
' "$PRIV" "$TREE"
cp "$TREE/native/one/ps5-fg-tester.elf" "$DEST/mvfg120.elf"
cp "$PRIV/mod.log" "$DEST/module-build.log"
for p in $(find "$PRIV/g6mod" -name llvm-pie.elf); do cp "$p" "$DEST/mod-pie.elf"; done
(cd "$DEST" && sha256sum mvfg120.elf mod-pie.elf | tee SHA256SUMS.txt)
