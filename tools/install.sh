#!/bin/bash
set -euo pipefail

EXT=/Library/Extensions
GPU=/Library/GPUBundles
KEXTS=(NVRMOpen.kext NVGeForce.kext)
BUNDLE=NVMTLDriver.bundle
ROOT=$(cd "$(dirname "$0")/.." && pwd)

die() { echo "error: $*" >&2; exit 1; }
AUXKC=/Library/KernelCollections/AuxiliaryKernelExtensions.kc
create_aux() {
  kmutil create -z -n aux -a x86_64 -V release --allow-missing-kdk \
    -B /System/Library/KernelCollections/BootKernelExtensions.kc \
    -S /System/Library/KernelCollections/SystemKernelExtensions.kc \
    -A "$AUXKC" -r "$EXT" -r /Library/Apple/System/Library/Extensions
}
has_kexts() {
  local out; out=$(kmutil inspect -B "$AUXKC" 2>/dev/null)
  grep -q com.lzhoang2801.NVRMOpen <<<"$out" && grep -q com.lzhoang2801.NVGeForce <<<"$out"
}
load_kexts() {
  if create_aux && has_kexts; then return 0; fi
  echo "kmutil create -z failed; loading kexts (approve in System Settings -> Privacy & Security if prompted)..."
  kmutil load -p "$EXT/NVRMOpen.kext" -p "$EXT/NVGeForce.kext" ||
    die "kmutil load failed. Approve the extensions in System Settings -> Privacy & Security, then reboot"
}
[ "$(id -u)" -eq 0 ] || die "run with sudo"
[ "$(uname -s)" = Darwin ] || die "macOS only"

cmd=${1:-}
case "$cmd" in
install)
  DIST=$(cd "${2:-$ROOT/build/Release/dist}" 2>/dev/null && pwd) || die "dist directory not found; run tools/build_no_xcode.sh first"
  for k in "${KEXTS[@]}" "$BUNDLE"; do [ -d "$DIST/$k" ] || die "$DIST/$k is missing"; done
  for k in "${KEXTS[@]}" "$BUNDLE"; do codesign --verify --deep --strict "$DIST/$k" 2>/dev/null || die "$k failed signature verification"; done

  other=$( { ls -d "$EXT"/NVRM*.kext "$EXT"/NVAccel*.kext "$EXT"/NVRMFB*.kext "$EXT"/NVRMAGDC*.kext "$EXT"/NM*.kext \
                   "$GPU"/nvmtl* 2>/dev/null || true; } | grep -v -E "/(NVRMOpen|NVGeForce)\.kext$" || true )
  if [ -n "$other" ] && [ "${FORCE:-0}" != 1 ]; then
    echo "Another NVIDIA/NullMoth driver appears to be installed:" >&2
    echo "$other" >&2
    die "remove it with its own uninstall.sh first (or re-run with FORCE=1 if you know it is safe)"
  fi

  if [ "${ASSUME_YES:-0}" != 1 ]; then
    echo "This will install NVRMOpen.kext, NVGeForce.kext and NVMTLDriver.bundle from:"
    echo "  $DIST"
    echo "A bad kernel driver can stop macOS from booting. Make sure you can boot with -nvrmoff."
    read -r -p "Continue? [y/N] " a; [ "$a" = y ] || [ "$a" = Y ] || die "aborted"
  fi

  BK=/Library/NVDriver-backup-$(date +%Y%m%d-%H%M%S)
  mkdir -p "$BK"
  for k in "${KEXTS[@]}"; do [ -d "$EXT/$k" ] && ditto "$EXT/$k" "$BK/$k"; done
  [ -d "$GPU/$BUNDLE" ] && ditto "$GPU/$BUNDLE" "$BK/$BUNDLE"
  echo "backup of any previous install: $BK"

  rm -rf "$EXT/NVRMOpen.kext" "$EXT/NVGeForce.kext" "$GPU/$BUNDLE"
  mkdir -p "$GPU"
  ditto "$DIST/NVRMOpen.kext"  "$EXT/NVRMOpen.kext"
  ditto "$DIST/NVGeForce.kext" "$EXT/NVGeForce.kext"
  ditto "$DIST/$BUNDLE"        "$GPU/$BUNDLE"
  chown -R root:wheel "$EXT/NVRMOpen.kext" "$EXT/NVGeForce.kext" "$GPU/$BUNDLE"
  chmod -R 755        "$EXT/NVRMOpen.kext" "$EXT/NVGeForce.kext" "$GPU/$BUNDLE"
  xattr -cr           "$EXT/NVRMOpen.kext" "$EXT/NVGeForce.kext" "$GPU/$BUNDLE"

  load_kexts
  echo "installed. Reboot to finish."
  ;;

uninstall)
  rm -rf "$EXT/NVRMOpen.kext" "$EXT/NVGeForce.kext" "$GPU/$BUNDLE" "$GPU/NVVADriver.bundle"
  create_aux || die "could not rebuild the auxiliary kernel collection (SIP filesystem protection on?); boot with -nvrmoff to keep the driver from loading"
  echo "removed. Reboot to finish."
  ;;

restore)
  BK=${2:-}; [ -d "$BK" ] || die "usage: install.sh restore <backup-dir>"
  rm -rf "$EXT/NVRMOpen.kext" "$EXT/NVGeForce.kext" "$GPU/$BUNDLE"
  for k in "${KEXTS[@]}"; do [ -d "$BK/$k" ] && ditto "$BK/$k" "$EXT/$k"; done
  [ -d "$BK/$BUNDLE" ] && { mkdir -p "$GPU"; ditto "$BK/$BUNDLE" "$GPU/$BUNDLE"; }
  chown -R root:wheel "$EXT"/NVRMOpen.kext "$EXT"/NVGeForce.kext "$GPU/$BUNDLE" 2>/dev/null || true
  if [ -d "$EXT/NVRMOpen.kext" ]; then load_kexts; else create_aux || die "could not rebuild the auxiliary kernel collection"; fi
  echo "restored from $BK. Reboot to finish."
  ;;

*)
  echo "usage: sudo $0 install [dist-dir] | uninstall | restore <backup-dir>" >&2
  exit 2
  ;;
esac
