/*
 * PROJECT:     NocturnalOS RTL8822CE wireless driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The part of the Linux kernel API the rtw88 core is built against
 * FILE:        drivers/network/dd/rtw88/compat/rtwcompat.h
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/*
 * Kept free of Windows headers on purpose: the rtw88 sources see only this,
 * compat.c implements the runtime part on top of the NT kernel.
 */
#ifndef _RTWCOMPAT_H_
#define _RTWCOMPAT_H_

#include <stddef.h>
#include <stdarg.h>
#include <stdbool.h>

/* ---------------------------------------------------------------- types */

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
typedef signed char s8;
typedef short s16;
typedef int s32;
typedef long long s64;
typedef u8 __u8;
typedef u16 __u16;
typedef u32 __u32;
typedef u64 __u64;
typedef s8 __s8;
typedef s16 __s16;
typedef s32 __s32;
typedef u16 __le16;
typedef u32 __le32;
typedef u64 __le64;
typedef u16 __be16;
typedef u32 __be32;
typedef u64 dma_addr_t;
typedef unsigned int gfp_t;
typedef long long ssize_t;
typedef unsigned long long uintptr_t;
typedef int irqreturn_t;
typedef struct { volatile int counter; } atomic_t;

#define __iomem
#define __packed __attribute__((packed))
#define __aligned(x) __attribute__((aligned(x)))
#define __maybe_unused __attribute__((unused))
#define __always_inline inline __attribute__((always_inline))
#define __must_check
#define __rcu
#define __force
#define __init
#define __exit
#define __counted_by(x)
#define __nonstring
#define fallthrough __attribute__((fallthrough))
#define likely(x) __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)
#define READ_ONCE(x) (*(volatile typeof(x) *)&(x))
#define WRITE_ONCE(x, v) (*(volatile typeof(x) *)&(x) = (v))
#define barrier() __asm__ __volatile__("" ::: "memory")
#define wmb() __sync_synchronize()
#define rmb() __sync_synchronize()
#define mb() __sync_synchronize()
#define dma_wmb() __sync_synchronize()
#define dma_rmb() __sync_synchronize()

#define GFP_KERNEL 0
#define GFP_ATOMIC 1
#define GFP_DMA 0

#define EXPORT_SYMBOL(x)
#define EXPORT_SYMBOL_GPL(x)
#define MODULE_AUTHOR(x)
#define MODULE_DESCRIPTION(x)
#define MODULE_LICENSE(x)
#define MODULE_FIRMWARE(x)
#define MODULE_DEVICE_TABLE(a, b)
#define MODULE_PARM_DESC(a, b)
#define module_param_named(a, b, c, d)
#define module_param(a, b, c)

/* errno */
#define EPERM 1
#define ENOENT 2
#define EIO 5
#define ENOMEM 12
#define EBUSY 16
#define EEXIST 17
#define ENODEV 19
#define EINVAL 22
#define ENOSPC 28
#define ERANGE 34
#define EOPNOTSUPP 95
#define ENOTSUPP 524
#define ETIMEDOUT 110
#define EALREADY 114
#define ENOBUFS 105
#define EFAULT 14
#define EAGAIN 11

/* ---------------------------------------------------------------- bits */

#define BITS_PER_LONG 32
#define __LITTLE_ENDIAN 1234
#define __LITTLE_ENDIAN_BITFIELD
#define BITS_PER_BYTE 8
#define BIT(n) (1U << (n))
#define BIT_ULL(n) (1ULL << (n))
#define GENMASK(h, l) (((~0U) - (1U << (l)) + 1) & (~0U >> (31 - (h))))
#define GENMASK_ULL(h, l) (((~0ULL) - (1ULL << (l)) + 1) & (~0ULL >> (63 - (h))))
#define BITS_TO_LONGS(n) (((n) + BITS_PER_LONG - 1) / BITS_PER_LONG)
#define DECLARE_BITMAP(name, bits) unsigned long name[BITS_TO_LONGS(bits)]

#define __bf_shf(x) (__builtin_ffsll(x) - 1)
#define FIELD_PREP(mask, val) (((typeof(mask))(val) << __bf_shf(mask)) & (mask))
#define FIELD_GET(mask, reg) ((typeof(mask))(((reg) & (mask)) >> __bf_shf(mask)))
#define FIELD_MAX(mask) ((typeof(mask))((mask) >> __bf_shf(mask)))
#define FIELD_FIT(mask, val) (!((((typeof(mask))(val)) << __bf_shf(mask)) & ~(mask)))

