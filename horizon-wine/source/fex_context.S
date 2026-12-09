/*
 * The exception entry of a thread with a slot (fex_exceptions.c) and the
 * exact return from a handled fault (wine_nx_fex_continue_context).
 *
 * Mesosphere before Atmosphere 1.12.2 (kern_k_scheduler_asm.s, fixed upstream
 * in 6bfe5b8b, "Fix fpu registers not being restored when thread switched out
 * during user exception handler") saves only q8-q15 when it switches out a
 * thread that is in a user exception handler and not in an SVC: from the
 * kernel's eret into this entry until its svcReturnFromException. q0-q7 and
 * q16-q31 then come back as they were at the thread's last full switch. Under
 * FEX those are the guest's xmm0-xmm7 and the JIT's temporaries: a game's
 * xmm6 went back to an older value of its own. The
 * Most CFW builds we have seen carry it.
 *
 * So the entry stores every q before anything else, into one buffer for the
 * process: the kernel lets one thread at a time into a user exception
 * (KProcess::EnterUserException) until its svcReturnFromException, so no other
 * thread can be between here and that svc. The ones the kernel loses go first,
 * four to an st1, and lie together: q0-q7 at 0, q16-q31 at 128, q8-q15 at 384.
 * The dump takes them from there. The counter's ticks around the stores go to
 * the dump's padding word, for the handler to say the thread was switched out
 * before they were safe (fex_exceptions.c, fex_exception_window_check). The
 * return loads the q registers last, just before its svc, and loads them again
 * when the counter says the thread was switched out while it did.
 *
 * What stays open is not all ours. The kernel sets
 * the handler's flag with interrupts on (HandleException runs
 * HandleUserException under KScopedInterruptEnable) and masks them only for
 * its way out, so a switch can come before the entry's first instruction, and
 * the counter cannot see it. Any switch will do: a timer interrupt on the core
 * runs the kernel's interrupt task, which switches the thread out even when
 * nothing else is ready. Only Atmosphere 1.12.2 and later close it.
 */
.equ FEX_VECTOR_RELOAD_TICKS, 16   /* 0.8 us of the 19.2 MHz counter */
.equ FEX_VECTOR_RELOAD_TRIES, 8

.section .bss.wine_nx_fex_vectors, "aw", %nobits
.balign 16
.global wine_nx_fex_vector_save
wine_nx_fex_vector_save:
    .space 512

.text
.balign 4
.global wine_nx_fex_continue_context
.type wine_nx_fex_continue_context, %function
wine_nx_fex_continue_context:
    brk #0xfec0
    b .
.size wine_nx_fex_continue_context, . - wine_nx_fex_continue_context

