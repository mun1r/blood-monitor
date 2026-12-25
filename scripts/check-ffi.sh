#!/bin/sh
# Fail when C3 extern fn declarations and C headers drift in name,
# return type, parameter count, or parameter types.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

python3 - <<'PY'
import difflib
import glob
import re
import sys
from pathlib import Path

C3_TYPE_MAP = {
    "void": "void",
    "long": "i64",
    "long*": "i64*",
    "usz": "usz",
    "char*": "u8*",
}

C_TYPE_MAP = {
    "void": "void",
    "int64_t": "i64",
    "int64_t*": "i64*",
    "size_t": "usz",
    "uint8_t*": "u8*",
    "const char*": "u8*",
    "char*": "u8*",
}

def strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//.*", "", text)
    return text

def norm_param(raw: str, tmap: dict) -> str:
    s = " ".join(raw.strip().split())
    if not s or s == "void":
        return ""
    # Separate type from trailing parameter name (e.g. "int64_t *out_x10" -> "int64_t*")
    m = re.match(r"^(.*?)\s*(\*?)\s*([A-Za-z_][A-Za-z0-9_]*)$", s)
    if not m:
        raise ValueError(f"Unparseable parameter: {raw!r}")
    base = m.group(1).strip()
    ptr = m.group(2)
    if base.endswith("*"):
        base = base[:-1].strip()
        ptr = "*"
    key = f"{base}{ptr}"
    if key not in tmap:
        raise ValueError(f"Unmapped FFI type: {key!r} (from {raw!r})")
    return tmap[key]

def parse_c3() -> list[str]:
    sigs = []
    for path in sorted(glob.glob("src/*.c3")):
        text = strip_comments(Path(path).read_text())
        for m in re.finditer(r"extern\s+fn\s+([A-Za-z0-9_*]+)\s+([A-Za-z0-9_]+)\s*\(([^;]*)\)\s*;", text):
            ret_raw, name, params_raw = m.group(1).strip(), m.group(2), m.group(3).strip()
            if ret_raw not in C3_TYPE_MAP:
                raise ValueError(f"{path}: unmapped return type {ret_raw!r} on {name}")
            ret = C3_TYPE_MAP[ret_raw]
            params = []
            if params_raw:
                for p in params_raw.split(","):
                    np = norm_param(p, C3_TYPE_MAP)
                    if np:
                        params.append(np)
            sigs.append(f"{ret} {name}({', '.join(params)})")
    return sorted(sigs)

def parse_headers() -> list[str]:
    sigs = []
    for path in ("csource/sampler.h", "csource/term.h"):
        text = strip_comments(Path(path).read_text())
        text = re.sub(r"(?m)^\s*#.*$", "", text)
        for stmt in text.split(";"):
            s = " ".join(stmt.strip().split())
            if not s:
                continue
            m = re.match(r"^([A-Za-z0-9_]+)\s+([A-Za-z0-9_]+)\s*\((.*)\)$", s)
            if not m:
                raise ValueError(f"{path}: unparseable declaration: {s!r}")
            ret_raw, name, params_raw = m.group(1), m.group(2), m.group(3).strip()
            if ret_raw not in C_TYPE_MAP:
                raise ValueError(f"{path}: unmapped return type {ret_raw!r} on {name}")
            ret = C_TYPE_MAP[ret_raw]
            params = []
            if params_raw and params_raw != "void":
                for p in params_raw.split(","):
                    np = norm_param(p, C_TYPE_MAP)
                    if np:
                        params.append(np)
            sigs.append(f"{ret} {name}({', '.join(params)})")
    return sorted(sigs)

c3_sigs = parse_c3()
h_sigs = parse_headers()
if c3_sigs != h_sigs:
    sys.stderr.write("FFI signature drift between src/*.c3 and csource/*.h:\n")
    for line in difflib.unified_diff(h_sigs, c3_sigs, fromfile="csource/*.h", tofile="src/*.c3", lineterm=""):
        sys.stderr.write(line + "\n")
    sys.exit(1)
print(f"FFI signatures match ({len(c3_sigs)} symbols)")
PY
