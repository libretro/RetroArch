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
#elif (defined(__powerpc64__) || defined(_ARCH_PPC64)) && defined(_CALL_ELF) && _CALL_ELF == 2
.text
.align 4
.globl co_probe
.type co_probe,@function
co_probe:
0:
addis 2,12,.TOC.-0b@ha
addi 2,2,.TOC.-0b@l
.localentry co_probe,.-co_probe
mflr 0
std 0,16(1)
stdu 1,-544(1)
std 2,24(1)
std 4,32(1)
mfcr 0
stw 0,40(1)
std 14,64(1)
std 15,72(1)
std 16,80(1)
std 17,88(1)
std 18,96(1)
std 19,104(1)
std 20,112(1)
std 21,120(1)
std 22,128(1)
std 23,136(1)
std 24,144(1)
std 25,152(1)
std 26,160(1)
std 27,168(1)
std 28,176(1)
std 29,184(1)
std 30,192(1)
std 31,200(1)
#if !defined(_SOFT_FLOAT) && !defined(__NO_FPRS__)
stfd 14,208(1)
stfd 15,216(1)
stfd 16,224(1)
stfd 17,232(1)
stfd 18,240(1)
stfd 19,248(1)
stfd 20,256(1)
stfd 21,264(1)
stfd 22,272(1)
stfd 23,280(1)
stfd 24,288(1)
stfd 25,296(1)
stfd 26,304(1)
stfd 27,312(1)
stfd 28,320(1)
stfd 29,328(1)
stfd 30,336(1)
stfd 31,344(1)
#endif
#if defined(__ALTIVEC__) || defined(__VSX__)
li 5,352
stvx 20,1,5
li 5,368
stvx 21,1,5
li 5,384
stvx 22,1,5
li 5,400
stvx 23,1,5
li 5,416
stvx 24,1,5
li 5,432
stvx 25,1,5
li 5,448
stvx 26,1,5
li 5,464
stvx 27,1,5
li 5,480
stvx 28,1,5
li 5,496
stvx 29,1,5
li 5,512
stvx 30,1,5
li 5,528
stvx 31,1,5
#endif
addi 14,4,14
addi 15,4,15
addi 16,4,16
addi 17,4,17
addi 18,4,18
addi 19,4,19
addi 20,4,20
addi 21,4,21
addi 22,4,22
addi 23,4,23
addi 24,4,24
addi 25,4,25
addi 26,4,26
addi 27,4,27
addi 28,4,28
addi 29,4,29
addi 30,4,30
addi 31,4,31
#if !defined(_SOFT_FLOAT) && !defined(__NO_FPRS__)
addi 6,4,0x10e
std 6,48(1)
lfd 14,48(1)
addi 6,4,0x10f
std 6,48(1)
lfd 15,48(1)
addi 6,4,0x110
std 6,48(1)
lfd 16,48(1)
addi 6,4,0x111
std 6,48(1)
lfd 17,48(1)
addi 6,4,0x112
std 6,48(1)
lfd 18,48(1)
addi 6,4,0x113
std 6,48(1)
lfd 19,48(1)
addi 6,4,0x114
std 6,48(1)
lfd 20,48(1)
addi 6,4,0x115
std 6,48(1)
lfd 21,48(1)
addi 6,4,0x116
std 6,48(1)
lfd 22,48(1)
addi 6,4,0x117
std 6,48(1)
lfd 23,48(1)
addi 6,4,0x118
std 6,48(1)
lfd 24,48(1)
addi 6,4,0x119
std 6,48(1)
lfd 25,48(1)
addi 6,4,0x11a
std 6,48(1)
lfd 26,48(1)
addi 6,4,0x11b
std 6,48(1)
lfd 27,48(1)
addi 6,4,0x11c
std 6,48(1)
lfd 28,48(1)
addi 6,4,0x11d
std 6,48(1)
lfd 29,48(1)
addi 6,4,0x11e
std 6,48(1)
lfd 30,48(1)
addi 6,4,0x11f
std 6,48(1)
lfd 31,48(1)
#endif
#if defined(__ALTIVEC__) || defined(__VSX__)
li 5,48
addi 6,4,0x214
addi 7,4,0x314
std 6,48(1)
std 7,56(1)
lvx 20,1,5
addi 6,4,0x215
addi 7,4,0x315
std 6,48(1)
std 7,56(1)
lvx 21,1,5
addi 6,4,0x216
addi 7,4,0x316
std 6,48(1)
std 7,56(1)
lvx 22,1,5
addi 6,4,0x217
addi 7,4,0x317
std 6,48(1)
std 7,56(1)
lvx 23,1,5
addi 6,4,0x218
addi 7,4,0x318
std 6,48(1)
std 7,56(1)
lvx 24,1,5
addi 6,4,0x219
addi 7,4,0x319
std 6,48(1)
std 7,56(1)
lvx 25,1,5
addi 6,4,0x21a
addi 7,4,0x31a
std 6,48(1)
std 7,56(1)
lvx 26,1,5
addi 6,4,0x21b
addi 7,4,0x31b
std 6,48(1)
std 7,56(1)
lvx 27,1,5
addi 6,4,0x21c
addi 7,4,0x31c
std 6,48(1)
std 7,56(1)
lvx 28,1,5
addi 6,4,0x21d
addi 7,4,0x31d
std 6,48(1)
std 7,56(1)
lvx 29,1,5
addi 6,4,0x21e
addi 7,4,0x31e
std 6,48(1)
std 7,56(1)
lvx 30,1,5
addi 6,4,0x21f
addi 7,4,0x31f
std 6,48(1)
std 7,56(1)
lvx 31,1,5
#endif
mtcrf 0x38,4
bl co_switch
nop
ld 9,32(1)
li 3,0
mfcr 6
lis 7,0x00ff
ori 7,7,0xf000
and 6,6,7
and 8,9,7
cmpd 6,8
beq 1f
addi 3,3,1
1:
ld 6,24(1)
cmpd 2,6
beq 1f
addi 3,3,1
1:
addi 7,9,14
cmpd 14,7
beq 1f
addi 3,3,1
1:
addi 7,9,15
cmpd 15,7
beq 1f
addi 3,3,1
1:
addi 7,9,16
cmpd 16,7
beq 1f
addi 3,3,1
1:
addi 7,9,17
cmpd 17,7
beq 1f
addi 3,3,1
1:
addi 7,9,18
cmpd 18,7
beq 1f
addi 3,3,1
1:
addi 7,9,19
cmpd 19,7
beq 1f
addi 3,3,1
1:
addi 7,9,20
cmpd 20,7
beq 1f
addi 3,3,1
1:
addi 7,9,21
cmpd 21,7
beq 1f
addi 3,3,1
1:
addi 7,9,22
cmpd 22,7
beq 1f
addi 3,3,1
1:
addi 7,9,23
cmpd 23,7
beq 1f
addi 3,3,1
1:
addi 7,9,24
cmpd 24,7
beq 1f
addi 3,3,1
1:
addi 7,9,25
cmpd 25,7
beq 1f
addi 3,3,1
1:
addi 7,9,26
cmpd 26,7
beq 1f
addi 3,3,1
1:
addi 7,9,27
cmpd 27,7
beq 1f
addi 3,3,1
1:
addi 7,9,28
cmpd 28,7
beq 1f
addi 3,3,1
1:
addi 7,9,29
cmpd 29,7
beq 1f
addi 3,3,1
1:
addi 7,9,30
cmpd 30,7
beq 1f
addi 3,3,1
1:
addi 7,9,31
cmpd 31,7
beq 1f
addi 3,3,1
1:
#if !defined(_SOFT_FLOAT) && !defined(__NO_FPRS__)
stfd 14,48(1)
ld 6,48(1)
addi 7,9,0x10e
cmpd 6,7
beq 1f
addi 3,3,1
1:
stfd 15,48(1)
ld 6,48(1)
addi 7,9,0x10f
cmpd 6,7
beq 1f
addi 3,3,1
1:
stfd 16,48(1)
ld 6,48(1)
addi 7,9,0x110
cmpd 6,7
beq 1f
addi 3,3,1
1:
stfd 17,48(1)
ld 6,48(1)
addi 7,9,0x111
cmpd 6,7
beq 1f
addi 3,3,1
1:
stfd 18,48(1)
ld 6,48(1)
addi 7,9,0x112
cmpd 6,7
beq 1f
addi 3,3,1
1:
stfd 19,48(1)
ld 6,48(1)
addi 7,9,0x113
cmpd 6,7
beq 1f
addi 3,3,1
1:
stfd 20,48(1)
ld 6,48(1)
addi 7,9,0x114
cmpd 6,7
beq 1f
addi 3,3,1
1:
stfd 21,48(1)
ld 6,48(1)
addi 7,9,0x115
cmpd 6,7
beq 1f
addi 3,3,1
1:
stfd 22,48(1)
ld 6,48(1)
addi 7,9,0x116
cmpd 6,7
beq 1f
addi 3,3,1
1:
stfd 23,48(1)
ld 6,48(1)
addi 7,9,0x117
cmpd 6,7
beq 1f
addi 3,3,1
1:
stfd 24,48(1)
ld 6,48(1)
addi 7,9,0x118
cmpd 6,7
beq 1f
addi 3,3,1
1:
stfd 25,48(1)
ld 6,48(1)
addi 7,9,0x119
cmpd 6,7
beq 1f
addi 3,3,1
1:
stfd 26,48(1)
ld 6,48(1)
addi 7,9,0x11a
cmpd 6,7
beq 1f
addi 3,3,1
1:
stfd 27,48(1)
ld 6,48(1)
addi 7,9,0x11b
cmpd 6,7
beq 1f
addi 3,3,1
1:
stfd 28,48(1)
ld 6,48(1)
addi 7,9,0x11c
cmpd 6,7
beq 1f
addi 3,3,1
1:
stfd 29,48(1)
ld 6,48(1)
addi 7,9,0x11d
cmpd 6,7
beq 1f
addi 3,3,1
1:
stfd 30,48(1)
ld 6,48(1)
addi 7,9,0x11e
cmpd 6,7
beq 1f
addi 3,3,1
1:
stfd 31,48(1)
ld 6,48(1)
addi 7,9,0x11f
cmpd 6,7
beq 1f
addi 3,3,1
1:
#endif
#if defined(__ALTIVEC__) || defined(__VSX__)
li 5,48
stvx 20,1,5
ld 6,48(1)
addi 7,9,0x214
cmpd 6,7
beq 1f
addi 3,3,1
1:
ld 6,56(1)
addi 7,9,0x314
cmpd 6,7
beq 1f
addi 3,3,1
1:
stvx 21,1,5
ld 6,48(1)
addi 7,9,0x215
cmpd 6,7
beq 1f
addi 3,3,1
1:
ld 6,56(1)
addi 7,9,0x315
cmpd 6,7
beq 1f
addi 3,3,1
1:
stvx 22,1,5
ld 6,48(1)
addi 7,9,0x216
cmpd 6,7
beq 1f
addi 3,3,1
1:
ld 6,56(1)
addi 7,9,0x316
cmpd 6,7
beq 1f
addi 3,3,1
1:
stvx 23,1,5
ld 6,48(1)
addi 7,9,0x217
cmpd 6,7
beq 1f
addi 3,3,1
1:
ld 6,56(1)
addi 7,9,0x317
cmpd 6,7
beq 1f
addi 3,3,1
1:
stvx 24,1,5
ld 6,48(1)
addi 7,9,0x218
cmpd 6,7
beq 1f
addi 3,3,1
1:
ld 6,56(1)
addi 7,9,0x318
cmpd 6,7
beq 1f
addi 3,3,1
1:
stvx 25,1,5
ld 6,48(1)
addi 7,9,0x219
cmpd 6,7
beq 1f
addi 3,3,1
1:
ld 6,56(1)
addi 7,9,0x319
cmpd 6,7
beq 1f
addi 3,3,1
1:
stvx 26,1,5
ld 6,48(1)
addi 7,9,0x21a
cmpd 6,7
beq 1f
addi 3,3,1
1:
ld 6,56(1)
addi 7,9,0x31a
cmpd 6,7
beq 1f
addi 3,3,1
1:
stvx 27,1,5
ld 6,48(1)
addi 7,9,0x21b
cmpd 6,7
beq 1f
addi 3,3,1
1:
ld 6,56(1)
addi 7,9,0x31b
cmpd 6,7
beq 1f
addi 3,3,1
1:
stvx 28,1,5
ld 6,48(1)
addi 7,9,0x21c
cmpd 6,7
beq 1f
addi 3,3,1
1:
ld 6,56(1)
addi 7,9,0x31c
cmpd 6,7
beq 1f
addi 3,3,1
1:
stvx 29,1,5
ld 6,48(1)
addi 7,9,0x21d
cmpd 6,7
beq 1f
addi 3,3,1
1:
ld 6,56(1)
addi 7,9,0x31d
cmpd 6,7
beq 1f
addi 3,3,1
1:
stvx 30,1,5
ld 6,48(1)
addi 7,9,0x21e
cmpd 6,7
beq 1f
addi 3,3,1
1:
ld 6,56(1)
addi 7,9,0x31e
cmpd 6,7
beq 1f
addi 3,3,1
1:
stvx 31,1,5
ld 6,48(1)
addi 7,9,0x21f
cmpd 6,7
beq 1f
addi 3,3,1
1:
ld 6,56(1)
addi 7,9,0x31f
cmpd 6,7
beq 1f
addi 3,3,1
1:
#endif
#if defined(__ALTIVEC__) || defined(__VSX__)
li 5,352
lvx 20,1,5
li 5,368
lvx 21,1,5
li 5,384
lvx 22,1,5
li 5,400
lvx 23,1,5
li 5,416
lvx 24,1,5
li 5,432
lvx 25,1,5
li 5,448
lvx 26,1,5
li 5,464
lvx 27,1,5
li 5,480
lvx 28,1,5
li 5,496
lvx 29,1,5
li 5,512
lvx 30,1,5
li 5,528
lvx 31,1,5
#endif
#if !defined(_SOFT_FLOAT) && !defined(__NO_FPRS__)
lfd 14,208(1)
lfd 15,216(1)
lfd 16,224(1)
lfd 17,232(1)
lfd 18,240(1)
lfd 19,248(1)
lfd 20,256(1)
lfd 21,264(1)
lfd 22,272(1)
lfd 23,280(1)
lfd 24,288(1)
lfd 25,296(1)
lfd 26,304(1)
lfd 27,312(1)
lfd 28,320(1)
lfd 29,328(1)
lfd 30,336(1)
lfd 31,344(1)
#endif
ld 14,64(1)
ld 15,72(1)
ld 16,80(1)
ld 17,88(1)
ld 18,96(1)
ld 19,104(1)
ld 20,112(1)
ld 21,120(1)
ld 22,128(1)
ld 23,136(1)
ld 24,144(1)
ld 25,152(1)
ld 26,160(1)
ld 27,168(1)
ld 28,176(1)
ld 29,184(1)
ld 30,192(1)
ld 31,200(1)
lwz 0,40(1)
mtcrf 0x38,0
ld 2,24(1)
addi 1,1,544
ld 0,16(1)
mtlr 0
blr
.size co_probe,.-co_probe
.section .note.GNU-stack,"",@progbits
#elif defined(__riscv) && __riscv_xlen == 64
.text
.align 2
.globl co_probe
.type co_probe,@function
co_probe:
addi sp,sp,-208
sd ra,0(sp)
sd a1,8(sp)
sd s0,16(sp)
sd s1,24(sp)
sd s2,32(sp)
sd s3,40(sp)
sd s4,48(sp)
sd s5,56(sp)
sd s6,64(sp)
sd s7,72(sp)
sd s8,80(sp)
sd s9,88(sp)
sd s10,96(sp)
sd s11,104(sp)
#if defined(__riscv_flen) && __riscv_flen == 64
fsd fs0,112(sp)
fsd fs1,120(sp)
fsd fs2,128(sp)
fsd fs3,136(sp)
fsd fs4,144(sp)
fsd fs5,152(sp)
fsd fs6,160(sp)
fsd fs7,168(sp)
fsd fs8,176(sp)
fsd fs9,184(sp)
fsd fs10,192(sp)
fsd fs11,200(sp)
#endif
addi s0,a1,1
addi s1,a1,2
addi s2,a1,3
addi s3,a1,4
addi s4,a1,5
addi s5,a1,6
addi s6,a1,7
addi s7,a1,8
addi s8,a1,9
addi s9,a1,10
addi s10,a1,11
addi s11,a1,12
#if defined(__riscv_flen) && __riscv_flen == 64
addi t0,a1,0x100
fmv.d.x fs0,t0
addi t0,a1,0x101
fmv.d.x fs1,t0
addi t0,a1,0x102
fmv.d.x fs2,t0
addi t0,a1,0x103
fmv.d.x fs3,t0
addi t0,a1,0x104
fmv.d.x fs4,t0
addi t0,a1,0x105
fmv.d.x fs5,t0
addi t0,a1,0x106
fmv.d.x fs6,t0
addi t0,a1,0x107
fmv.d.x fs7,t0
addi t0,a1,0x108
fmv.d.x fs8,t0
addi t0,a1,0x109
fmv.d.x fs9,t0
addi t0,a1,0x10a
fmv.d.x fs10,t0
addi t0,a1,0x10b
fmv.d.x fs11,t0
#endif
call co_switch
ld t2,8(sp)
li a0,0
addi t0,t2,1
xor t1,s0,t0
snez t1,t1
add a0,a0,t1
addi t0,t2,2
xor t1,s1,t0
snez t1,t1
add a0,a0,t1
addi t0,t2,3
xor t1,s2,t0
snez t1,t1
add a0,a0,t1
addi t0,t2,4
xor t1,s3,t0
snez t1,t1
add a0,a0,t1
addi t0,t2,5
xor t1,s4,t0
snez t1,t1
add a0,a0,t1
addi t0,t2,6
xor t1,s5,t0
snez t1,t1
add a0,a0,t1
addi t0,t2,7
xor t1,s6,t0
snez t1,t1
add a0,a0,t1
addi t0,t2,8
xor t1,s7,t0
snez t1,t1
add a0,a0,t1
addi t0,t2,9
xor t1,s8,t0
snez t1,t1
add a0,a0,t1
addi t0,t2,10
xor t1,s9,t0
snez t1,t1
add a0,a0,t1
addi t0,t2,11
xor t1,s10,t0
snez t1,t1
add a0,a0,t1
addi t0,t2,12
xor t1,s11,t0
snez t1,t1
add a0,a0,t1
#if defined(__riscv_flen) && __riscv_flen == 64
addi t0,t2,0x100
fmv.x.d t1,fs0
xor t1,t1,t0
snez t1,t1
add a0,a0,t1
addi t0,t2,0x101
fmv.x.d t1,fs1
xor t1,t1,t0
snez t1,t1
add a0,a0,t1
addi t0,t2,0x102
fmv.x.d t1,fs2
xor t1,t1,t0
snez t1,t1
add a0,a0,t1
addi t0,t2,0x103
fmv.x.d t1,fs3
xor t1,t1,t0
snez t1,t1
add a0,a0,t1
addi t0,t2,0x104
fmv.x.d t1,fs4
xor t1,t1,t0
snez t1,t1
add a0,a0,t1
addi t0,t2,0x105
fmv.x.d t1,fs5
xor t1,t1,t0
snez t1,t1
add a0,a0,t1
addi t0,t2,0x106
fmv.x.d t1,fs6
xor t1,t1,t0
snez t1,t1
add a0,a0,t1
addi t0,t2,0x107
fmv.x.d t1,fs7
xor t1,t1,t0
snez t1,t1
add a0,a0,t1
addi t0,t2,0x108
fmv.x.d t1,fs8
xor t1,t1,t0
snez t1,t1
add a0,a0,t1
addi t0,t2,0x109
fmv.x.d t1,fs9
xor t1,t1,t0
snez t1,t1
add a0,a0,t1
addi t0,t2,0x10a
fmv.x.d t1,fs10
xor t1,t1,t0
snez t1,t1
add a0,a0,t1
addi t0,t2,0x10b
fmv.x.d t1,fs11
xor t1,t1,t0
snez t1,t1
add a0,a0,t1
#endif
#if defined(__riscv_flen) && __riscv_flen == 64
fld fs0,112(sp)
fld fs1,120(sp)
fld fs2,128(sp)
fld fs3,136(sp)
fld fs4,144(sp)
fld fs5,152(sp)
fld fs6,160(sp)
fld fs7,168(sp)
fld fs8,176(sp)
fld fs9,184(sp)
fld fs10,192(sp)
fld fs11,200(sp)
#endif
ld s0,16(sp)
ld s1,24(sp)
ld s2,32(sp)
ld s3,40(sp)
ld s4,48(sp)
ld s5,56(sp)
ld s6,64(sp)
ld s7,72(sp)
ld s8,80(sp)
ld s9,88(sp)
ld s10,96(sp)
ld s11,104(sp)
ld ra,0(sp)
addi sp,sp,208
ret
.size co_probe,.-co_probe
.section .note.GNU-stack,"",@progbits
#elif defined(__s390x__)
.text
.align 8
.globl co_probe
.type co_probe,@function
co_probe:
stmg %r6,%r15,48(%r15)
lgr %r1,%r15
aghi %r15,-240
stg %r1,0(%r15)
stg %r3,160(%r15)
#if !defined(__SOFT_FLOAT)
std %f8,176(%r15)
std %f9,184(%r15)
std %f10,192(%r15)
std %f11,200(%r15)
std %f12,208(%r15)
std %f13,216(%r15)
std %f14,224(%r15)
std %f15,232(%r15)
#endif
lgr %r6,%r3
aghi %r6,6
lgr %r7,%r3
aghi %r7,7
lgr %r8,%r3
aghi %r8,8
lgr %r9,%r3
aghi %r9,9
lgr %r10,%r3
aghi %r10,10
lgr %r11,%r3
aghi %r11,11
lgr %r12,%r3
aghi %r12,12
lgr %r13,%r3
aghi %r13,13
#if !defined(__SOFT_FLOAT)
lgr %r1,%r3
aghi %r1,0x108
stg %r1,168(%r15)
ld %f8,168(%r15)
lgr %r1,%r3
aghi %r1,0x109
stg %r1,168(%r15)
ld %f9,168(%r15)
lgr %r1,%r3
aghi %r1,0x10a
stg %r1,168(%r15)
ld %f10,168(%r15)
lgr %r1,%r3
aghi %r1,0x10b
stg %r1,168(%r15)
ld %f11,168(%r15)
lgr %r1,%r3
aghi %r1,0x10c
stg %r1,168(%r15)
ld %f12,168(%r15)
lgr %r1,%r3
aghi %r1,0x10d
stg %r1,168(%r15)
ld %f13,168(%r15)
lgr %r1,%r3
aghi %r1,0x10e
stg %r1,168(%r15)
ld %f14,168(%r15)
lgr %r1,%r3
aghi %r1,0x10f
stg %r1,168(%r15)
ld %f15,168(%r15)
#endif
brasl %r14,co_switch
lg %r4,160(%r15)
lghi %r2,0
lgr %r1,%r4
aghi %r1,6
cgr %r6,%r1
je 1f
aghi %r2,1
1:
lgr %r1,%r4
aghi %r1,7
cgr %r7,%r1
je 1f
aghi %r2,1
1:
lgr %r1,%r4
aghi %r1,8
cgr %r8,%r1
je 1f
aghi %r2,1
1:
lgr %r1,%r4
aghi %r1,9
cgr %r9,%r1
je 1f
aghi %r2,1
1:
lgr %r1,%r4
aghi %r1,10
cgr %r10,%r1
je 1f
aghi %r2,1
1:
lgr %r1,%r4
aghi %r1,11
cgr %r11,%r1
je 1f
aghi %r2,1
1:
lgr %r1,%r4
aghi %r1,12
cgr %r12,%r1
je 1f
aghi %r2,1
1:
lgr %r1,%r4
aghi %r1,13
cgr %r13,%r1
je 1f
aghi %r2,1
1:
#if !defined(__SOFT_FLOAT)
std %f8,168(%r15)
lg %r5,168(%r15)
lgr %r1,%r4
aghi %r1,0x108
cgr %r5,%r1
je 1f
aghi %r2,1
1:
std %f9,168(%r15)
lg %r5,168(%r15)
lgr %r1,%r4
aghi %r1,0x109
cgr %r5,%r1
je 1f
aghi %r2,1
1:
std %f10,168(%r15)
lg %r5,168(%r15)
lgr %r1,%r4
aghi %r1,0x10a
cgr %r5,%r1
je 1f
aghi %r2,1
1:
std %f11,168(%r15)
lg %r5,168(%r15)
lgr %r1,%r4
aghi %r1,0x10b
cgr %r5,%r1
je 1f
aghi %r2,1
1:
std %f12,168(%r15)
lg %r5,168(%r15)
lgr %r1,%r4
aghi %r1,0x10c
cgr %r5,%r1
je 1f
aghi %r2,1
1:
std %f13,168(%r15)
lg %r5,168(%r15)
lgr %r1,%r4
aghi %r1,0x10d
cgr %r5,%r1
je 1f
aghi %r2,1
1:
std %f14,168(%r15)
lg %r5,168(%r15)
lgr %r1,%r4
aghi %r1,0x10e
cgr %r5,%r1
je 1f
aghi %r2,1
1:
std %f15,168(%r15)
lg %r5,168(%r15)
lgr %r1,%r4
aghi %r1,0x10f
cgr %r5,%r1
je 1f
aghi %r2,1
1:
ld %f8,176(%r15)
ld %f9,184(%r15)
ld %f10,192(%r15)
ld %f11,200(%r15)
ld %f12,208(%r15)
ld %f13,216(%r15)
ld %f14,224(%r15)
ld %f15,232(%r15)
#endif
lmg %r6,%r15,288(%r15)
br %r14
.size co_probe,.-co_probe
.section .note.GNU-stack,"",@progbits
#elif defined(__loongarch_lp64)
.text
.align 2
.globl co_probe
.type co_probe,@function
co_probe:
addi.d $sp,$sp,-160
st.d $ra,$sp,0
st.d $a1,$sp,8
st.d $fp,$sp,16
st.d $s0,$sp,24
st.d $s1,$sp,32
st.d $s2,$sp,40
st.d $s3,$sp,48
st.d $s4,$sp,56
st.d $s5,$sp,64
st.d $s6,$sp,72
st.d $s7,$sp,80
st.d $s8,$sp,88
#if defined(__loongarch_frlen) && __loongarch_frlen == 64
fst.d $fs0,$sp,96
fst.d $fs1,$sp,104
fst.d $fs2,$sp,112
fst.d $fs3,$sp,120
fst.d $fs4,$sp,128
fst.d $fs5,$sp,136
fst.d $fs6,$sp,144
fst.d $fs7,$sp,152
#endif
addi.d $fp,$a1,1
addi.d $s0,$a1,2
addi.d $s1,$a1,3
addi.d $s2,$a1,4
addi.d $s3,$a1,5
addi.d $s4,$a1,6
addi.d $s5,$a1,7
addi.d $s6,$a1,8
addi.d $s7,$a1,9
addi.d $s8,$a1,10
#if defined(__loongarch_frlen) && __loongarch_frlen == 64
addi.d $t0,$a1,0x100
movgr2fr.d $fs0,$t0
addi.d $t0,$a1,0x101
movgr2fr.d $fs1,$t0
addi.d $t0,$a1,0x102
movgr2fr.d $fs2,$t0
addi.d $t0,$a1,0x103
movgr2fr.d $fs3,$t0
addi.d $t0,$a1,0x104
movgr2fr.d $fs4,$t0
addi.d $t0,$a1,0x105
movgr2fr.d $fs5,$t0
addi.d $t0,$a1,0x106
movgr2fr.d $fs6,$t0
addi.d $t0,$a1,0x107
movgr2fr.d $fs7,$t0
#endif
bl co_switch
ld.d $t2,$sp,8
move $a0,$zero
addi.d $t0,$t2,1
xor $t1,$fp,$t0
sltu $t1,$zero,$t1
add.d $a0,$a0,$t1
addi.d $t0,$t2,2
xor $t1,$s0,$t0
sltu $t1,$zero,$t1
add.d $a0,$a0,$t1
addi.d $t0,$t2,3
xor $t1,$s1,$t0
sltu $t1,$zero,$t1
add.d $a0,$a0,$t1
addi.d $t0,$t2,4
xor $t1,$s2,$t0
sltu $t1,$zero,$t1
add.d $a0,$a0,$t1
addi.d $t0,$t2,5
xor $t1,$s3,$t0
sltu $t1,$zero,$t1
add.d $a0,$a0,$t1
addi.d $t0,$t2,6
xor $t1,$s4,$t0
sltu $t1,$zero,$t1
add.d $a0,$a0,$t1
addi.d $t0,$t2,7
xor $t1,$s5,$t0
sltu $t1,$zero,$t1
add.d $a0,$a0,$t1
addi.d $t0,$t2,8
xor $t1,$s6,$t0
sltu $t1,$zero,$t1
add.d $a0,$a0,$t1
addi.d $t0,$t2,9
xor $t1,$s7,$t0
sltu $t1,$zero,$t1
add.d $a0,$a0,$t1
addi.d $t0,$t2,10
xor $t1,$s8,$t0
sltu $t1,$zero,$t1
add.d $a0,$a0,$t1
#if defined(__loongarch_frlen) && __loongarch_frlen == 64
addi.d $t0,$t2,0x100
movfr2gr.d $t1,$fs0
xor $t1,$t1,$t0
sltu $t1,$zero,$t1
add.d $a0,$a0,$t1
addi.d $t0,$t2,0x101
movfr2gr.d $t1,$fs1
xor $t1,$t1,$t0
sltu $t1,$zero,$t1
add.d $a0,$a0,$t1
addi.d $t0,$t2,0x102
movfr2gr.d $t1,$fs2
xor $t1,$t1,$t0
sltu $t1,$zero,$t1
add.d $a0,$a0,$t1
addi.d $t0,$t2,0x103
movfr2gr.d $t1,$fs3
xor $t1,$t1,$t0
sltu $t1,$zero,$t1
add.d $a0,$a0,$t1
addi.d $t0,$t2,0x104
movfr2gr.d $t1,$fs4
xor $t1,$t1,$t0
sltu $t1,$zero,$t1
add.d $a0,$a0,$t1
addi.d $t0,$t2,0x105
movfr2gr.d $t1,$fs5
xor $t1,$t1,$t0
sltu $t1,$zero,$t1
add.d $a0,$a0,$t1
addi.d $t0,$t2,0x106
movfr2gr.d $t1,$fs6
xor $t1,$t1,$t0
sltu $t1,$zero,$t1
add.d $a0,$a0,$t1
addi.d $t0,$t2,0x107
movfr2gr.d $t1,$fs7
xor $t1,$t1,$t0
sltu $t1,$zero,$t1
add.d $a0,$a0,$t1
#endif
#if defined(__loongarch_frlen) && __loongarch_frlen == 64
fld.d $fs0,$sp,96
fld.d $fs1,$sp,104
fld.d $fs2,$sp,112
fld.d $fs3,$sp,120
fld.d $fs4,$sp,128
fld.d $fs5,$sp,136
fld.d $fs6,$sp,144
fld.d $fs7,$sp,152
#endif
ld.d $fp,$sp,16
ld.d $s0,$sp,24
ld.d $s1,$sp,32
ld.d $s2,$sp,40
ld.d $s3,$sp,48
ld.d $s4,$sp,56
ld.d $s5,$sp,64
ld.d $s6,$sp,72
ld.d $s7,$sp,80
ld.d $s8,$sp,88
ld.d $ra,$sp,0
addi.d $sp,$sp,160
jr $ra
.size co_probe,.-co_probe
.section .note.GNU-stack,"",@progbits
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
