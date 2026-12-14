#!/bin/bash
set -euo pipefail

export PATH="/usr/bin:/bin:/usr/sbin:/sbin"
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"

GPU_DIR="/Library/GPUBundles"
MTL_BUNDLE="$GPU_DIR/AppleIntelTGLGraphicsMTLDriver.bundle"
MTL_MACOS="$MTL_BUNDLE/Contents/MacOS"
AV1_BUNDLE_DST="$GPU_DIR/XeAV1.bundle"
LOADER_DST="$MTL_MACOS/XeAV1Ldr"
BACKUP_DIR="/Library/XeAV1-backup"
DISABLE_FLAG="$GPU_DIR/XeAV1.disabled"

resolve_payload() {
  local name="$1"
  if [ -e "$ROOT_DIR/$name" ]; then
    echo "$ROOT_DIR/$name"
  elif [ -e "$ROOT_DIR/build/$name" ]; then
    echo "$ROOT_DIR/build/$name"
  else
    echo ""
  fi
}

require_root() {
  if [ "$(id -u)" -ne 0 ]; then
    echo "error: run with sudo" >&2
    exit 1
  fi
}

resolve_sign_identity() {
  if [ -n "${SIGN_IDENTITY:-}" ]; then
    echo "$SIGN_IDENTITY"
    return
  fi
  local found="" console_user="" kc=""
  console_user="$(stat -f '%Su' /dev/console 2>/dev/null || true)"
  for kc in "/Library/Keychains/System.keychain" \
            ${console_user:+"/Users/$console_user/Library/Keychains/login.keychain-db"}; do
    [ -f "$kc" ] || continue
    found="$(security find-identity -v -p codesigning "$kc" 2>/dev/null \
      | sed -n 's/.*"\([^"]*\)".*/\1/p' \
      | grep -iE 'VP9|XeAV1|WhateverXe|Software Signing' \
      | head -n 1 || true)"
    [ -n "$found" ] && break
  done
  echo "${found:--}"
}

sign_item() {
  local target="$1"
  local id="${RESOLVED_SIGN_ID:-${SIGN_IDENTITY:--}}"
  codesign -f -s "$id" "$target"
}

cmd_status() {
  local host=""
  for f in AppleIntelTGLGraphicsMTLDriver CS; do
    if [ -f "$MTL_MACOS/$f" ] && otool -L "$MTL_MACOS/$f" 2>/dev/null | grep -q "@loader_path/XeAV1Ldr"; then
      host="${host:+$host }$f"
    fi
  done
  if [ -n "$host" ]; then
    echo "mtl_hook: XeAV1Ldr load command present in: $host"
  else
    echo "mtl_hook: stock / no XeAV1Ldr load command"
  fi
  echo "loader: $([ -f "$LOADER_DST" ] && echo installed || echo missing) ($LOADER_DST)"
  echo "bundle: $([ -d "$AV1_BUNDLE_DST" ] && echo installed || echo missing) ($AV1_BUNDLE_DST)"
  echo "disable_flag: $([ -e "$DISABLE_FLAG" ] && echo PRESENT || echo absent)"
  echo "boot_args_off: $(sysctl -n kern.bootargs 2>/dev/null | tr ' ' '\n' | grep -cx -- -xeav1off || true)"
}

cmd_install() {
  require_root
  RESOLVED_SIGN_ID="$(resolve_sign_identity)"
  echo "signing: $RESOLVED_SIGN_ID"
  local av1_bundle loader_bin dep_script strong_flag=""
  av1_bundle="$(resolve_payload XeAV1.bundle)"
  loader_bin="$(resolve_payload XeAV1Ldr)"
  dep_script="$SCRIPT_DIR/mtl_dep.py"

  [ -d "$av1_bundle" ] || { echo "error: XeAV1.bundle not found (run make bundle first)" >&2; exit 1; }
  [ -f "$loader_bin" ] || { echo "error: XeAV1Ldr not found (run make loader first)" >&2; exit 1; }
  [ -d "$MTL_MACOS" ] || { echo "error: $MTL_MACOS not found" >&2; exit 1; }
  if [ "${XEAV1_STRONG_LOAD:-0}" = "1" ]; then
    strong_flag="--strong"
  fi

  mkdir -p "$BACKUP_DIR"
  for f in AppleIntelTGLGraphicsMTLDriver CS; do
    if [ -f "$MTL_MACOS/$f" ] && [ ! -f "$BACKUP_DIR/$f" ]; then
      cp -p "$MTL_MACOS/$f" "$BACKUP_DIR/$f"
    fi
  done

  local tmp target_name=""
  tmp="$(mktemp -d)"
  trap 'rm -rf "$tmp"' EXIT

  for f in AppleIntelTGLGraphicsMTLDriver CS; do
    if [ -f "$BACKUP_DIR/$f" ] && python3 -I "$dep_script" $strong_flag "$BACKUP_DIR/$f" "$tmp/$f" 2>/dev/null; then
      target_name="$f"
      break
    fi
  done
  [ -n "$target_name" ] || { echo "error: no Mach-O header pad in AppleIntelTGLGraphicsMTLDriver or CS" >&2; exit 1; }

  rm -rf "$AV1_BUNDLE_DST.new"
  cp -R "$av1_bundle" "$AV1_BUNDLE_DST.new"
  chmod -R a+rX "$AV1_BUNDLE_DST.new"
  chmod 755 "$AV1_BUNDLE_DST.new/Contents/MacOS/XeAV1"
  sign_item "$AV1_BUNDLE_DST.new/Contents/MacOS/XeAV1"
  sign_item "$AV1_BUNDLE_DST.new"
  rm -rf "$AV1_BUNDLE_DST"
  mv "$AV1_BUNDLE_DST.new" "$AV1_BUNDLE_DST"

  cp "$loader_bin" "$LOADER_DST.new"
  chmod 755 "$LOADER_DST.new"
  sign_item "$LOADER_DST.new"
  mv -f "$LOADER_DST.new" "$LOADER_DST"

  cp "$tmp/$target_name" "$MTL_MACOS/$target_name.new"
  chmod 755 "$MTL_MACOS/$target_name.new"
  sign_item "$MTL_MACOS/$target_name.new"
  mv -f "$MTL_MACOS/$target_name.new" "$MTL_MACOS/$target_name"
  sign_item "$MTL_BUNDLE"

  rm -f "$DISABLE_FLAG"
  cmd_status
  echo "Installed XeAV1 userspace bundle & Metal auto-loader (host=$target_name). Relaunch video apps to activate."
}

cmd_remove() {
  require_root
  RESOLVED_SIGN_ID="$(resolve_sign_identity)"
  rm -f "$LOADER_DST" "$DISABLE_FLAG"
  rm -rf "$AV1_BUNDLE_DST"
  for f in AppleIntelTGLGraphicsMTLDriver CS; do
    if [ -f "$BACKUP_DIR/$f" ]; then
      cp -p "$BACKUP_DIR/$f" "$MTL_MACOS/$f.new"
      chmod 755 "$MTL_MACOS/$f.new"
      sign_item "$MTL_MACOS/$f.new"
      mv -f "$MTL_MACOS/$f.new" "$MTL_MACOS/$f"
    fi
  done
  sign_item "$MTL_BUNDLE"
  cmd_status
  echo "Removed XeAV1 userspace bundle & Metal auto-loader."
}

case "${1:-status}" in
  status) cmd_status ;;
  install) cmd_install ;;
  remove) cmd_remove ;;
  *) echo "usage: $0 {status|install|remove}" >&2; exit 1 ;;
esac
