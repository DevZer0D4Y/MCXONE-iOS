#!/bin/sh
# Build the recompiled game for the Windows development host (x64).
set -e
cd "$(dirname "$0")"
GEN=../generated/xr
OUT=../build-xr/host
mkdir -p "$OUT/obj"; rm -f "$OUT/mcxr.exe"
CF="-O2 -w -ffreestanding -fasynchronous-unwind-tables -Iruntime"
JOBS=${JOBS:-12}
# generated code (only rebuilt when the .c is newer than the .o)
find $GEN -name '*.c' | while read f; do
  o="$OUT/obj/$(basename "$f" .c).o"
  if [ ! -f "$o" ] || [ "$f" -nt "$o" ] || [ runtime/xr.h -nt "$o" ]; then echo "$f"; fi
done | xargs -r -P $JOBS -I{} sh -c 'clang -c '"$CF"' -I$(dirname {}) {} -o '"$OUT"'/obj/$(basename {} .c).o || echo "FAILED {}"'
RT="runtime/xr_rt.c runtime/hle_kernel.c runtime/hle_registry.c runtime/hle_winrt.c runtime/hle_eh.c runtime/hle_threadpool.c runtime/hle_winrt_obj.c runtime/hle_winrt_classes.c runtime/hle_winrt_input.c runtime/hle_winrt_async.c runtime/hle_winrt_storage.c runtime/input_win.c runtime/winrt_meta.c runtime/hle_d3d.c runtime/hle_d3d_device.c runtime/hle_d3d_context.c runtime/d3d_meta.c runtime/hle_xg.c runtime/hle_xcompress.c runtime/lzx.c runtime/hle_miles.c runtime/hle_msvcr.c runtime/hle_xaudio.c runtime/audio_out.c runtime/gfx_format.c ${GFX:-runtime/gfx_d3d11.c} runtime/os_win.c runtime/main_host.c"
for f in $RT; do clang -c -O1 -g -D_CRT_SECURE_NO_WARNINGS -Wall -Wno-unused-function -Iruntime "$f" -o "$OUT/obj/rt_$(basename "$f" .c).o"; done
clang -fuse-ld=lld -g "$OUT"/obj/*.o -o "$OUT/mcxr.exe" -Wl,/STACK:67108864 -ld3d11 -ldxgi -ldxguid -luser32 -lwinmm "/c/Program Files/LLVM/lib/clang/22/lib/windows/clang_rt.builtins-x86_64.lib"
echo built "$OUT/mcxr.exe"
