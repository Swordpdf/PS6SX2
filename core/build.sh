#!/bin/bash
# Build the PS2 core payload (ps6core.elf): PS5SX2's emulator core as its own payload process beside the game, with
# the frame / pad / sound link to the in-game console (port 9131), the GS stream (port 9132) and the shelf.
# Run from WSL / Linux after PS5SX2 itself was built with patches/ps5sx2-6ca7271.patch applied (its coreorbis
# objects and objects.txt are linked in here).
#   PS5SX2=<PS5SX2 checkout>        default ~/ps2wt/ps6core
#   PS5SX2_DEPS=<PS5SX2's deps>     default ~/ps5sx2-build/deps (SDK in sdk285, glslang, ryml)
#   LLVM_CONFIG=<llvm-config>       default ~/lldbin/llvm-config-lld18
# Output: $PS5SX2/ps5/coreorbis/ps6core/ps6core.elf (+ ps6core-s.elf without debug info)
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
W=${PS5SX2:-$HOME/ps2wt/ps6core}
DEPS=${PS5SX2_DEPS:-$HOME/ps5sx2-build/deps}
SDK=$DEPS/sdk285
C=$W/ps5/coreorbis
OUT=$C/ps6core
export PS5_PAYLOAD_SDK=$SDK
export LLVM_CONFIG=${LLVM_CONFIG:-$HOME/lldbin/llvm-config-lld18}
[ -f "$C/objects.txt" ] || { echo "no $C/objects.txt: build PS5SX2 (with the patch) first"; exit 1; }
mkdir -p "$OUT/obj"
cp "$HERE"/core_main.cpp "$HERE"/core_stubs.cpp "$HERE"/core_shelf.inc "$HERE"/shelf_draw.h "$OUT/"
cd "$C"
INC="-I./include-orbis -I$W/ps5/third_party/zlib -I$W -I$W/pcsx2 -I$W/3rdparty/include -I$W/3rdparty/fmt/include -I$W/3rdparty/fast_float/include -I$W/3rdparty/rapidjson/include -I$W/3rdparty/simpleini/include -I$W/3rdparty/ccc/src -I$W/3rdparty/xbyak -I$W/3rdparty/zydis/include -I$W/3rdparty/zydis/dependencies/zycore/include -I$W/3rdparty/imgui/include -I$W/3rdparty/soundtouch/soundtouch -I$W/3rdparty/freesurround/include -I$DEPS/ryml/src -I$DEPS/ryml/ext/c4core.src -I$W/3rdparty/vulkan/include -I$W/ps5/frontend"

rm -f "$OUT/obj/core_main.o"
"$SDK/bin/prospero-clang++" -Wall -Wextra -g -O2 -std=c++20 -march=znver2 -msse4.1 -mavx2 -mno-vzeroupper -D_M_X86=1 -D__POSIX__=1 \
  -DXBYAK_NO_EXCEPTION -DOVERRIDE_HOST_PAGE_SIZE=0x4000 -DOVERRIDE_HOST_CACHE_LINE_SIZE=64 -fno-exceptions -fno-rtti \
  -ffunction-sections -fdata-sections -Wno-macro-redefined -Wno-unused-function -include common/Threading.h $INC \
  -DENABLE_VULKAN=1 -DORBIS_VULKAN=1 -DPS5SX2_ACHIEVEMENTS=1 -Wno-unused-parameter \
  -c "$OUT/core_main.cpp" -o "$OUT/obj/core_main.o" > "$OUT/core_main.log" 2>&1
grep -v "no version information" "$OUT/core_main.log" | grep -E "error|warning" | head -40
[ -f "$OUT/obj/core_main.o" ] || { echo "core_main.o: compile failed"; exit 1; }

rm -f "$OUT/obj/core_stubs.o"
"$SDK/bin/prospero-clang++" -Wall -Wextra -O2 -std=c++20 -march=znver2 -ffunction-sections -fdata-sections -fno-exceptions -fno-rtti \
  -c "$OUT/core_stubs.cpp" -o "$OUT/obj/core_stubs.o" 2>&1 | grep -v "no version information" | head -20
[ -f "$OUT/obj/core_stubs.o" ] || { echo "core_stubs.o: compile failed"; exit 1; }

