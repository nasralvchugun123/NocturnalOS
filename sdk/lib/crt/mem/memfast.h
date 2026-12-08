/*
 * PROJECT:     NocturnalOS CRT
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Word sized memmove/memset for x86-64 with GCC or Clang
 *
 * The plain C versions move one byte per iteration, and everything that
 * copies pixels (the compositor, present, the DIB engine) goes through them.
 * Bulk work is done with rep movsq / rep stosq, the rest eight bytes at a
 * time. No vector registers are touched, so this is fine at any IRQL.
 * memcpy keeps the memmove semantics it always had: callers that copy
 * overlapping buffers with it keep working.
 */

#pragma once

#if defined(__GNUC__) && defined(__x86_64__)

#define MEMFAST_AVAILABLE 1

/* Below this a rep prefix costs more than it saves */
#define MEMFAST_REP_MIN 64

typedef unsigned long long __attribute__((__may_alias__, __aligned__(1))) memfast_u64;

static __inline__ __attribute__((__always_inline__))
void *
memfast_move(void *dest, const void *src, size_t count)
{
    unsigned char *d = (unsigned char *)dest;
    const unsigned char *s = (const unsigned char *)src;

    if (d <= s || d >= s + count)
    {
        /* Forward. Also right when the target overlaps below the source:
         * every word is read before anything at or above it is written */
        if (count >= MEMFAST_REP_MIN)
        {
            size_t cq = count >> 3;

            __asm__ __volatile__("rep movsq"
                                 : "+D"(d), "+S"(s), "+c"(cq)
                                 :
                                 : "memory");
            count &= 7;
        }

        while (count >= 8)
        {
            *(memfast_u64 *)d = *(const memfast_u64 *)s;
            d += 8;
            s += 8;
            count -= 8;
        }

        while (count > 0)
        {
            *d++ = *s++;
            count--;
        }
    }
    else
    {
        /* The target overlaps above the source: back to front */
        d += count;
        s += count;

        while (count >= 8)
        {
            d -= 8;
            s -= 8;
            *(memfast_u64 *)d = *(const memfast_u64 *)s;
            count -= 8;
        }

        while (count > 0)
        {
            *--d = *--s;
            count--;
        }
    }

    return dest;
}

static __inline__ __attribute__((__always_inline__))
void *
memfast_set(void *dest, int val, size_t count)
{
    unsigned char *d = (unsigned char *)dest;
    unsigned long long v = (unsigned long long)(unsigned char)val * 0x0101010101010101ULL;

    if (count >= MEMFAST_REP_MIN)
    {
        size_t cq = count >> 3;

        __asm__ __volatile__("rep stosq"
                             : "+D"(d), "+c"(cq)
                             : "a"(v)
                             : "memory");
        count &= 7;
    }

    while (count >= 8)
    {
        *(memfast_u64 *)d = v;
        d += 8;
        count -= 8;
    }

    while (count > 0)
    {
        *d++ = (unsigned char)val;
        count--;
    }

    return dest;
}

#endif /* __GNUC__ && __x86_64__ */
