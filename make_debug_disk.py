import struct
import os

def create_debug_disk():
    # 1. Gather components
    boot_data = b''
    if os.path.exists('build/boot_sect.bin'):
        with open('build/boot_sect.bin', 'rb') as f:
            boot_data = f.read()
    
    stage2_data = b''
    if os.path.exists('build/stage2.bin'):
        with open('build/stage2.bin', 'rb') as f:
            stage2_data = f.read()
            
    kernel_data = b''
    if os.path.exists('build/kernel.bin'):
        with open('build/kernel.bin', 'rb') as f:
            kernel_data = f.read()
            print(f"Kernel Size: {len(kernel_data)} bytes")
    
    if len(kernel_data) == 0:
        print("ERROR: build/kernel.bin not found or empty! Aborting.")
        import sys
        sys.exit(1)

    # 2. Calculate needed size (Padded to 300MB to include data partition)
    # 50MB for kernel/system, 250MB for data.
    min_size = 300 * 1024 * 1024 
    required_size = 2048 + len(kernel_data)
    
    total_size = max(min_size, required_size)
    
    # 3. Align to 512 bytes for VirtualBox compatibility
    if total_size % 512 != 0:
        total_size = (total_size + 511) // 512 * 512
        
    print(f"Total Disk Image Size: {total_size} bytes")
    disk = bytearray(total_size)
    
    # 4. Fill disk
    if boot_data:
        disk[0:len(boot_data)] = boot_data
    
    # Boot signature
    disk[510:512] = b'\x55\xAA'

    # 4.4 MBR Partition Table: Partition 1 pointing to Data Partition at LBA 102400 (50MB)
    DATA_LBA = 102400
    DATA_SECTORS = 409600 # 200MB (fills remainder of 300MB disk)
    # sys_id: 0x0E (FAT16 LBA) or 0x06 (FAT16) matching pure_data.img
    p1 = struct.pack('<B3sB3sII', 0x80, b'\x00\x00\x00', 0x0E, b'\xFF\xFF\xFF', DATA_LBA, DATA_SECTORS)
    disk[446:446+16] = p1
    
    if stage2_data:
        disk[512:512+len(stage2_data)] = stage2_data
        print(f"Stage 2 Size: {len(stage2_data)} bytes")

    # 4.5 Inject kernel sector count for Stage 2 (last 4 bytes of Sector 3)
    # The bootloader is loaded at 0x7E00, so this will be at 0x83FC.
    kernel_sectors = (len(kernel_data) + 511) // 512
    print(f"Kernel Sectors: {kernel_sectors}")
    disk[2044:2048] = kernel_sectors.to_bytes(4, byteorder='little')
        
    if kernel_data:
        disk[2048:2048+len(kernel_data)] = kernel_data

    # 4.6 Merge Data Disk if exists (at 50MB offset = sector 102400)
    data_offset = 50 * 1024 * 1024
    if os.path.exists('pure_data.img'):
        with open('pure_data.img', 'rb') as f:
            data_disk = f.read()
            if len(data_disk) > (total_size - data_offset):
                print("Warning: data disk too large, truncating")
                data_disk = data_disk[:(total_size - data_offset)]
            disk[data_offset:data_offset+len(data_disk)] = data_disk
            print(f"Merged pure_data.img at offset {data_offset}")

    # 5. Write to file
    with open('pureos.img', 'wb') as f:
        f.write(disk)
    print("Created pureos.img")

    # 6. Upload Icons
    try:
        from bulk_upload_icons import main as upload_icons
        print("Uploading icons...")
        upload_icons()
    except ImportError:
        print("Warning: bulk_upload_icons.py not found, skipping icon upload")
    except Exception as e:
        print(f"Error uploading icons: {e}")

    # 7. Upload Songs
    try:
        from bulk_upload_songs import main as upload_songs
        print("Uploading songs...")
        upload_songs()
    except ImportError:
        print("Warning: bulk_upload_songs.py not found, skipping song upload")
    except Exception as e:
        print(f"Error uploading songs: {e}")

    # 8. Upload Wi-Fi Firmware
    try:
        from bulk_upload_firmware import main as upload_firmware
        print("Uploading Wi-Fi firmware...")
        upload_firmware()
    except ImportError:
        print("Warning: bulk_upload_firmware.py not found, skipping firmware upload")
    except Exception as e:
        print(f"Error uploading firmware: {e}")

    # 8. Upload PDFs
    print("Uploading PDFs...")
    try:
        import subprocess
        if os.path.exists("pdftest.pdf"):
            subprocess.run(["python", "upload_pdf.py", "pdftest.pdf"], check=False)
        if os.path.exists("Building OS Networking and Search.pdf"):
            subprocess.run(["python", "upload_pdf.py", "Building OS Networking and Search.pdf"], check=False)
    except Exception as e:
        print(f"Error uploading PDFs: {e}")

    # 8.5 Upload Presentations
    print("Uploading Presentations...")
    try:
        if os.path.exists("VULTUREX.PPT"):
            subprocess.run(["python", "upload_pdf.py", "VULTUREX.PPT"], check=False)
        if os.path.exists("VULTUREX.DECK"):
            subprocess.run(["python", "upload_pdf.py", "VULTUREX.DECK"], check=False)
        for i in range(1, 7):
            for ext in ["PNG", "JPG"]:
                sld = f"VXSLD{i}.{ext}"
                th = f"VXTH{i}.{ext}"
                if os.path.exists(sld): subprocess.run(["python", "upload_pdf.py", sld], check=False)
                if os.path.exists(th): subprocess.run(["python", "upload_pdf.py", th], check=False)
    except Exception as e:
        print(f"Error uploading Presentations: {e}")

    # 9. Upload Hill Climb Assets & Video
    print("Uploading Hill Climb Assets & Video...")
    try:
        if os.path.exists("videos/videotest.mp4"): subprocess.run(["python", "upload_pdf.py", "videos/videotest.mp4"], check=False)
        if os.path.exists("car.png"): subprocess.run(["python", "upload_pdf.py", "car.png"], check=False)
        if os.path.exists("tire.png"): subprocess.run(["python", "upload_pdf.py", "tire.png"], check=False)
        if os.path.exists("ground.png"): subprocess.run(["python", "upload_pdf.py", "ground.png"], check=False)
        if os.path.exists("surf.png"): subprocess.run(["python", "upload_pdf.py", "surf.png"], check=False)
        if os.path.exists("coin5.png"): subprocess.run(["python", "upload_pdf.py", "coin5.png"], check=False)
        if os.path.exists("coin25.png"): subprocess.run(["python", "upload_pdf.py", "coin25.png"], check=False)
        if os.path.exists("coin100.png"): subprocess.run(["python", "upload_pdf.py", "coin100.png"], check=False)
        if os.path.exists("coin500.png"): subprocess.run(["python", "upload_pdf.py", "coin500.png"], check=False)
    except Exception as e:
        print(f"Error uploading Hill Climb assets: {e}")

    # 10. Upload User-space Programs if built
    print("Uploading User-space Programs...")
    if os.path.exists("busybox"):
        try:
            subprocess.run(["python", "upload_pdf.py", "busybox"], check=False)
        except Exception as e:
            print(f"Error uploading busybox: {e}")
    if os.path.exists("curl"):
        try:
            subprocess.run(["python", "upload_pdf.py", "curl"], check=False)
        except Exception as e:
            print(f"Error uploading curl: {e}")
    for exe in ["purebox.exe", "test_user.exe", "argv_test.exe", "wm_test.exe", "job.exe", "socktest.exe", "cairo.exe", "cairo_demo.exe", "cairo_de.exe", "cario.exe", "cario_de.exe", "thrdtest.exe"]:
        path = os.path.join("build", exe)
        if os.path.exists(path):
            try:
                subprocess.run(["python", "upload_pdf.py", path], check=False)
            except Exception as e:
                print(f"Error uploading {exe}: {e}")

    # 11. Deploy WebKit JSC and Linux Libraries
    if os.path.exists("deploy_webkit_jsc.py"):
        print("Deploying WebKit JSC and Linux Libraries...")
        try:
            from deploy_webkit_jsc import main as deploy_jsc
            deploy_jsc()
        except Exception as e:
            print(f"Error deploying WebKit JSC: {e}")

if __name__ == '__main__':
    create_debug_disk()
