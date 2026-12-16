[bits 32]
section .text
global _start
extern kernel_main
global kernel_stack_top
global kernel_stack_bottom

_start:
    cli

    ; Check if we're already in long mode (UEFI path)
    mov ecx, 0xC0000080
    rdmsr
    test eax, 0x400
    jnz uefi_entry

    ; ==============================================================
    ; 1. CPU Capability Verification (imitate Linux verify_cpu.S)
    ; ==============================================================
    ; Check if CPUID is supported by toggling EFLAGS.ID (bit 21)
    pushfd
    pop eax
    mov ecx, eax
    xor eax, (1 << 21)
    push eax
    popfd
    pushfd
    pop eax
    push ecx
    popfd              ; Restore original EFLAGS
    xor eax, ecx
    jz .no_cpuid       ; Failed to toggle bit 21 -> CPUID not supported

    ; Check for extended CPUID functions (need at least 0x80000001)
    mov eax, 0x80000000
    cpuid
    cmp eax, 0x80000001
    jb .no_long_mode

    ; Query CPUID 0x80000001 for Long Mode (EDX bit 29) and NX (EDX bit 20)
    mov eax, 0x80000001
    cpuid
    test edx, (1 << 29)
    jz .no_long_mode   ; Long Mode not supported!

    ; Save NX capability flag (bit 20) in EBP for EFER setup
    mov ebp, edx
    and ebp, (1 << 20)

    ; ==============================================================
    ; 2. Setup 64-bit Paging (PML4 -> PDPT -> PD)
    ; ==============================================================
    ; ZERO BSS FIRST (before we fill paging tables in BSS)
    extern _bss_start
    extern _bss_end
    mov edi, _bss_start
    and edi, 0x3FFFFFFF ; Physical address
    mov ecx, _bss_end
    and ecx, 0x3FFFFFFF
    sub ecx, edi
    shr ecx, 2          ; 4 bytes at a time (dwords)
    xor eax, eax
    rep stosd

    ; Link tables (using physical addresses)
    ; Link PML4 -> PDPT
    mov eax, pdpt_table
    and eax, 0x3FFFFFFF
    or eax, 0x03 ; Present, R/W
    mov edi, pml4_table
    and edi, 0x3FFFFFFF
    mov [edi], eax

    ; Link PDPT[0] -> pd_table_low (0 - 1GB identity map)
    mov eax, pd_table_low
    and eax, 0x3FFFFFFF
    or eax, 0x03
    mov edi, pdpt_table
    and edi, 0x3FFFFFFF
    mov [edi], eax

    ; Link PDPT[1] -> pd_table_1 (1GB - 2GB identity map)
    mov eax, pd_table_1
    and eax, 0x3FFFFFFF
    or eax, 0x03
    mov [edi + 1 * 8], eax

    ; Link PDPT[2] -> pd_table_2 (2GB - 3GB identity map)
    mov eax, pd_table_2
    and eax, 0x3FFFFFFF
    or eax, 0x03
    mov [edi + 2 * 8], eax

    ; Link PDPT[3] -> pd_table_high (for 0xC0000000 virtual / 3GB - 4GB)
    mov eax, pd_table_high
    and eax, 0x3FFFFFFF
    or eax, 0x03
    mov [edi + 3 * 8], eax

    ; --- Map 0 - 1GB in pd_table_low (and mirror in pd_table_high for 0xC0000000) ---
    mov ebx, pd_table_low
    and ebx, 0x3FFFFFFF
    mov ecx, pd_table_high
    and ecx, 0x3FFFFFFF
    mov eax, 0x00000083 ; Start at physical 0, Present, RW, 2MB size
    xor edx, edx
.map_1gb:
    mov [ebx + edx * 8], eax
    mov [ecx + edx * 8], eax
    add eax, 0x200000
    inc edx
    cmp edx, 512
    jl .map_1gb

    ; --- Map 1GB - 2GB in pd_table_1 ---
    mov ebx, pd_table_1
    and ebx, 0x3FFFFFFF
    mov eax, 0x40000083 ; Physical 1GB
    xor edx, edx
.map_2gb:
    mov [ebx + edx * 8], eax
    add eax, 0x200000
    inc edx
    cmp edx, 512
    jl .map_2gb

    ; --- Map 2GB - 3GB in pd_table_2 ---
    mov ebx, pd_table_2
    and ebx, 0x3FFFFFFF
    mov eax, 0x80000083 ; Physical 2GB
    xor edx, edx