#define u8_get_bits(v, m) ((u8)FIELD_GET(m, v))
#define u16_get_bits(v, m) ((u16)FIELD_GET(m, v))
#define u32_get_bits(v, m) ((u32)FIELD_GET(m, v))
#define le16_get_bits(v, m) ((u16)FIELD_GET(m, v))
#define le32_get_bits(v, m) ((u32)FIELD_GET(m, v))
#define u8_encode_bits(v, m) ((u8)FIELD_PREP(m, v))
#define u16_encode_bits(v, m) ((u16)FIELD_PREP(m, v))
#define u32_encode_bits(v, m) ((u32)FIELD_PREP(m, v))
#define le16_encode_bits(v, m) ((u16)FIELD_PREP(m, v))
#define le32_encode_bits(v, m) ((u32)FIELD_PREP(m, v))
#define u64_encode_bits(v, m) ((u64)FIELD_PREP(m, (u64)(v)))
#define le64_get_bits(v, m) ((u64)FIELD_GET(m, v))
#define le64_encode_bits(v, m) ((u64)FIELD_PREP(m, (u64)(v)))
#define u32_replace_bits(old, v, m) (((old) & ~(m)) | FIELD_PREP(m, v))
#define le32p_replace_bits(p, v, m) (*(p) = (*(p) & ~(m)) | FIELD_PREP(m, v))
#define u32p_replace_bits(p, v, m) (*(p) = (*(p) & ~(m)) | FIELD_PREP(m, v))
#define u8p_replace_bits(p, v, m) (*(p) = (u8)((*(p) & ~(m)) | FIELD_PREP(m, v)))

static inline int fls(unsigned int x) { return x ? 32 - __builtin_clz(x) : 0; }
static inline int ffs(int x) { return __builtin_ffs(x); }
static inline unsigned long __ffs(unsigned long x) { return __builtin_ctzl(x); }
static inline unsigned long __fls(unsigned long x) { return 31 - __builtin_clzl(x); }
static inline int hweight8(unsigned int w) { return __builtin_popcount(w & 0xff); }
static inline int hweight16(unsigned int w) { return __builtin_popcount(w & 0xffff); }
static inline int hweight32(unsigned int w) { return __builtin_popcount(w); }
static inline int ilog2(unsigned long long v) { return 63 - __builtin_clzll(v); }

static inline bool test_bit(unsigned int nr, const volatile unsigned long *a)
{ return (a[nr / BITS_PER_LONG] >> (nr % BITS_PER_LONG)) & 1; }
static inline void set_bit(unsigned int nr, volatile unsigned long *a)
{ __atomic_fetch_or(&a[nr / BITS_PER_LONG], 1UL << (nr % BITS_PER_LONG), __ATOMIC_SEQ_CST); }
static inline void clear_bit(unsigned int nr, volatile unsigned long *a)
{ __atomic_fetch_and(&a[nr / BITS_PER_LONG], ~(1UL << (nr % BITS_PER_LONG)), __ATOMIC_SEQ_CST); }
static inline bool test_and_set_bit(unsigned int nr, volatile unsigned long *a)
{ return (__atomic_fetch_or(&a[nr / BITS_PER_LONG], 1UL << (nr % BITS_PER_LONG), __ATOMIC_SEQ_CST) >> (nr % BITS_PER_LONG)) & 1; }
static inline bool test_and_clear_bit(unsigned int nr, volatile unsigned long *a)
{ return (__atomic_fetch_and(&a[nr / BITS_PER_LONG], ~(1UL << (nr % BITS_PER_LONG)), __ATOMIC_SEQ_CST) >> (nr % BITS_PER_LONG)) & 1; }
#define __set_bit set_bit
#define __clear_bit clear_bit

static inline unsigned long find_next_bit(const unsigned long *a, unsigned long size, unsigned long off)
{ for (; off < size; off++) if (test_bit(off, a)) return off; return size; }
static inline unsigned long find_next_zero_bit(const unsigned long *a, unsigned long size, unsigned long off)
{ for (; off < size; off++) if (!test_bit(off, a)) return off; return size; }
#define find_first_bit(a, size) find_next_bit(a, size, 0)
#define find_first_zero_bit(a, size) find_next_zero_bit(a, size, 0)
#define for_each_set_bit(bit, addr, size) \
    for ((bit) = find_first_bit((addr), (size)); (bit) < (size); (bit) = find_next_bit((addr), (size), (bit) + 1))
static inline void bitmap_zero(unsigned long *a, unsigned int n)
{ __builtin_memset(a, 0, BITS_TO_LONGS(n) * sizeof(unsigned long)); }
static inline void bitmap_fill(unsigned long *a, unsigned int n)
{ __builtin_memset(a, 0xff, BITS_TO_LONGS(n) * sizeof(unsigned long)); }
static inline bool bitmap_empty(const unsigned long *a, unsigned int n)
{ return find_first_bit(a, n) >= n; }

