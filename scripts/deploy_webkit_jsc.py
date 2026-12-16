import os
import struct
from fat16_helper import Fat16FS, to_fat_name

LIBS = [
    ('ld-linux-x86-64.so.2', 'linux_libs/ld-linux-x86-64.so.2'),
    ('libc.so.6', 'linux_libs/libc.so.6'),
    ('libm.so.6', 'linux_libs/libm.so.6'),
    ('libstdc++.so.6', 'linux_libs/libstdc++.so.6.0.30'),
    ('libgcc_s.so.1', 'linux_libs/libgcc_s.so.1'),
    ('libatomic.so.1', 'linux_libs/libatomic.so.1.2.0'),
    ('libjavascriptcoregtk-4.0.so.18', 'libjavascriptcoregtk-4.0.so.18'),
    ('libglib-2.0.so.0', 'linux_libs/libglib-2.0.so.0.7200.1'),
    ('libgobject-2.0.so.0', 'linux_libs/libgobject-2.0.so.0.7200.1'),
    ('libgio-2.0.so.0', 'linux_libs/libgio-2.0.so.0.7200.1'),
    ('libicui18n.so.70', 'linux_libs/libicui18n.so.70.1'),
    ('libicuuc.so.70', 'linux_libs/libicuuc.so.70.1'),
    ('libicudata.so.70', 'linux_libs/libicudata.so.70.1'),
    ('libsystemd.so.0', 'linux_libs/libsystemd.so.0.32.0'),
    ('liblzma.so.5', 'linux_libs/liblzma.so.5.2.5'),
    ('libzstd.so.1', 'linux_libs/libzstd.so.1.4.8'),
    ('liblz4.so.1', 'linux_libs/liblz4.so.1.9.3'),
    ('libcap.so.2', 'linux_libs/libcap.so.2.44'),
    ('libgcrypt.so.20', 'linux_libs/libgcrypt.so.20.3.4'),
    ('libgpg-error.so.0', 'linux_libs/libgpg-error.so.0.32.1'),
]

def add_alias_entry(fs, dir_cluster, fat_name_11, start_cluster, file_size):
    if isinstance(fat_name_11, str):
        fat_name_11 = fat_name_11.encode('ascii')
    fat_name_11 = fat_name_11[:11].ljust(11)

    curr = dir_cluster
    entry_offset = -1
    while 2 <= curr < len(fs.fat) and curr < 0xFFF8:
        cluster_off = fs.data_start + (curr - 2) * fs.cluster_size
        fs.f.seek(cluster_off)
        data = bytearray(fs.f.read(fs.cluster_size))
        entries_per_cluster = fs.cluster_size // 32
        for i in range(entries_per_cluster):
            entry = data[i*32 : (i+1)*32]
            if entry[0] in (0x00, 0xE5):
                if entry_offset == -1:
                    entry_offset = cluster_off + i * 32
                if entry[0] == 0x00:
                    break
            elif entry[0:11] == fat_name_11:
                entry_offset = cluster_off + i * 32
                break
        if entry_offset != -1:
            break
        curr = fs.fat[curr]

    if entry_offset == -1:
        raise RuntimeError(f"No slot in directory for alias {fat_name_11}")

    entry_struct = struct.pack('<11sBBBHHHHHHHI',
        fat_name_11, 0x20, 0, 0, 0, 0, 0, 0, 0, 0,
        start_cluster, file_size
    )
    fs.f.seek(entry_offset)
    fs.f.write(entry_struct)

def deploy_to_image(disk_path, offset):
    if not os.path.exists(disk_path):
        print(f"Skipping non-existent {disk_path}")
        return
    print(f"\n==========================================")
    print(f"Deploying WebKit JSC to {disk_path} (offset {offset})")
    print(f"==========================================")
    fs = Fat16FS(disk_path, offset)

    # 1. Upload jsc to root directory
    with open('jsc', 'rb') as f:
        jsc_data = f.read()
    print("Uploading jsc binary to /jsc...")
    fs.upload_file(0, to_fat_name('jsc'), jsc_data)

    # 1.5 Upload /test.js containing print(1 + 2);\n
    test_js_data = b"print(1 + 2);\n"
    print("Uploading /test.js...")
    fs.upload_file(0, to_fat_name('test.js'), test_js_data)

    # 2. Ensure /lib64 and /lib directories
    lib64_cluster = fs.ensure_directory("LIB64      ")
    lib_cluster = fs.ensure_directory("LIB        ")
    bin_cluster = fs.ensure_directory("BIN        ")

    # Alias /bin/jsc
    # Read jsc's cluster and size from root
    fs.f.seek(fs.root_start)
    root_data = fs.f.read(fs.root_entries * 32)
    jsc_name = to_fat_name('jsc')
    jsc_cluster = 0
    jsc_size = len(jsc_data)
    for i in range(fs.root_entries):
        e = root_data[i*32:(i+1)*32]
        if e[:11] == jsc_name:
            jsc_cluster = struct.unpack('<H', e[26:28])[0]
            break
    if jsc_cluster > 0:
        add_alias_entry(fs, bin_cluster, jsc_name, jsc_cluster, jsc_size)
        print("Aliased /bin/jsc to same cluster.")

    # 3. Upload all libraries to /lib64 and alias to /lib
    for lib_name, lib_path in LIBS:
        if not os.path.exists(lib_path):
            print(f"WARNING: {lib_path} does not exist!")
            continue
        with open(lib_path, 'rb') as f:
            lib_data = f.read()
        fat_name = to_fat_name(lib_name)
        print(f"Uploading {lib_name} -> {fat_name.decode('latin-1').strip()} to /lib64...")
        fs.upload_file(lib64_cluster, fat_name, lib_data)

        # Get start cluster of uploaded file in lib64
        fs.f.seek(fs.data_start + (lib64_cluster - 2) * fs.cluster_size)
        dir_data = fs.f.read(fs.cluster_size)
        start_cluster = 0
        for i in range(fs.cluster_size // 32):
            e = dir_data[i*32:(i+1)*32]
            if e[:11] == fat_name:
                start_cluster = struct.unpack('<H', e[26:28])[0]
                break
        if start_cluster > 0:
            add_alias_entry(fs, lib_cluster, fat_name, start_cluster, len(lib_data))

    fs.close()
    print(f"Successfully finished deployment to {disk_path}!")

def main():
    targets = []
    if os.path.exists('pure_data.img'):
        targets.append(('pure_data.img', 0))
    if os.path.exists('pureos_nvme.img'):
        targets.append(('pureos_nvme.img', 0))
    if os.path.exists('pureos.img'):
        targets.append(('pureos.img', 50 * 1024 * 1024))
    if os.path.exists('pureos_boot.img'):
        targets.append(('pureos_boot.img', 50 * 1024 * 1024))

    for path, offset in targets:
        deploy_to_image(path, offset)

if __name__ == '__main__':
    main()