.map_3gb:
    mov [ebx + edx * 8], eax
    add eax, 0x200000
    inc edx
    cmp edx, 512
    jl .map_3gb

    ; Map LFB (0xE0000000) - Expanded to 16MB (8 entries) in pd_table_high
    mov eax, 0xE0000083
    mov [ecx + 256 * 8], eax
    mov eax, 0xE0200083
    mov [ecx + 257 * 8], eax
    mov eax, 0xE0400083
    mov [ecx + 258 * 8], eax
    mov eax, 0xE0600083
    mov [ecx + 259 * 8], eax
    mov eax, 0xE0800083
    mov [ecx + 260 * 8], eax
    mov eax, 0xE0A00083
    mov [ecx + 261 * 8], eax
    mov eax, 0xE0C00083
    mov [ecx + 262 * 8], eax
    mov eax, 0xE0E00083
    mov [ecx + 263 * 8], eax

    ; Identity map IOAPIC (0xFEC00000) and Local APIC (0xFEE00000) in pd_table_high
    mov eax, 0xFEC00083
    mov [ecx + 502 * 8], eax
    mov eax, 0xFEE00083
    mov [ecx + 503 * 8], eax

    ; Enable PAE, PSE, and SSE
    mov eax, cr4
    or eax, 0x00000630 ; PAE = bit 5, PSE = bit 4, OSFXSR = bit 9, OSXMMEXCPT = bit 10
    mov cr4, eax

    ; Set CR3 to PML4
    mov eax, pml4_table
    and eax, 0x3FFFFFFF
    mov cr3, eax

    ; Enable Long Mode (EFER.LME = 1) and NX (EFER.NXE = 1) if supported
    mov ecx, 0xC0000080
    rdmsr
    or eax, 0x00000100 ; LME = bit 8
    test ebp, ebp
    jz .skip_nx
    or eax, 0x00000800 ; NXE = bit 11
.skip_nx:
    wrmsr

    ; Enable Paging
    mov eax, cr0
    or eax, 0x80010001 ; PG + PE + WP
    mov cr0, eax

    ; Load 64-bit GDT (physical pointer access since EIP implies physical)
    mov eax, gdt64.pointer
    and eax, 0x3FFFFFFF
    lgdt [eax]

    ; Far jump to 64-bit code
    jmp 0x08:long_mode_entry

.no_cpuid:
    mov dx, 0x3F8
    mov al, 'N'
    out dx, al
    mov al, 'C'
    out dx, al
    mov al, 'P'
    out dx, al
    cli
.hang_cpuid:
    hlt
    jmp .hang_cpuid

.no_long_mode:
    mov dx, 0x3F8
    mov al, 'N'
    out dx, al
    mov al, '6'
    out dx, al
    mov al, '4'
    out dx, al
    cli
.hang_long_mode:
    hlt
    jmp .hang_long_mode

[bits 64]
extern _bss_start
extern _bss_end

uefi_entry:
    ; We are already in 64-bit mode. Paging and GDT are set by UEFI stub.
    ; Zero BSS first (same as the 32-bit path) because the flat kernel image
    ; does not carry zeroed .bss and the UEFI stub does not guarantee it.
    ; Use physical addresses: the stub identity-maps the first 1GB.
    cld
    mov rax, _bss_start
    mov rdi, rax
    mov rax, _bss_end
    sub rax, rdi
    mov rcx, rax
    shr rcx, 3          ; 8 bytes at a time (qwords)
    xor rax, rax
    rep stosq

    ; Load the kernel GDT, then reload CS via far return (push selector, push RIP, retfq)
    mov rax, gdt64.pointer
    lgdt [rax]

    push qword 0x08
    lea rax, [rel long_mode_entry]
    push rax
    retfq

long_mode_entry:
    ; Set up segments (canonical 64-bit kernel data descriptors)
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    ; Zero MSR_GS_BASE (MSR 0xC0000101) to sanitize per-CPU base register (imitate Linux head_64.S)
    mov ecx, 0xC0000101
    xor eax, eax
    xor edx, edx
    wrmsr

    ; Set up higher-half stack
    mov rsp, kernel_stack_top

    ; Sanitize RFLAGS (like Haiku OS: push 2 / popfq)
    push qword 2
    popfq

    ; ==============================================================
    ; 3. Minimal Diagnostic Boot IDT (imitate Linux load_stage1_idt)
    ; ==============================================================
    lea rdi, [rel early_idt]
    lea rbx, [rel early_stub_table]
    xor ecx, ecx         ; vector counter 0..31
