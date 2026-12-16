/* Checkpoint-only BSD block switch. No devfs node, no media writes. */
#include <sys/fcntl.h>
#include <sys/disk.h>
#include <sys/uio.h>
#include <miscfs/specfs/specdev.h>
#define MZ_BLOCK_COUNT 244277248U
typedef int (*mz_sector_fn)(unsigned, uint32_t *);
static mz_sector_fn mz_read_sector;
static dev_t mz_dev = NODEV;
static uint64_t mz_blocks;
static int mz_group_major = -1;
static uint32_t mz_group_counts[58];
static uint32_t mz_group_start[58], mz_mapped_lba;

static uint64_t
mz_count_for(dev_t dev)
{
    if (dev == NODEV) return 0;
    if (dev == mz_dev) return mz_blocks;
    unsigned n = minor(dev);
    if (mz_group_major < 0 || n < 1 || n > 57 ||
        dev != makedev(mz_group_major, n)) return 0;
    return mz_group_counts[n];
}
static buf_t mz_request;
static uint32_t mz_tail_lba, mz_tail_bytes;
static vnode_t mz_cache_vp;
static vnode_t mz_byte_vp;
static unsigned mz_page_mask;
static unsigned mz_cache_lba, mz_cache_calls;
static uint32_t mz_cache_bytes;
static uint32_t mz_data[1024];

static int
mz_open(dev_t dev, int flags, int kind, struct proc *proc)
{
    (void)kind; (void)proc;
    if (!mz_count_for(dev)) return ENXIO;
    return flags & FWRITE ? EROFS : 0;
}

static int
mz_close(dev_t dev, int flags, int kind, struct proc *proc)
{
    (void)flags; (void)kind; (void)proc;
    return mz_count_for(dev) ? 0 : ENXIO;
}

/* specfs set_blocksize uses d_psize as bytes per block. */
static int mz_size(dev_t dev) { return mz_count_for(dev) ? 512 : -1; }

static int
mz_ioctl(dev_t dev, u_long cmd, caddr_t data, int flag, struct proc *proc)
{
    (void)flag; (void)proc;
    uint64_t count = mz_count_for(dev);
    if (!count) return ENXIO;
    if (!data) return EINVAL;
    switch (cmd) {
    case DKIOCGETBLOCKSIZE: *(uint32_t *)data = 512; return 0;
    case DKIOCGETBLOCKCOUNT: *(uint64_t *)data = count; return 0;
    case DKIOCISWRITABLE: *(uint32_t *)data = 0; return 0;
    /* spec_open requests 512 and restores 512. Never change geometry. */
    case DKIOCSETBLOCKSIZE: return *(uint32_t *)data == 512 ? 0 : EROFS;
    default: return ENOTTY;
    }
}

