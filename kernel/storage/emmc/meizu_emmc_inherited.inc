/* SPDX-License-Identifier: MIT */
#include "emmc_pio.h"

/* Meizu 15 GOP row 1536, 1080 pixels per row. One-shot diagnostic. */
static volatile uint32_t *pio_strip;
static unsigned pio_step, pio_pending;
static uint32_t pio_fifo[128], pio_words;
static uint32_t pio_ready, pio_before, pio_after;
static unsigned pio_short_wait;
static uint16_t pio_mode;
static unsigned pio_rejected;
static void
pio_draw(unsigned n)
{
    if (!pio_strip || n <= pio_step || n > 15) return;
    for (unsigned y = 0; y < 32; ++y)
        for (unsigned x = 12; x < 60; ++x)
            pio_strip[y*1080 + (n-1)*72 + x] = 0xffffffffU;
    __asm__ volatile ("dsb sy" ::: "memory");
    pio_step = n;
}

static void
pio_mark(unsigned n)
{
    /* No framebuffer traffic from command issue until request return. */
    if (n >= 6 && n <= 13)
        pio_pending |= 1U << n;
    else
        pio_draw(n);
}

/* Never sleep during the early single-sector diagnostic. wait_status
 * still has both an elapsed-time limit and a finite poll count. */
static void
meizu_pio_spin(void *context, uint32_t us)
{
    (void)context;
    (void)us;
    __asm__ volatile ("yield" ::: "memory");
}

static uint32_t
meizu_pio_read32(void *context, uint16_t offset)
{
    if (offset == 0x10) pio_mark(10);
    if (offset == 0x34) pio_mark(3);
    /* Single eMMC CMD8 only. Drain the FIFO without interleaved register or
     * framebuffer accesses, then serve the cached words to the PIO caller. */
    if (offset == 0x20) {
        if (!pio_words) {
            volatile uint32_t *regs = (volatile uint32_t *)context;
            pio_mark(12);
            pio_ready = regs[0x24 / 4];
            uint64_t start = meizu_rpm_v0_now(context);
            uint64_t elapsed = 0;
            for (unsigned i = 0; i < 100000; ++i) {
                meizu_pio_spin(context, 1);
                elapsed = meizu_rpm_v0_now(context) - start;
                if (elapsed >= 100) break;
            }
            pio_short_wait = elapsed < 100;
            pio_before = regs[0x24 / 4];
            for (unsigned i = 0; i < 128; ++i) {
                uint32_t word = regs[0x20 / 4];
                __asm__ volatile ("dsb sy" ::: "memory");
                pio_fifo[i] = word;
            }
            __asm__ volatile ("dsb sy" ::: "memory");
            pio_after = regs[0x24 / 4];
            pio_mark(13);
        }
        return pio_fifo[pio_words++];
    }
    uint32_t v = *(volatile uint32_t *)((vm_offset_t)context + offset);
    if (offset == 0x30 && (v & 1)) pio_mark(7);
    if (offset == 0x30 && (v & 32)) pio_mark(11);
    return v;
}

static void
meizu_pio_write16(void *context, uint16_t offset, uint16_t value)
{
    /* Stage the two halves for a single aligned CMD8 issue. */
    if (offset == 0x0c) {
        pio_mode = value;
        return;
    }
    if (offset == 0x0e) {
        pio_mark(5);
        if (pio_mode != 0x0010U || value != 0x083aU) {
            pio_rejected = 1;
            return;
        }
        *(volatile uint32_t *)((vm_offset_t)context + 0x0c) =
            ((uint32_t)value << 16) | pio_mode;
        pio_mode = 0;
    } else {
        *(volatile uint16_t *)((vm_offset_t)context + offset) = value;
    }
    __asm__ volatile ("dsb sy" ::: "memory");
    if (offset == 0x0e) pio_mark(6);
}

static void
meizu_pio_write32(void *context, uint16_t offset, uint32_t value)
{
    if (offset == 0x38) pio_mark(4);
    if (offset == 0x30 && value == 1) pio_mark(8);
    *(volatile uint32_t *)((vm_offset_t)context + offset) = value;
    __asm__ volatile ("dsb sy" ::: "memory");
    if (offset == 0x30 && value == 1) pio_mark(9);
}

