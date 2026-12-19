#!/usr/bin/env python3
"""Report which of a gguf's tensor types the Hexagon NPU matmul takes, from the file's header alone.

    python3 scripts/gguf-npu-coverage.py model.gguf [more.gguf ...]

A weight type the DSP matmul refuses is not converted for it. Dense 2-D weights are re-encoded to
Q8_0 at load (core/src/moe/device_arena.cpp: device_type_for), but an expert tensor is 3-D and routed
through MUL_MAT_ID, which that path does not cover, so its nodes are split back to the CPU and every
device graph is cut around them (docs/npu-prefill.md). The split is decided by tensor type alone, so
the gguf's tensor table answers the question before any weight is read, and that table sits at the
front of the file: an HTTP Range request for the first ~45 MB covers a 200k-vocabulary model's table,
which is how a download can be screened without taking the weights (scripts/fetch-hf-subset.py).

The accepted set is not written here. It is read out of htp_matmul_check_types() in
third_party/llama.cpp/ggml/src/ggml-hexagon/htp-kparams.cpp, and the type names out of the ggml_type
enum in ggml.h, so a submodule bump that changes either cannot leave this reporting a stale answer
(the removed 31..33 and 36..38 ids are a hint of how a hand-kept table ages).

What it prints: per type, its tensor count and whether the matmul takes it, then the tensors that do
not stay on the device and the share of the file's tensors they are. Exit status is 1 when a file
carries a refused type, 2 when a file cannot be read to the end of its table (usually a partial
download), and 0 otherwise, so it can gate a script that fetches models.

Counts are tensors, not bytes: a split is per node, and one `IQ4_XS` token-embedding table weighs more
than a hundred 3-bit expert slices.
"""

import os
import re
import struct
import sys
from collections import Counter

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GGML_H = os.path.join(ROOT, "third_party", "llama.cpp", "ggml", "include", "ggml.h")
HTP_KPARAMS = os.path.join(ROOT, "third_party", "llama.cpp", "ggml", "src", "ggml-hexagon",
                           "htp-kparams.cpp")

# gguf metadata value types, in the order the spec numbers them.
U8, I8, U16, I16, U32, I32, F32, BOOL, STR, ARR, U64, I64, F64 = range(13)
SCALAR = {U8: 1, I8: 1, U16: 2, I16: 2, U32: 4, I32: 4, F32: 4, BOOL: 1, U64: 8, I64: 8, F64: 8}


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def ggml_types():
    """type id -> enum name, without the GGML_TYPE_ prefix."""
    text = read(GGML_H)
    m = re.search(r"enum ggml_type\s*\{(.*?)\};", text, re.S)
    if not m:
        sys.exit("gguf-npu-coverage: no enum ggml_type in %s" % GGML_H)
    ids = {}
    for name, value in re.findall(r"GGML_TYPE_([A-Z0-9_]+)\s*=\s*(\d+)\s*,", m.group(1)):
        if name != "COUNT":
            ids[int(value)] = name
    if not ids:
        sys.exit("gguf-npu-coverage: enum ggml_type parsed empty in %s" % GGML_H)
    return ids


def npu_matmul_types():
    """The GGML_TYPE_* names htp_matmul_check_types() takes, for MUL_MAT and for MUL_MAT_ID."""
    text = read(HTP_KPARAMS)
    m = re.search(r"^static bool htp_matmul_check_types\(.*?(?=^static |\Z)", text, re.S | re.M)
    if not m:
        sys.exit("gguf-npu-coverage: no htp_matmul_check_types() in %s" % HTP_KPARAMS)
    names = set(re.findall(r"case GGML_TYPE_([A-Z0-9_]+)\s*:", m.group(0)))
    if not names:
        sys.exit("gguf-npu-coverage: no case labels in htp_matmul_check_types() in %s" % HTP_KPARAMS)
    return names


