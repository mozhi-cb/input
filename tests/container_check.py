#!/usr/bin/env python3
"""container_check.py — structural verification of the MZXL container.

Usage: container_check.py <Input.mzx> <mozhi.toml>

Checks (without executing any module code):
  * MZXL magic, format version 1, header size 160
  * container checksum  (SHA-256 over [0,104) ++ [136,total))
  * payload checksum    (SHA-256 over the payload)
  * payload is an ELF shared object (ET_DYN)
  * metadata identity matches [package] name/version and [mzx] module
  * declared exports match [mzx.exports] exactly (names + arities)
Exit0 = all checks passed.
"""
import hashlib
import json
import struct
import sys


def parse_manifest(path):
    """Minimal TOML reader for the keys this package uses."""
    out = {}
    section = None
    for raw in open(path, encoding="utf-8"):
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        if line.startswith("[") and line.endswith("]"):
            section = line[1:-1].strip()
            out.setdefault(section, {})
            continue
        if "=" not in line or section is None:
            continue
        k, v = (x.strip() for x in line.split("=", 1))
        if v.startswith('"') and v.endswith('"'):
            v = v[1:-1]
        out[section][k] = v
    return out


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    mzx_path, manifest_path = sys.argv[1], sys.argv[2]
    data = open(mzx_path, "rb").read()
    man = parse_manifest(manifest_path)
    failures = []

    def check(cond, msg):
        if not cond:
            failures.append(msg)

    check(len(data) >= 160, "file too small")
    if len(data) < 160:
        print("\n".join("FAIL: " + f for f in failures))
        return 1

    check(data[0:4] == b"MZXL", "bad magic %r" % data[0:4])
    fmt, abi = struct.unpack_from("<HH", data, 4)
    hdr_size = struct.unpack_from("<I", data, 8)[0]
    check(fmt == 1, "format version %d != 1" % fmt)
    check(hdr_size == 160, "header size %d != 160" % hdr_size)
    total = struct.unpack_from("<Q", data, 36)[0]
    check(total == len(data), "total size %d != file size %d" % (total, len(data)))
    meta_off = struct.unpack_from("<Q", data, 44)[0]
    meta_size = struct.unpack_from("<I", data, 52)[0]
    payload_off = struct.unpack_from("<Q", data, 56)[0]
    payload_size = struct.unpack_from("<Q", data, 64)[0]
    payload_sha = data[72:104]
    container_sha = data[104:136]
    reserved = data[136:160]
    check(reserved == b"\x00" * 24, "reserved bytes not zero")
    check(meta_off == 160, "metadata offset != 160")
    check(payload_off == 160 + meta_size, "payload offset mismatch")
    check(payload_off + payload_size == total, "payload extent mismatch")

    calc_container = hashlib.sha256(data[:104] + data[136:]).digest()
    check(calc_container == container_sha, "container checksum mismatch")
    payload = data[payload_off:payload_off + payload_size]
    calc_payload = hashlib.sha256(payload).digest()
    check(calc_payload == payload_sha, "payload checksum mismatch")

    check(payload[:4] == b"\x7fELF", "payload is not ELF")
    if payload[:4] == b"\x7fELF":
        e_type = struct.unpack_from("<H", payload, 16)[0]
        check(e_type == 3, "payload ELF e_type %d != ET_DYN (shared object)" % e_type)

    try:
        meta = json.loads(data[meta_off:meta_off + meta_size].decode("utf-8"))
    except Exception as exc:  # noqa: BLE001
        failures.append("metadata JSON unreadable: %s" % exc)
        meta = {}

    pkg = man.get("package", {})
    mzx = man.get("mzx", {})
    exports = man.get("mzx.exports", {})

    check(meta.get("name") == pkg.get("name"),
          "metadata name %r != manifest %r" % (meta.get("name"), pkg.get("name")))
    check(meta.get("version") == pkg.get("version"),
          "metadata version %r != manifest %r" % (meta.get("version"), pkg.get("version")))
    check(meta.get("module") == mzx.get("module"),
          "metadata module %r != manifest %r" % (meta.get("module"), mzx.get("module")))

    meta_exports = {e["name"]: e["arity"] for e in meta.get("exports", [])}
    want = {}
    for k, v in exports.items():
        want[k] = -1 if v in ("variadic", '"variadic"') else int(v)
    check(meta_exports == want,
          "exports mismatch:\n  container: %s\n  manifest:  %s"
          % (sorted(meta_exports.items()), sorted(want.items())))

    check(abi in (1, 2), "unexpected ABI stamp %d" % abi)

    if failures:
        for f in failures:
            print("FAIL: " + f)
        return 1
    print("container_check OK (%s: %d exports, %d payload bytes, ABI %d)"
          % (meta.get("name"), len(meta_exports), payload_size, abi))
    return 0


if __name__ == "__main__":
    sys.exit(main())
