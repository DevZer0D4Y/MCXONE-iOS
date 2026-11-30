#!/bin/sh
# Build the iOS app (arm64) on macOS: recompile -> Metal shaders -> compile -> .app -> unsigned .ipa
#   MOUNT=<game Mount folder with Minecraft.Client.exe, mssdurango.dll, Miles/>  (default ../../Mount)
#   SKIP_GEN=1 reuses ../generated/xr
set -e
cd "$(dirname "$0")"
MOUNT=${MOUNT:-../../Mount}
OUT=../build-xr/ios
GEN=../generated/xr
JOBS=${JOBS:-$(sysctl -n hw.ncpu)}
SDK=$(xcrun --sdk iphoneos --show-sdk-path)
CLANG=$(xcrun --sdk iphoneos -f clang)
CCACHE=$(command -v ccache || true)   # content-hashed cache: regenerated-but-identical sources are not recompiled
CC="$CCACHE $CLANG -arch arm64 -isysroot $SDK -mios-version-min=16.4"
mkdir -p "$OUT/obj" "$OUT/msl"
for f in "$MOUNT/Minecraft.Client.exe" "$MOUNT/mssdurango.dll" "$MOUNT/Miles/binkadurango.asi"          sysdlls/ucrtbase.dll sysdlls/msvcp140.dll sysdlls/vcruntime140.dll sysdlls/vcruntime140_1.dll          sysdlls/concrt140.dll sysdlls/vccorlib140.dll; do
  [ -f "$f" ] || { echo "missing $f (see README.md)"; exit 1; }
done

# 1. recompile the x86-64 binaries to C
if [ -z "$SKIP_GEN" ]; then MOUNT="$MOUNT" sh ./build_all.sh; fi

# 2. shaders: DXBC embedded in the executable -> MSL -> shaders.metallib
python3 shader/build_msl.py "$MOUNT/Minecraft.Client.exe" "$OUT/msl"
for f in "$OUT"/msl/*.metal; do
  xcrun -sdk iphoneos metal -std=ios-metal2.4 -mios-version-min=16.4 -c "$f" -o "${f%.metal}.air"
done
xcrun -sdk iphoneos metallib "$OUT"/msl/*.air -o "$OUT/shaders.metallib"

# 3. compile (ccache skips unchanged translation units)
CF="-O2 -w -ffreestanding -Iruntime"
# (BSD xargs limits -I replacement length, so the per-file command lives in a helper script)
cat > "$OUT/cc1.sh" <<EOS
#!/bin/sh
f="\$1"
$CC -c $CF -I"\$(dirname "\$f")" "\$f" -o "$OUT/obj/\$(basename "\$f" .c).o" || echo "FAILED \$f"
EOS
find $GEN -name '*.c' | xargs -n 1 -P "$JOBS" sh "$OUT/cc1.sh" | tee "$OUT/compile.log"
if grep -q FAILED "$OUT/compile.log"; then echo "generated code failed to compile"; exit 1; fi
for f in $(find $GEN -name '*.c'); do
  [ -f "$OUT/obj/$(basename "$f" .c).o" ] || { echo "missing object for $f"; exit 1; }
done
RT="runtime/xr_rt.c runtime/hle_kernel.c runtime/hle_registry.c runtime/hle_winrt.c runtime/hle_eh.c runtime/hle_threadpool.c
    runtime/hle_winrt_obj.c runtime/hle_winrt_classes.c runtime/hle_winrt_input.c runtime/hle_winrt_async.c runtime/hle_winrt_storage.c
    runtime/winrt_meta.c runtime/hle_d3d.c runtime/hle_d3d_device.c runtime/hle_d3d_context.c runtime/d3d_meta.c runtime/hle_xg.c
    runtime/hle_xcompress.c runtime/lzx.c runtime/hle_miles.c runtime/hle_msvcr.c runtime/hle_xaudio.c runtime/audio_out.c
    runtime/gfx_format.c runtime/dxbc_refl.c runtime/os_posix.c"
OBJC="runtime/gfx_metal.m runtime/input_ios.m ios/TouchControls.m ios/main.m"
for f in $RT; do $CC -c -O2 -g -Wall -Wno-unused-function -Iruntime "$f" -o "$OUT/obj/rt_$(basename "$f" .c).o"; done
for f in $OBJC; do $CC -c -O2 -g -fobjc-arc -Wall -Wno-unused-function -Iruntime "$f" -o "$OUT/obj/rt_$(basename "$f" .m).o"; done

# 4. link
APP="$OUT/Payload/MCXONE.app"
rm -rf "$OUT/Payload"
mkdir -p "$APP/sysdlls"
$CC -o "$APP/MCXONE" "$OUT"/obj/*.o -framework UIKit -framework Foundation -framework Metal -framework QuartzCore \
    -framework AudioToolbox -framework AVFoundation -framework GameController -framework CoreGraphics -Wl,-dead_strip

# 5. bundle + ad-hoc signature (re-sign with your own certificate before installing)
cp ios/Info.plist "$APP/Info.plist"
# Optional icon: place your own catalog in ios/Assets.xcassets (not versioned).
if [ -d ios/Assets.xcassets ]; then
  xcrun actool ios/Assets.xcassets --compile "$APP" --platform iphoneos       --minimum-deployment-target 16.4 --target-device iphone --target-device ipad       --app-icon AppIcon --output-partial-info-plist "$OUT/icon-info.plist"
  python3 ios/merge_icon_plist.py "$APP/Info.plist" "$OUT/icon-info.plist"
fi
cp "$OUT/shaders.metallib" "$APP/"
cp sysdlls/*.dll "$APP/sysdlls/"
codesign -f -s - --entitlements ios/entitlements.plist "$APP"
(cd "$OUT" && rm -f MCXONE.ipa && zip -qr MCXONE.ipa Payload)
echo "built $OUT/MCXONE.ipa"