static void
mz_strategy(buf_t bp)
{
    uint32_t bytes = buf_count(bp);
    daddr64_t block = buf_blkno(bp);
    int error = 0;
    buf_setresid(bp, bytes);
    /* Partition probes stop after translation. Never call the media reader. */
    if (mz_group_major >= 0) {
        dev_t dev = buf_device(bp);
        uint64_t count = mz_count_for(dev);
        int page_probe = mz_byte_vp && buf_vnode(bp) == mz_byte_vp &&
            (buf_flags(bp) & B_META) && bytes == 4096 && !(block & 7);
        if (!count || (bp != mz_request && !page_probe) || !buf_vnode(bp) ||
            buf_vnode(bp)->v_rdev != dev) error = ENXIO;
        else if (!(buf_flags(bp) & B_READ)) error = EROFS;
        else if (block < 0 || (uint64_t)block >= count || !bytes || bytes % 512 ||
            bytes > sizeof(mz_data) || (!page_probe && bytes / 512 > count - (uint64_t)block))
            error = EINVAL;
        else {
            mz_mapped_lba = mz_group_start[minor(dev)] + (uint32_t)block;
            error = EACCES;
        }
        buf_seterror(bp, error);
        buf_biodone(bp);
        return;
    }
    int page = mz_byte_vp && buf_vnode(bp) == mz_byte_vp &&
        (block == 0 || block == 8 || block == 16) && bytes == 4096;
    /* Only spec_read may receive a short final page at the metadata limit. */
    uint32_t transfer = page && block == 16 ? 512U : bytes;
    int cached = (buf_flags(bp) & B_META) && (page ||
        (mz_cache_vp && buf_vnode(bp) == mz_cache_vp && block == mz_cache_lba &&
        bytes == mz_cache_bytes));
    if ((!cached && bp != mz_request) || buf_device(bp) != mz_dev || !mz_read_sector)
        error = ENXIO;
    else if (!(buf_flags(bp) & B_READ)) error = EROFS;
    else if (block < 0 || block >= MZ_BLOCK_COUNT || !bytes || bytes % 512 ||
        bytes > sizeof(mz_data) || bytes / 512 > MZ_BLOCK_COUNT - block ||
        !buf_dataptr(bp) || buf_size(bp) < bytes ||
        (!cached && buf_dataptr(bp) != (uintptr_t)mz_data)) error = EINVAL;
    else if (block + transfer / 512 > 17 &&
        (block != mz_tail_lba || bytes != mz_tail_bytes ||
        (cached ? (page || !mz_cache_vp) : bp != mz_request)))
        error = EACCES;
    else {
        if (cached) ++mz_cache_calls;
        if (page) mz_page_mask |= 1U << (unsigned)(block / 8);
        for (unsigned i = 0; i < transfer / 512; ++i) {
            if (mz_read_sector((unsigned)block + i, mz_data + 128 * i)) {
                error = EIO;
                break;
            }
            buf_setresid(bp, bytes - (i + 1) * 512);
        }
        if (cached && !error) {
            uint8_t *dst = (uint8_t *)buf_dataptr(bp);
            memcpy(dst, mz_data, transfer);
            if (transfer < bytes) memset(dst + transfer, 0, bytes - transfer);
        }
    }
    if (error) buf_seterror(bp, error);
    buf_biodone(bp);
}

static const struct bdevsw mz_switch = {
    .d_open = mz_open, .d_close = mz_close, .d_strategy = mz_strategy,
    .d_ioctl = mz_ioctl, .d_dump = eno_dump, .d_psize = mz_size, .d_type = D_DISK
};

static int
mz_submit(vnode_t vp, daddr64_t block, uint32_t bytes, uint32_t *resid)
{
    buf_t bp = buf_alloc(vp);
    if (!bp) return ENOMEM;
    bp->b_dev = vp->v_rdev;
    buf_setflags(bp, B_READ);
    buf_setblkno(bp, block);
    buf_setcount(bp, bytes);
    buf_setsize(bp, sizeof(mz_data));
    buf_setdataptr(bp, (uintptr_t)mz_data);
    mz_request = bp;
    int err = VNOP_STRATEGY(bp);
    if (!err) err = buf_biowait(bp);
    mz_request = NULL;
    *resid = buf_resid(bp);
    buf_setdataptr(bp, 0);
    buf_free(bp);
    return err;
}