class Table:
    """A gguf's tensor table, or as much of it as the file holds."""

    def __init__(self, path):
        self.path = path
        self.arch = None
        self.version = None
        self.n_tensors = 0
        self.counts = Counter()
        self.by_type = {}

    def read(self):
        with open(self.path, "rb") as f:
            def take(n):
                b = f.read(n)
                if len(b) != n:
                    raise EOFError
                return b

            def u32():
                return struct.unpack("<I", take(4))[0]

            def u64():
                return struct.unpack("<Q", take(8))[0]

            def skip_str():
                f.seek(u64(), 1)

            def skip_value(t):
                if t == STR:
                    skip_str()
                elif t == ARR:
                    et, n = u32(), u64()
                    if et in SCALAR:
                        f.seek(n * SCALAR[et], 1)
                    else:
                        for _ in range(n):
                            skip_value(et)
                elif t in SCALAR:
                    f.seek(SCALAR[t], 1)
                else:
                    sys.exit("gguf-npu-coverage: %s: unknown metadata type %d" % (self.path, t))

            if take(4) != b"GGUF":
                sys.exit("gguf-npu-coverage: %s: not a gguf" % self.path)
            self.version = u32()
            if self.version == 1:
                self.n_tensors, n_kv = struct.unpack("<II", take(8))
            elif self.version in (2, 3):
                self.n_tensors, n_kv = struct.unpack("<QQ", take(16))
            else:
                sys.exit("gguf-npu-coverage: %s: gguf v%d" % (self.path, self.version))

            for _ in range(n_kv):
                n = u64()
                key = take(n).decode("utf-8", "replace")
                t = u32()
                if key == "general.architecture" and t == STR:
                    n = u64()
                    self.arch = take(n).decode("utf-8", "replace")
                else:
                    skip_value(t)

            for _ in range(self.n_tensors):
                n = u64()
                name = take(n).decode("utf-8", "replace")
                n_dims = u32()
                take(8 * n_dims)                        # dims
                t = u32()
                take(8)                                 # offset
                self.counts[t] += 1
                self.by_type.setdefault(t, []).append(name)


def main(paths):
    ids = ggml_types()
    takes = npu_matmul_types()
    status = 0
    for path in paths:
        t = Table(path)
        try:
            t.read()
        except EOFError:
            print("%s: table ends early, %d of %d tensors read -- partial download?"
                  % (path, sum(t.counts.values()), t.n_tensors))
            status = max(status, 2)
        print("%s  arch %s, gguf v%s, %d tensors"
              % (path, t.arch or "?", t.version or "?", t.n_tensors))
        if not t.counts:
            print()
            continue
        print("  %-10s %7s  %s" % ("TYPE", "TENSORS", "MATMUL"))
        for tid, count in t.counts.most_common():
            name = ids.get(tid)
            verdict = "?" if name is None else ("taken" if name in takes else "REFUSED")
            print("  %-10s %7d  %s" % (name or "type %d" % tid, count, verdict))
        refused = [(tid, ids.get(tid, "type %d" % tid), n) for tid, n in t.counts.items()
                   if ids.get(tid) not in takes]
        off = sum(n for _, _, n in refused)
        if off:
            status = max(status, 1)
            print("  %d of %d tensors (%.0f%%) in types the matmul refuses, so those nodes run on the"
                  % (off, t.n_tensors, 100.0 * off / t.n_tensors))
            print("  CPU inside every device graph:")
            for tid, name, n in sorted(refused, key=lambda r: -r[2]):
                names = t.by_type[tid]
                shown = ", ".join(names[:3]) + (", ..." if len(names) > 3 else "")
                print("    %-10s %4d  %s" % (name, n, shown))
        else:
            print("  every tensor type is taken: no split from the weights")
        print()
    return status


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit("usage: gguf-npu-coverage.py model.gguf [more.gguf ...]")
    sys.exit(main(sys.argv[1:]))