void
meizu_emmc_inherited_probe(void)
{
    static const struct emmc_pio_ops ops = {
        meizu_pio_read32, meizu_pio_write16, meizu_pio_write32,
        meizu_rpm_v0_now, meizu_pio_spin
    };
    pio_strip = (volatile uint32_t *)ml_io_map_with_prot(
        0x9d400000 + 1536 * 4320, 0x24000, VM_PROT_READ | VM_PROT_WRITE);
    pio_mark(1);
    vm_offset_t registers = ml_io_map_with_prot(0xc0c4000, 0x1000,
        VM_PROT_READ | VM_PROT_WRITE);
    struct emmc_pio_host host = {
        .ops = &ops, .context = (void *)registers, .sectors = 244277248,
        .command_timeout_us = 50000, .data_timeout_us = 100000,
        .poll_interval_us = 1, .block_addressed = 1, .ack_ready_before_read = 1,
    };
    uint8_t sector[512];
    uint32_t report = 0x6150ff00;
    uint32_t detail = 0;

    if (registers != 0) {
        pio_mark(2);
        pio_words = 0;
        pio_pending = 0;
        pio_short_wait = 0;
        pio_mode = 0;
        pio_rejected = 0;
        int result = emmc_pio_read_inherited_ext_csd(&host, sector, sizeof(sector));
        uint32_t final_state = pio_words == 128 ?
            *(volatile uint32_t *)(registers + 0x24) : 0;
        for (unsigned n = 6; n <= 13; ++n)
            if (pio_pending & (1U << n)) pio_draw(n);
        if (pio_words == 128) pio_mark(14);
        report = 0x61500000 | ((uint32_t)-result << 8) | host.phase;
        detail = result == EMMC_PIO_CARD_ERROR ?
            host.last_card_status : host.last_interrupt_status;
        /* Diagnostic fingerprint only. TRANSFER is reached after all 128
         * words. Never accept a timed-out buffer as a successful read. */
        if (result == EMMC_PIO_OK ||
            (result == EMMC_PIO_TIMEOUT && host.phase == EMMC_PIO_TRANSFER)) {
            report = (result == EMMC_PIO_OK ? 0x61510000U : 0x61520000U) |
                ((uint32_t)sector[192] << 8) | sector[196];
            /* EXT_CSD SEC_COUNT is little endian. */
            detail = (uint32_t)sector[212] | ((uint32_t)sector[213] << 8) |
                ((uint32_t)sector[214] << 16) | ((uint32_t)sector[215] << 24);
            unsigned same = 1;
            while (same < 128 && pio_fifo[same] == pio_fifo[0])
                ++same;
            if (same == 128 && pio_fifo[0] != 0) {
                report = result == EMMC_PIO_OK ? 0x61540000U : 0x61550000U;
                detail = pio_fifo[0];
            } else if (result == EMMC_PIO_TIMEOUT && same == 128 && pio_fifo[0] == 0 &&
                emmc_pio_sector_crc32(sector) == 0xb2aa7578U) {
                /* Four 12-bit Present State samples, oldest first. */
                report = 0x61530000U | ((pio_ready & 0xfffU) << 4) |
                    ((pio_before >> 8) & 0xfU);
                detail = ((pio_before & 0xffU) << 24) |
                    ((pio_after & 0xfffU) << 12) | (final_state & 0xfffU);
            }
        }
    }
    if (pio_rejected) report = 0x61570000U | pio_mode;
    if (pio_short_wait) report |= 0x00080000U;
    pio_mark(15);
    loader_jump(2, ((uint64_t)report << 32) | detail);
}

/* Draw 4 x 3 register pairs in the unused rows below the loader bars. */
static void
meizu_hex_field(volatile uint32_t *fb, unsigned x, unsigned y,
    uint32_t value, unsigned digits, uint32_t color)
{
    static const uint8_t rows[16][7] = {
        {14,17,19,21,25,17,14}, {4,12,4,4,4,4,14},
        {14,17,1,2,4,8,31}, {30,1,1,14,1,1,30},
        {2,6,10,18,31,2,2}, {31,16,16,30,1,1,30},
        {14,16,16,30,17,17,14}, {31,1,2,4,8,8,8},
        {14,17,17,14,17,17,14}, {14,17,17,15,1,1,14},
        {14,17,17,31,17,17,17}, {30,17,17,30,17,17,30},
        {15,16,16,16,16,16,15}, {30,17,17,17,17,17,30},
        {31,16,16,30,16,16,31}, {31,16,16,30,16,16,16}
    };
    for (unsigned i = 0; i < digits; ++i) {
        unsigned digit = (value >> (4 * (digits - i - 1))) & 15U;
        for (unsigned r = 0; r < 35; ++r)
            for (unsigned c = 0; c < 30; ++c)
                fb[(y + r) * 1080 + x + i * 30 + c] =
                    (rows[digit][r / 5] & (16U >> (c / 5))) ? color : 0;
    }
}

/* Display decimal checkpoints even if the return stub is never reached. */
static uint32_t
mz_decimal(unsigned n)
{
    return (n / 100 % 10) * 256 + (n / 10 % 10) * 16 + n % 10;
}