/* ---------------------------------------------------------------- misc */

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define container_of(p, t, m) ((t *)((char *)(p) - offsetof(t, m)))
#define sizeof_field(t, m) sizeof(((t *)0)->m)
#define min(a, b) ({ typeof(a) _a = (a); typeof(b) _b = (b); _a < _b ? _a : _b; })
#define max(a, b) ({ typeof(a) _a = (a); typeof(b) _b = (b); _a > _b ? _a : _b; })
#define min_t(t, a, b) ((t)(a) < (t)(b) ? (t)(a) : (t)(b))
#define max_t(t, a, b) ((t)(a) > (t)(b) ? (t)(a) : (t)(b))
#define min3(a, b, c) min(min(a, b), c)
#define max3(a, b, c) max(max(a, b), c)
#define clamp(v, lo, hi) min(max(v, lo), hi)
#define clamp_t(t, v, lo, hi) min_t(t, max_t(t, v, lo), hi)
#define clamp_val(v, lo, hi) clamp_t(typeof(v), v, lo, hi)
#define abs(x) ({ typeof(x) _x = (x); _x < 0 ? -_x : _x; })
#define swap(a, b) do { typeof(a) _t = (a); (a) = (b); (b) = _t; } while (0)
#define DIV_ROUND_UP(n, d) (((n) + (d) - 1) / (d))
#define DIV_ROUND_CLOSEST(x, d) (((x) + ((d) / 2)) / (d))
#define ALIGN(x, a) (((x) + ((a) - 1)) & ~((typeof(x))(a) - 1))
#define IS_ALIGNED(x, a) (((x) & ((typeof(x))(a) - 1)) == 0)
#define BUILD_BUG_ON(c) _Static_assert(!(c), #c)
#define BUILD_BUG_ON_ZERO(c) 0
#define static_assert(c, ...) _Static_assert(c, #c)
#define IS_ENABLED(x) 0
#define __stringify_1(x) #x
#define __stringify(x) __stringify_1(x)
#define U8_MAX 0xff
#define S8_MAX 127
#define S8_MIN (-128)
#define U16_MAX 0xffff
#define U32_MAX 0xffffffffU
#define INT_MAX 0x7fffffff
#define cond_resched() do { } while (0)
#define might_sleep() do { } while (0)
#define lockdep_assert_held(l) do { } while (0)
#define lockdep_assert_wiphy(w) do { } while (0)
#define rcu_read_lock() do { } while (0)
#define rcu_read_unlock() do { } while (0)
#define rcu_dereference(p) (p)
#define rcu_assign_pointer(p, v) ((p) = (v))
#define RCU_INIT_POINTER(p, v) ((p) = (v))
#define synchronize_rcu() do { } while (0)
#define synchronize_net() do { } while (0)

static inline u8 bcd2bin(u8 v) { return (v & 0x0f) + (v >> 4) * 10; }
static inline u16 swab16(u16 v) { return __builtin_bswap16(v); }
static inline u32 swab32(u32 v) { return __builtin_bswap32(v); }
#define cpu_to_le16(x) ((u16)(x))
#define cpu_to_le32(x) ((u32)(x))
#define cpu_to_le64(x) ((u64)(x))
#define le16_to_cpu(x) ((u16)(x))
#define le32_to_cpu(x) ((u32)(x))
#define le64_to_cpu(x) ((u64)(x))
#define le16_to_cpus(x) do { } while (0)
#define __le16_to_cpu(x) ((u16)(x))
#define __le32_to_cpu(x) ((u32)(x))
#define __cpu_to_le16(x) ((u16)(x))
#define __cpu_to_le32(x) ((u32)(x))
#define cpu_to_be16(x) __builtin_bswap16(x)
#define cpu_to_be32(x) __builtin_bswap32(x)
#define be16_to_cpu(x) __builtin_bswap16(x)
#define be32_to_cpu(x) __builtin_bswap32(x)
#define htons(x) __builtin_bswap16(x)
#define ntohs(x) __builtin_bswap16(x)
static inline u16 get_unaligned_le16(const void *p) { const u8 *b = p; return b[0] | (b[1] << 8); }
static inline u32 get_unaligned_le32(const void *p) { const u8 *b = p; return b[0] | (b[1] << 8) | (b[2] << 16) | ((u32)b[3] << 24); }
static inline void put_unaligned_le16(u16 v, void *p) { u8 *b = p; b[0] = (u8)v; b[1] = (u8)(v >> 8); }
static inline void put_unaligned_le32(u32 v, void *p) { u8 *b = p; b[0] = (u8)v; b[1] = (u8)(v >> 8); b[2] = (u8)(v >> 16); b[3] = (u8)(v >> 24); }

#define memcpy __builtin_memcpy
#define memset __builtin_memset
#define memcmp __builtin_memcmp
#define memmove __builtin_memmove
#define strlen __builtin_strlen
#define memzero_explicit(p, n) __builtin_memset(p, 0, n)
int snprintf(char *buf, size_t size, const char *fmt, ...);
int scnprintf(char *buf, size_t size, const char *fmt, ...);
void sort(void *base, size_t num, size_t size, int (*cmp)(const void *, const void *), void *swp);