.global __wrap___libnx_exception_entry
.type __wrap___libnx_exception_entry, %function
__wrap___libnx_exception_entry:
    mrs x7, cntpct_el0
    adrp x2, wine_nx_fex_vector_save
    add x2, x2, :lo12:wine_nx_fex_vector_save
    st1 {v0.16b, v1.16b, v2.16b, v3.16b}, [x2], #64
    st1 {v4.16b, v5.16b, v6.16b, v7.16b}, [x2], #64
    st1 {v16.16b, v17.16b, v18.16b, v19.16b}, [x2], #64
    st1 {v20.16b, v21.16b, v22.16b, v23.16b}, [x2], #64
    st1 {v24.16b, v25.16b, v26.16b, v27.16b}, [x2], #64
    st1 {v28.16b, v29.16b, v30.16b, v31.16b}, [x2], #64
    st1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x2], #64
    st1 {v12.16b, v13.16b, v14.16b, v15.16b}, [x2]
    mrs x8, cntpct_el0
    sub x7, x8, x7
    cbz x1, .Loriginal
    ldr x2, [x1, #0x58]
    adrp x3, wine_nx_fex_continue_context
    add x3, x3, :lo12:wine_nx_fex_continue_context
    cmp x2, x3
    b.eq .Lrestore

    mrs x2, tpidrro_el0
    adrp x3, wine_nx_fex_exception_slots
    add x3, x3, :lo12:wine_nx_fex_exception_slots
    mov w4, #256
.Lfind:
    ldar x5, [x3]
    cmp x2, x5
    b.eq .Lcapture
    add x3, x3, #24
    subs w4, w4, #1
    b.ne .Lfind
.Loriginal:
    adrp x2, wine_nx_fex_vector_save
    add x2, x2, :lo12:wine_nx_fex_vector_save
    ld1 {v0.16b, v1.16b, v2.16b, v3.16b}, [x2], #64
    ld1 {v4.16b, v5.16b, v6.16b, v7.16b}, [x2], #64
    ld1 {v16.16b, v17.16b, v18.16b, v19.16b}, [x2], #64
    ld1 {v20.16b, v21.16b, v22.16b, v23.16b}, [x2], #64
    ld1 {v24.16b, v25.16b, v26.16b, v27.16b}, [x2], #64
    ld1 {v28.16b, v29.16b, v30.16b, v31.16b}, [x2], #64
    ld1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x2], #64
    ld1 {v12.16b, v13.16b, v14.16b, v15.16b}, [x2]
    b __real___libnx_exception_entry

