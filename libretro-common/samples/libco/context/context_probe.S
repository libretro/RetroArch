#if defined(__aarch64__) && !defined(_WIN32)
.text
.global co_probe
.type co_probe,%function
co_probe:
sub sp,sp,#192
stp x19,x20,[sp,#0]
stp x21,x22,[sp,#16]
stp x23,x24,[sp,#32]
stp x25,x26,[sp,#48]
stp x27,x28,[sp,#64]
stp x29,x30,[sp,#80]
stp d8,d9,[sp,#96]
stp d10,d11,[sp,#112]
stp d12,d13,[sp,#128]
stp d14,d15,[sp,#144]
stp x0,x1,[sp,#160]
add x19,x1,#19
add x20,x1,#20
add x21,x1,#21
add x22,x1,#22
add x23,x1,#23
add x24,x1,#24
add x25,x1,#25
add x26,x1,#26
add x27,x1,#27
add x28,x1,#28
add x29,x1,#29
fmov d8,x1
fmov d9,x1
fmov d10,x1
fmov d11,x1
fmov d12,x1
fmov d13,x1
fmov d14,x1
fmov d15,x1
bl co_switch
ldr x9,[sp,#168]
mov w0,#0
add x10,x9,#19
cmp x19,x10
cset w11,ne
add w0,w0,w11
add x10,x9,#20
cmp x20,x10
cset w11,ne
add w0,w0,w11
add x10,x9,#21
cmp x21,x10
cset w11,ne
add w0,w0,w11
add x10,x9,#22
cmp x22,x10
cset w11,ne
add w0,w0,w11
add x10,x9,#23
cmp x23,x10
cset w11,ne
add w0,w0,w11
add x10,x9,#24
cmp x24,x10
cset w11,ne
add w0,w0,w11
add x10,x9,#25
cmp x25,x10
cset w11,ne
add w0,w0,w11
add x10,x9,#26
cmp x26,x10
cset w11,ne
add w0,w0,w11
add x10,x9,#27
cmp x27,x10
cset w11,ne
add w0,w0,w11
add x10,x9,#28
cmp x28,x10
cset w11,ne
add w0,w0,w11
add x10,x9,#29
cmp x29,x10
cset w11,ne
add w0,w0,w11
fmov x10,d8
cmp x10,x9
cset w11,ne
add w0,w0,w11
fmov x10,d9
cmp x10,x9
cset w11,ne
add w0,w0,w11
fmov x10,d10
cmp x10,x9
cset w11,ne
add w0,w0,w11
fmov x10,d11
cmp x10,x9
cset w11,ne
add w0,w0,w11
fmov x10,d12
cmp x10,x9
cset w11,ne
add w0,w0,w11
fmov x10,d13
cmp x10,x9
cset w11,ne
add w0,w0,w11
fmov x10,d14
cmp x10,x9
cset w11,ne
add w0,w0,w11
fmov x10,d15
cmp x10,x9
cset w11,ne
add w0,w0,w11
ldp d8,d9,[sp,#96]
ldp d10,d11,[sp,#112]
ldp d12,d13,[sp,#128]
ldp d14,d15,[sp,#144]
ldp x19,x20,[sp,#0]
ldp x21,x22,[sp,#16]
ldp x23,x24,[sp,#32]
ldp x25,x26,[sp,#48]
ldp x27,x28,[sp,#64]
ldp x29,x30,[sp,#80]
add sp,sp,#192
ret
.size co_probe,.-co_probe
.section .note.GNU-stack,"",%progbits
#elif defined(__arm__) || defined(__ARM_EABI__)
.text
.align 2
.globl co_probe
.type co_probe,%function
#if defined(__thumb2__)
.syntax unified
.thumb
.thumb_func
#else
.arm
#endif
co_probe:
push {r4,r5,r6,r7,r8,r9,r10,r11,lr}
sub sp,sp,#4
#if defined(__ARM_FP) || (defined(__VFP_FP__) && !defined(__SOFTFP__))
#if defined(__ARM_FP) && !(__ARM_FP & 8)
vpush {s16-s31}
#else
vpush {d8-d15}
#endif
#endif
push {r2,r3}
add r4,r2,#4
add r5,r2,#5
add r6,r2,#6
add r7,r2,#7
add r8,r2,#8
add r9,r2,#9
add r10,r2,#10
add r11,r2,#11
#if defined(__ARM_FP) || (defined(__VFP_FP__) && !defined(__SOFTFP__))
#if defined(__ARM_FP) && !(__ARM_FP & 8)
add r1,r2,#0x18
add r12,r3,#0x28
vmov s16,r1
vmov s17,r12
add r1,r2,#0x19
add r12,r3,#0x29
vmov s18,r1
vmov s19,r12
add r1,r2,#0x1a
add r12,r3,#0x2a
vmov s20,r1
vmov s21,r12
add r1,r2,#0x1b
add r12,r3,#0x2b
vmov s22,r1
vmov s23,r12
add r1,r2,#0x1c
add r12,r3,#0x2c
vmov s24,r1
vmov s25,r12
add r1,r2,#0x1d
add r12,r3,#0x2d
vmov s26,r1
vmov s27,r12
add r1,r2,#0x1e
add r12,r3,#0x2e
vmov s28,r1
vmov s29,r12
add r1,r2,#0x1f
add r12,r3,#0x2f
vmov s30,r1
vmov s31,r12
#else
add r1,r2,#0x18
add r12,r3,#0x28
vmov d8,r1,r12
add r1,r2,#0x19
add r12,r3,#0x29
vmov d9,r1,r12
add r1,r2,#0x1a
add r12,r3,#0x2a
vmov d10,r1,r12
add r1,r2,#0x1b
add r12,r3,#0x2b
vmov d11,r1,r12
add r1,r2,#0x1c
add r12,r3,#0x2c
vmov d12,r1,r12
add r1,r2,#0x1d
add r12,r3,#0x2d
vmov d13,r1,r12
add r1,r2,#0x1e
add r12,r3,#0x2e
vmov d14,r1,r12
add r1,r2,#0x1f
add r12,r3,#0x2f
vmov d15,r1,r12
#endif
#endif
bl co_switch
ldr r1,[sp,#0]
ldr r2,[sp,#4]
mov r0,#0
add r3,r1,#4
cmp r4,r3
beq 1f
add r0,r0,#1
1:
add r3,r1,#5
cmp r5,r3
beq 1f
add r0,r0,#1
1:
add r3,r1,#6
cmp r6,r3
beq 1f
add r0,r0,#1
1:
add r3,r1,#7
cmp r7,r3
beq 1f
add r0,r0,#1
1:
add r3,r1,#8
cmp r8,r3
beq 1f
add r0,r0,#1
1:
add r3,r1,#9
cmp r9,r3
beq 1f
add r0,r0,#1
1:
add r3,r1,#10
cmp r10,r3
beq 1f
add r0,r0,#1
1:
add r3,r1,#11
cmp r11,r3
beq 1f
add r0,r0,#1
1:
#if defined(__ARM_FP) || (defined(__VFP_FP__) && !defined(__SOFTFP__))
#if defined(__ARM_FP) && !(__ARM_FP & 8)
vmov r3,s16
vmov r12,s17
#else
vmov r3,r12,d8
#endif
add lr,r1,#0x18
cmp r3,lr
beq 1f
add r0,r0,#1
1:
add lr,r2,#0x28
cmp r12,lr
beq 1f
add r0,r0,#1
1:
#if defined(__ARM_FP) && !(__ARM_FP & 8)
vmov r3,s18
vmov r12,s19
#else
vmov r3,r12,d9
#endif
add lr,r1,#0x19
cmp r3,lr
beq 1f
add r0,r0,#1
1:
add lr,r2,#0x29
cmp r12,lr
beq 1f
add r0,r0,#1
1:
#if defined(__ARM_FP) && !(__ARM_FP & 8)
vmov r3,s20
vmov r12,s21
#else
vmov r3,r12,d10
#endif
add lr,r1,#0x1a
cmp r3,lr
beq 1f
add r0,r0,#1
1:
add lr,r2,#0x2a
cmp r12,lr
beq 1f
add r0,r0,#1
1:
#if defined(__ARM_FP) && !(__ARM_FP & 8)
vmov r3,s22
vmov r12,s23
#else
vmov r3,r12,d11
#endif
add lr,r1,#0x1b
cmp r3,lr
beq 1f
add r0,r0,#1
1:
add lr,r2,#0x2b
cmp r12,lr
beq 1f
add r0,r0,#1
1:
#if defined(__ARM_FP) && !(__ARM_FP & 8)
vmov r3,s24
vmov r12,s25
#else
vmov r3,r12,d12
#endif
add lr,r1,#0x1c
cmp r3,lr
beq 1f
add r0,r0,#1
1:
add lr,r2,#0x2c
cmp r12,lr
beq 1f
add r0,r0,#1
1:
#if defined(__ARM_FP) && !(__ARM_FP & 8)
vmov r3,s26
vmov r12,s27
#else
vmov r3,r12,d13
#endif
add lr,r1,#0x1d
cmp r3,lr
beq 1f
add r0,r0,#1
1:
add lr,r2,#0x2d
cmp r12,lr
beq 1f
add r0,r0,#1
1:
#if defined(__ARM_FP) && !(__ARM_FP & 8)
vmov r3,s28
vmov r12,s29
#else
vmov r3,r12,d14
#endif
add lr,r1,#0x1e
cmp r3,lr
beq 1f
add r0,r0,#1
1:
add lr,r2,#0x2e
cmp r12,lr
beq 1f
add r0,r0,#1
1:
#if defined(__ARM_FP) && !(__ARM_FP & 8)
vmov r3,s30
vmov r12,s31
#else
vmov r3,r12,d15
#endif
add lr,r1,#0x1f
cmp r3,lr
beq 1f
add r0,r0,#1
1:
add lr,r2,#0x2f
cmp r12,lr
beq 1f
add r0,r0,#1
1:
#endif
add sp,sp,#8
#if defined(__ARM_FP) || (defined(__VFP_FP__) && !defined(__SOFTFP__))
#if defined(__ARM_FP) && !(__ARM_FP & 8)
vpop {s16-s31}
#else
vpop {d8-d15}
#endif
#endif
add sp,sp,#4
pop {r4,r5,r6,r7,r8,r9,r10,r11,lr}
bx lr
.size co_probe,.-co_probe
.section .note.GNU-stack,"",%progbits
#elif defined(__x86_64__) && defined(_WIN32)
.intel_syntax noprefix
.text
.globl co_probe
.def co_probe; .scl 2; .type 32; .endef
.seh_proc co_probe
co_probe:
sub rsp,280
.seh_stackalloc 280
mov [rsp+32],rbp
.seh_savereg rbp,32
mov [rsp+40],rsi
.seh_savereg rsi,40
mov [rsp+48],rdi
.seh_savereg rdi,48
mov [rsp+56],rbx
.seh_savereg rbx,56
mov [rsp+64],r12
.seh_savereg r12,64
mov [rsp+72],r13
.seh_savereg r13,72
mov [rsp+80],r14
.seh_savereg r14,80
mov [rsp+88],r15
.seh_savereg r15,88
movaps [rsp+96],xmm6
.seh_savexmm xmm6,96
movaps [rsp+112],xmm7
.seh_savexmm xmm7,112
movaps [rsp+128],xmm8
.seh_savexmm xmm8,128
movaps [rsp+144],xmm9
.seh_savexmm xmm9,144
movaps [rsp+160],xmm10
.seh_savexmm xmm10,160
movaps [rsp+176],xmm11
.seh_savexmm xmm11,176
movaps [rsp+192],xmm12
.seh_savexmm xmm12,192
movaps [rsp+208],xmm13
.seh_savexmm xmm13,208
movaps [rsp+224],xmm14
.seh_savexmm xmm14,224
movaps [rsp+240],xmm15
.seh_savexmm xmm15,240
.seh_endprologue
mov [rsp+256],rcx
mov [rsp+264],rdx
lea rbp,[rdx+1]
lea rsi,[rdx+2]
lea rdi,[rdx+3]
lea rbx,[rdx+4]
lea r12,[rdx+5]
lea r13,[rdx+6]
lea r14,[rdx+7]
lea r15,[rdx+8]
movq xmm6,rdx
punpcklqdq xmm6,xmm6
movq xmm7,rdx
punpcklqdq xmm7,xmm7
movq xmm8,rdx
punpcklqdq xmm8,xmm8
movq xmm9,rdx
punpcklqdq xmm9,xmm9
movq xmm10,rdx
punpcklqdq xmm10,xmm10
movq xmm11,rdx
punpcklqdq xmm11,xmm11
movq xmm12,rdx
punpcklqdq xmm12,xmm12
movq xmm13,rdx
punpcklqdq xmm13,xmm13
movq xmm14,rdx
punpcklqdq xmm14,xmm14
movq xmm15,rdx
punpcklqdq xmm15,xmm15
call co_switch
mov r9,[rsp+264]
xor eax,eax
lea r10,[r9+1]
cmp rbp,r10
setne r8b
movzx r8d,r8b
add eax,r8d
lea r10,[r9+2]
cmp rsi,r10
setne r8b
movzx r8d,r8b
add eax,r8d
lea r10,[r9+3]
cmp rdi,r10
setne r8b
movzx r8d,r8b
add eax,r8d
lea r10,[r9+4]
cmp rbx,r10
setne r8b
movzx r8d,r8b
add eax,r8d
lea r10,[r9+5]
cmp r12,r10
setne r8b
movzx r8d,r8b
add eax,r8d
lea r10,[r9+6]
cmp r13,r10
setne r8b
movzx r8d,r8b
add eax,r8d
lea r10,[r9+7]
cmp r14,r10
setne r8b
movzx r8d,r8b
add eax,r8d
lea r10,[r9+8]
cmp r15,r10
setne r8b
movzx r8d,r8b
add eax,r8d
movq r10,xmm6
cmp r10,r9
setne r8b
movzx r8d,r8b
add eax,r8d
movhlps xmm0,xmm6
movq r10,xmm0
cmp r10,r9
setne r8b
movzx r8d,r8b
add eax,r8d
movq r10,xmm7
cmp r10,r9
setne r8b
movzx r8d,r8b
add eax,r8d
movhlps xmm0,xmm7
movq r10,xmm0
cmp r10,r9
setne r8b
movzx r8d,r8b
add eax,r8d
movq r10,xmm8
cmp r10,r9
setne r8b
movzx r8d,r8b
add eax,r8d
movhlps xmm0,xmm8
movq r10,xmm0
cmp r10,r9
setne r8b
movzx r8d,r8b
add eax,r8d
movq r10,xmm9
cmp r10,r9
setne r8b
movzx r8d,r8b
add eax,r8d
movhlps xmm0,xmm9
movq r10,xmm0
cmp r10,r9
setne r8b
movzx r8d,r8b
add eax,r8d
movq r10,xmm10
cmp r10,r9
setne r8b
movzx r8d,r8b
add eax,r8d
movhlps xmm0,xmm10
movq r10,xmm0
cmp r10,r9
setne r8b
movzx r8d,r8b
add eax,r8d
movq r10,xmm11
cmp r10,r9
setne r8b
movzx r8d,r8b
add eax,r8d
movhlps xmm0,xmm11
movq r10,xmm0
cmp r10,r9
setne r8b
movzx r8d,r8b
add eax,r8d
movq r10,xmm12
cmp r10,r9
setne r8b
movzx r8d,r8b
add eax,r8d
movhlps xmm0,xmm12
movq r10,xmm0
cmp r10,r9
setne r8b
movzx r8d,r8b
add eax,r8d
movq r10,xmm13
cmp r10,r9
setne r8b
movzx r8d,r8b
add eax,r8d
movhlps xmm0,xmm13
movq r10,xmm0
cmp r10,r9
setne r8b
movzx r8d,r8b
add eax,r8d
movq r10,xmm14
cmp r10,r9
setne r8b
movzx r8d,r8b
add eax,r8d
movhlps xmm0,xmm14
movq r10,xmm0
cmp r10,r9
setne r8b
movzx r8d,r8b
add eax,r8d
movq r10,xmm15
cmp r10,r9
setne r8b
movzx r8d,r8b
add eax,r8d
movhlps xmm0,xmm15
movq r10,xmm0
cmp r10,r9
setne r8b
movzx r8d,r8b
add eax,r8d
movaps xmm6,[rsp+96]
movaps xmm7,[rsp+112]
movaps xmm8,[rsp+128]
movaps xmm9,[rsp+144]
movaps xmm10,[rsp+160]
movaps xmm11,[rsp+176]
movaps xmm12,[rsp+192]
movaps xmm13,[rsp+208]
movaps xmm14,[rsp+224]
movaps xmm15,[rsp+240]
mov rbp,[rsp+32]
mov rsi,[rsp+40]
mov rdi,[rsp+48]
mov rbx,[rsp+56]
mov r12,[rsp+64]
mov r13,[rsp+72]
mov r14,[rsp+80]
mov r15,[rsp+88]
add rsp,280
ret
.seh_endproc
#elif defined(__x86_64__) && !defined(__APPLE__)
.intel_syntax noprefix
.text
.globl co_probe
.type co_probe,@function
co_probe:
sub rsp,72
mov [rsp+0],rbp
mov [rsp+8],rbx
mov [rsp+16],r12
mov [rsp+24],r13
mov [rsp+32],r14
mov [rsp+40],r15
mov [rsp+56],rsi
lea rbp,[rsi+1]
lea rbx,[rsi+2]
lea r12,[rsi+3]
lea r13,[rsi+4]
lea r14,[rsi+5]
lea r15,[rsi+6]
call co_switch
mov r9,[rsp+56]
xor eax,eax
lea r10,[r9+1]
cmp rbp,r10
setne r8b
movzx r8d,r8b
add eax,r8d
lea r10,[r9+2]
cmp rbx,r10
setne r8b
movzx r8d,r8b
add eax,r8d
lea r10,[r9+3]
cmp r12,r10
setne r8b
movzx r8d,r8b
add eax,r8d
lea r10,[r9+4]
cmp r13,r10
setne r8b
movzx r8d,r8b
add eax,r8d
lea r10,[r9+5]
cmp r14,r10
setne r8b
movzx r8d,r8b
add eax,r8d
lea r10,[r9+6]
cmp r15,r10
setne r8b
movzx r8d,r8b
add eax,r8d
mov rbp,[rsp+0]
mov rbx,[rsp+8]
mov r12,[rsp+16]
mov r13,[rsp+24]
mov r14,[rsp+32]
mov r15,[rsp+40]
add rsp,72
ret
.size co_probe,.-co_probe
.section .note.GNU-stack,"",@progbits
.att_syntax prefix
#else
#error Unsupported register fixture target
#endif
