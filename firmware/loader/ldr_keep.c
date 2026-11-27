/* SPDX-License-Identifier: GPL-3.0-only */
/* zp12's update loader: the sectors of the sample area it must not write (27.11.2026, big sampling).
 * The package carries the factory kit in [ZK_LO, ZK_HI) (firmware/src/sp_layout.h); once a factory sample is
 * deleted, own samples may lie there. An update writes every sector of the area as the package has it, except
 * those an own sample has a byte in: the samples' directory (firmware/src/sp_samples.c, 0xD8000 / 0xD9000, the
 * newest good copy) lists them. A slot whose data CRC-32 (the directory's trailer) no longer matches is not kept
 * (another firmware's app was written over it): the kit goes back there, and the app drops the slot. A slot without
 * a CRC (a 2.x editor's directory) is kept as it is.
 * Hooks: ldr_fread(off, p, n), 0 = ok; ota_idle() (the watchdog). */
#define LK_DIR0 0xD8000u
#define LK_MAGIC 0x4D53505Au                     /* "ZPSM" */
#define LK_TMAGIC 0x314B505Au                    /* "ZPK1" */
#define LK_NSLOT 24u
#define LK_DIRLEN 604u                           /* 16 + 24 x 20 + the trailer (4 + 4 + 24 x 4 + 4) */
#define LK_NSECT ((ZK_HI - ZK_LO) / 0x1000u)

static uint32_t ldr_keep_map[(LK_NSECT + 31u) / 32u];   /* bit s: sector ZK_LO + s x 4 KiB holds an own sample */

static uint32_t lk_crc(const uint8_t *p, uint32_t n, uint32_t c)   /* CRC-32 (zlib's), continued from c */
{
    static const uint32_t T[16] = {0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu, 0x76DC4190u, 0x6B6B51F4u,
                                   0x4DB26158u, 0x5005713Cu, 0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
                                   0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu};
    c = ~c;
    while (n--) {
        c ^= *p++;
        c = (c >> 4) ^ T[c & 15u];
        c = (c >> 4) ^ T[c & 15u];
    }
    return ~c;
}
static uint32_t lk_rd32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static int ldr_kept(uint32_t s)                  /* sector s (a flash offset) must stay as it is */
{
    uint32_t i;
    if (s < ZK_LO || s >= ZK_HI)
        return 0;
    i = (s - ZK_LO) >> 12;
    return (ldr_keep_map[i >> 5] >> (i & 31u)) & 1u;
}

/* the map, from the device's directory; 0 = done (no directory: nothing kept), < 0 = a read failed */
static int ldr_keep_scan(void)
{
    static uint8_t d[2][LK_DIRLEN], b[512];
    uint32_t i, best = 2, trail;
    const uint8_t *t;
    for (i = 0; i < sizeof ldr_keep_map / 4u; i++)
        ldr_keep_map[i] = 0;
    for (i = 0; i < 2u; i++) {
        if (ldr_fread(LK_DIR0 + i * 0x1000u, d[i], LK_DIRLEN))
            return -1;
        if (lk_rd32(d[i]) == LK_MAGIC && lk_crc(d[i] + 16, LK_NSLOT * 20u, 0) == lk_rd32(d[i] + 12) &&
            (best == 2u || lk_rd32(d[i] + 4) > lk_rd32(d[best] + 4)))
            best = i;
    }
    if (best == 2u)
        return 0;
    t = d[best];
    trail = lk_rd32(t + 496) == LK_TMAGIC && lk_crc(t + 16, LK_DIRLEN - 20u, 0) == lk_rd32(t + 600);
    for (i = 0; i < LK_NSLOT; i++) {
        const uint8_t *sl = t + 16 + i * 20u;
        uint32_t off = lk_rd32(sl), n = lk_rd32(sl + 4), bytes = (n + 1u) / 2u * 3u, want = trail ? lk_rd32(t + 504 + i * 4u) : 0u, a;
        if (!off || n < 2u || off < ZK_LO || off >= ZK_HI || bytes > ZK_HI - off)
            continue;                            /* (not in the sample area: never written by the loader anyway) */
        if (want) {                              /* its bytes still its own? */
            uint32_t c = 0;
            for (a = 0; a < bytes; a += sizeof b) {
                uint32_t k = bytes - a < sizeof b ? bytes - a : sizeof b;
                if (ldr_fread(off + a, b, k))
                    return -1;
                c = lk_crc(b, k, c);
                ota_idle();                      /* (the watchdog, USB: up to ~0.7 MB to read) */
            }
            if (c != want)
                continue;
        }
        for (a = off & ~0xFFFu; a < off + bytes; a += 0x1000u) {
            uint32_t s = (a - ZK_LO) >> 12;
            ldr_keep_map[s >> 5] |= 1u << (s & 31u);
        }
    }
    return 0;
}