/* atomics */
#define ATOMIC_INIT(i) { (i) }
static inline int atomic_read(const atomic_t *v) { return __atomic_load_n(&v->counter, __ATOMIC_SEQ_CST); }
static inline void atomic_set(atomic_t *v, int i) { __atomic_store_n(&v->counter, i, __ATOMIC_SEQ_CST); }
static inline void atomic_inc(atomic_t *v) { __atomic_fetch_add(&v->counter, 1, __ATOMIC_SEQ_CST); }
static inline void atomic_dec(atomic_t *v) { __atomic_fetch_sub(&v->counter, 1, __ATOMIC_SEQ_CST); }
static inline int atomic_inc_return(atomic_t *v) { return __atomic_add_fetch(&v->counter, 1, __ATOMIC_SEQ_CST); }
static inline int atomic_dec_return(atomic_t *v) { return __atomic_sub_fetch(&v->counter, 1, __ATOMIC_SEQ_CST); }
static inline bool atomic_dec_and_test(atomic_t *v) { return atomic_dec_return(v) == 0; }
static inline void atomic_add(int i, atomic_t *v) { __atomic_fetch_add(&v->counter, i, __ATOMIC_SEQ_CST); }

/* ---------------------------------------------------------------- runtime (compat.c) */

void *rtwc_alloc(size_t size, bool zero);
void rtwc_free(const void *p);
void rtwc_udelay(unsigned int us);
void rtwc_msleep(unsigned int ms);
unsigned long rtwc_jiffies(void);
void rtwc_log(int level, const char *fmt, ...);
void rtwc_warn(const char *file, int line);

#define kmalloc(s, f) rtwc_alloc(s, false)
#define kzalloc(s, f) rtwc_alloc(s, true)
#define kcalloc(n, s, f) rtwc_alloc((size_t)(n) * (s), true)
#define kmalloc_array(n, s, f) rtwc_alloc((size_t)(n) * (s), false)
#define vmalloc(s) rtwc_alloc(s, false)
#define vzalloc(s) rtwc_alloc(s, true)
#define kvzalloc(s, f) rtwc_alloc(s, true)
#define kfree(p) rtwc_free(p)
#define vfree(p) rtwc_free(p)
#define kvfree(p) rtwc_free(p)
static inline void *kmemdup(const void *src, size_t len, gfp_t gfp)
{ void *p = rtwc_alloc(len, false); if (p) memcpy(p, src, len); return p; }
#define kmalloc_obj(obj, ...) rtwc_alloc(sizeof(obj), false)
#define kzalloc_obj(obj, ...) rtwc_alloc(sizeof(obj), true)
#define devm_kmemdup(dev, src, len, gfp) kmemdup(src, len, gfp)
#define devm_kmemdup_array(dev, src, n, size, gfp) kmemdup(src, (size_t)(n) * (size), gfp)
#define round_jiffies_relative(j) (j)
#define device_get_mac_address(dev, addr) (-ENOENT)
void rtwc_random(void *buf, size_t len);
#define get_random_bytes(b, l) rtwc_random(b, l)

#define HZ 1000
#define jiffies rtwc_jiffies()
#define msecs_to_jiffies(m) ((unsigned long)(m))
#define usecs_to_jiffies(u) ((unsigned long)(((u) + 999) / 1000))
#define jiffies_to_msecs(j) ((unsigned int)(j))
#define time_after(a, b) ((long)((b) - (a)) < 0)
#define time_before(a, b) time_after(b, a)
#define time_after_eq(a, b) ((long)((a) - (b)) >= 0)
#define time_is_after_jiffies(a) time_before(jiffies, a)
#define time_is_before_jiffies(a) time_after(jiffies, a)
#define udelay(us) rtwc_udelay(us)
#define ndelay(ns) rtwc_udelay(1)
#define mdelay(ms) rtwc_udelay((ms) * 1000)
#define msleep(ms) rtwc_msleep(ms)
#define usleep_range(a, b) rtwc_udelay(a)
#define fsleep(us) rtwc_udelay(us)

#define read_poll_timeout(op, val, cond, sleep_us, timeout_us, sleep_before, ...) \
({ \
    unsigned int __left = (timeout_us) / ((sleep_us) ? (sleep_us) : 1) + 1; \
    int __ret = 0; \
    if (sleep_before && (sleep_us)) rtwc_udelay(sleep_us); \
    for (;;) { \
        (val) = op(__VA_ARGS__); \
        if (cond) break; \
        if (!__left--) { (val) = op(__VA_ARGS__); __ret = (cond) ? 0 : -ETIMEDOUT; break; } \
        rtwc_udelay((sleep_us) ? (sleep_us) : 1); \
    } \
    __ret; \
})
#define read_poll_timeout_atomic read_poll_timeout