static void
meizu_root_progress(uint64_t n)
{
    static volatile uint32_t *screen;
    static unsigned sequence;
    if (n == 175 && !screen) {
        screen = (volatile uint32_t *)ml_io_map_with_prot(
            0x9d400000 + 1280 * 4320, 376 * 4320, VM_PROT_READ | VM_PROT_WRITE);
    }
    if (!screen || n > 999) return;
    if (n == 515 || n == 516 || n == 526 || n == 527) return;
    unsigned seq = __atomic_fetch_add(&sequence, 1U, __ATOMIC_RELAXED);
    unsigned pos = seq % (loader_stub_slot[2] == 536 ? 16U : 24U);
    unsigned x = 16 + (pos % 4) * 264, y = 16 + (pos / 4) * 56;
    meizu_hex_field(screen, x + 110, y, mz_decimal((unsigned)n), 3, 0xffffffffU);
    meizu_hex_field(screen, x, y, mz_decimal(seq + 1), 3, 0xff70e070U);
    /* Checkpoint 536: PID, syscall, x0 and x2, then the full saved PC and x1.
     * Flag any high bits outside the short fields instead of silently truncating. */
    if (n == 536 && loader_stub_slot[2] == 536 && loader_probe_values[16] == 536) {
        const uint64_t *v = loader_probe_values;
        const uint32_t green = 0xff70e070U, white = 0xffffffffU;
        unsigned overflow = (v[10] > 255 || v[11] > 255 || v[13] > 255 || v[15] > 255);
        for (unsigned i = 0; i < 4; i++) {
            unsigned left = 16 + 264 * i;
            unsigned slot = i < 2 ? i + 10 : (i == 2 ? 13 : 15);
            meizu_hex_field(screen, left, 240, 0xA0 + i, 2, green);
            meizu_hex_field(screen, left + 110, 240, (uint32_t)v[slot], 2, white);
        }
        for (unsigned i = 0; i < 2; i++) {
            unsigned top = 288 + 48 * i;
            uint64_t value = v[12 + 2 * i];
            meizu_hex_field(screen, 16, top, 0xB0 + i, 2, green);
            meizu_hex_field(screen, 126, top, (uint32_t)(value >> 32), 8, white);
            meizu_hex_field(screen, 366, top, (uint32_t)value, 8, white);
        }
        meizu_hex_field(screen, 808, 288, 0xF0, 2, green);
        meizu_hex_field(screen, 918, 288, overflow, 2, white);
    }
    /* Final row for the init execve return. A1 01 means /sbin/launchd.
     * E0 is followed by all 32 bits of errno in hex, including zero. */
    if (n == 535 && loader_stub_slot[2] == 535 && loader_probe_values[16] == 535) {
        meizu_hex_field(screen, 16, 336, 0xA1, 2, 0xff70e070U);
        meizu_hex_field(screen, 126, 336, (uint32_t)loader_probe_values[14], 2, 0xffffffffU);
        meizu_hex_field(screen, 280, 336, 0xE0, 2, 0xff70e070U);
        meizu_hex_field(screen, 390, 336, (uint32_t)loader_probe_values[15], 8, 0xffffffffU);
    }
    __asm__ volatile ("dsb sy" ::: "memory");
}

/* Compact uppercase preview only. Matching uses the original UTF-16LE. */
static void
mz_show_label(volatile uint32_t *fb, unsigned y, unsigned slot, const uint32_t *entry)
{
    static const uint8_t rows[][7] = {
        {14,17,17,31,17,17,17},{30,17,17,30,17,17,30},{15,16,16,16,16,16,15},
        {30,17,17,17,17,17,30},{31,16,16,30,16,16,31},{31,16,16,30,16,16,16},
        {15,16,16,23,17,17,15},{17,17,17,31,17,17,17},{14,4,4,4,4,4,14},
        {7,2,2,2,2,18,12},{17,18,20,24,20,18,17},{16,16,16,16,16,16,31},
        {17,27,21,21,17,17,17},{17,25,21,19,17,17,17},{14,17,17,17,17,17,14},
        {30,17,17,30,16,16,16},{14,17,17,17,21,18,13},{30,17,17,30,20,18,17},
        {15,16,16,14,1,1,30},{31,4,4,4,4,4,4},{17,17,17,17,17,17,14},
        {17,17,17,17,17,10,4},{17,17,17,21,21,27,17},{17,17,10,4,10,17,17},
        {17,17,10,4,4,4,4},{31,1,2,4,8,16,31},
        {0,0,0,0,0,0,31},{0,0,0,31,0,0,0},{14,17,1,2,4,0,4}
    };
    meizu_hex_field(fb, 18, y, slot, 2, 0xff70e070U);
    const uint8_t *s = (const uint8_t *)(entry + 14);
    for (unsigned i = 0; i < 36; ++i) {
        unsigned ch = s[2*i] | ((unsigned)s[2*i+1] << 8);
        if (!ch) break;
        unsigned x = 96 + i * 27;
        if (ch >= '0' && ch <= '9') {
            meizu_hex_field(fb, x, y, ch - '0', 1, 0xffffffffU);
            continue;
        }
        if (ch >= 'a' && ch <= 'z') ch -= 32;
        unsigned g = ch >= 'A' && ch <= 'Z' ? ch - 'A' :
            ch == '_' ? 26 : ch == '-' ? 27 : 28;
        for (unsigned r = 0; r < 28; ++r)
            for (unsigned c = 0; c < 24; ++c)
                fb[(y + r + 3) * 1080 + x + c] =
                    (rows[g][r / 4] & (16U >> (c / 4))) ? 0xffffffffU : 0;
    }
}

