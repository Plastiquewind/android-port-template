"""Function starts in the code the catalog does not cover: every 16-byte aligned address in a gap that follows
int3 / nop padding (or a ret) and decodes to at least a few instructions without hitting invalid bytes.
MSVC pads between functions with int3 and aligns them to 16, so these are functions reached only through
pointers made at run time (none of disasm32's scans sees them).

usage: python tools/gap_seeds.py EXE functions.json -o seeds.json
"""
import argparse
import json
import pefile
from capstone import Cs, CS_ARCH_X86, CS_MODE_32

ap = argparse.ArgumentParser()
ap.add_argument('exe')
ap.add_argument('functions')
ap.add_argument('-o', '--output', required=True)
args = ap.parse_args()
pe = pefile.PE(args.exe, fast_load=True)
data = pe.__data__
base = pe.OPTIONAL_HEADER.ImageBase
cat = json.load(open(args.functions))
code_start, code_end = cat['code_start'], cat['code_end']
# Addresses map through the section that holds code_start (the code section, .text for MSVC images), also past
# its end, as the catalog's code range was scanned.
text = next(s for s in pe.sections if s.VirtualAddress <= code_start - base < s.VirtualAddress + s.Misc_VirtualSize)
TEXT_VA, TEXT_RAW = base + text.VirtualAddress, text.PointerToRawData
def rd(va, n):
    o = va - TEXT_VA + TEXT_RAW
    return data[o:o + n]

covered = bytearray(code_end - code_start)
for f in cat['functions']:
    lo, hi = max(f['address'], code_start), min(f['end'], code_end)
    if hi > lo:
        covered[lo - code_start:hi - code_start] = b'\x01' * (hi - lo)
known = {f['address'] for f in cat['functions']}
md = Cs(CS_ARCH_X86, CS_MODE_32)
seeds = []
va = (code_start + 15) & ~15
while va < code_end:
    if not covered[va - code_start] and va not in known:
        before = rd(va - 1, 1)[0]
        body = rd(va, 64)
        if before in (0xCC, 0x90, 0xC3) and body[:1] not in (b'\xcc', b'\x00', b'\x90'):
            insns = list(md.disasm(body, va))
            if len(insns) >= 4 and insns[0].mnemonic not in ('add', 'int3'):
                seeds.append(va)
    va += 16
json.dump(seeds, open(args.output, 'w'))
print(len(seeds), 'gap seeds')
