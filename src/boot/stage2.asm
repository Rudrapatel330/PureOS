; stage2.asm - ROBUST CHS LOAD + VESA 16bpp
ORG 0x7E00
BITS 16

start:
    cld                     ; Clear direction flag for all string ops (Linux header.S best practice)

    ; Save boot drive passed from stage1 (DL)
    mov [boot_drive], dl

    ; Serial trace '2' (Stage 2)
    mov al, '2'
    mov dx, 0x3F8
    out dx, al

    ; Setup segments (Standardize)
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00

    ; Print "Stage2"
    mov si, msg_start
    call print_string
    mov si, msg_start
    call ser_print_string

    ; Inform BIOS that OS targets 64-bit Long Mode (imitate Linux main.c: set_bios_mode)
    mov ax, 0xEC00
    mov bx, 2
    int 0x15

    ; ============= VESA INIT =============
    ; Try mode 0x144 (1024x768x32bpp) first
    mov cx, 0x0144
    mov ax, 0x4F02
    mov bx, 0x4144
    int 0x10
    cmp ax, 0x004F
    je .mode_ok

    ; Fallback to mode 0x118 (1024x768)
    mov cx, 0x0118
    mov ax, 0x4F02
    mov bx, 0x4118
    int 0x10
    cmp ax, 0x004F
    jne vesa_failed

.mode_ok:
    ; Serial trace 'V' (VESA OK)
    mov al, 'V'
    mov dx, 0x3F8
    out dx, al

    ; Get/Store FB Info
    mov ax, 0x4F01
    mov di, mode_info
    int 0x10
    
    ; Populate boot_info_t at 0x6000
    ; First zero the entire 256-byte boot_info_t structure (0x6000 to 0x6100)
    push es
    xor ax, ax
    mov es, ax
    mov di, 0x6000
    mov cx, 64          ; 64 dwords = 256 bytes
    xor eax, eax
    cld
    rep stosd
    pop es

    ; boot_info_t magic "PUREOS\0\0"
    mov dword [0x6000], 0x4F530000
    mov dword [0x6004], 0x50555245
    
    ; boot_method = 0 (BIOS)
    mov dword [0x6008], 0
    
    ; fb_addr_lo (from mode_info + 40)
    mov eax, [mode_info + 40]
    mov [0x600C], eax
    
    ; fb_addr_hi = 0
    mov dword [0x6010], 0
    
    ; fb_width (mode_info + 18)
    movzx eax, word [mode_info + 18]
    mov [0x6014], eax
    
    ; fb_height (mode_info + 20)
    movzx eax, word [mode_info + 20]
    mov [0x6018], eax
    
    ; fb_pitch (mode_info + 16)
    movzx eax, word [mode_info + 16]
    mov [0x601C], eax
    
    ; fb_bpp (mode_info + 25)
    movzx eax, byte [mode_info + 25]
    mov [0x6020], eax
    
    ; ============= E820 MEMORY MAP =============
    ; Store memory map at 0x6100 (right after boot_info_t)
    mov dword [0x6024], 0x6100 ; memory_map_addr
    mov dword [0x602C], 24     ; entry_size
    
    xor ebx, ebx            ; Continuation value
    mov di, 0x6100          ; ES:DI = buffer
    mov dword [0x6028], 0   ; Counter
.e820_loop:
    mov eax, 0xE820
    mov ecx, 24
    mov edx, 0x534D4150     ; "SMAP"
    int 0x15
    jc .e820_done
    cmp eax, 0x534D4150
    jne .e820_done
    
    add di, 24
    inc dword [0x6028]
    cmp dword [0x6028], 128 ; Limit to 128 entries (imitate Linux E820_MAX_ENTRIES) to prevent buffer overflow
    jae .e820_done
    test ebx, ebx
    jnz .e820_loop
.e820_done:

    ; ============= UNREAL MODE SETUP =============
    mov al, 'U'
    mov dx, 0x3F8
    out dx, al

    ; Re-assert A20 gate safety before Unreal Mode 4GB copying (imitate Linux enable_a20)
    in al, 0x92
    test al, 0x02
    jnz .a20_ok_unreal
    or al, 0x02
    and al, 0xFE
    out 0x92, al
.a20_ok_unreal:

    cli
    lgdt [gdt_desc]     ; Load Flat GDT
    mov eax, cr0
    or al, 1
    mov cr0, eax        ; Enter P-Mode
    jmp $+2             ; Flush pipeline

    mov bx, 0x10        ; Data Segment (4GB Flat)
    mov ds, bx          ; Load DS with 4GB limit
    mov es, bx          ; Load ES with 4GB limit
    mov fs, bx          ; Load FS with 4GB limit
    mov gs, bx          ; Load GS with 4GB limit
    
    and al, 0xFE
    mov cr0, eax        ; Return to Real Mode
    jmp $+2             ; Flush pipeline
    
    ; Setup segment registers for BIOS/Stage2 logic (Base 0, 64KB default)
    ; But FS and GS will retain their 4GB limits from P-Mode cache!
    xor ax, ax
    mov ds, ax
    mov es, ax
    sti

    mov al, 'T'
    mov dx, 0x3F8
    out dx, al

    ; ============= KERNEL LOAD (LBA) =============
    mov dword [kernel_target_ptr], 0x100000 ; Start at 1MB
    mov dword [lba_sector], 4               ; Kernel starts at Sector 4
    
    ; The sector count is injected into Sector 3 (0x83FC)
    mov eax, [0x83FC]
    mov [sectors_to_load], eax

    mov al, 'C'
    mov dx, 0x3F8
    out dx, al

