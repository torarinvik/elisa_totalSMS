#!/bin/sh
# Build the Elisa module(s) in src/ and verify each against the TotalSMS reference
# via the incremental porting harness.
#
#   ./verify.sh [module]     # default: scheduler
#
# Layout:
#   src/                 tracked Elisa reimplementation (this repo)
#   TotalSMS/            gitignored reference C/Zig + verification harness
#
# Requires the Elisa compiler. Override with ELC=/path/to/elisacore.
set -e
REPO=$(cd "$(dirname "$0")" && pwd)
SRC=${1:-scheduler}
ELC=${ELC:-/tmp/elc}
REF="$REPO/TotalSMS"

# src/<name>.elisa -> harness module name (differ where the Elisa file drops the
# sms_ prefix). Extend as modules are added.
case "$SRC" in
  joypad) MODULE=sms_joypad ;;
  z80)    MODULE=sms_z80 ;;
  vdp)    MODULE=sms_vdp ;;
  bus)    MODULE=sms_bus ;;
  savestate)     MODULE=sms_savestate ;;
  rom_database)  MODULE=sms_rom_database ;;
  *)      MODULE=$SRC ;;
esac

[ -x "$ELC" ] || { echo "Elisa compiler not found at $ELC; set ELC=..."; exit 2; }
[ -d "$REF" ] || { echo "reference tree $REF missing (gitignored); nothing to verify against"; exit 2; }

mkdir -p "$REPO/build"

# ./verify.sh all — build ALL 9 modules, localize internal symbols (Elisa emits
# non-exported defs as globals, which collide across objects), link the pure-Elisa
# core against parity.c, and diff vs the C reference on every ROM.
if [ "$SRC" = all ]; then
  FRAMES=${2:-600}
  mkdir -p "$REPO/build/loc"
  for m in sms bus z80 vdp joypad rom_database savestate scheduler sn76489; do
    echo "building target $m"
    "$ELC" build "$m" --project "$REPO" 2>/dev/null || \
      { echo "build failed: $m"; exit 1; }
    grep '^export fn' "$REPO/src/$m.elisa" | sed -E 's/export fn ([A-Za-z0-9_]+).*/_\1/' \
      > "$REPO/build/loc/$m.exp"
    ld -r "$REPO/build/$m.o" -o "$REPO/build/loc/$m.o" \
      -exported_symbols_list "$REPO/build/loc/$m.exp"
  done
  cd "$REF"
  D=$(mktemp -d); trap 'rm -rf "$D"' EXIT
  cc -O2 -Isrc/sn76489 -c src/sn76489/blargg/blip_wrap.c -o "$D/blip_wrap.o"
  cc -O2 -Isrc/sn76489 -c src/sn76489/blargg/blip_buf.c  -o "$D/blip_buf.o"
  printf 'void arena_free(void* a) { (void)a; }\n' > "$D/arena_stub.c"
  cc -O2 -c "$D/arena_stub.c" -o "$D/arena_stub.o"
  cc -O1 -std=c99 -Izig_src_patched/core zig_output/parity.c \
     "$REPO"/build/loc/*.o "$D/blip_wrap.o" "$D/blip_buf.o" "$D/arena_stub.o" -o "$D/parity_all" \
     2>&1 | grep -v "was built for newer" || true
  [ -x zig_output/parity_c ] || sh zig_output/verify_parity.sh "$FRAMES" >/dev/null 2>&1 || true
  st=0
  for rom in roms/*.sms; do
    ./zig_output/parity_c "$rom" "$FRAMES" > "$D/ref.out"
    "$D/parity_all"       "$rom" "$FRAMES" > "$D/port.out"
    if diff -q "$D/ref.out" "$D/port.out" >/dev/null; then
      printf 'PASS  %-28s [ALL 9 modules Elisa]\n' "$(basename "$rom")"
    else
      printf 'FAIL  %-28s\n' "$(basename "$rom")"
      diff "$D/ref.out" "$D/port.out" | head -6; st=1
    fi
  done
  exit $st
fi

OBJ="$REPO/build/$SRC.o"
echo "building target $SRC -> build/$SRC.o"
"$ELC" build "$SRC" --project "$REPO" 2>&1 | grep -v "duplicate libraries" || true

cd "$REF"
sh zig_output/port_module.sh "$MODULE" "$OBJ" "${2:-600}"
