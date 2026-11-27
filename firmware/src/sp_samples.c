/* SPDX-License-Identifier: GPL-3.0-only */
/* zp12's own samples, put there by the web editor (web/editor.html over sp_link.c) or sampled on the machine
 * (sp_sampler.c): a directory in flash, two copies (0xD8000, 0xD9000) with a generation and a CRC, the newest
 * good one counts; the samples themselves packed as the kit's (12 bit, 2 in 3 bytes) in the free rooms, read
 * through the plain XIP window. Read at the start, and when the editor says RELOAD. They play as waves
 * KIT_NWAVE + slot.
 *   directory: magic "ZPSM", gen, flags (bit 0: sloopDX's bank room holds samples), CRC32 of the slots,
 *              24 slots of {flash offset (0: empty), samples, rate Hz, flags (bit 0: stored for 45->33, bit 1: at
 *              double speed), -, name[8]}
 * 27.11.2026 (big sampling): the factory kit lies in the flash too, in the sample area [ZK_LO, ZK_HI)
 * (sp_layout.h); a factory sample can be deleted (the editor) and its room then holds own samples. After the
 * 2.x directory (496 bytes, as 2.x and its editor read and write it) comes a trailer:
 *              magic "ZPK1", the factory waves deleted (bit k: wave k), each slot's data CRC-32 (0: not known),
 *              CRC-32 of the slots and the trailer (so a 2.x editor's directory, which ends at 496, has none: then
 *              nothing is deleted and no slot is checked)
 * A factory wave plays when it is not deleted and its bytes still have their CRC (KIT_WAVE[].crc): an own sample
 * written over it, another firmware installed in between, it is silent until the kit is restored (the editor,
 * or a new install: the loader writes every sector of the area no own sample holds). Its pads keep it (sp_store.c).
 * An own sample whose CRC no longer matches (another firmware's app over the area) leaves the directory.
 * A new factory kit (ZS_KIT_ID bumped) must also clear kdel (its bits name waves by index) and keep its waves where
 * the old ones were deleted only if that room is free: the loader keeps the sectors of own samples, so a wave moved
 * under one is gone (silent) until the kit is restored. */
#define ZU_DIR0 0xD8000u
#define ZU_MAGIC 0x4D53505Au                     /* "ZPSM" */
#define ZU_TMAGIC 0x314B505Au                    /* "ZPK1": the trailer (3.0) */
typedef struct { uint32_t off, n; uint16_t rate; uint8_t flags, rsv; char name[8]; } zu_slot_t;
typedef struct {
    uint32_t magic, gen, flags, crc;
    zu_slot_t s[SP_NUSER];                       /* (2.x: up to here) */
    uint32_t tmagic, kdel, scrc[SP_NUSER], tcrc;
} zu_dir_t;
typedef char zu_dir_is_604[sizeof(zu_dir_t) == 604u && __builtin_offsetof(zu_dir_t, tmagic) == 496u ? 1 : -1];
static zu_dir_t zu_dir;
static uint8_t zu_kit[KIT_NWAVE];                /* the factory waves: 0 there, 1 deleted (its bytes intact), 2 gone */
#define ZU_TLEN ((uint32_t)sizeof(zu_dir_t) - 20u)   /* the trailer's CRC: from the slots to scrc[] */
#define ZU_BYTES(n) (((n) + 1u) / 2u * 3u)

static int zu_room(uint32_t off, uint32_t bytes)  /* inside one room a sample may lie in */
{
    return FL_IN(off, bytes, ZK_LO, ZK_HI) || FL_IN(off, bytes, 0xA0000u, 0xC4000u) || FL_IN(off, bytes, 0xDA000u, 0xDC000u) ||
           FL_IN(off, bytes, 0xE5000u, 0xE9000u) || FL_IN(off, bytes, 0xEA000u, 0xFC000u);
}
static int zu_trail_ok(const zu_dir_t *d)
{
    return d->tmagic == ZU_TMAGIC && zs_crc((const uint8_t *)d->s, ZU_TLEN) == d->tcrc;
}