static int
mz_cached_probe(vnode_t vp, uint32_t *out, uint32_t *copy)
{
    mz_cache_calls = 0;
    /* Cold read and cache hit, then repeat after dropping this probe's buffers. */
    for (unsigned pass = 0; pass < 4; ++pass) {
        if (pass == 2) {
            out[6] = buf_invalidateblks(vp, 0, 0, 0);
            if (out[6]) return 33;
        }
        for (unsigned lba = 0; lba < 17; lba += 8) {
            unsigned bytes = lba == 16 ? 512 : 4096;
            buf_t bp = NULL;
            out[9] = lba;
            mz_cache_lba = lba;
            mz_cache_bytes = bytes;
            mz_cache_vp = vp;
            int err = buf_meta_bread(vp, lba, bytes, NULL, &bp);
            mz_cache_vp = NULL;
            out[7] = mz_cache_calls;
            if (!bp) err = err ? err : EIO;
            else {
                if (!err && (buf_resid(bp) || buf_count(bp) != bytes ||
                    !buf_dataptr(bp) || buf_size(bp) < bytes)) err = EIO;
                if (!err) {
                    void *data = (void *)buf_dataptr(bp);
                    if (!pass) memcpy(copy + lba * 128, data, bytes);
                    else if (memcmp(copy + lba * 128, data, bytes)) err = EIO;
                }
                buf_brelse(bp);
            }
            out[6] = err;
            if (err) return pass < 2 ? 30 + pass : 34 + (pass - 2);
            unsigned expected = (pass / 2) * 3 + ((pass & 1) ? 3U : lba / 8 + 1);
            if (mz_cache_calls != expected) return pass < 2 ? 32 : 36;
        }
    }
    /* Fetch two full pages and the final GPT sector through spec_read. */
    out[9] = PAGE_SIZE;
    if (PAGE_SIZE != 4096) return 37;
    out[6] = buf_invalidateblks(vp, 0, 0, 0);
    if (out[6]) return 41;
    mz_page_mask = 0;
    static uint8_t sample[17 * 512];
    const off_t offset = 0;
    uio_t uio = uio_create(2, offset, UIO_SYSSPACE, UIO_READ);
    if (!uio) {
        out[6] = ENOMEM;
        return 38;
    }
    int err = uio_addiov(uio, (user_addr_t)(uintptr_t)sample, 173);
    if (!err) err = uio_addiov(uio, (user_addr_t)(uintptr_t)(sample + 173), sizeof(sample) - 173);
    if (!err) {
        mz_byte_vp = vp;
        err = VNOP_READ(vp, uio, 0, vfs_context_kernel());
        mz_byte_vp = NULL;
    }
    out[5] = mz_page_mask;
    out[6] = err;
    out[7] = (uint32_t)uio_resid(uio);
    out[9] = (uint32_t)uio_offset(uio);
    uio_free(uio);
    if (err || out[7] || out[9] != offset + sizeof(sample)) return 39;
    if (memcmp(sample, (const uint8_t *)copy + offset, sizeof(sample))) return 40;
    if (mz_page_mask != 7 || mz_cache_calls != 9) return 42;
    /* Rebuild all 60 GPT slots through independent byte reads on a cold cache. */
    out[6] = buf_invalidateblks(vp, 0, 0, 0);
    if (out[6]) return 72;
    mz_page_mask = 0;
    memset(sample + 1024, 0, sizeof(sample) - 1024);
    for (unsigned i = 0; i < 62; ++i) {
        uint8_t guard[131];
        memset(guard, 0xa5, sizeof(guard));
        unsigned start = i < 60 ? 1024 + (59 - i) * 128 : (i - 59) * 4096 - 63;
        unsigned len = i < 60 ? 128 : 129;
        out[4] = i < 60 ? 60 - i : i + 1;
        uio_t part = uio_create(2, start, UIO_SYSSPACE, UIO_READ);
        if (!part) { out[6] = ENOMEM; return 73; }
        err = uio_addiov(part, (user_addr_t)(uintptr_t)(guard + 1), 37);
        if (!err) err = uio_addiov(part, (user_addr_t)(uintptr_t)(guard + 38), len - 37);
        if (!err) {
            mz_byte_vp = vp;
            err = VNOP_READ(vp, part, 0, vfs_context_kernel());
            mz_byte_vp = NULL;
        }
        out[6] = err;
        out[7] = (uint32_t)uio_resid(part);
        out[9] = (uint32_t)uio_offset(part);
        uio_free(part);
        if (err || out[7] || out[9] != start + len) return 74;
        if (guard[0] != 0xa5 || guard[len + 1] != 0xa5 ||
            memcmp(guard + 1, (const uint8_t *)copy + start, len)) return 75;
        if (i < 60) memcpy(sample + start, guard + 1, len);
        if (i >= 59 && (mz_page_mask != 7 || mz_cache_calls != 12)) {
            out[6] = mz_cache_calls;
            return 76;
        }
    }
    memcpy(copy, sample, sizeof(sample));
    return 21;
}

