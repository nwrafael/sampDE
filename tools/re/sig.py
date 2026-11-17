#!/usr/bin/env python3
# Shortest unique byte signature starting at a VA, with relocatable operands wildcarded: sig.py <exe> <va>...
import re
import subprocess
import sys

import pefile

exe = sys.argv[1]
pe = pefile.PE(exe, fast_load=True)
base = pe.OPTIONAL_HEADER.ImageBase
text = next(s for s in pe.sections if s.Name.rstrip(b"\0") == b".text")
text_va = base + text.VirtualAddress
code = text.get_data()


def instructions(va, count=24):
    out = subprocess.run(["llvm-objdump", "-d", f"--start-address={va:#x}", f"--stop-address={va + 160:#x}", exe],
                         capture_output=True, text=True, check=True).stdout
    for line in out.splitlines():
        m = re.match(r"\s*([0-9a-f]+):\s+((?:[0-9a-f]{2} )+)\s*(.*)", line)
        if not m:
            continue
        addr, raw, asm = int(m.group(1), 16), bytes.fromhex(m.group(2)), m.group(3)
        yield addr, raw, asm
        count -= 1
        if not count:
            return


def masked(addr, raw, asm):
    mask = [True] * len(raw)
    target = None
    if m := re.search(r"# 0x([0-9a-f]+)", asm):  # rip-relative operand
        target = int(m.group(1), 16)
    elif re.match(r"(call|jmp|j[a-z]+)\s", asm) and len(raw) >= 5 and (m := re.search(r"0x([0-9a-f]+)", asm)):
        target = int(m.group(1), 16)
    if target is not None:
        for p in range(len(raw) - 3):
            disp = int.from_bytes(raw[p:p + 4], "little", signed=True)
            if any(addr + len(raw) - tail + disp == target for tail in (0, 1, 2, 4)) or addr + len(raw) + disp == target:
                mask[p:p + 4] = [False] * 4
                break
    return [b if keep else None for b, keep in zip(raw, mask)]


def unique(pattern):
    rx = re.compile(b"".join(b"." if b is None else re.escape(bytes([b])) for b in pattern), re.S)
    hits = 0
    for _ in rx.finditer(code):
        hits += 1
        if hits > 1:
            return False
    return hits == 1


for arg in sys.argv[2:]:
    va = int(arg, 16)
    pattern = []
    for addr, raw, asm in instructions(va):
        pattern += masked(addr, raw, asm)
        if len(pattern) >= 8 and unique(pattern):
            print(f"{va:#x}: " + " ".join("?" if b is None else f"{b:02X}" for b in pattern))
            break
    else:
        print(f"{va:#x}: not unique within the first instructions")
