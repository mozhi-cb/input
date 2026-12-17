#!/usr/bin/env bash
# package_release.sh — assemble the MZX-only release assets into dist/.
#
# Inputs (must already exist, produced and tested by tests/run_tests.sh):
#   build/Input.mzx   fresh, verified container
#   mozhi.toml        manifest (entry = dist/Input.mzx)
#
# Outputs in dist/:
#   Input.mzx              the artifact (copied from build/)
#   Input.mzx.sha256       sidecar: "<sha256>  Input.mzx"
#   Input.mz.pkg.zip       install archive: Input/mozhi.toml +
#                          Input/dist/Input.mzx only (no source)
#   checksums-sha256.txt   hashes of Input.mzx and Input.mz.pkg.zip
#   release-manifest.json  name/version/platform/exports + hashes
#
# Usage: bash scripts/package_release.sh
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
cd "$REPO"

[ -f build/Input.mzx ] || { echo "package_release: build/Input.mzx missing (run: mz pkg build --format mzx .)" >&2; exit 1; }

# 1. canonical artifact
mkdir -p dist
cp build/Input.mzx dist/Input.mzx

# 2. sidecar checksum (mz_shell convention)
( cd dist && sha256sum Input.mzx > Input.mzx.sha256 )

# 3. install archive: manifest + container at its entry path only
python3 - <<'PY'
import os, zipfile
os.chdir(".")
with zipfile.ZipFile("dist/Input.mz.pkg.zip", "w", zipfile.ZIP_DEFLATED) as z:
    z.write("mozhi.toml", "Input/mozhi.toml")
    z.write("dist/Input.mzx", "Input/dist/Input.mzx")
print("wrote dist/Input.mz.pkg.zip")
PY

# 4. combined checksums
( cd dist && sha256sum Input.mzx Input.mz.pkg.zip > checksums-sha256.txt )

# 5. release manifest
python3 - <<'PY'
import hashlib, json, struct
data = open("dist/Input.mzx", "rb").read()
meta_off = struct.unpack_from("<Q", data, 44)[0]
meta_size = struct.unpack_from("<I", data, 52)[0]
meta = json.loads(data[meta_off:meta_off + meta_size].decode())
plat = data[12:36].split(b"\0")[0].decode()
out = {
    "name": meta["name"],
    "version": meta["version"],
    "module": meta["module"],
    "format": "MZXL/1",
    "abi": 1,
    "platform": plat,
    "exports": meta["exports"],
    "assets": {
        "Input.mzx": hashlib.sha256(data).hexdigest(),
        "Input.mz.pkg.zip": hashlib.sha256(open("dist/Input.mz.pkg.zip", "rb").read()).hexdigest(),
    },
}
with open("dist/release-manifest.json", "w") as f:
    json.dump(out, f, indent=2)
    f.write("\n")
print("wrote dist/release-manifest.json:", out["name"], out["version"], out["platform"])
PY

echo "package_release OK:"
ls -la dist/
