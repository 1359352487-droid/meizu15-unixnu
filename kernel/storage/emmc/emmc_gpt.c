/* SPDX-License-Identifier: MIT */
#include "emmc_gpt.h"

struct header {
    uint8_t guid[16];
    uint64_t first, last, array;
    uint32_t count, size, crc;
};
static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint64_t le64(const uint8_t *p)
{
    return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32;
}
static void copy(uint8_t *to, const uint8_t *from, unsigned length)
{
    for (unsigned i = 0; i < length; ++i) to[i] = from[i];
}
static int same(const uint8_t *a, const uint8_t *b, unsigned length)
{
    for (unsigned i = 0; i < length; ++i) if (a[i] != b[i]) return 0;
    return 1;
}
static int zero(const uint8_t *p, unsigned length)
{
    for (unsigned i = 0; i < length; ++i) if (p[i]) return 0;
    return 1;
}
static uint32_t crc_step(uint32_t crc, const uint8_t *data, unsigned length)
{
    for (unsigned i = 0; i < length; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (UINT32_C(0xedb88320) & (0U - (crc & 1U)));
    }
    return crc;
}
static int read_mbr(struct emmc_pio_host *host)
{
    uint8_t block[512];
    int error = emmc_pio_read512(host, 0, block, sizeof(block));
    unsigned protective = 0;
    if (error) return error;
    if (block[510] != 0x55 || block[511] != 0xaa) return EMMC_GPT_FORMAT;
    for (unsigned i = 0; i < 4; ++i) {
        const uint8_t *entry = block + 446 + i * 16;
        if (!entry[4]) continue;
        if (entry[4] != 0xee) return EMMC_GPT_UNSUPPORTED;
        if (entry[0] || le32(entry + 8) != 1 ||
            le32(entry + 12) != (uint32_t)(host->sectors - 1))
            return EMMC_GPT_FORMAT;
        ++protective;
    }
    return protective == 1 ? EMMC_PIO_OK : EMMC_GPT_FORMAT;
}
static int read_header(struct emmc_pio_host *host, int backup, struct header *h)
{
    uint8_t block[512];
    uint64_t at = backup ? host->sectors - 1 : 1;
    uint64_t other = backup ? 1 : host->sectors - 1;
    uint32_t length, saved_crc;
    int error = emmc_pio_read512(host, at, block, sizeof(block));
    if (error) return error;
    if (!same(block, (const uint8_t *)"EFI PART", 8)) return EMMC_GPT_FORMAT;
    if (le32(block + 8) != UINT32_C(0x00010000)) return EMMC_GPT_UNSUPPORTED;
    length = le32(block + 12);
    if (length < 92 || length > 512 || le32(block + 20)) return EMMC_GPT_FORMAT;
    saved_crc = le32(block + 16);
    for (unsigned i = 16; i < 20; ++i) block[i] = 0;
    if ((crc_step(UINT32_MAX, block, length) ^ UINT32_MAX) != saved_crc)
        return EMMC_GPT_FORMAT;
    if (le64(block + 24) != at || le64(block + 32) != other)
        return EMMC_GPT_FORMAT;
    h->first = le64(block + 40); h->last = le64(block + 48);
    h->array = le64(block + 72); h->count = le32(block + 80);
    h->size = le32(block + 84); h->crc = le32(block + 88);
    copy(h->guid, block + 56, 16);
    if (zero(h->guid, 16) || h->first < 2 || h->last < h->first ||
        h->last >= host->sectors - 1 || !h->count || h->size < 128 ||
        (h->size & (h->size - 1))) return EMMC_GPT_FORMAT;
    if (h->count > 4096 || h->size > 4096 ||
        (uint64_t)h->count * h->size > UINT32_C(1048576))
        return EMMC_GPT_UNSUPPORTED;
    uint64_t blocks = ((uint64_t)h->count * h->size + 511) / 512;
    if (h->array >= host->sectors || blocks > host->sectors - h->array)
        return EMMC_GPT_FORMAT;
    if (backup) {
        if (h->array <= h->last || h->array + blocks > at) return EMMC_GPT_FORMAT;
    } else {
        if (h->array < 2 || h->array + blocks > h->first) return EMMC_GPT_FORMAT;
    }
    return EMMC_PIO_OK;
}
static int valid_entry(const uint8_t *entry, const struct header *h)
{
    if (zero(entry, 16)) return EMMC_PIO_OK;
    if (zero(entry + 16, 16) || le64(entry + 32) < h->first ||
        le64(entry + 40) > h->last || le64(entry + 32) > le64(entry + 40))
        return EMMC_GPT_FORMAT;
    return EMMC_PIO_OK;
}
static int read_target(struct emmc_pio_host *host, const struct header *h,
                        uint32_t index, uint8_t target[128])
{
    uint8_t block[512];
    uint64_t offset = (uint64_t)(index - 1) * h->size;
    int error = emmc_pio_read512(host, h->array + offset / 512, block, sizeof(block));
    if (error) return error;
    copy(target, block + offset % 512, 128);
    return valid_entry(target, h);
}
static int scan_array(struct emmc_pio_host *host, const struct header *h,
                       uint32_t index, const uint8_t target[128])
{
    uint8_t block[512];
    uint32_t bytes = h->count * h->size, processed = 0, crc = UINT32_MAX;
    uint64_t first = le64(target + 32), last = le64(target + 40);
    int target_used = !zero(target, 16);
    while (processed < bytes) {
        unsigned length = bytes - processed < 512 ? bytes - processed : 512;
        int error = emmc_pio_read512(host, h->array + processed / 512, block, sizeof(block));
        if (error) return error;
        crc = crc_step(crc, block, length);
        for (unsigned offset = 0; offset < length; offset += 128) {
            uint32_t position = processed + offset;
            if (position % h->size) continue;
            const uint8_t *entry = block + offset;
            error = valid_entry(entry, h);
            if (error) return error;
            if (position / h->size == index - 1) {
                if (!same(entry, target, 128)) return EMMC_GPT_FORMAT;
            } else if (target_used && !zero(entry, 16)) {
                if (same(entry + 16, target + 16, 16) ||
                    (le64(entry + 32) <= last && first <= le64(entry + 40)))
                    return EMMC_GPT_FORMAT;
            }
        }
        processed += length;
    }
    return (crc ^ UINT32_MAX) == h->crc ? EMMC_PIO_OK : EMMC_GPT_FORMAT;
}
int emmc_gpt_read_verified_partition(struct emmc_pio_host *host,
                                      uint32_t index,
                                      struct emmc_gpt_partition *output)
{
    struct header primary, backup;
    struct emmc_gpt_partition result = {0};
    uint8_t target[128];
    int error;
    if (!host || !output || !index || host->sectors < 6) return EMMC_PIO_INVALID;
    if (host->sectors > (uint64_t)UINT32_MAX + 1) return EMMC_GPT_UNSUPPORTED;
    error = read_mbr(host); if (error) return error;
    error = read_header(host, 0, &primary); if (error) return error;
    error = read_header(host, 1, &backup); if (error) return error;
    if (!same(primary.guid, backup.guid, 16) || primary.first != backup.first ||
        primary.last != backup.last || primary.count != backup.count ||
        primary.size != backup.size || primary.crc != backup.crc)
        return EMMC_GPT_FORMAT;
    if (index > primary.count) return EMMC_PIO_INVALID;
    error = read_target(host, &primary, index, target); if (error) return error;
    error = scan_array(host, &primary, index, target); if (error) return error;
    error = scan_array(host, &backup, index, target); if (error) return error;
    if (zero(target, 16)) return EMMC_GPT_NOT_FOUND;
    copy(result.disk_guid, primary.guid, 16); copy(result.type_guid, target, 16);
    copy(result.unique_guid, target + 16, 16);
    result.first_lba = le64(target + 32); result.last_lba = le64(target + 40);
    result.attributes = le64(target + 48); result.index = index;
    for (unsigned i = 0; i < 36; ++i)
        result.name[i] = (uint16_t)target[56 + i * 2] | (uint16_t)target[57 + i * 2] << 8;
    *output = result;
    return EMMC_PIO_OK;
}
