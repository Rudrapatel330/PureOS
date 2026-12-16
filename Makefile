# PureOS 64-bit Makefile
CC = .\tools\bin\x86_64-elf-gcc.exe
LD = .\tools\bin\x86_64-elf-ld.exe
NASM = D:\nasm\nasm.exe

CFLAGS = -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -mcmodel=large \
         -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/gui -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/fs -Isrc/apps -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests -Isrc/net -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/core -Isrc/net/protocols -Isrc/net/security

LDFLAGS = -T linker.ld

KERNEL_ASM_SOURCES = src/kernel/pure_kernel.asm \
                     src/kernel/hal/interrupt.asm \
                     src/kernel/hal/isr.asm \
                     src/kernel/hal/idt_load.asm \
                     src/kernel/hal/gdt_flush.asm \
                     src/kernel/hal/trampoline.asm \
                     src/kernel/hal/syscall_entry.asm

KERNEL_C_SOURCES = src/kernel/kernel.c \
                   src/kernel/hal/idt.c \
                   src/kernel/hal/isr.c \
                   src/kernel/hal/gdt.c \
                   src/kernel/hal/hal.c \
                   src/kernel/hal/pic.c \
                   src/kernel/hal/paging.c \
                   src/kernel/hal/gfx_device.c \
                   src/kernel/mm/vm.c \
                   src/kernel/mm/mem.c \
                   src/kernel/string.c \
                   src/kernel/diag/profiler.c \
                   src/kernel/simd.c \
                   src/kernel/wm/gfx_2d.c \
                   src/kernel/wm/gfx_2d_test.c \
                   src/kernel/sched/task.c \
                   src/kernel/diag/hang.c \
                   src/kernel/sched/syscall.c \
                   src/kernel/diag/tests.c \
                   src/kernel/diag/panic.c \
                   src/kernel/diag/debug.c \
                   src/kernel/wm/screenshot_core.c \
                   src/drivers/video/bga.c \
                   src/drivers/video/vmsvga.c \
                   src/drivers/video/svga3d.c \
                   src/drivers/video/vmsvga3d.c \
                   src/drivers/input/keyboard.c \
                   src/drivers/input/mouse.c \
                   src/drivers/bus/timer.c \
                   src/drivers/bus/pci.c \
                   src/fs/vfs.c \
                   src/fs/fat.c \
                   src/fs/ext2.c \
                   src/fs/page_cache.c \
                   src/kernel/sched/signal.c \
                   src/kernel/wm/desktop.c \
                   src/kernel/apps.c \
                   src/kernel/wm/window.c \
                   src/kernel/wm/compositor.c \
                   src/kernel/config.c \
                    src/kernel/wm/anim.c \
                    src/kernel/wm/dragdrop.c \
                    src/gui/taskbar.c \
                   src/gui/shellbar_color.c \
                   src/gui/startmenu.c \
                   src/gui/sysmenu.c \
                   src/drivers/video/camera.c \
                   src/apps/media/camera.c \
                   src/apps/productivity/chat.c \
                    src/drivers/usb/uvc.c \
                    src/drivers/usb/ohci.c \
                    src/kernel/sched/ipc.c \
                    src/kernel/wm/purewm.c \
                    src/kernel/hal/cpu_power.c

KERNEL_ASM_OBJS = $(patsubst %.asm, build/%_asm.o, $(notdir $(KERNEL_ASM_SOURCES)))
KERNEL_C_OBJS = $(patsubst %.c, build/%.o, $(notdir $(KERNEL_C_SOURCES)))

RUST_DIR = rust
RUST_LIB = $(RUST_DIR)/target/x86_64-unknown-none/release/libpureos_rust.a

all: pureos.img

$(RUST_LIB): $(wildcard $(RUST_DIR)/src/*.rs)
	cd $(RUST_DIR) && cargo build --release

pureos.img: build/boot_sect.bin build/stage2.bin build/kernel.bin
	python make_debug_disk.py

build/kernel.bin: $(KERNEL_ASM_OBJS) $(KERNEL_C_OBJS) $(RUST_LIB)
	$(LD) $(LDFLAGS) -o $@ $^ --oformat binary

build/boot_sect.bin: src/boot/boot_sect.asm
	$(NASM) -f bin $< -o $@

build/stage2.bin: src/boot/stage2.asm
	$(NASM) -f bin $< -o $@

# Pattern rules for kernel objects
build/%_asm.o: src/kernel/%.asm
	$(NASM) -f elf64 $< -o $@
build/%_asm.o: src/kernel/hal/%.asm
	$(NASM) -f elf64 $< -o $@
build/syscall_entry_asm.o: src/kernel/hal/syscall_entry.asm
	$(NASM) -f elf64 $< -o $@

build/%.o: src/kernel/%.c
	$(CC) $(CFLAGS) -c $< -o $@
build/%.o: src/kernel/hal/%.c
	$(CC) $(CFLAGS) -c $< -o $@
build/%.o: src/drivers/%.c
	$(CC) $(CFLAGS) -c $< -o $@
build/%.o: src/fs/%.c
	$(CC) $(CFLAGS) -c $< -o $@

build/%.o: src/gui/%.c
	$(CC) $(CFLAGS) -c $< -o $@

build/%.o: src/apps/%.c
	$(CC) $(CFLAGS) -c $< -o $@

# Userland Rules
USER_CFLAGS = -ffreestanding -mno-red-zone -O2 -Wall -Iinclude
USER_LDFLAGS = -T src/lib/user.ld

USER_CFLAGS = -ffreestanding -mno-red-zone -O2 -Wall -Iinclude -Isrc/lib
USER_LDFLAGS = -T src/lib/user.ld

USER_OBJS = build/crt0.o build/libc.o build/libpure.o

userland: build/ld-pureos.so build/purebox.exe build/pkg.exe build/wm_test.exe

build/crt0.o: src/lib/crt0.asm
	$(NASM) -f elf64 $< -o $@

build/libc.o: src/lib/libc.c
	$(CC) $(USER_CFLAGS) -c $< -o $@

build/libpure.o: src/lib/libpure.c
	$(CC) $(USER_CFLAGS) -c $< -o $@

build/ld-pureos.so: src/lib/ld_so.c $(USER_OBJS)
	$(CC) $(USER_CFLAGS) -fPIC -shared -Wl,-T,src/lib/user.ld $< $(USER_OBJS) -o $@

build/purebox.exe: src/apps/tests/purebox.c $(USER_OBJS)
	$(CC) $(USER_CFLAGS) $< $(USER_OBJS) $(USER_LDFLAGS) -o $@

build/pkg.exe: src/apps/system/pkg.c $(USER_OBJS)
	$(CC) $(USER_CFLAGS) $< $(USER_OBJS) $(USER_LDFLAGS) -o $@

build/wm_test.exe: src/apps/tests/wm_test.c $(USER_OBJS)
	$(CC) $(USER_CFLAGS) $< $(USER_OBJS) $(USER_LDFLAGS) -o $@

clean:
	del /Q build\*.o build\*.bin build\*.exe build\*.so os-image.bin pureos.img