.Lcapture:
    ldr x4, [x3, #16]
    ldr x3, [x3, #8]
    ldr x5, [x1, #80]
    cmp x5, x3
    b.lo .Lsave
    cmp x5, x4
    b.hs .Lsave
    sub x5, x5, #0x400
    and x5, x5, #-16
    add x6, x3, #0x1000
    cmp x5, x6
    b.lo .Loriginal
    mov x3, x5
    mov x4, x5
.Lsave:
    str w0, [x3]
    mrs x2, fpcr
    str w2, [x3, #4]
    mrs x2, fpsr
    str w2, [x3, #8]
    mov w2, #0xfec0
    str w2, [x3, #12]
    ldp x5, x6, [x1, #0]
    stp x5, x6, [x3, #16]
    ldp x5, x6, [x1, #16]
    stp x5, x6, [x3, #32]
    ldp x5, x6, [x1, #32]
    stp x5, x6, [x3, #48]
    ldp x5, x6, [x1, #48]
    stp x5, x6, [x3, #64]
    ldr x5, [x1, #64]
    str x5, [x3, #80]
    stp x9, x10, [x3, #88]
    stp x11, x12, [x3, #104]
    stp x13, x14, [x3, #120]
    stp x15, x16, [x3, #136]
    stp x17, x18, [x3, #152]
    stp x19, x20, [x3, #168]
    stp x21, x22, [x3, #184]
    stp x23, x24, [x3, #200]
    stp x25, x26, [x3, #216]
    stp x27, x28, [x3, #232]
    str x29, [x3, #248]
    ldr x5, [x1, #72]
    str x5, [x3, #256]
    ldr x5, [x1, #80]
    str x5, [x3, #264]
    ldr x5, [x1, #88]
    str x5, [x3, #272]
    str x7, [x3, #280]
    /* through q8-q11: an old kernel keeps q8-q15 whole, and the handler
     * reads the dump, not the live registers. Dump order: q0-q7 at 288 from
     * the buffer's 0, q8-q15 from its 384, q16-q31 from its 128. */
    adrp x6, wine_nx_fex_vector_save
    add x6, x6, :lo12:wine_nx_fex_vector_save
    add x5, x3, #288
    ld1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x6], #64
    st1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x5], #64
    ld1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x6], #64
    st1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x5], #64
    add x2, x6, #256
    ld1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x2], #64
    st1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x5], #64
    ld1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x2]
    st1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x5], #64
    ld1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x6], #64
    st1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x5], #64
    ld1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x6], #64
    st1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x5], #64
    ld1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x6], #64
    st1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x5], #64
    ld1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x6]
    st1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x5]
    sub x2, x2, #64
    ld1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x2]
    ldr w5, [x1, #96]
    str w5, [x3, #800]
    ldr w5, [x1, #100]
    str w5, [x3, #804]
    ldr w5, [x1, #104]
    str w5, [x3, #808]
    ldr w5, [x1, #108]
    str w5, [x3, #812]
    ldr x5, [x1, #112]
    str x5, [x3, #816]
    str x3, [x1]
    str x4, [x1, #80]
    adrp x5, __libnx_exception_returnentry
    add x5, x5, :lo12:__libnx_exception_returnentry
    str x5, [x1, #88]
    mov w0, wzr
    svc #0x28
    b .

.Lrestore:
    ldr x2, [x1]
    ldp x3, x4, [x2, #8]
    stp x3, x4, [x1, #0]
    ldp x3, x4, [x2, #24]
    stp x3, x4, [x1, #16]
    ldp x3, x4, [x2, #40]
    stp x3, x4, [x1, #32]
    ldp x3, x4, [x2, #56]
    stp x3, x4, [x1, #48]
    ldr x3, [x2, #72]
    str x3, [x1, #64]
    ldr x3, [x2, #248]
    str x3, [x1, #72]
    ldr x3, [x2, #256]
    str x3, [x1, #80]
    ldr x3, [x2, #264]
    str x3, [x1, #88]
    ldr w3, [x2, #4]
    str w3, [x1, #96]
    ldr w3, [x2, #784]
    msr fpcr, x3
    ldr w3, [x2, #788]
    msr fpsr, x3
    ldp x9, x10, [x2, #80]
    ldp x11, x12, [x2, #96]
    ldp x13, x14, [x2, #112]
    ldp x15, x16, [x2, #128]
    ldp x17, x18, [x2, #144]
    ldp x19, x20, [x2, #160]
    ldp x21, x22, [x2, #176]
    ldp x23, x24, [x2, #192]
    ldp x25, x26, [x2, #208]
    ldp x27, x28, [x2, #224]
    ldr x29, [x2, #240]
    /* x0-x8 and the flags go back from the kernel's copy: free from here.
     * The deadline is set before the loads, so that after the last one only
     * cmp, b.hs and the svc are left open. */
    mov w0, wzr
    mov w5, #FEX_VECTOR_RELOAD_TRIES
    add x6, x2, #272
.Lvectors:
    mrs x3, cntpct_el0
    add x3, x3, #FEX_VECTOR_RELOAD_TICKS
    mov x4, x6
    ld1 {v0.16b, v1.16b, v2.16b, v3.16b}, [x4], #64
    ld1 {v4.16b, v5.16b, v6.16b, v7.16b}, [x4], #64
    ld1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x4], #64
    ld1 {v12.16b, v13.16b, v14.16b, v15.16b}, [x4], #64
    ld1 {v16.16b, v17.16b, v18.16b, v19.16b}, [x4], #64
    ld1 {v20.16b, v21.16b, v22.16b, v23.16b}, [x4], #64
    ld1 {v24.16b, v25.16b, v26.16b, v27.16b}, [x4], #64
    ld1 {v28.16b, v29.16b, v30.16b, v31.16b}, [x4]
    mrs x4, cntpct_el0
    cmp x4, x3
    b.hs .Lreload
    svc #0x28
    b .
.Lreload:
    adrp x7, wine_nx_fex_vector_reloads
    ldr x8, [x7, :lo12:wine_nx_fex_vector_reloads]
    add x8, x8, #1
    str x8, [x7, :lo12:wine_nx_fex_vector_reloads]
    subs w5, w5, #1
    b.ne .Lvectors
    svc #0x28
    b .
.size __wrap___libnx_exception_entry, . - __wrap___libnx_exception_entry
.section .note.GNU-stack,"",%progbits
