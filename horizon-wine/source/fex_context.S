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
 * thread can be between here and that svc. The dump takes them from there.
 * The counter's ticks around the stores go to the dump's padding word, for the
 * handler to say the thread was switched out before they were safe
 * (fex_exceptions.c, fex_exception_window_check). The return loads the q
 * registers last, just before its svc, and loads them again when the counter
 * says the thread was switched out while it did; a few instructions stay open.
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
    stp q0, q1, [x2, #0]
    stp q2, q3, [x2, #32]
    stp q4, q5, [x2, #64]
    stp q6, q7, [x2, #96]
    stp q16, q17, [x2, #256]
    stp q18, q19, [x2, #288]
    stp q20, q21, [x2, #320]
    stp q22, q23, [x2, #352]
    stp q24, q25, [x2, #384]
    stp q26, q27, [x2, #416]
    stp q28, q29, [x2, #448]
    stp q30, q31, [x2, #480]
    stp q8, q9, [x2, #128]
    stp q10, q11, [x2, #160]
    stp q12, q13, [x2, #192]
    stp q14, q15, [x2, #224]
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
    ldp q0, q1, [x2, #0]
    ldp q2, q3, [x2, #32]
    ldp q4, q5, [x2, #64]
    ldp q6, q7, [x2, #96]
    ldp q8, q9, [x2, #128]
    ldp q10, q11, [x2, #160]
    ldp q12, q13, [x2, #192]
    ldp q14, q15, [x2, #224]
    ldp q16, q17, [x2, #256]
    ldp q18, q19, [x2, #288]
    ldp q20, q21, [x2, #320]
    ldp q22, q23, [x2, #352]
    ldp q24, q25, [x2, #384]
    ldp q26, q27, [x2, #416]
    ldp q28, q29, [x2, #448]
    ldp q30, q31, [x2, #480]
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
    /* through q8-q9: an old kernel keeps q8-q15 whole, and the handler
     * reads the dump, not the live registers */
    adrp x6, wine_nx_fex_vector_save
    add x6, x6, :lo12:wine_nx_fex_vector_save
    ldp q8, q9, [x6, #0]
    stp q8, q9, [x3, #288]
    ldp q8, q9, [x6, #32]
    stp q8, q9, [x3, #320]
    ldp q8, q9, [x6, #64]
    stp q8, q9, [x3, #352]
    ldp q8, q9, [x6, #96]
    stp q8, q9, [x3, #384]
    ldp q8, q9, [x6, #128]
    stp q8, q9, [x3, #416]
    ldp q8, q9, [x6, #160]
    stp q8, q9, [x3, #448]
    ldp q8, q9, [x6, #192]
    stp q8, q9, [x3, #480]
    ldp q8, q9, [x6, #224]
    stp q8, q9, [x3, #512]
    ldp q8, q9, [x6, #256]
    stp q8, q9, [x3, #544]
    ldp q8, q9, [x6, #288]
    stp q8, q9, [x3, #576]
    ldp q8, q9, [x6, #320]
    stp q8, q9, [x3, #608]
    ldp q8, q9, [x6, #352]
    stp q8, q9, [x3, #640]
    ldp q8, q9, [x6, #384]
    stp q8, q9, [x3, #672]
    ldp q8, q9, [x6, #416]
    stp q8, q9, [x3, #704]
    ldp q8, q9, [x6, #448]
    stp q8, q9, [x3, #736]
    ldp q8, q9, [x6, #480]
    stp q8, q9, [x3, #768]
    ldp q8, q9, [x6, #128]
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
    /* x0-x8 and the flags go back from the kernel's copy: free from here. */
    mov w5, #FEX_VECTOR_RELOAD_TRIES
.Lvectors:
    mrs x3, cntpct_el0
    ldp q0, q1, [x2, #272]
    ldp q2, q3, [x2, #304]
    ldp q4, q5, [x2, #336]
    ldp q6, q7, [x2, #368]
    ldp q8, q9, [x2, #400]
    ldp q10, q11, [x2, #432]
    ldp q12, q13, [x2, #464]
    ldp q14, q15, [x2, #496]
    ldp q16, q17, [x2, #528]
    ldp q18, q19, [x2, #560]
    ldp q20, q21, [x2, #592]
    ldp q22, q23, [x2, #624]
    ldp q24, q25, [x2, #656]
    ldp q26, q27, [x2, #688]
    ldp q28, q29, [x2, #720]
    ldp q30, q31, [x2, #752]
    mrs x4, cntpct_el0
    sub x4, x4, x3
    cmp x4, #FEX_VECTOR_RELOAD_TICKS
    b.hs .Lreload
    mov w0, wzr
    svc #0x28
    b .
.Lreload:
    adrp x6, wine_nx_fex_vector_reloads
    ldr x7, [x6, :lo12:wine_nx_fex_vector_reloads]
    add x7, x7, #1
    str x7, [x6, :lo12:wine_nx_fex_vector_reloads]
    subs w5, w5, #1
    b.ne .Lvectors
    mov w0, wzr
    svc #0x28
    b .
.size __wrap___libnx_exception_entry, . - __wrap___libnx_exception_entry
.section .note.GNU-stack,"",%progbits