.init_idt_loop:
    mov rax, [rbx + rcx * 8]
    mov rdx, rax
    shr rdx, 32          ; high 32 bits
    mov word [rdi], ax                  ; offset 0..15
    mov word [rdi + 2], 0x08            ; selector 0x08
    mov byte [rdi + 4], 0               ; IST = 0
    mov byte [rdi + 5], 0x8E            ; Present, Ring 0, Interrupt Gate
    shr eax, 16
    mov word [rdi + 6], ax              ; offset 16..31
    mov dword [rdi + 8], edx            ; offset 32..63
    mov dword [rdi + 12], 0             ; reserved
    add rdi, 16
    inc ecx
    cmp ecx, 32
    jl .init_idt_loop

    lea rax, [rel early_idtr]
    lidt [rax]

    ; ==============================================================
    ; 4. System V AMD64 ABI Parameter Delivery
    ; ==============================================================
    ; RDI = first argument: pointer to boot_info_t (0x6000)
    ; RSI = second argument: 0
    mov rdi, 0x6000
    xor rsi, rsi

    ; Call C Kernel
    mov rax, kernel_main
    call rax

    cli
.hang:
    hlt
    jmp .hang

; Early Exception Stubs (0..31)
%assign vec 0
%rep 32
early_stub_%+vec:
    push qword vec
    jmp early_fault_common
%assign vec vec+1
%endrep

align 8
early_stub_table:
%assign vec 0
%rep 32
    dq early_stub_%+vec
%assign vec vec+1
%endrep

early_fault_common:
    push rax
    push rdx
    push rbx
    push rcx
    mov dx, 0x3F8
    mov al, '!'
    out dx, al
    mov al, 'E'
    out dx, al
    mov al, 'X'
    out dx, al
    mov al, 'C'
    out dx, al
    mov al, ':'
    out dx, al

    ; Vector number is at [rsp + 32] (due to 4 pushes = 32 bytes)
    mov rax, [rsp + 32]

    ; High hex nibble (vector >> 4)
    mov rbx, rax
    shr rbx, 4
    and bl, 0x0F
    cmp bl, 10
    jl .hex1
    add bl, 'A' - 10
    jmp .out1
.hex1:
    add bl, '0'
.out1:
    mov al, bl
    out dx, al

    ; Low hex nibble (vector & 0x0F)
    mov rbx, [rsp + 32]
    and bl, 0x0F
    cmp bl, 10
    jl .hex2
    add bl, 'A' - 10
    jmp .out2
.hex2:
    add bl, '0'
.out2:
    mov al, bl
    out dx, al

    mov al, 10 ; newline '\n'
    out dx, al

    cli
.early_fault_hang:
    hlt
    jmp .early_fault_hang

section .bss
align 4096
pml4_table:
    resb 4096
pdpt_table:
    resb 4096
pd_table_low:
    resb 4096
pd_table_1:
    resb 4096
pd_table_2:
    resb 4096
pd_table_high:
    resb 4096

align 16
early_idt:
    resb 32 * 16

section .data

align 16
early_idtr:
    dw 32 * 16 - 1
    dq early_idt

align 8
gdt64:
    dq 0 ; Null Descriptor
.code: equ $ - gdt64
    ; 64-bit code descriptor: L=1, P=1, DPL=0, Type=RX
    dw 0
    dw 0
    db 0
    db 0x9A
    db 0x20 ; L=1
    db 0
.data: equ $ - gdt64
    ; 64-bit data descriptor: P=1, DPL=0, Type=RW
    dw 0
    dw 0
    db 0
    db 0x92
    db 0
    db 0
.pointer:
    dw $ - gdt64 - 1
    dq gdt64 ; 64-bit LGDT reads a 10-byte operand (limit + 8-byte base)

align 8
uefi_far_jump:
    dq 0          ; offset64 (filled at runtime)
    dw 0x08       ; kernel code selector

section .bss
alignb 16
kernel_stack_bottom:
    resb 65536 ; 64KB Stack
kernel_stack_top:
