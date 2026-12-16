import os
import sys
import glob
import subprocess
from concurrent.futures import ThreadPoolExecutor

BASE_DIR = os.path.abspath(os.path.dirname(__file__))
MUSL_DIR = os.path.join(BASE_DIR, 'musl-1.2.5')
BUILD_DIR = os.path.join(BASE_DIR, 'build', 'musl')
GCC = os.path.join(BASE_DIR, 'tools', 'bin', 'x86_64-elf-gcc.exe')
AR = os.path.join(BASE_DIR, 'tools', 'bin', 'x86_64-elf-ar.exe')

os.makedirs(BUILD_DIR, exist_ok=True)

INCLUDES = [
    f'-I{os.path.join(MUSL_DIR, "arch", "x86_64")}',
    f'-I{os.path.join(MUSL_DIR, "arch", "generic")}',
    f'-I{os.path.join(MUSL_DIR, "src", "include")}',
    f'-I{os.path.join(MUSL_DIR, "src", "internal")}',
    f'-I{os.path.join(MUSL_DIR, "include")}',
]

CFLAGS = [
    '-ffreestanding',
    '-mno-red-zone',
    '-O2',
    '-D_XOPEN_SOURCE=700',
    '-pipe',
] + INCLUDES

# Collect C files across core standard library modules
MODULES = [
    'string', 'ctype', 'stdlib', 'stdio', 'math', 'complex',
    'locale', 'multibyte', 'prng', 'time', 'env', 'errno',
    'fenv', 'mman', 'network', 'select', 'thread', 'unistd',
    'fcntl', 'stat', 'dirent', 'conf', 'exit', 'signal', 'ipc', 'misc'
]

c_files = []
for mod in MODULES:
    mod_path = os.path.join(MUSL_DIR, 'src', mod)
    if os.path.exists(mod_path):
        for f in glob.glob(os.path.join(mod_path, '*.c')):
            c_files.append(f)

# Also include arch-specific x86_64 assembly or C files if any
arch_path = os.path.join(MUSL_DIR, 'src', 'thread', 'x86_64')
if os.path.exists(arch_path):
    for f in glob.glob(os.path.join(arch_path, '*.c')):
        c_files.append(f)

print(f"Found {len(c_files)} musl C source files across {len(MODULES)} modules.")

def compile_file(f):
    rel = os.path.relpath(f, MUSL_DIR)
    # create a safe unique obj name: mod_filename.o
    parts = rel.replace('\\', '/').split('/')
    obj_name = '_'.join(parts[1:]).replace('.c', '.o')
    obj_path = os.path.join(BUILD_DIR, obj_name)
    
    cmd = [GCC] + CFLAGS + ['-c', f, '-o', obj_path]
    res = subprocess.run(cmd, capture_output=True, text=True)
    return f, obj_path, res.returncode, res.stderr

print("Starting parallel compilation with GCC 15.2.0...")
with ThreadPoolExecutor(max_workers=8) as ex:
    results = list(ex.map(compile_file, c_files))

successful_objs = [r[1] for r in results if r[2] == 0]
failed = [r for r in results if r[2] != 0]

print(f"\nCompilation finished!")
print(f"  Successfully compiled: {len(successful_objs)} / {len(c_files)}")
print(f"  Failed: {len(failed)}")

if failed:
    print("\nSample failures:")
    for f, obj, rc, err in failed[:10]:
        print(f"  [{os.path.basename(f)}]: {err.strip()[:150]}")

# Create archive build/libmusl.a using response file to avoid Windows command line length limit
output_lib = os.path.join(BASE_DIR, 'build', 'libmusl.a')
rsp_path = os.path.join(BUILD_DIR, 'ar_objs.rsp')
with open(rsp_path, 'w') as rsp:
    for obj in successful_objs:
        rsp.write(obj.replace('\\', '/') + '\n')

print(f"\nCreating static library: {output_lib}...")
ar_cmd = [AR, 'rcs', output_lib, f'@{rsp_path}']
res = subprocess.run(ar_cmd, capture_output=True, text=True)
if res.returncode == 0:
    size = os.path.getsize(output_lib)
    print(f"SUCCESS: Created {output_lib} ({size:,} bytes, {len(successful_objs)} object files)!")
else:
    print(f"AR failed: {res.stderr}")
