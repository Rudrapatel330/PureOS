[BITS 64]
[GLOBAL _start]
[EXTERN main]
[EXTERN exit]

section .text
_start:
    ; Standard userland entry
    xor rbp, rbp

    ; SysV AMD64 ABI entry:
    ; [rsp] = argc
    ; [rsp + 8] = argv[0]
    ; envp follows argv NULL terminator
    mov rdi, [rsp]              ; argc
    lea rsi, [rsp + 8]          ; argv
    lea rdx, [rsi + rdi*8 + 8]  ; envp (after argv NULL)

    ; 16-byte stack alignment before call
    and rsp, -16

    ; Call main(argc, argv, envp)
    call main

    ; If main returns, call exit(rax)
    mov rdi, rax
    call exit

    ; Should never reach here
    hlt

[GLOBAL __pure_clone]
[GLOBAL clone]

__pure_clone:
clone:
    ; int clone(int (*fn)(void *), void *child_stack, int flags, void *arg, int *ptid, void *tls, int *ctid)
    ; SysV ABI: rdi=fn, rsi=child_stack, rdx=flags, rcx=arg, r8=ptid, r9=tls, [rsp+8]=ctid
    test rdi, rdi
    jz .err
    test rsi, rsi
    jz .err

    ; Align child_stack down to 16 bytes and push arg, then fn
    and rsi, -16
    sub rsi, 16
    mov [rsi], rdi        ; [child_stack] = fn
    mov [rsi + 8], rcx    ; [child_stack + 8] = arg

    ; Save callee-saved registers
    push rbx
    push rbp

    ; Syscall convention for int 0x80:
    ; rax = 38 (SYS_CLONE)
    ; rbx = flags
    ; rcx = child_stack (pointing to [fn, arg])
    ; rdx = ptid
    ; rsi = ctid ([rsp + 24])
    ; rdi = tls (r9)

    mov rax, 38
    mov rbx, rdx
    mov rcx, rsi
    mov rdx, r8
    mov rsi, [rsp + 24]
    mov rdi, r9

    int 0x80

    test rax, rax
    jz .child_thread

    ; Parent thread returns child TID
    pop rbp
    pop rbx
    ret

.child_thread:
    ; Child thread entry
    xor rbp, rbp
    pop rax               ; fn
    pop rdi               ; arg
    call rax              ; fn(arg)

    ; Thread finished: exit(rax)
    mov rbx, rax
    mov rax, 0            ; SYS_EXIT
    int 0x80
    hlt

.err:
    mov rax, -1
    ret