/* The last KiB holds the firmware reference, separate from the DMA target. */
static volatile uint32_t meizu_probe_page[1024] __attribute__((aligned(4096))) = {
    [0] = 0x620e4d5aU, [1] = 0xa37895bcU, [1023] = 0x8da113e6U
};

/* One 512-byte CMD17 using the confirmed UEFI data area. The descriptor
 * and guards live inside the same reserved page for the entire boot. */
static void
meizu_adma_read_once(volatile uint32_t *p, uint64_t base,
    volatile uint32_t *r, unsigned pass, uint32_t *v)
{
    /* 0..18 primary, 19 backup header, then explicit backup LBAs only. */
    unsigned lba = pass < 4 ? ((pass & 1U) ^ 1U) :
        pass < 19 ? pass - 2 : pass == 19 ? 244277247U : pass;
    v[0] = 1;
    if (!r || (pass >= 20 &&
        (lba < 244277215U || lba >= 244277247U))) return;
    v[0] = 2;
    v[1] = r[0x30 / 4];
    v[2] = r[0x24 / 4];
    v[3] = r[0x28 / 4];
    v[4] = r[0x0c / 4];
    v[5] = r[0x40 / 4];
    if (!base || (base & 4095U) || ml_vtophys((vm_offset_t)&p[128]) != base + 512 ||
        base > 0xfffff000ULL || base != static_kvtophys((const void *)p) ||
        ml_vtophys((vm_offset_t)&p[512]) != base + 2048 ||
        ml_vtophys((vm_offset_t)&p[1023]) != base + 4092 ||
        v[1] || (v[2] & 0xfffU) != 0xf0U || v[3] != 0xb38U ||
        v[4] != 0x11220013U || v[5] != 0x742dc8b2U ||
        (r[0x2c / 4] & 7U) != 7U || (r[0x34 / 4] & 0x027f0003U) != 0x027f0003U ||
        r[0x38 / 4] || r[0x54 / 4] || r[0x58 / 4] || r[0x5c / 4]) return;

    volatile uint32_t *buf = p + 128;
    volatile uint32_t *desc = p + 512;
    p[127] = 0x619abcdeU;
    p[256] = 0x619edcbaU;
    for (unsigned i = 0; i < 128; ++i) buf[i] = 0xa5a50000U ^ (pass << 8) ^ i;
    desc[0] = 0x02000023U; /* ADMA2 v3, 512 bytes, VALID | END | TRAN */
    desc[1] = (uint32_t)base + 512;
    desc[2] = 0;
    desc[3] = 0;
    uint64_t ctr;
    __asm__ volatile ("mrs %0, ctr_el0" : "=r"(ctr));
    unsigned line = 4U << ((ctr >> 16) & 15U);
    if (line < 16 || line > 256) return;
    for (unsigned off = 0; off < 4096; off += line)
        __asm__ volatile ("dc civac, %0" :: "r"((vm_offset_t)p + off) : "memory");
    __asm__ volatile ("dsb sy" ::: "memory");

    r[0x5c / 4] = 0;
    r[0x58 / 4] = (uint32_t)base + 2048;
    r[0x04 / 4] = 0x00010200U;
    r[0x08 / 4] = lba;
    __asm__ volatile ("dsb sy" ::: "memory");
    v[0] = 3;
    v[3] = r[0x58 / 4];
    v[4] = r[0x04 / 4];
    v[5] = r[0x08 / 4];
    if (v[3] != base + 2048 || r[0x5c / 4] || v[4] != 0x10200U ||
        v[5] != lba || r[0x30 / 4] || (r[0x24 / 4] & 7U)) {
        r[0x58 / 4] = 0;
        __asm__ volatile ("dsb sy" ::: "memory");
        return;
    }
    r[0x0c / 4] = 0x11220013U;
    __asm__ volatile ("dsb sy" ::: "memory");
    uint64_t t = meizu_rpm_v0_now(NULL);
    v[0] = 4;
    for (unsigned i = 0; i < 1000000; ++i) {
        v[1] = r[0x30 / 4];
        if (v[1] & 0xffff8000U) { v[0] = 5; break; }
        if ((v[1] & 3U) == 3U) { v[0] = 6; break; }
        if (meizu_rpm_v0_now(NULL) - t >= 100000) break;
        __asm__ volatile ("yield" ::: "memory");
    }
    v[2] = r[0x24 / 4];
    v[3] = r[0x10 / 4];
    v[4] = r[0x54 / 4];
    v[5] = r[0x58 / 4];
    v[9] = r[0x04 / 4];
    v[10] = r[0x0c / 4];
    v[11] = (uint32_t)(meizu_rpm_v0_now(NULL) - t);
    if (v[0] != 6 || (v[2] & 7U)) return;
    r[0x30 / 4] = 3;
    r[0x58 / 4] = 0;
    __asm__ volatile ("dsb sy" ::: "memory");
    for (unsigned off = 0; off < 1536; off += line)
        __asm__ volatile ("dc ivac, %0" :: "r"((vm_offset_t)p + off) : "memory");
    __asm__ volatile ("dsb sy" ::: "memory");
    uint32_t copy[128];
    uint32_t any = 0;
    for (unsigned i = 0; i < 128; ++i) {
        copy[i] = buf[i];
        any |= copy[i];
    }
    if (!any && lba < 2) v[8] |= 16U;
    v[7] = emmc_pio_sector_crc32((const uint8_t *)copy);
    v[9] = copy[0];
    v[10] = copy[1];
    if (p[127] != 0x619abcdeU || p[256] != 0x619edcbaU) v[8] |= 0x10000U;
    if ((v[3] & 0xfff98008U) || v[4]) v[8] |= 0x20000U;
    if (lba < 2) {
        if (lba ? (copy[0] != 0x20494645U || copy[1] != 0x54524150U)
                : (copy[127] >> 16) != 0xaa55U) v[8] |= 1U;
        if (v[7] != (lba ? 0x1337df93U : 0xa22ab8baU)) v[8] |= 2U;
    }
    if (p[0] != 0x620e4d5aU || p[1023] != 0x8da113e6U) v[8] |= 4U;
    if (r[0x30 / 4] || r[0x58 / 4] || r[0x5c / 4]) v[8] |= 8U;
    v[0] = v[8] ? 7 : 8;
}