#define KERN_ERR "E"
#define KERN_WARNING "W"
#define KERN_INFO "I"
#define KERN_DEBUG "D"
#define printk(...) rtwc_log(1, __VA_ARGS__)
#define pr_err(...) rtwc_log(0, __VA_ARGS__)
#define pr_warn(...) rtwc_log(1, __VA_ARGS__)
#define pr_info(...) rtwc_log(2, __VA_ARGS__)
#define pr_debug(...) do { } while (0)
#define dev_err(d, ...) rtwc_log(0, __VA_ARGS__)
#define dev_warn(d, ...) rtwc_log(1, __VA_ARGS__)
#define dev_info(d, ...) rtwc_log(2, __VA_ARGS__)
#define dev_dbg(d, ...) do { } while (0)
#define WARN(c, ...) ({ int __c = !!(c); if (__c) { rtwc_warn(__FILE__, __LINE__); rtwc_log(1, __VA_ARGS__); } __c; })
#define WARN_ON(c) ({ int __c = !!(c); if (__c) rtwc_warn(__FILE__, __LINE__); __c; })
#define WARN_ONCE(c, ...) WARN(c, __VA_ARGS__)
#define WARN_ON_ONCE(c) WARN_ON(c)
#define BUG_ON(c) WARN_ON(c)

/* locks */
typedef struct { u64 lock; u8 irql; } spinlock_t;
struct mutex { u64 storage[8]; };
struct completion { u64 storage[4]; };
typedef struct { int dummy; } wait_queue_head_t;

void rtwc_spin_init(spinlock_t *l);
void rtwc_spin_lock(spinlock_t *l);
void rtwc_spin_unlock(spinlock_t *l);
void rtwc_mutex_init(struct mutex *m);
void rtwc_mutex_lock(struct mutex *m);
void rtwc_mutex_unlock(struct mutex *m);
void rtwc_completion_init(struct completion *c);
void rtwc_complete(struct completion *c);
unsigned long rtwc_wait_completion(struct completion *c, unsigned long timeout);

#define spin_lock_init(l) rtwc_spin_init(l)
#define spin_lock(l) rtwc_spin_lock(l)
#define spin_unlock(l) rtwc_spin_unlock(l)
#define spin_lock_bh(l) rtwc_spin_lock(l)
#define spin_unlock_bh(l) rtwc_spin_unlock(l)
#define spin_lock_irq(l) rtwc_spin_lock(l)
#define spin_unlock_irq(l) rtwc_spin_unlock(l)
#define spin_lock_irqsave(l, f) do { (f) = 0; rtwc_spin_lock(l); } while (0)
#define spin_unlock_irqrestore(l, f) do { (void)(f); rtwc_spin_unlock(l); } while (0)
#define mutex_init(m) rtwc_mutex_init(m)
#define mutex_lock(m) rtwc_mutex_lock(m)
#define mutex_unlock(m) rtwc_mutex_unlock(m)
#define mutex_destroy(m) do { } while (0)
#define init_completion(c) rtwc_completion_init(c)
#define reinit_completion(c) rtwc_completion_init(c)
#define complete(c) rtwc_complete(c)
#define complete_all(c) rtwc_complete(c)
#define wait_for_completion_timeout(c, t) rtwc_wait_completion(c, t)
#define wait_for_completion(c) rtwc_wait_completion(c, 0)
#define init_waitqueue_head(w) do { } while (0)
#define wake_up(w) do { } while (0)
#define wake_up_all(w) do { } while (0)
#define wait_event_timeout(w, cond, t) \
({ unsigned long __t = (t); while (!(cond) && __t) { rtwc_msleep(1); __t--; } __t; })

/* lists */
struct list_head { struct list_head *next, *prev; };
#define LIST_HEAD_INIT(n) { &(n), &(n) }
#define LIST_HEAD(n) struct list_head n = LIST_HEAD_INIT(n)
static inline void INIT_LIST_HEAD(struct list_head *l) { l->next = l; l->prev = l; }
static inline void __list_add(struct list_head *n, struct list_head *p, struct list_head *x)
{ x->prev = n; n->next = x; n->prev = p; p->next = n; }
static inline void list_add(struct list_head *n, struct list_head *h) { __list_add(n, h, h->next); }
static inline void list_add_tail(struct list_head *n, struct list_head *h) { __list_add(n, h->prev, h); }
static inline void list_del(struct list_head *e) { e->next->prev = e->prev; e->prev->next = e->next; e->next = e->prev = e; }
static inline void list_del_init(struct list_head *e) { list_del(e); }
static inline bool list_empty(const struct list_head *h) { return h->next == h; }
#define list_entry(p, t, m) container_of(p, t, m)
#define list_first_entry(h, t, m) list_entry((h)->next, t, m)
#define list_first_entry_or_null(h, t, m) (list_empty(h) ? NULL : list_first_entry(h, t, m))
#define list_for_each_entry(p, h, m) \
    for (p = list_entry((h)->next, typeof(*p), m); &p->m != (h); p = list_entry(p->m.next, typeof(*p), m))