# the shelf's game scan is PS5SX2's own (fe_games.cpp)
rm -f "$OUT/obj/fe_games.o"
"$SDK/bin/prospero-clang++" -Wall -Wextra -O2 -std=c++20 -march=znver2 -ffunction-sections -fdata-sections -fno-exceptions -fno-rtti \
  -I"$W/3rdparty/libchdr/include" -I"$W/ps5/third_party/lz4" -I"$W/ps5/third_party/zlib" \
  -c "$W/ps5/frontend/fe_games.cpp" -o "$OUT/obj/fe_games.o" > "$OUT/fe_games.log" 2>&1
grep -E "error" "$OUT/fe_games.log" | head -20
[ -f "$OUT/obj/fe_games.o" ] || { echo "fe_games.o: compile failed"; exit 1; }
echo "core_main.o + core_stubs.o + fe_games.o OK"

# PS5SX2's core objects, minus the app's own memory / directory shims and demo renderer
EXCL="orbis-shims/mmapshim.o orbis-shims/orbismem.o orbis-shims/demo_renderer.o orbis-shims/dirshim.o"
rm -f "$OUT/libps5sx2core.a"
while read -r o; do
  skip=0; for e in $EXCL; do case $o in *$e) skip=1;; esac; done
  [ $skip = 1 ] && continue
  echo "$o"
done < objects.txt > "$OUT/archive-objs.txt"
llvm-ar-18 rcs "$OUT/libps5sx2core.a" $(cat "$OUT/archive-objs.txt") || { echo "ar failed"; exit 1; }
echo "archive: $(wc -l < "$OUT/archive-objs.txt") objects"

STUBS=$(find "$SDK/target/lib" -maxdepth 1 -name '*.so' ! -name 'libScePosixForWebKit.so' ! -name 'libSceGLSlimVSH.so' | sort)
G=$DEPS/glslang/build-ps5
GL="$G/glslang/libglslang.a $G/glslang/libMachineIndependent.a $G/glslang/libGenericCodeGen.a $G/glslang/libglslang-default-resource-limits.a"
[ -f "$G/glslang/OSDependent/Unix/libOSDependent.a" ] && GL="$GL $G/glslang/OSDependent/Unix/libOSDependent.a"
rm -f "$OUT/ps6core.elf"
# --wrap: thread priorities / CPU sets, the message pump, sound, direct memory (payloads get none: shared memory
# stands in), abort (no system crash dump), GSUpdateConfig (the GS-stream mode has no GS device)
"$SDK/bin/prospero-clang++" -o "$OUT/ps6core.elf" "$OUT/obj/core_main.o" "$OUT/obj/core_stubs.o" "$OUT/obj/fe_games.o" \
  -Wl,--gc-sections -Wl,--wrap=pthread_create -Wl,--wrap=_ZN4Host23PumpMessagesOnCPUThreadEv -Wl,--wrap=sceAudioOutOpen \
  -Wl,--wrap=sceKernelGetDirectMemorySize -Wl,--wrap=sceKernelAvailableDirectMemorySize -Wl,--wrap=sceKernelAllocateDirectMemory \
  -Wl,--wrap=sceKernelMapDirectMemory -Wl,--wrap=sceKernelReleaseDirectMemory -Wl,--wrap=abort \
  -Wl,--wrap=_Z14GSUpdateConfigRKN11Pcsx2Config9GSOptionsE -Wl,--error-limit=0 \
  -Wl,--defsym=__orbis_text_start=__text_start -Wl,--defsym=__orbis_text_end=__text_end \
  -Wl,--start-group "$OUT/libps5sx2core.a" $GL -Wl,--end-group \
  -Wl,--as-needed $STUBS > "$OUT/link.log" 2>&1
echo "link exit $?"
grep "undefined symbol" "$OUT/link.log" | sed 's/.*undefined symbol: //' | sort | uniq -c | sort -rn | head -40
llvm-strip-18 --strip-debug -o "$OUT/ps6core-s.elf" "$OUT/ps6core.elf" && ls -la "$OUT/ps6core.elf" "$OUT/ps6core-s.elf" && sha256sum "$OUT/ps6core-s.elf"