static uint32_t
meizu_gpt_crc(uint32_t crc, const volatile uint8_t *data, unsigned bytes)
{
    while (bytes--) {
        crc ^= *data++;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1U) ? 0xedb88320U : 0);
    }
    return crc;
}

static uint32_t meizu_primary_entries[60][32];
extern int meizu_bsd_read_probe(int (*)(unsigned, uint32_t *), uint32_t *, uint32_t *,
    unsigned, uint64_t, const uint32_t *);
static uint32_t mz_backup_header[128];
static volatile uint32_t *mz_regs;
static uint32_t mz_result[17 * 128];
extern int meizu_bsd_group_probe(const uint32_t *, uint32_t *);

/* Translate a nonempty byte window within a validated GPT entry. No I/O. */
static int
mz_partition_window(const uint32_t *entry, uint64_t offset, uint64_t length,
    uint64_t *absolute)
{
    if (!(entry[0] | entry[1] | entry[2] | entry[3]) || entry[9] || entry[11] ||
        entry[8] < 34 || entry[10] < entry[8] || entry[10] >= 244277247U) return 0;
    uint64_t size = ((uint64_t)entry[10] - entry[8] + 1) << 9;
    if (!length || offset >= size || length > size - offset) return 0;
    *absolute = ((uint64_t)entry[8] << 9) + offset;
    return 1;
}
static unsigned mz_reads;
static int
mz_read_metadata(unsigned lba, uint32_t *dst)
{
    if (!mz_regs) return -1;
    unsigned base = mz_backup_header[18];
    if (lba > 16 && lba != 244277247U &&
        (base < 244277215U || base > 244277232U || lba < base || lba - base >= 15))
        return -1;
    uint32_t v[12] = {0};
    volatile uint32_t *p = meizu_probe_page;
    unsigned pass = lba < 2 ? (lba ^ 1U) : lba <= 16 ? lba + 2 :
        lba == 244277247U ? 19 : lba;
    meizu_adma_read_once(p, ml_vtophys((vm_offset_t)p), mz_regs, pass, v);
    if (v[0] != 8) return -1;
    for (unsigned i = 0; i < 128; ++i) dst[i] = p[128+i];
    ++mz_reads;
    return 0;
}

