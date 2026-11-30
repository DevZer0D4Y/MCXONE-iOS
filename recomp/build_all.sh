#!/bin/sh
# Recompile the game executable and the Microsoft runtime DLLs it depends on.
set -e
cd "$(dirname "$0")"
OUT=../generated/xr
MOUNT=${MOUNT:-../../Mount}
mkdir -p "$OUT"
PY=${PYTHON:-}
if [ -z "$PY" ]; then for c in python python3; do if $c -c "import capstone" 2>/dev/null; then PY=$c; break; fi; done; fi
rm -f "$OUT"/*.failed
run() {
  if "$PY" xrecomp.py "$1" "$OUT/$2" "$2" $XR_GEN_FLAGS > "$OUT/$2.log" 2>&1; then tail -1 "$OUT/$2.log" | sed "s/^/$2: /"
  else echo "$2: FAILED"; tail -20 "$OUT/$2.log"; touch "$OUT/$2.failed"; fi
}
run "$MOUNT/Minecraft.Client.exe" mc &
run sysdlls/ucrtbase.dll ucrt &
run sysdlls/msvcp140.dll msvcp &
run sysdlls/vcruntime140.dll vcrt &
run sysdlls/vcruntime140_1.dll vcrt1 &
run sysdlls/concrt140.dll concrt &
run sysdlls/vccorlib140.dll corlib &
run "$MOUNT/mssdurango.dll" mss &
run "$MOUNT/Miles/binkadurango.asi" binka &
wait
if ls "$OUT"/*.failed > /dev/null 2>&1; then echo "recompilation failed"; exit 1; fi
