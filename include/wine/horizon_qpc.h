/*
 * QueryPerformanceCounter without a system call on Horizon (Autorun)
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#ifndef __WINE_WINE_HORIZON_QPC_H
#define __WINE_WINE_HORIZON_QPC_H

/* Windows reads its performance counter in the process when
 * KUSER_SHARED_DATA says it may (QpcBypassEnabled, ddk/wdm.h): with a
 * hypervisor's page the TSC times a multiplier, high half, is the counter at
 * QpcFrequency 10 MHz. Ours is the same sum on the system counter
 * (CNTPCT_EL0, which FEX's RDTSC reads too, shifted left by its TSC scale):
 * the unix side's NtQueryPerformanceCounter is that counter in 100 ns
 * (horizon_interrupt_time), so either way gives the same value, and a game
 * may mix them. Windows' own flag stays clear, as there is no hypervisor
 * page: a reader that knows Windows' layout goes on through the system call.
 * The unix side fills it all (dlls/ntdll/unix/virtual.c, usd_init_qpc);
 * kernelbase reads it (dlls/kernelbase/sync.c, QueryPerformanceCounter). */
#define HORIZON_QPC_BYPASS 0x08   /* in QpcBypassEnabled, a bit Windows leaves unused */

/* After KUSER_SHARED_DATA (0x738 bytes), in its page. */
#define HORIZON_QPC_OFFSET 0x800
#define HORIZON_QPC_MAGIC  0x4350514e  /* "NQPC" */

struct horizon_qpc
{
    unsigned int       magic;
    unsigned int       frequency;   /* of the system counter, CNTFRQ_EL0, in Hz */
    unsigned long long multiplier;  /* 2^64 * 10^7 / frequency, rounded up */
    unsigned long long page;        /* where the page is: a reader with another address reads a copy */
};

/* High 64 bits of a * b: one UMULH on 64 bits, 32-bit halves on i386
 * (HORIZON_QPC_HALVES takes them anywhere, for the host test). */
static inline unsigned long long horizon_qpc_mulhi( unsigned long long a, unsigned long long b )
{
#if defined(__SIZEOF_INT128__) && !defined(HORIZON_QPC_HALVES)
    return (unsigned long long)(((unsigned __int128)a * b) >> 64);
#else
    unsigned long long al = (unsigned int)a, ah = a >> 32, bl = (unsigned int)b, bh = b >> 32;
    unsigned long long low_low = al * bl, high_low = ah * bl, low_high = al * bh;
    unsigned long long middle = (low_low >> 32) + (unsigned int)high_low + low_high;

    return ah * bh + (high_low >> 32) + (middle >> 32);
#endif
}

/* The system counter in 100 ns. Rounded up, the multiplier gives the same as
 * counter * 10^7 / frequency rounded down while the error it adds,
 * counter / 2^64, stays under the smallest fraction, 1 / frequency; at
 * 19.2 MHz the fraction is in 48ths, so for 2^58 ticks, four centuries. */
static inline unsigned long long horizon_qpc_100ns( unsigned long long counter, unsigned long long multiplier )
{
    return horizon_qpc_mulhi( counter, multiplier );
}

#ifdef __SIZEOF_INT128__
/* 0 when the counter is no faster than 10 MHz or its rate does not fit. */
static inline unsigned long long horizon_qpc_multiplier( unsigned long long frequency )
{
    if (frequency <= 10000000 || frequency > 0xffffffff) return 0;
    return (unsigned long long)((((unsigned __int128)10000000 << 64) + frequency - 1) / frequency);
}
#endif

#endif  /* __WINE_WINE_HORIZON_QPC_H */