void
meizu_emmc_inherited_snapshot(void)
{
    static const uint8_t labels[] = {
        0xa0, 0xa1, 0xa2, 0xb0, 0xb1, 0xb2,
        0xc0, 0xc1, 0xc2, 0xd0, 0xd1, 0xd2
    };
    volatile uint32_t *p = meizu_probe_page;
    uint64_t start = ml_vtophys((vm_offset_t)p);
    volatile uint32_t *regs = (volatile uint32_t *)ml_io_map_with_prot(
        0xc0c4000, 0x1000, VM_PROT_READ | VM_PROT_WRITE);
    uint32_t values[12] = {0};
    unsigned done = 0, stage = 0;
    uint32_t detail = 0;
    uint32_t reference[128];
    for (unsigned i = 0; i < 128; ++i) reference[i] = p[768 + i];
    uint32_t crc = emmc_pio_sector_crc32((const uint8_t *)reference);
    if (p[2] != 5 || p[3] != start || p[4] != 1 || p[5] ||
        p[6] != crc || crc != 0x1337df93U || reference[0] != 0x20494645U ||
        reference[1] != 0x54524150U || p[1023] != 0x8da113e6U) {
        stage = 9;
        values[0] = p[2];
        values[1] = p[5];
        values[2] = detail = crc;
    }
    for (unsigned pass = 0; pass < 4 && stage != 9; ++pass) {
        uint32_t v[12] = {0};
        meizu_adma_read_once(p, start, regs, pass, v);
        if (v[0] == 8) {
            for (unsigned i = 0; i < 128; ++i) {
                if (p[768 + i] != reference[i]) v[8] |= 32U;
                if (!(pass & 1U) && p[128 + i] != reference[i]) v[8] |= 64U;
            }
            if (v[8]) v[0] = 7;
        }
        stage = v[0];
        detail = stage == 7 ? v[8] : stage == 8 ? v[7] : v[1];
        values[3 * pass] = stage;
        values[3 * pass + 1] = stage >= 7 ? v[7] : v[1];
        values[3 * pass + 2] = v[11];
        if (stage != 8) break;
        ++done;
    }
    if (done == 4) {
        /* Both XNU header reads matched the independent reference word for word. */
        values[0] = reference[3];
        values[1] = reference[4];
        reference[4] = 0;
        values[2] = ~meizu_gpt_crc(~0U, (const uint8_t *)reference, 92);
        values[3] = reference[18];
        values[4] = reference[20];
        values[5] = reference[21];
        values[6] = reference[22];
        values[7] = values[8] = values[9] = values[10] = values[11] = 0;
        stage = 10;
        detail = values[2];
        if (values[0] == 92 && values[1] == values[2] && reference[2] == 0x10000 &&
            reference[6] == 1 && !reference[7] && reference[8] == 244277247U &&
            !reference[9] && reference[10] >= 34 && !reference[11] &&
            reference[12] >= reference[10] && reference[12] < 244277247U &&
            !reference[13] && reference[18] == 2 && !reference[19] &&
            reference[20] == 60 && reference[21] == 128) {
            uint32_t remaining = reference[20], rolling = ~0U;
            while (remaining) {
                uint32_t v[12] = {0};
                values[9] = done - 2;
                meizu_adma_read_once(p, start, regs, done, v);
                stage = v[0];
                values[10] += v[11];
                if (stage != 8) {
                    values[11] = detail = stage == 7 ? v[8] : v[1];
                    break;
                }
                unsigned entries = remaining > 4 ? 4 : remaining;
                for (unsigned i = 0; i < entries; ++i) {
                    volatile uint32_t *entry = p + 128 + 32 * i;
                    for (unsigned j = 0; j < 32; ++j)
                        meizu_primary_entries[60 - remaining + i][j] = entry[j];
                    if (entry[0] | entry[1] | entry[2] | entry[3]) ++values[8];
                }
                rolling = meizu_gpt_crc(rolling, (volatile uint8_t *)(p + 128), entries * 128);
                values[7] = ~rolling;
                ++done;
                remaining -= entries;
            }
            if (!remaining) {
                detail = values[7];
                stage = values[6] == values[7] && values[8] ? 12 : 11;
            }
        }
        values[11] = stage;
    }
    if (stage == 12) {
        uint32_t v[12] = {0};
        uint32_t backup[23];
        for (unsigned i = 0; i < 12; ++i) values[i] = 0;
        values[9] = 244277247U;
        meizu_adma_read_once(p, start, regs, done, v);
        stage = v[0];
        detail = stage == 7 ? v[8] : v[1];
        if (stage == 8) {
            ++done;
            for (unsigned i = 0; i < 23; ++i) backup[i] = p[128+i];
            for (unsigned i = 0; i < 128; ++i) mz_backup_header[i] = p[128+i];
            values[0] = backup[18];
            values[1] = backup[4];
            backup[4] = 0;
            values[2] = ~meizu_gpt_crc(~0U, (const uint8_t *)backup, 92);
            values[3] = backup[22];
            uint32_t bad = 0;
            for (unsigned i = 0; i < 23; ++i) {
                if (i == 18) continue;
                unsigned k = i == 6 ? 8 : i == 8 ? 6 : i;
                if (backup[i] != reference[k]) bad |= 1U << i;
            }
            if (values[1] != values[2]) bad |= 1U << 24;
            if (backup[18] < 244277215U || backup[18] > 244277232U ||
                backup[18] <= reference[12]) bad |= 1U << 25;
            stage = 13;
            detail = bad;
            if (!bad) {
                uint32_t rolling = ~0U;
                for (unsigned i = 0; i < 15; ++i) {
                    uint32_t block[12] = {0};
                    values[9] = backup[18] + i;
                    meizu_adma_read_once(p, start, regs, values[9], block);
                    stage = block[0];
                    detail = stage == 7 ? block[8] : block[1];
                    if (stage != 8) break;
                    ++done;
                    rolling = meizu_gpt_crc(rolling, (volatile uint8_t *)(p + 128), 512);
                    values[4] = ~rolling;
                    for (unsigned j = 0; j < 128; ++j)
                        if (p[128+j] != meizu_primary_entries[i*4+j/32][j%32]) ++values[5];
                }
                if (done == 35) {
                    for (unsigned i = 0; i < 60; ++i) {
                        const uint32_t *e = meizu_primary_entries[i];
                        if (!(e[0]|e[1]|e[2]|e[3])) continue;
                        ++values[6];
                        if (e[9] || e[11] || e[8] < reference[10] ||
                            e[10] > reference[12] || e[8] > e[10]) ++values[7];
                        for (unsigned j = 0; j < i; ++j) {
                            const uint32_t *a = meizu_primary_entries[j];
                            if ((a[0]|a[1]|a[2]|a[3]) && e[8] <= a[10] &&
                                a[8] <= e[10]) ++values[8];
                        }
                    }
                    detail = values[4];
                    stage = values[3] != values[4] || values[5] ? 14 :
                        values[7] || values[8] || values[6] != 57 ? 15 : 16;
                }
            }
        }
        values[10] = detail;
        values[11] = stage;
    }
    if (stage == 16) {
        for (unsigned i = 0; i < 12; ++i) values[i] = 0;
        mz_regs = regs;
        mz_reads = 0;
        stage = meizu_bsd_read_probe(mz_read_metadata, values, mz_result, 0, 244277248U, mz_backup_header);
        mz_regs = NULL;
        done += mz_reads;
        if (stage == 21) {
            values[9] = 0;
            for (unsigned i = 0; i < 60 * 32; ++i)
                if (mz_result[256+i] != meizu_primary_entries[i/32][i%32]) ++values[9];
            values[10] = ~meizu_gpt_crc(~0U, (const uint8_t *)(mz_result + 256), 60 * 128);
            stage = mz_reads == 116 && !values[9] && values[10] == reference[22] &&
                emmc_pio_sector_crc32((const uint8_t *)mz_result) == 0xa22ab8baU &&
                emmc_pio_sector_crc32((const uint8_t *)(mz_result + 128)) == 0x1337df93U ? 25 : 24;
        }
        if (stage == 25) {
            /* Android /proc/partitions, mmcblk0p1..57, KiB (rounded down). */
            static const uint32_t android_kib[57] = {
                3584, 3584, 4096, 4096, 512, 512, 512, 512, 512, 512,
                2048, 1024, 1024, 1024, 32768, 112640, 16384, 1024, 1024, 256,
                256, 1, 65536, 4, 1024, 8192, 1024, 16, 1024, 512,
                1024, 128, 64, 64, 256, 1024, 4, 1, 8, 2048,
                2048, 32768, 1024, 512, 2048, 7168, 4096, 20480, 65536, 65536,
                65536, 1048576, 4194304, 131072, 65536, 524288, 115453935,
            };
            values[0] = values[1] = values[2] = 0;
            values[3] = values[4] = 0;
            for (unsigned i = 0; i < 60; ++i) {
                const uint32_t *e = mz_result + 256 + 32 * i;
                unsigned used = !!(e[0] | e[1] | e[2] | e[3]);
                uint32_t kib = used ? (e[10] - e[8] + 1U) / 2U : 0;
                uint32_t expected = i < 57 ? android_kib[i] : 0;
                values[0] += used;
                if (used != (i < 57) || kib != expected) {
                    if (!values[1]++) {
                        values[2] = i + 1;
                        values[3] = kib;
                        values[4] = expected;
                    }
                }
            }
            stage = values[0] == 57 && !values[1] ? 44 : 43;
        }
        if (stage == 44) {
            /* Exact names in the UTF-16LE GPT field. No partition I/O. */
            static const char names[6][9] = {
                "boot", "system", "userdata", "recovery", "vendor", "cache"
            };
            for (unsigned k = 0; k < 10; ++k) values[k] = 0;
            for (unsigned i = 0; i < 57; ++i) {
                const uint32_t *e = mz_result + 256 + 32 * i;
                const uint8_t *name = (const uint8_t *)(e + 14);
                for (unsigned k = 0; k < 6; ++k) {
                    unsigned j = 0;
                    while (j < sizeof(names[k]) && names[k][j] &&
                        !name[2*j+1] && name[2*j] == (uint8_t)names[k][j]) ++j;
                    if (j == sizeof(names[k]) || names[k][j] ||
                        name[2*j] || name[2*j+1]) continue;
                    if (values[k]) values[7] |= 1U << k;
                    else {
                        values[k] = i + 1;
                        values[6] |= 1U << k;
                        if (k == 1) {
                            values[8] = e[8];
                            values[9] = e[10] - e[8] + 1U;
                        }
                    }
                }
            }
            stage = values[7] ? 46 : values[6] != 0x2f ? 45 :
                values[0] != 50 || values[1] != 53 || values[2] != 57 ||
                values[3] != 51 || values[5] != 56 || values[8] != 0x360000 ||
                values[9] != 0x800000 ? 48 : 49;
        }
        if (stage == 49) {
            for (unsigned i = 0; i < 8; ++i) values[i] = 0;
            for (unsigned i = 0; i < 60; ++i) {
                const uint32_t *e = mz_result + 256 + 32 * i;
                uint64_t pos = ~(uint64_t)0;
                if (i >= 57) {
                    if (mz_partition_window(e, 0, 1, &pos)) values[1] |= 128U;
                    else ++values[5];
                    continue;
                }
                uint64_t start = (uint64_t)e[8] * 512;
                uint64_t end = ((uint64_t)e[10] + 1) * 512;
                uint64_t size = end - start;
                unsigned bad = 0;
                if (!mz_partition_window(e, 0, size, &pos) || pos != start) bad |= 1;
                if (!mz_partition_window(e, size - 512, 512, &pos) || pos != end - 512) bad |= 2;
                if (!mz_partition_window(e, size - 1, 1, &pos) || pos != end - 1) bad |= 4;
                if (i == 52) {
                    values[3] = (uint32_t)(pos >> 32);
                    values[4] = (uint32_t)pos;
                }
                if (mz_partition_window(e, size, 1, &pos)) bad |= 8;
                if (mz_partition_window(e, size - 1, 2, &pos)) bad |= 16;
                if (mz_partition_window(e, 1, ~(uint64_t)0, &pos)) bad |= 32;
                if (mz_partition_window(e, ~(uint64_t)0, 1, &pos) ||
                    mz_partition_window(e, 0, 0, &pos) || pos != end - 1) bad |= 64;
                if (bad && !values[2]) values[2] = i + 1;
                values[1] |= bad;
                if (!bad) ++values[0];
            }
            stage = values[0] == 57 && !values[1] && values[5] == 3 &&
                values[3] == 1 && values[4] == 0x6bffffffU ? 51 : 50;
        }
        if (stage == 51) {
            unsigned passed = 0;
            for (unsigned i = 0; i < 57; ++i) {
                const uint32_t *e = mz_result + 256 + 32 * i;
                uint64_t blocks = (uint64_t)e[10] - e[8] + 1;
                for (unsigned j = 0; j < 10; ++j) values[j] = 0;
                stage = meizu_bsd_read_probe(NULL, values, NULL, i + 1, blocks, NULL);
                values[1] = i + 1;
                if (stage != 53) break;
                ++passed;
            }
            values[0] = passed;
            if (passed == 57) stage = 55;
        }
        if (stage == 55) {
            for (unsigned i = 0; i < 10; ++i) values[i] = 0;
            stage = meizu_bsd_group_probe(mz_result + 256, values);
        }
        detail = (stage == 24 || stage == 86) ? values[10] :
            stage == 50 ? (values[2] << 8) | values[1] :
            (stage == 45 || stage == 46) ? (values[7] << 8) | values[6] :
            stage == 43 ? values[2] : values[6];
        values[11] = stage;
    }
    volatile uint32_t *fb = (volatile uint32_t *)ml_io_map_with_prot(
        0x9d400000 + 1280 * 4320, 376 * 4320, VM_PROT_READ | VM_PROT_WRITE);
    if (fb) {
        for (unsigned i = 0; i < sizeof(labels); ++i) {
            unsigned x = 18 + (i % 3) * 360;
            unsigned y = 22 + (i / 3) * 54;
            meizu_hex_field(fb, x, y, labels[i], 2, 0xff70e070U);
            meizu_hex_field(fb, x + 78, y, values[i], 8, 0xffffffffU);
        }
        if (stage == 86) {
            mz_show_label(fb, 234, 53, mz_result + 256 + 52 * 32);
            mz_show_label(fb, 278, 56, mz_result + 256 + 55 * 32);
            mz_show_label(fb, 322, 57, mz_result + 256 + 56 * 32);
        }
        __asm__ volatile ("dsb sy" ::: "memory");
    }
    uint64_t code = fb ? UINT64_C(0x6461000000000000) : UINT64_C(0x6462000000000000);
    loader_jump(2, code | ((uint64_t)done << 40) | ((uint64_t)stage << 32) | detail);
}
