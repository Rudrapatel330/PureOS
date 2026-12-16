import struct
import sys

target = sys.argv[1] if len(sys.argv) > 1 else 'jsc'
with open(target, 'rb') as f:
    data = f.read()

magic = data[:4]
assert magic == b'\x7fELF'

e_type, e_machine, e_version, e_entry, e_phoff, e_shoff, e_flags, e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx = struct.unpack('<HHIQQQIHHHHHH', data[16:64])

print(f'ELF type: {e_type} (2=EXEC, 3=DYN), machine: 0x{e_machine:x} (0x3E=x86-64), entry: 0x{e_entry:x}, phnum: {e_phnum}')

interp = None
dyn_offset = None
dyn_size = None

for i in range(e_phnum):
    ph = data[e_phoff + i*e_phentsize : e_phoff + (i+1)*e_phentsize]
    p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack('<IIQQQQQQ', ph[:56])
    if p_type == 3: # PT_INTERP
        interp = data[p_offset : p_offset + p_filesz].rstrip(b'\x00').decode('latin-1')
    elif p_type == 2: # PT_DYNAMIC
        dyn_offset = p_offset
        dyn_size = p_filesz

print(f'PT_INTERP: {interp}')

dt_strtab = None
dt_needed = []
p = dyn_offset
while p < dyn_offset + dyn_size:
    d_tag, d_val = struct.unpack('<qQ', data[p:p+16])
    if d_tag == 0: break
    if d_tag == 5: # DT_STRTAB
        dt_strtab = d_val
    elif d_tag == 1: # DT_NEEDED
        dt_needed.append(d_val)
    p += 16

strtab_file_offset = None
for i in range(e_phnum):
    ph = data[e_phoff + i*e_phentsize : e_phoff + (i+1)*e_phentsize]
    p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack('<IIQQQQQQ', ph[:56])
    if p_type == 1: # PT_LOAD
        if p_vaddr <= dt_strtab < p_vaddr + p_filesz:
            strtab_file_offset = p_offset + (dt_strtab - p_vaddr)
            break

print('DT_STRTAB file offset:', hex(strtab_file_offset) if strtab_file_offset else None)
if strtab_file_offset:
    for offset in dt_needed:
        end = data.find(b'\x00', strtab_file_offset + offset)
        libname = data[strtab_file_offset + offset : end].decode('latin-1')
        print('  DT_NEEDED:', libname)
