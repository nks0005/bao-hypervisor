#!/usr/bin/env bash
# Build + run bao qemu-test on qemu-aarch64-virt.
#
# Usage:
#   ./configs/run/run.sh              # build (BOOT_TRACE=y) + run
#   ./configs/run/run.sh --no-trace   # build without boot.S stage logs
#   ./configs/run/run.sh --run-only   # skip build, just qemu
#   ./configs/run/run.sh --build-only # build only
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT"

PLATFORM=qemu-aarch64-virt
CONFIG=qemu-test
BOOT_TRACE=y
DO_BUILD=1
DO_RUN=1

CLANG_BIN="${CLANG_BIN:-$HOME/toolchains/llvm-18/usr/lib/llvm-18/bin/clang}"
QEMU_BIN="${QEMU_BIN:-$(command -v qemu-system-aarch64 || true)}"
if [[ -z "$QEMU_BIN" ]]; then
  QEMU_BIN="$HOME/Documents/GitHub/farm/arm/hypervisor/test/deps/usr/bin/qemu-system-aarch64"
fi

for arg in "$@"; do
  case "$arg" in
    --no-trace)  BOOT_TRACE=n ;;
    --run-only)  DO_BUILD=0 ;;
    --build-only) DO_RUN=0 ;;
    -h|--help)
      sed -n '2,10p' "$0"
      exit 0
      ;;
    *)
      echo "unknown arg: $arg (try --help)" >&2
      exit 1
      ;;
  esac
done

BAO_BIN="$ROOT/bin/$PLATFORM/$CONFIG/bao.bin"

if [[ "$DO_BUILD" -eq 1 ]]; then
  [[ -x "$CLANG_BIN" ]] || { echo "clang not found: $CLANG_BIN" >&2; exit 1; }
  echo "==> guest"
  make -C "$ROOT/configs/qemu-test/guest"
  echo "==> bao  PLATFORM=$PLATFORM CONFIG=$CONFIG BOOT_TRACE=$BOOT_TRACE"
  # BOOT_TRACE is a cppflag — clean so a flag flip actually rebuilds boot.S
  make PLATFORM="$PLATFORM" CONFIG="$CONFIG" clean >/dev/null
  make PLATFORM="$PLATFORM" CONFIG="$CONFIG" BOOT_TRACE="$BOOT_TRACE" \
       CROSS_COMPILE="$CLANG_BIN"
fi

[[ -f "$BAO_BIN" ]] || { echo "missing $BAO_BIN — build first" >&2; exit 1; }

if [[ "$DO_RUN" -eq 1 ]]; then
  [[ -x "$QEMU_BIN" ]] || { echo "qemu-system-aarch64 not found" >&2; exit 1; }
  echo "==> qemu  ($QEMU_BIN)"
  echo "    quit: Ctrl-C"

  # -nographic muxes the monitor onto stdio, so Ctrl-C is eaten by the guest.
  # -display none -serial stdio: serial out only, Ctrl-C delivers SIGINT to QEMU.
  trap 'stty sane 2>/dev/null || true' EXIT
  exec "$QEMU_BIN" \
    -M virt,virtualization=on,gic-version=3 \
    -cpu cortex-a53 \
    -smp 4 \
    -m 256M \
    -display none \
    -serial stdio \
    -kernel "$BAO_BIN"
fi