static int
mz_tail_probe(vnode_t vp, uint32_t *out, const uint32_t *copy, const uint32_t *header)
{
    if (!header || header[18] < MZ_BLOCK_COUNT - 33 || header[18] > MZ_BLOCK_COUNT - 16)
        return 78;
    const uint32_t starts[] = {MZ_BLOCK_COUNT - 1, header[18], header[18] + 8};
    const uint32_t sizes[] = {512, 4096, 3584};
    for (unsigned i = 0; i < 3; ++i) {
        out[4] = mz_tail_lba = starts[i];
        mz_tail_bytes = sizes[i];
        out[6] = mz_submit(vp, starts[i], sizes[i], &out[7]);
        mz_tail_bytes = mz_tail_lba = 0;
        if (out[6] || out[7]) return 79;
        const uint32_t *expected = i == 0 ? header : copy + 256 + (i - 1) * 1024;
        for (unsigned j = 0; j < sizes[i] / 4; ++j) {
            if (mz_data[j] != expected[j]) {
                out[6] = j;
                out[7] = mz_data[j] ^ expected[j];
                return 80;
            }
        }
    }
    /* Alternate primary/backup sectors, then revisit in reverse without I/O. */
    out[6] = buf_invalidateblks(vp, 0, 0, 0);
    if (out[6]) return 82;
    unsigned before = mz_cache_calls;
    for (unsigned i = 0; i < 64; ++i) {
        unsigned index = i < 32 ? i : 63 - i;
        unsigned sector = index / 2;
        int backup = index & 1;
        uint32_t lba = backup ? (sector ? header[18] + sector - 1 : MZ_BLOCK_COUNT - 1)
                              : sector + 1;
        const uint32_t *expected = backup && !sector ? header : copy + (sector + 1) * 128;
        out[4] = mz_cache_lba = lba;
        mz_cache_bytes = 512;
        if (backup) {
            mz_tail_lba = lba;
            mz_tail_bytes = 512;
        }
        buf_t bp = NULL;
        mz_cache_vp = vp;
        int err = buf_meta_bread(vp, lba, 512, NULL, &bp);
        mz_cache_vp = NULL;
        mz_tail_lba = mz_tail_bytes = 0;
        if (!err && (!bp || buf_blkno(bp) != lba || buf_resid(bp) ||
            buf_count(bp) != 512 || buf_size(bp) < 512 || !buf_dataptr(bp) ||
            memcmp((const void *)buf_dataptr(bp), expected, 512))) err = EIO;
        if (bp) buf_brelse(bp);
        out[6] = err;
        out[7] = mz_cache_calls - before;
        out[9] = i;
        if (err) return i < 32 ? 83 : 84;
        if (out[7] != (i < 32 ? i + 1 : 32)) return 85;
    }
    return 21;
}

