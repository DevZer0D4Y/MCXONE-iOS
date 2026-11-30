/* run_native(NState *s, void (*fn)(void)): load all registers (except rsp)
 * and flags from *s, call fn (one original instruction + ret), store back.
 * Windows x64 calling convention. */
.intel_syntax noprefix
.text
.globl run_native
run_native:
    push rbx
    push rbp
    push rdi
    push rsi
    push r12
    push r13
    push r14
    push r15
    sub rsp, 0xa8
    vmovdqu [rsp+0x00], xmm6
    vmovdqu [rsp+0x10], xmm7
    vmovdqu [rsp+0x20], xmm8
    vmovdqu [rsp+0x30], xmm9
    vmovdqu [rsp+0x40], xmm10
    vmovdqu [rsp+0x50], xmm11
    vmovdqu [rsp+0x60], xmm12
    vmovdqu [rsp+0x70], xmm13
    vmovdqu [rsp+0x80], xmm14
    vmovdqu [rsp+0x90], xmm15
    mov [rip+g_state], rcx
    mov [rip+g_fn], rdx
    mov rax, rcx
    vmovdqu ymm0, [rax+144+0*32]
    vmovdqu ymm1, [rax+144+1*32]
    vmovdqu ymm2, [rax+144+2*32]
    vmovdqu ymm3, [rax+144+3*32]
    vmovdqu ymm4, [rax+144+4*32]
    vmovdqu ymm5, [rax+144+5*32]
    vmovdqu ymm6, [rax+144+6*32]
    vmovdqu ymm7, [rax+144+7*32]
    vmovdqu ymm8, [rax+144+8*32]
    vmovdqu ymm9, [rax+144+9*32]
    vmovdqu ymm10, [rax+144+10*32]
    vmovdqu ymm11, [rax+144+11*32]
    vmovdqu ymm12, [rax+144+12*32]
    vmovdqu ymm13, [rax+144+13*32]
    vmovdqu ymm14, [rax+144+14*32]
    vmovdqu ymm15, [rax+144+15*32]
    push qword ptr [rax+128]
    popfq
    mov rcx, [rax+8]
    mov rdx, [rax+16]
    mov rbx, [rax+24]
    mov rbp, [rax+40]
    mov rsi, [rax+48]
    mov rdi, [rax+56]
    mov r8,  [rax+64]
    mov r9,  [rax+72]
    mov r10, [rax+80]
    mov r11, [rax+88]
    mov r12, [rax+96]
    mov r13, [rax+104]
    mov r14, [rax+112]
    mov r15, [rax+120]
    mov rax, [rax+0]
    call qword ptr [rip+g_fn]
    pushfq
    push rax
    mov rax, [rip+g_state]
    pop qword ptr [rax+0]
    pop qword ptr [rax+128]
    mov [rax+8], rcx
    mov [rax+16], rdx
    mov [rax+24], rbx
    mov [rax+40], rbp
    mov [rax+48], rsi
    mov [rax+56], rdi
    mov [rax+64], r8
    mov [rax+72], r9
    mov [rax+80], r10
    mov [rax+88], r11
    mov [rax+96], r12
    mov [rax+104], r13
    mov [rax+112], r14
    mov [rax+120], r15
    vmovdqu [rax+144+0*32], ymm0
    vmovdqu [rax+144+1*32], ymm1
    vmovdqu [rax+144+2*32], ymm2
    vmovdqu [rax+144+3*32], ymm3
    vmovdqu [rax+144+4*32], ymm4
    vmovdqu [rax+144+5*32], ymm5
    vmovdqu [rax+144+6*32], ymm6
    vmovdqu [rax+144+7*32], ymm7
    vmovdqu [rax+144+8*32], ymm8
    vmovdqu [rax+144+9*32], ymm9
    vmovdqu [rax+144+10*32], ymm10
    vmovdqu [rax+144+11*32], ymm11
    vmovdqu [rax+144+12*32], ymm12
    vmovdqu [rax+144+13*32], ymm13
    vmovdqu [rax+144+14*32], ymm14
    vmovdqu [rax+144+15*32], ymm15
    vmovdqu xmm6, [rsp+0x00]
    vmovdqu xmm7, [rsp+0x10]
    vmovdqu xmm8, [rsp+0x20]
    vmovdqu xmm9, [rsp+0x30]
    vmovdqu xmm10, [rsp+0x40]
    vmovdqu xmm11, [rsp+0x50]
    vmovdqu xmm12, [rsp+0x60]
    vmovdqu xmm13, [rsp+0x70]
    vmovdqu xmm14, [rsp+0x80]
    vmovdqu xmm15, [rsp+0x90]
    vzeroupper
    add rsp, 0xa8
    pop r15
    pop r14
    pop r13
    pop r12
    pop rsi
    pop rdi
    pop rbp
    pop rbx
    ret

.data
.globl g_state
g_state: .quad 0
g_fn: .quad 0
