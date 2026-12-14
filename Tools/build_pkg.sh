#!/bin/bash
set -euo pipefail

export PATH="/usr/bin:/bin:/usr/sbin:/sbin"
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT_DIR/build}"
VERSION="${VERSION:-1.0.0}"
OUT_DIR="${OUT_DIR:-$BUILD_DIR/dist}"
OUT_PKG="$OUT_DIR/XeAV1-v${VERSION}-macOS.pkg"

AV1_BUNDLE="$BUILD_DIR/XeAV1.bundle"
LOADER_BIN="$BUILD_DIR/XeAV1Ldr"

[ -d "$AV1_BUNDLE" ] || { echo "error: $AV1_BUNDLE missing (run make bundle first)" >&2; exit 1; }
[ -f "$LOADER_BIN" ] || { echo "error: $LOADER_BIN missing (run make loader first)" >&2; exit 1; }

WORK_DIR="$(mktemp -d)"
trap 'rm -rf "$WORK_DIR"' EXIT

PKG_ROOT="$WORK_DIR/root"
PKG_SCRIPTS="$WORK_DIR/scripts"
PKG_RES="$WORK_DIR/resources"
STAGE_APP="$PKG_ROOT/Library/Application Support/XeAV1"

mkdir -p "$STAGE_APP/Tools" "$PKG_SCRIPTS" "$PKG_RES"

cp -R "$AV1_BUNDLE" "$STAGE_APP/XeAV1.bundle"
cp "$LOADER_BIN" "$STAGE_APP/XeAV1Ldr"
cp "$ROOT_DIR/Tools/install.sh" "$STAGE_APP/Tools/install.sh"
cp "$ROOT_DIR/Tools/mtl_dep.py" "$STAGE_APP/Tools/mtl_dep.py"
cp "$ROOT_DIR/README.md" "$STAGE_APP/README.md"
cp "$ROOT_DIR/LICENSE" "$STAGE_APP/LICENSE"
cp "$ROOT_DIR/LICENSE" "$PKG_RES/LICENSE"

cat > "$STAGE_APP/Tools/uninstall.command" <<'UCMD'
#!/bin/bash
set -euo pipefail
exec sudo "/Library/Application Support/XeAV1/Tools/install.sh" remove
UCMD

chmod -R a+rX "$PKG_ROOT"
chmod 755 "$STAGE_APP/XeAV1.bundle/Contents/MacOS/XeAV1" \
          "$STAGE_APP/XeAV1Ldr" \
          "$STAGE_APP/Tools/install.sh" \
          "$STAGE_APP/Tools/mtl_dep.py" \
          "$STAGE_APP/Tools/uninstall.command"

cp "$ROOT_DIR/Tools/pkg/preinstall" "$PKG_SCRIPTS/preinstall"
cp "$ROOT_DIR/Tools/pkg/postinstall" "$PKG_SCRIPTS/postinstall"
chmod 755 "$PKG_SCRIPTS/preinstall" "$PKG_SCRIPTS/postinstall"

sed "s/__VERSION__/${VERSION}/g" "$ROOT_DIR/Tools/pkg/Distribution.xml.in" > "$WORK_DIR/Distribution.xml"

mkdir -p "$OUT_DIR"

pkgbuild --analyze --root "$PKG_ROOT" "$WORK_DIR/components.plist" >/dev/null
python3 - "$WORK_DIR/components.plist" <<'PY'
import plistlib, sys
p = sys.argv[1]
with open(p, "rb") as f:
    comps = plistlib.load(f)
for c in comps:
    c["BundleIsRelocatable"] = False
with open(p, "wb") as f:
    plistlib.dump(comps, f)
PY

pkgbuild \
  --root "$PKG_ROOT" \
  --component-plist "$WORK_DIR/components.plist" \
  --scripts "$PKG_SCRIPTS" \
  --identifier "com.abyan.XeAV1.installer" \
  --version "$VERSION" \
  --install-location "/" \
  --ownership recommended \
  "$WORK_DIR/XeAV1-component.pkg"

productbuild \
  --distribution "$WORK_DIR/Distribution.xml" \
  --package-path "$WORK_DIR" \
  --resources "$PKG_RES" \
  "$OUT_PKG"

echo "Built installer package: $OUT_PKG"
