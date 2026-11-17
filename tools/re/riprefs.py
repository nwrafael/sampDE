#!/usr/bin/env python3
# Finds RIP-relative references (disp32 + optional imm tail) to target VAs: riprefs.py <exe> <va>...
# Each hit shows the containing function from .pdata (chained unwind entries resolved to their primary).
import bisect
import struct
import sys

import numpy as np
import pefile

pe = pefile.PE(sys.argv[1], fast_load=True)
base = pe.OPTIONAL_HEADER.ImageBase
image = pe.get_memory_mapped_image()


def load_pdata():
    d = pe.OPTIONAL_HEADER.DATA_DIRECTORY[3]
    raw = image[d.VirtualAddress:d.VirtualAddress + d.Size]
    entries = [struct.unpack_from("<III", raw, i) for i in range(0, len(raw) - 11, 12)]
    starts = [e[0] for e in entries]
    return starts, entries


starts, entries = load_pdata()


def function_of(rva):
    i = bisect.bisect_right(starts, rva) - 1
    while i >= 0:
        begin, end, unwind = entries[i]
        if not begin <= rva < end:
            return None
        flags = image[unwind] >> 3
        if not flags & 0x4:  # UNW_FLAG_CHAININFO
            return begin
        count = image[unwind + 2]
        chained = unwind + 4 + ((count + 1) & ~1) * 2
        begin = struct.unpack_from("<I", image, chained)[0]
        i = bisect.bisect_right(starts, begin) - 1
        rva = begin
    return None


targets = np.array([int(t, 16) for t in sys.argv[2:]], dtype=np.int64)
for sec in pe.sections:
    if not sec.Characteristics & 0x20000000:  # executable
        continue
    raw = np.frombuffer(sec.get_data(), dtype=np.uint8)
    n = len(raw) - 3
    disp = (raw[:n].astype(np.int64) | raw[1:n + 1].astype(np.int64) << 8 | raw[2:n + 2].astype(np.int64) << 16
            | raw[3:n + 3].astype(np.int64) << 24)
    disp = np.where(disp >= 1 << 31, disp - (1 << 32), disp)
    va = base + sec.VirtualAddress + np.arange(n, dtype=np.int64)
    for tail in (0, 1, 4):
        dest = va + 4 + tail + disp
        for i in np.nonzero(np.isin(dest, targets))[0]:
            fn = function_of(int(va[i]) - base)
            where = f"fn {base + fn:#x}" if fn is not None else "fn ?"
            print(f"{dest[i]:#x} <- {va[i]:#x} (tail {tail}) {where}")