extern int meizu_bsd_read_probe(mz_sector_fn, uint32_t *, uint32_t *, unsigned, uint64_t, const uint32_t *);
int
meizu_bsd_read_probe(mz_sector_fn read_sector, uint32_t *out, uint32_t *copy,
    unsigned slice, uint64_t count, const uint32_t *header)
{
    /* Only the whole-disk metadata probe can install a media callback. */
    if (slice ? (slice > 57 || read_sector || copy || !count || count >= MZ_BLOCK_COUNT) :
        (!read_sector || !copy || count != MZ_BLOCK_COUNT)) return 52;
    int slot = bdevsw_add(-1, &mz_switch);
    out[0] = slot;
    if (slot < 0) return 17;
    mz_blocks = count;
    mz_dev = makedev(slot, slice);
    mz_read_sector = read_sector;
    const struct bdevsw *sw = &bdevsw[slot];
    out[1] = sw->d_psize(mz_dev);
    out[2] = sw->d_open(mz_dev, FWRITE, S_IFBLK, NULL);
    int stage = 18;
    if (out[1] == 512 && out[2] == EROFS) {
        vnode_t vp = NULL;
        vfs_context_t ctx = vfs_context_kernel();
        out[6] = bdevvp(mz_dev, &vp);
        if (out[6]) stage = 27;
        else {
            uint64_t blocks = UINT64_MAX;
            uint32_t size = 0, writable = 1;
            int err = VNOP_IOCTL(vp, DKIOCGETBLOCKSIZE, (caddr_t)&size, FREAD, ctx);
            if (!err) err = VNOP_IOCTL(vp, DKIOCGETBLOCKCOUNT, (caddr_t)&blocks, FREAD, ctx);
            if (!err) err = VNOP_IOCTL(vp, DKIOCISWRITABLE, (caddr_t)&writable, FREAD, ctx);
            out[3] = size;
            out[4] = (uint32_t)blocks;
            out[5] = writable;
            out[6] = err;
            if (slice) {
                out[7] = (uint32_t)((uint64_t)vp->v_specdevsize >> 32);
                out[9] = (uint32_t)vp->v_specdevsize;
            }
            if (err || size != 512 || blocks != count || writable) stage = 26;
            else if (vp->v_specsize != size || vp->v_specdevsize != blocks * size) stage = 28;
            else if (slice) stage = vp->v_rdev == mz_dev ? 53 : 54;
            else {
                stage = 19;
                out[6] = mz_submit(vp, MZ_BLOCK_COUNT, 512, &out[7]);
                if (out[6] == EINVAL && out[7] == 512) {
                    stage = 20;
                    /* Reject a request straddling the metadata boundary before DMA. */
                    out[6] = mz_submit(vp, 16, 1024, &out[7]);
                    if (out[6] == EACCES && out[7] == 1024) {
                        stage = mz_cached_probe(vp, out, copy);
                        if (stage == 21) stage = mz_tail_probe(vp, out, copy, header);
                    }
                }
            }
            int close_err = VNOP_CLOSE(vp, FREAD, ctx);
            if (close_err) {
                out[6] = close_err;
                stage = 29;
            }
            vnode_recycle(vp);
            vnode_rele(vp);
            vnode_put(vp);
        }
    }
    mz_read_sector = NULL;
    mz_dev = NODEV;
    mz_blocks = 0;
    out[8] = bdevsw_remove(slot, &mz_switch);
    return out[8] == (uint32_t)slot ? stage : 23;
}