load_loop:
    ; 1. Calculate how many sectors to read (max 64 sectors = 32KB)
    mov eax, [sectors_to_load]
    test eax, eax
    jz load_finished
    
    cmp eax, 64
    jbe .last_chunk
    mov word [dap_count], 64
    jmp .read
.last_chunk:
    mov [dap_count], ax 
    
.read:
    ; 2. Set DAP (Disk Address Packet)
    mov word [dap_segment], 0x1000 ; Into 0x1000:0000 = 0x10000
    mov word [dap_offset], 0x0000
    
    mov eax, [lba_sector]
    mov [dap_lba_low], eax
    ; dap_lba_high is 0
    
    ; 3. BIOS Extended Read
    mov ah, 0x42
    mov dl, [boot_drive]
    mov si, dap_size
    int 0x13
    jc load_err
    
    ; 4. Unreal Mode Burst Copy (from ES:0000 to GS:EDI)
    movzx ecx, word [dap_count]
    imul ecx, 128 ; (sectors * 512) / 4 = sectors * 128 dwords
    
    mov edi, [kernel_target_ptr]
    mov esi, 0x10000 ; Source physical address: ES:0000 = 0x1000:0x0000 = 0x10000
    
.copy_loop:
    mov eax, [esi]
    mov [gs:edi], eax
    add esi, 4
    add edi, 4
    loop .copy_loop

    ; 5. Update iteration state
    movzx eax, word [dap_count]
    add [lba_sector], eax
    sub [sectors_to_load], eax
    
    shl eax, 9 ; Offset = sectors * 512
    add [kernel_target_ptr], eax
    
    ; 6. Heartbeat '+'
    mov al, '+'
    mov dx, 0x3F8
    out dx, al
    
    jmp load_loop

load_finished:
    ; Total loaded: 15000 sectors = 7.5MB
    
    ; Serial trace 'L' (Loaded)
    mov al, 'L'
    mov dx, 0x3F8
    out dx, al

    mov si, msg_load_ok
    call print_string

    ; ============= PMODE SWITCH =============
    ; ============= PMODE SWITCH (Linux pm.c & pmjump.S) =============
    cli

    ; Reset math coprocessor / FPU (imitate Linux pm.c: reset_coprocessor)
    xor al, al
    out 0xF0, al
    out 0xF1, al

    ; Mask all legacy 8259 PIC interrupts before entering PMODE (imitate Linux pm.c: mask_all_interrupts)
    mov al, 0xFF
    out 0xA1, al        ; Mask secondary PIC (IRQs 8-15)
    out 0x21, al        ; Mask primary PIC (IRQs 0-7)

    ; Load Null IDT (imitate Linux pm.c: setup_idt, prevents triple faults on stray real-mode interrupts)
    lidt [null_idt_desc]

    ; Load Flat GDT and flip CR0.PE
    lgdt [gdt_desc]
    mov eax, cr0
    or eax, 1
    mov cr0, eax
    
    jmp dword 0x08:pmode

vesa_failed:
    ; Serial trace 'F' (VESA FAIL)
    mov al, 'F'
    mov dx, 0x3F8
    out dx, al
    jmp $

load_err:
    ; VESA is active, so we just write red pixels to the framebuffer to indicate an error
    mov edi, [0x6000]       ; Framebuffer address saved earlier
    mov edi, [0x600C]       ; Framebuffer address saved earlier at boot_info_t.fb_addr_lo (was incorrectly 0x6000)
    mov ecx, 1024 * 768 / 2
    mov eax, 0xF800F800     ; Red pixels
    rep stosd
    jmp $

; UTILS
print_string:
    lodsb
    or al, al
    jz .done
    mov ah, 0x0E
    int 0x10
    jmp print_string
.done:
    ret

ser_print_string:
    push dx
    push ax
    mov dx, 0x3F8
.ser_loop:
    lodsb
    or al, al
    jz .ser_done
    out dx, al
    jmp .ser_loop
.ser_done:
    pop ax
    pop dx
    ret

boot_drive db 0
sectors_to_load dd 0
kernel_target_ptr dd 0

; Disk Address Packet
align 4
dap_size db 0x10
dap_zero db 0
dap_count dw 0
dap_offset dw 0
dap_segment dw 0
lba_sector:
dap_lba_low dd 0
dap_lba_high dd 0
msg_start db 'S2', 0
msg_load_ok db 'K', 0

align 4
gdt:
    dw 0, 0, 0, 0
    dw 0xFFFF, 0, 0x9A00, 0x00CF
    dw 0xFFFF, 0, 0x9200, 0x00CF
gdt_desc:
    dw $ - gdt - 1
    dd gdt

null_idt_desc:
    dw 0                ; Limit = 0 (Linux setup_idt)
    dd 0                ; Base = 0

mode_info: times 256 db 0

BITS 32
pmode:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    ; Kernel is ALREADY loaded at 0x100000 due to Unreal Mode copy!
    ; Serial trace 'K' (Kernel Jump)
    mov al, 'K'
    mov dx, 0x3F8
    out dx, al

    jmp dword 0x08:0x100000

times 1536-($-$$) db 0