#define list_for_each_entry_safe(p, n, h, m) \
    for (p = list_entry((h)->next, typeof(*p), m), n = list_entry(p->m.next, typeof(*p), m); \
         &p->m != (h); p = n, n = list_entry(n->m.next, typeof(*n), m))
#define list_for_each_entry_rcu list_for_each_entry

/* work */
struct work_struct;
typedef void (*work_func_t)(struct work_struct *work);
/* q picks the worker thread: 0 for rtw88, 1 for the station layer */
struct work_struct { struct list_head entry; work_func_t func; volatile int state; int q; };
struct delayed_work { struct work_struct work; unsigned long due; volatile int armed; struct list_head dentry; };
struct workqueue_struct { int dummy; };

void rtwc_queue_work(struct work_struct *w);
void rtwc_queue_delayed_work(struct delayed_work *w, unsigned long delay);
bool rtwc_cancel_work(struct work_struct *w, bool sync);
bool rtwc_cancel_delayed_work(struct delayed_work *w, bool sync);
void rtwc_flush_work(struct work_struct *w);

#define INIT_WORK(w, f) do { INIT_LIST_HEAD(&(w)->entry); (w)->func = (f); (w)->state = 0; (w)->q = 0; } while (0)
#define INIT_DELAYED_WORK(w, f) do { INIT_WORK(&(w)->work, f); (w)->armed = 0; INIT_LIST_HEAD(&(w)->dentry); } while (0)
#define to_delayed_work(w) container_of(w, struct delayed_work, work)
#define schedule_work(w) rtwc_queue_work(w)
#define queue_work(q, w) rtwc_queue_work(w)
#define schedule_delayed_work(w, d) rtwc_queue_delayed_work(w, d)
#define queue_delayed_work(q, w, d) rtwc_queue_delayed_work(w, d)
#define mod_delayed_work(q, w, d) do { rtwc_cancel_delayed_work(w, false); rtwc_queue_delayed_work(w, d); } while (0)
#define cancel_work_sync(w) rtwc_cancel_work(w, true)
#define cancel_work(w) rtwc_cancel_work(w, false)
#define cancel_delayed_work_sync(w) rtwc_cancel_delayed_work(w, true)
#define cancel_delayed_work(w) rtwc_cancel_delayed_work(w, false)
#define flush_work(w) rtwc_flush_work(w)
#define flush_workqueue(q) do { } while (0)
#define delayed_work_pending(w) ((w)->armed)
#define WQ_UNBOUND 1
#define WQ_HIGHPRI 2
static struct workqueue_struct rtwc_wq_dummy __attribute__((unused));
#define alloc_workqueue(n, f, m) (&rtwc_wq_dummy)
#define alloc_ordered_workqueue(n, f) (&rtwc_wq_dummy)
#define destroy_workqueue(q) do { } while (0)

/* timers */
struct timer_list { u64 ktimer[8]; u64 kdpc[8]; void (*function)(struct timer_list *); unsigned long expires; };
void rtwc_timer_setup(struct timer_list *t, void (*fn)(struct timer_list *));
int rtwc_mod_timer(struct timer_list *t, unsigned long expires);
int rtwc_del_timer(struct timer_list *t);
#define timer_setup(t, fn, flags) rtwc_timer_setup(t, fn)
#define mod_timer(t, e) rtwc_mod_timer(t, e)
#define del_timer_sync(t) rtwc_del_timer(t)
#define del_timer(t) rtwc_del_timer(t)
#define timer_delete_sync(t) rtwc_del_timer(t)
#define timer_container_of(var, t, f) container_of(t, typeof(*var), f)
#define from_timer(var, t, f) container_of(t, typeof(*var), f)

/* ewma, from linux/average.h */
#define DECLARE_EWMA(name, _precision, _weight_rcp) \
    struct ewma_##name { unsigned long internal; }; \
    static inline void ewma_##name##_init(struct ewma_##name *e) { e->internal = 0; } \
    static inline unsigned long ewma_##name##_read(struct ewma_##name *e) { return e->internal >> (_precision); } \
    static inline void ewma_##name##_add(struct ewma_##name *e, unsigned long val) \
    { \
        unsigned long internal = READ_ONCE(e->internal); \
        unsigned long weight_rcp = ilog2(_weight_rcp); \
        unsigned long precision = _precision; \
        WRITE_ONCE(e->internal, internal ? \
            (((internal << weight_rcp) - internal) + (val << precision)) >> weight_rcp : \
            (val << precision)); \
    }