/* d as the directory's next generation, into its older copy (the newer one stays good until this one is) */
static int zu_write(zu_dir_t *d)
{
    uint32_t a, took;
    d->magic = ZU_MAGIC;
    d->gen = (zu_dir.magic == ZU_MAGIC ? zu_dir.gen : d->gen) + 1u;
    d->tmagic = ZU_TMAGIC;
    d->crc = zs_crc((const uint8_t *)d->s, sizeof d->s);
    d->tcrc = zs_crc((const uint8_t *)d->s, ZU_TLEN);
    a = ZU_DIR0 + (d->gen & 1u) * 0x1000u;
    if (fl_erase4k_quiet(a, &took)) return -1;
    return fl_write(a, (const uint8_t *)d, sizeof *d);
}

static void zu_load(void)
{
    static zu_dir_t d[2];
    uint32_t i, k, best = 2, drop = 0;
    for (i = 0; i < SP_NUSER; i++) {             /* none first (a voice on one of them stops) */
        sp_wave[KIT_NWAVE + i].n = 0;
        ui_uname[i][0] = 0;
        ui_uflags[i] = 0;
    }
    for (i = 0; i < 2u && flash_ok; i++)
        if (!st_read(ZU_DIR0 + i * 0x1000u, &d[i], sizeof d[i]) && d[i].magic == ZU_MAGIC &&
            zs_crc((const uint8_t *)d[i].s, sizeof d[i].s) == d[i].crc && (best == 2u || d[i].gen > d[best].gen))
            best = i;
    if (best == 2u)
        memset(&zu_dir, 0, sizeof zu_dir);
    else {
        zu_dir = d[best];
        if (!zu_trail_ok(&zu_dir)) {             /* (a 2.x directory: nothing deleted, nothing to check) */
            zu_dir.kdel = 0;
            memset(zu_dir.scrc, 0, sizeof zu_dir.scrc);
        }
    }
    for (k = 0; k < KIT_NWAVE; k++) {            /* the factory waves: deleted? still there? */
        uint32_t n = KIT_WAVE[k].n;
        zu_kit[k] = zs_crc((const uint8_t *)FL_XIP(ZK_LO + KIT_WAVE[k].off), ZU_BYTES(n)) != KIT_WAVE[k].crc ? 2u :
                    (zu_dir.kdel >> k) & 1u ? 1u : 0u;
        sp_wave[k].n = zu_kit[k] ? 0u : n;
    }
    for (i = 0; i < SP_NCH; i++)                 /* (a voice on a wave that went stops) */
        if (sp_ch[i].w && !sp_ch[i].w->n) sp_ch[i].on = 0;
    if (zu_dir.magic != ZU_MAGIC)
        return;
    for (i = 0; i < SP_NUSER; i++) {
        const zu_slot_t *s = &zu_dir.s[i];
        if (!s->off || s->n < 2u || s->n > 1000000u || s->rate < 8000u || s->rate > 48000u || !zu_room(s->off, ZU_BYTES(s->n)))
            continue;
        if (zu_dir.scrc[i] && zs_crc((const uint8_t *)FL_XIP(s->off), ZU_BYTES(s->n)) != zu_dir.scrc[i]) {
            drop |= 1u << i;                     /* its bytes are not its any more */
            continue;
        }
        sp_wave[KIT_NWAVE + i].d = (const uint8_t *)FL_XIP(s->off);
        sp_wave[KIT_NWAVE + i].rate = s->rate;
        ui_uflags[i] = s->flags;
        for (k = 0; k < 8u && s->name[k] >= 32 && s->name[k] < 127; k++) ui_uname[i][k] = s->name[k];
        ui_uname[i][k] = 0;
        if (!k) { ui_uname[i][0] = 'U'; ui_uname[i][1] = (char)('A' + i); ui_uname[i][2] = 0; }
        sp_wave[KIT_NWAVE + i].n = s->n;         /* (last: the sample is there before a voice can take it) */
    }
    if (drop && flash_ok) {                      /* those out of the directory (the room is free again, the loader
                                                  * rewrites the kit there): once, a new generation */
        static zu_dir_t w;
        w = zu_dir;
        for (i = 0; i < SP_NUSER; i++)
            if ((drop >> i) & 1u) { memset(&w.s[i], 0, sizeof w.s[i]); w.scrc[i] = 0; }
        if (!zu_write(&w)) zu_dir = w;
    }
}
