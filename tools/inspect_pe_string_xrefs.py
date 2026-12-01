"""Locate x64 RIP-relative references to selected strings in a PE image."""
import argparse
from pathlib import Path

import capstone
import pefile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image', type=Path)
    parser.add_argument('text', nargs='+')
    parser.add_argument('--context', type=int, default=8)
    args = parser.parse_args()

    data = args.image.read_bytes()
    pe = pefile.PE(data=data, fast_load=True)
    base = pe.OPTIONAL_HEADER.ImageBase
    executable = [s for s in pe.sections if s.Characteristics & 0x20000000]
    decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    decoder.detail = True
    instructions = []
    for section in executable:
        raw = section.get_data()
        instructions.extend(decoder.disasm(raw, base + section.VirtualAddress))

    for wanted in args.text:
        needle = wanted.encode('utf-8')
        offsets = []
        start = 0
        while True:
            offset = data.find(needle, start)
            if offset < 0:
                break
            offsets.append(offset)
            start = offset + 1
        print(f'STRING {wanted!r}')
        if not offsets:
            print('  not found')
            continue
        for offset in offsets:
            rva = pe.get_rva_from_offset(offset)
            address = base + rva
            print(f'  file=0x{offset:x} rva=0x{rva:x} va=0x{address:x}')
            matches = []
            for index, insn in enumerate(instructions):
                for operand in insn.operands:
                    if (operand.type == capstone.x86.X86_OP_MEM and
                            operand.mem.base == capstone.x86.X86_REG_RIP):
                        target = insn.address + insn.size + operand.mem.disp
                        if target == address:
                            matches.append(index)
            if not matches:
                print('    no direct RIP-relative xref')
            for index in matches:
                print(f'    XREF 0x{instructions[index].address:x}')
                begin = max(0, index - args.context)
                end = min(len(instructions), index + args.context + 1)
                for insn in instructions[begin:end]:
                    marker = '  >' if insn.address == instructions[index].address else '   '
                    print(f'{marker} {insn.address:#x}: {insn.mnemonic:<8} {insn.op_str}')


if __name__ == '__main__':
    main()