/* firmware */
struct firmware { size_t size; const u8 *data; };
struct device { void *priv; };
int rtwc_request_firmware(const struct firmware **fw, const char *name);
void rtwc_release_firmware(const struct firmware *fw);
#define request_firmware(fw, name, dev) rtwc_request_firmware(fw, name)
#define release_firmware(fw) rtwc_release_firmware(fw)
#define FW_ACTION_UEVENT 1
static inline int request_firmware_nowait(void *m, int u, const char *name, struct device *d, gfp_t g,
                                          void *ctx, void (*cont)(const struct firmware *, void *))
{ const struct firmware *fw = NULL; rtwc_request_firmware(&fw, name); cont(fw, ctx); return 0; }
#define dev_coredumpv(d, data, len, gfp) rtwc_free(data)
#define THIS_MODULE NULL

/* ---------------------------------------------------------------- sk_buff */

#define NET_SKB_PAD 64
struct sk_buff {
    struct sk_buff *next, *prev;
    u8 *head;
    u8 *data;
    unsigned int len;
    unsigned int end;
    u16 queue_mapping;
    u16 protocol;
    u32 priority;
    u8 cb[56] __aligned(8);
};
struct sk_buff_head { struct sk_buff *next, *prev; u32 qlen; spinlock_t lock; };

static inline struct sk_buff *__rtwc_alloc_skb(unsigned int size, unsigned int headroom)
{
    struct sk_buff *skb = rtwc_alloc(sizeof(*skb), true);
    if (!skb) return NULL;
    skb->head = rtwc_alloc(size + headroom, false);
    if (!skb->head) { rtwc_free(skb); return NULL; }
    skb->data = skb->head + headroom;
    skb->end = size + headroom;
    return skb;
}
#define alloc_skb(s, g) __rtwc_alloc_skb(s, 0)
#define dev_alloc_skb(s) __rtwc_alloc_skb(s, NET_SKB_PAD)
static inline void kfree_skb(struct sk_buff *skb) { if (skb) { rtwc_free(skb->head); rtwc_free(skb); } }
#define dev_kfree_skb(s) kfree_skb(s)
#define dev_kfree_skb_any(s) kfree_skb(s)
#define dev_kfree_skb_irq(s) kfree_skb(s)
#define consume_skb(s) kfree_skb(s)
static inline unsigned int skb_headroom(const struct sk_buff *s) { return (unsigned int)(s->data - s->head); }
static inline unsigned int skb_tailroom(const struct sk_buff *s) { return s->end - skb_headroom(s) - s->len; }
static inline u8 *skb_tail_pointer(const struct sk_buff *s) { return s->data + s->len; }
static inline void *skb_put(struct sk_buff *s, unsigned int len) { u8 *t = s->data + s->len; s->len += len; return t; }
static inline void *skb_put_data(struct sk_buff *s, const void *d, unsigned int len) { void *t = skb_put(s, len); memcpy(t, d, len); return t; }
static inline void *skb_put_zero(struct sk_buff *s, unsigned int len) { void *t = skb_put(s, len); memset(t, 0, len); return t; }
static inline void *skb_push(struct sk_buff *s, unsigned int len) { s->data -= len; s->len += len; return s->data; }
static inline void *skb_pull(struct sk_buff *s, unsigned int len) { if (len > s->len) return NULL; s->data += len; s->len -= len; return s->data; }
static inline void skb_reserve(struct sk_buff *s, int len) { s->data += len; }
static inline void skb_trim(struct sk_buff *s, unsigned int len) { if (s->len > len) s->len = len; }
static inline u16 skb_get_queue_mapping(const struct sk_buff *s) { return s->queue_mapping; }
static inline void skb_set_queue_mapping(struct sk_buff *s, u16 q) { s->queue_mapping = q; }
static inline int skb_linearize(struct sk_buff *s) { return 0; }
static inline struct sk_buff *skb_copy(const struct sk_buff *s, gfp_t g)
{ struct sk_buff *n = __rtwc_alloc_skb(s->end, 0); if (!n) return NULL; n->data = n->head + skb_headroom(s); memcpy(n->head, s->head, s->end); n->len = s->len; memcpy(n->cb, s->cb, sizeof(n->cb)); return n; }

