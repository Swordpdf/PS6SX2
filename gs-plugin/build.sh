#!/bin/bash
# Build the GS for the in-game console: PCSX2's GS (hardware renderer, Vulkan) from PS5SX2's objects + glslang as ONE
# relocatable object (ps2gs.o) whose only global definitions are ps2gs_*, then the same linked on its own as a PIE
# (gsplugin.elf) that tools/mkgsplugin.py turns into the live plugin file the module loads (/data/ps5-fg/tvgs-plugin.bin).
# Run from WSL / Linux after PS5SX2 was built with patches/ps5sx2-6ca7271.patch applied.
#   PS5SX2=<PS5SX2 checkout>        default ~/ps2wt/ps6core
#   PS5SX2_DEPS=<PS5SX2's deps>     default ~/ps5sx2-build/deps
# Output: $PS5SX2/ps5/coreorbis/ps2gs/ps2gs.o (linked into the module) and .../ps2gs/gsplugin.elf
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
W=${PS5SX2:-$HOME/ps2wt/ps6core}
DEPS=${PS5SX2_DEPS:-$HOME/ps5sx2-build/deps}
SDK=$DEPS/sdk285
C=$W/ps5/coreorbis
OUT=$C/ps2gs
mkdir -p "$OUT"
cp "$HERE"/ps2gs_api.cpp "$HERE"/ps2gs_stubs.cpp "$HERE"/gen_asmstubs.py "$OUT/"
cd "$C"
INC="-I./include-orbis -I$W/ps5/third_party/zlib -I$W -I$W/pcsx2 -I$W/3rdparty/include -I$W/3rdparty/fmt/include -I$W/3rdparty/fast_float/include -I$W/3rdparty/rapidjson/include -I$W/3rdparty/simpleini/include -I$W/3rdparty/ccc/src -I$W/3rdparty/xbyak -I$W/3rdparty/zydis/include -I$W/3rdparty/zydis/dependencies/zycore/include -I$W/3rdparty/imgui/include -I$W/3rdparty/soundtouch/soundtouch -I$W/3rdparty/freesurround/include -I$DEPS/ryml/src -I$DEPS/ryml/ext/c4core.src -I$W/3rdparty/vulkan/include"
CXXF="-DPS2GS_MODULE=1 -Wall -O2 -std=c++20 -march=znver2 -msse4.1 -mavx2 -mno-vzeroupper -D_M_X86=1 -D__POSIX__=1 -DXBYAK_NO_EXCEPTION -DOVERRIDE_HOST_PAGE_SIZE=0x4000 -DOVERRIDE_HOST_CACHE_LINE_SIZE=64 -fno-exceptions -fno-rtti -ffunction-sections -fdata-sections -Wno-macro-redefined -Wno-unused-function -Wno-unused-parameter -include common/Threading.h $INC -DENABLE_VULKAN=1 -DORBIS_VULKAN=1 -DPS5SX2_ACHIEVEMENTS=1"
for f in ps2gs_api ps2gs_stubs; do
  rm -f "$OUT/$f.o"
  "$SDK/bin/prospero-clang++" $CXXF -c "$OUT/$f.cpp" -o "$OUT/$f.o" 2>&1 | grep -v "no version information" | head -30
  [ -f "$OUT/$f.o" ] || { echo "$f: compile failed"; exit 1; }
done
# empty stand-ins for what the GS objects name but never run (gsstubs.txt = the nm listing of those symbols)
python3 "$OUT/gen_asmstubs.py" "$HERE/gsstubs.txt" "$OUT/ps2gs_stubs.o" "$OUT/ps2gs_api.o" > "$OUT/ps2gs_asmstubs.S" || exit 1
"$SDK/bin/prospero-clang" -c "$OUT/ps2gs_asmstubs.S" -o "$OUT/ps2gs_asmstubs.o" 2>&1 | grep -v "no version information" | head
[ -f "$OUT/ps2gs_asmstubs.o" ] || { echo "asm stubs: failed"; exit 1; }
G=$DEPS/glslang/build-ps5
GL=""; for a in glslang/libglslang.a glslang/libMachineIndependent.a glslang/libGenericCodeGen.a glslang/libglslang-default-resource-limits.a glslang/OSDependent/Unix/libOSDependent.a SPIRV/libSPIRV.a; do [ -f "$G/$a" ] && GL="$GL $G/$a"; done
rm -f "$OUT/ps2gs-r.o" "$OUT/ps2gs.o"
# PS5SX2's assert handler only printfs: the bundle's own (ps2gs_stubs.cpp) writes to the GS log first
llvm-objcopy-18 --redefine-sym _Z14pxOnAssertFailPKciS0_S0_=_Z19pxOnAssertFailOrbisPKciS0_S0_ \
  "$C/obj-vk/shim/orbis-shims/stubs.o" "$OUT/orbis_stubs.o" || exit 1
# gsobjs.txt: the GS's objects, relative to the PS5SX2 checkout
ld.lld-18 -r -o "$OUT/ps2gs-r.o" $(grep -v orbis-shims/stubs.o "$HERE/gsobjs.txt" | sed "s|^|$W/|") "$OUT/orbis_stubs.o" \
  "$OUT/ps2gs_api.o" "$OUT/ps2gs_stubs.o" "$OUT/ps2gs_asmstubs.o" --start-group $GL --end-group 2>&1 | head -20
[ -f "$OUT/ps2gs-r.o" ] || { echo "ld -r failed"; exit 1; }
llvm-objcopy-18 --wildcard --keep-global-symbol='ps2gs_*' "$OUT/ps2gs-r.o" "$OUT/ps2gs.o" || exit 1
size "$OUT/ps2gs.o"
echo "globals defined:"; nm --defined-only -g "$OUT/ps2gs.o" | awk '{print "  " $3}'
nm -u "$OUT/ps2gs.o" | awk '{print $2}' | sort -u > "$OUT/undef.txt"
echo "undefined: $(wc -l < "$OUT/undef.txt") (resolved against the module by tools/mkgsplugin.py)"

# the live plugin: the same bundle as a PIE (its undefined symbols are resolved against one exact module build)
rm -f "$OUT/gsplugin.elf"
ld.lld-18 -pie -o "$OUT/gsplugin.elf" "$OUT/ps2gs.o" --unresolved-symbols=ignore-all -e 0 -z max-page-size=0x4000 \
  --hash-style=sysv --gc-sections --export-dynamic-symbol='ps2gs_*' -z norelro 2>&1 | head -20
[ -f "$OUT/gsplugin.elf" ] || { echo "plugin link failed"; exit 1; }
echo "plugin: $OUT/gsplugin.elf -> python3 tools/mkgsplugin.py $OUT/gsplugin.elf <module mod-pie.elf> tvgs-plugin.bin"
