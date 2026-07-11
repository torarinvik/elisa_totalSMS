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

OBJ="$REPO/build/$SRC.o"
mkdir -p "$REPO/build"
echo "compiling src/$SRC.elisa -> build/$SRC.o"
"$ELC" -emit obj -O0 -o "$OBJ" "$REPO/src/$SRC.elisa" 2>&1 | grep -v "duplicate libraries" || true

cd "$REF"
sh zig_output/port_module.sh "$MODULE" "$OBJ" "${2:-600}"