static inline void skb_queue_head_init(struct sk_buff_head *q)
{ q->next = q->prev = (struct sk_buff *)q; q->qlen = 0; spin_lock_init(&q->lock); }
#define __skb_queue_head_init(q) skb_queue_head_init(q)
static inline u32 skb_queue_len(const struct sk_buff_head *q) { return q->qlen; }
static inline bool skb_queue_empty(const struct sk_buff_head *q) { return q->next == (const struct sk_buff *)q; }
static inline struct sk_buff *skb_peek(const struct sk_buff_head *q)
{ struct sk_buff *s = q->next; return s == (const struct sk_buff *)q ? NULL : s; }
static inline void __skb_insert(struct sk_buff *n, struct sk_buff *prev, struct sk_buff *next, struct sk_buff_head *q)
{ n->next = next; n->prev = prev; next->prev = prev->next = n; q->qlen++; }
static inline void __skb_queue_tail(struct sk_buff_head *q, struct sk_buff *n) { __skb_insert(n, q->prev, (struct sk_buff *)q, q); }
static inline void __skb_queue_head(struct sk_buff_head *q, struct sk_buff *n) { __skb_insert(n, (struct sk_buff *)q, q->next, q); }
static inline void __skb_unlink(struct sk_buff *s, struct sk_buff_head *q)
{ q->qlen--; s->next->prev = s->prev; s->prev->next = s->next; s->next = s->prev = NULL; }
static inline struct sk_buff *__skb_dequeue(struct sk_buff_head *q) { struct sk_buff *s = skb_peek(q); if (s) __skb_unlink(s, q); return s; }
static inline void skb_queue_tail(struct sk_buff_head *q, struct sk_buff *n) { spin_lock(&q->lock); __skb_queue_tail(q, n); spin_unlock(&q->lock); }
static inline void skb_queue_head(struct sk_buff_head *q, struct sk_buff *n) { spin_lock(&q->lock); __skb_queue_head(q, n); spin_unlock(&q->lock); }
static inline struct sk_buff *skb_dequeue(struct sk_buff_head *q) { struct sk_buff *s; spin_lock(&q->lock); s = __skb_dequeue(q); spin_unlock(&q->lock); return s; }
static inline void skb_unlink(struct sk_buff *s, struct sk_buff_head *q) { spin_lock(&q->lock); __skb_unlink(s, q); spin_unlock(&q->lock); }
static inline void skb_queue_purge(struct sk_buff_head *q) { struct sk_buff *s; while ((s = skb_dequeue(q))) kfree_skb(s); }
#define __skb_queue_purge(q) skb_queue_purge(q)
#define skb_queue_walk(q, s) for (s = (q)->next; s != (struct sk_buff *)(q); s = s->next)
#define skb_queue_walk_safe(q, s, t) for (s = (q)->next, t = s->next; s != (struct sk_buff *)(q); s = t, t = s->next)
static inline void skb_queue_splice_init(struct sk_buff_head *l, struct sk_buff_head *h)
{ struct sk_buff *s; while ((s = __skb_dequeue(l))) __skb_queue_tail(h, s); }

/* ---------------------------------------------------------------- ethernet */

#define ETH_ALEN 6
#define ETH_HLEN 14
#define ETH_P_IP 0x0800
#define ETH_P_PAE 0x888E
#define ETH_P_ARP 0x0806
#define IPPROTO_UDP 17
struct iphdr { u8 ihl_version; u8 tos; __be16 tot_len; __be16 id; __be16 frag_off; u8 ttl; u8 protocol; u16 check; __be32 saddr; __be32 daddr; };
struct udphdr { __be16 source; __be16 dest; __be16 len; u16 check; };
/* the station layer hands rtw_tx frames whose payload starts with the IP header */
static inline struct iphdr *ip_hdr(const struct sk_buff *s) { return (struct iphdr *)s->data; }
static inline struct udphdr *udp_hdr(const struct sk_buff *s) { return (struct udphdr *)(s->data + ((s->data[0] & 0xf) * 4)); }
#define offsetofend(t, m) (offsetof(t, m) + sizeof_field(t, m))
static inline void ether_addr_copy(u8 *d, const u8 *s) { memcpy(d, s, ETH_ALEN); }
static inline bool ether_addr_equal(const u8 *a, const u8 *b) { return !memcmp(a, b, ETH_ALEN); }
static inline void eth_zero_addr(u8 *a) { memset(a, 0, ETH_ALEN); }
static inline void eth_broadcast_addr(u8 *a) { memset(a, 0xff, ETH_ALEN); }
static inline bool is_zero_ether_addr(const u8 *a) { return !(a[0] | a[1] | a[2] | a[3] | a[4] | a[5]); }
static inline bool is_broadcast_ether_addr(const u8 *a) { return (a[0] & a[1] & a[2] & a[3] & a[4] & a[5]) == 0xff; }
static inline bool is_multicast_ether_addr(const u8 *a) { return a[0] & 1; }
static inline bool is_valid_ether_addr(const u8 *a) { return !is_multicast_ether_addr(a) && !is_zero_ether_addr(a); }
static inline void eth_random_addr(u8 *a) { rtwc_random(a, ETH_ALEN); a[0] &= 0xfe; a[0] |= 0x02; }
static inline void get_random_mask_addr(u8 *buf, const u8 *addr, const u8 *mask) { memcpy(buf, addr, ETH_ALEN); }
#define pr_fmt(x) x
#define MACSTR "%02x:%02x:%02x:%02x:%02x:%02x"

#include "rtwmac80211.h"

#endif
