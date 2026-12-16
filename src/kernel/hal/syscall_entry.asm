[BITS 64]
[GLOBAL syscall_entry_asm]
[EXTERN syscall_handler]
[EXTERN kernel_stack_top]

default rel

; 
; Fast syscall entry point (via MSR LSTAR)
;

syscall_entry_asm:
    ; Swap to kernel GS base (for per-CPU data)
    swapgs
    
    ; Save user RSP to gs:24 temporarily
    mov [gs:24], rsp
    mov rsp, [gs:8]
    
    ; Construct registers_t on kernel stack
    push 0x23          ; ss
    push qword [gs:24] ; rsp (user)
    push r11           ; rflags (syscall saves RFLAGS in r11)
    push 0x1B          ; cs (user code segment)
    push rcx           ; rip (syscall saves RIP in rcx)
    push 0             ; err_code
    push 0x88          ; int_no (CPU syscall instruction, distinct from int 0x80)
    
    ; Save general purpose registers
    ; Save general purpose registers
    push rax
    push rcx           ; rcx
    push rdx
    push rbx
    push rbp
    push rsi
    push rdi
    push r8            ; original r8 (5th syscall argument)
    push r9
    push r10
    push r11           ; r11
    push r12
    push r13
    push r14
    push r15
    
    ; Set up arguments for C handler (SysV ABI requires DF=0)
    cld
    mov rdi, rsp
    
    ; Call the C syscall handler
    call syscall_handler
    
    ; Restore regs from returned regs_t pointer (rax)
    mov rsp, rax
    
    ; Pop general purpose registers
    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rdi
    pop rsi
    pop rbp
    pop rbx
    pop rdx
    pop rcx
    pop rax
    
    ; Skip int_no, err_code
    add rsp, 16

    ; Stack now holds exactly the iretq frame: [rip][cs][rflags][rsp][ss]
    ; Swap GS back and return to user mode via iretq (uses frame CS/SS directly)
    swapgs
    iretq

