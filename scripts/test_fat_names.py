def to_fat_name(filename):
    fat_name = [' '] * 11
    if filename in ('.', '..'):
        fat_name[0] = '.'
        if filename == '..': fat_name[1] = '.'
        return ''.join(fat_name)
    p = 0
    i = 0
    while i < 8 and p < len(filename) and filename[p] != '.':
        c = filename[p].upper()
        fat_name[i] = c
        i += 1
        p += 1
    while p < len(filename) and filename[p] != '.':
        p += 1
    if p < len(filename) and filename[p] == '.':
        p += 1
        i = 0
        while i < 3 and p < len(filename):
            c = filename[p].upper()
            fat_name[8 + i] = c
            i += 1
            p += 1
    return ''.join(fat_name)

libs = [
    'jsc',
    'ld-linux-x86-64.so.2',
    'libc.so.6',
    'libm.so.6',
    'libstdc++.so.6',
    'libgcc_s.so.1',
    'libatomic.so.1',
    'libjavascriptcoregtk-4.0.so.18',
    'libglib-2.0.so.0',
    'libgobject-2.0.so.0',
    'libgio-2.0.so.0',
    'libicui18n.so.70',
    'libicuuc.so.70',
    'libicudata.so.70',
    'libsystemd.so.0',
    'liblzma.so.5',
    'libzstd.so.1',
    'liblz4.so.1',
    'libcap.so.2',
    'libgcrypt.so.20',
    'libgpg-error.so.0',
]

seen = {}
collisions = 0
for lib in libs:
    fn = to_fat_name(lib)
    print(f'{lib:35} -> "{fn}"')
    if fn in seen:
        print(f'  *** COLLISION with {seen[fn]}! ***')
        collisions += 1
    seen[fn] = lib

print('Total collisions:', collisions)