extern int meizu_bsd_group_probe(const uint32_t *, uint32_t *);
int
meizu_bsd_group_probe(const uint32_t *entries, uint32_t *out)
{
    vnode_t held[58] = {0};
    vfs_context_t ctx = vfs_context_kernel();
    if (mz_read_sector || mz_dev != NODEV || mz_group_major >= 0) return 56;
    for (unsigned n = 1; n <= 57; ++n) {
        const uint32_t *e = entries + (n - 1) * 32;
        if (e[9] || e[11] || e[8] > e[10] || e[10] >= MZ_BLOCK_COUNT) return 56;
        mz_group_counts[n] = e[10] - e[8] + 1;
        mz_group_start[n] = e[8];
    }
    int slot = bdevsw_add(-1, &mz_switch);
    if (slot < 0) return 17;
    mz_group_major = slot;
    out[3] = slot;
    int stage = 57;
    for (unsigned n = 1; n <= 57; ++n) {
        dev_t dev = makedev(slot, n);
        out[4] = n;
        out[5] = bdevsw[slot].d_open(dev, FWRITE, S_IFBLK, NULL);
        if (out[5] != EROFS) goto release_all;
        out[6] = bdevvp(dev, &held[n]);
        if (out[6]) goto release_all;
        ++out[0];
    }
    stage = 58;
    for (unsigned n = 57; n; --n) {
        vnode_t vp = held[n];
        const uint32_t *e = entries + (n - 1) * 32;
        uint64_t blocks = 0;
        uint32_t size = 0, writable = 1;
        out[4] = n;
        int err = VNOP_IOCTL(vp, DKIOCGETBLOCKCOUNT, (caddr_t)&blocks, FREAD, ctx);
        if (!err) err = VNOP_IOCTL(vp, DKIOCGETBLOCKSIZE, (caddr_t)&size, FREAD, ctx);
        if (!err) err = VNOP_IOCTL(vp, DKIOCISWRITABLE, (caddr_t)&writable, FREAD, ctx);
        out[6] = err;
        if (err || writable || size != 512 || blocks != (uint64_t)e[10] + 1 - e[8] ||
            vp->v_rdev != makedev(slot, n) || vp->v_specsize != size ||
            vp->v_specdevsize != blocks * size) goto release_all;
        ++out[1];
    }
    stage = 59;
    for (unsigned n = 58; n <= 60; ++n) {
        if (bdevsw[slot].d_open(makedev(slot, n), FREAD, S_IFBLK, NULL) != ENXIO)
            goto release_all;
        ++out[7];
    }
    out[7] = 0;
    for (unsigned n = 1; n <= 57; ++n) {
        const uint32_t *e = entries + (n - 1) * 32;
        daddr64_t last = (daddr64_t)e[10] - e[8];
        const daddr64_t blocks[] = {0, last, last + 1, last};
        out[4] = n;
        for (unsigned k = 0; k < 4; ++k) {
            uint32_t bytes = k == 3 ? 1024 : 512, resid = 0;
            stage = 62 + k;
            mz_mapped_lba = ~0U;
            int err = mz_submit(held[n], blocks[k], bytes, &resid);
            if (err != (k < 2 ? EACCES : EINVAL) || resid != bytes ||
                mz_mapped_lba != (k == 0 ? e[8] : k == 1 ? e[10] : ~0U)) {
                out[6] = err;
                out[7] = mz_mapped_lba;
                goto release_all;
            }
            ++out[7];
        }
    }
    out[7] = 0;
    for (unsigned n = 1; n <= 57; ++n) {
        const uint32_t *e = entries + (n - 1) * 32;
        off_t end = ((off_t)e[10] + 1 - e[8]) * 512;
        const off_t offsets[] = {-1, (end + 4095) & ~(off_t)4095, end - 1, 0};
        out[4] = n;
        for (unsigned k = 0; k < 4; ++k) {
            stage = 67 + k;
            uint8_t sample = 0xa5;
            uio_t u = uio_create(1, offsets[k], UIO_SYSSPACE, UIO_READ);
            if (!u) { out[6] = ENOMEM; goto release_all; }
            int err = uio_addiov(u, (user_addr_t)(uintptr_t)&sample, 1);
            mz_mapped_lba = ~0U;
            if (!err) {
                mz_byte_vp = held[n];
                err = VNOP_READ(held[n], u, 0, ctx);
                mz_byte_vp = NULL;
            }
            int unchanged = uio_resid(u) == 1 && uio_offset(u) == offsets[k] &&
                sample == 0xa5;
            uio_free(u);
            uint32_t expected = k < 2 ? ~0U : e[8] + (uint32_t)(offsets[k] / 4096) * 8;
            if (err != (k < 2 ? EINVAL : EACCES) || !unchanged || mz_mapped_lba != expected) {
                out[6] = err;
                out[7] = mz_mapped_lba;
                goto release_all;
            }
            ++out[7];
        }
    }
    out[4] = 0;
    stage = 86;
release_all:
    for (unsigned n = out[0]; n; --n) {
        vnode_t vp = held[n];
        int err = VNOP_CLOSE(vp, FREAD, ctx);
        if (err) { out[9] = err; stage = 60; }
        else ++out[2];
        vnode_recycle(vp);
        vnode_rele(vp);
        vnode_put(vp);
    }
    mz_group_major = -1;
    out[8] = bdevsw_remove(slot, &mz_switch);
    return out[8] == (uint32_t)slot ? stage : 23;
}
