/* SPDX-License-Identifier: GPL-3.0-only */
/* Sampling on the machine. The computer (or a phone) plays into the FM-1 over USB (usb.c FELUCCA_UAI, the
 * FM-1 is its speaker); the SAMPLE page (GLO > SAMPLE, or LFO tapped) takes it into flash as an own sample, onto
 * the selected pad. REC: the room is erased first (ERASE %: the flash holds everything while it erases, the
 * sound stutters), then the take waits for the input to pass THRESH, runs TIME seconds or until REC again, and
 * goes into the directory the web editor uses (sp_samples.c), in the largest free run of its rooms (sloopDX's
 * bank room only when the editor was allowed to use it). Mono (L + R), two one-pole low-passes at 0.42 of RATE,
 * resampled from 44.1 kHz, 12 bit, packed as the kit. A page is programmed only just after a USB packet came in,
 * so the next one is never lost (the flash blocks the interrupts ~0.7 ms a page). The state and the settings
 * are in sp_ui.c (smp), the UI draws them. */

static const uint16_t SMP_THR[7] = {0, 129, 260, 519, 1036, 2067, 4125};   /* OFF, -48 .. -18 dB of full scale */

#define SMP_NQ 8u                                /* pages waiting for the flash (2 KB) */
static uint8_t smp_q[SMP_NQ][256] __attribute__((aligned(4)));
static uint32_t smp_qw, smp_qr;                  /* pages filled, pages written */
static uint32_t smp_bytes;                       /* bytes of the take produced */
static uint32_t smp_r, smp_ph, smp_step, smp_pk_last;
static int32_t smp_z1, smp_z2, smp_prev, smp_hold;
static uint8_t smp_has_hold;

/* the rooms a sample may lie in (as sp_samples.c zu_room), [lo, hi); 27.11.2026: first the sample area with the
 * factory kit (what its deleted waves left free) */
static uint32_t smp_rooms(uint32_t r[5][2])
{
    uint32_t n = 0;
    r[n][0] = ZK_LO; r[n++][1] = ZK_HI;
    if (zu_dir.magic == ZU_MAGIC && (zu_dir.flags & 1u)) { r[n][0] = 0xA0000u; r[n++][1] = 0xC4000u; }
    r[n][0] = 0xDA000u; r[n++][1] = 0xDC000u;
    r[n][0] = 0xE5000u; r[n++][1] = 0xE9000u;
    r[n][0] = 0xEA000u; r[n++][1] = 0xFC000u;
    return n;
}

static int smp_reuse = -1;                       /* the slot the take replaces (the pad's own sample, on no other pad) */
static uint32_t smp_slot_bytes(uint32_t i) { return ZU_BYTES(zu_dir.s[i].n); }
static int smp_slot_used(uint32_t i) { return zu_dir.magic == ZU_MAGIC && zu_dir.s[i].off && zu_dir.s[i].n && (int)i != smp_reuse; }

/* the pad's own sample, if only this pad plays it: a new take may take its place (-1: none) */
static int smp_replaceable(uint32_t pad)
{
    uint32_t w = sp_sound[pad % SP_NSOUND].wave, k;
    if (w < KIT_NWAVE || w >= KIT_NWAVE + SP_NUSER || zu_dir.magic != ZU_MAGIC || !zu_dir.s[w - KIT_NWAVE].off)
        return -1;
    for (k = 0; k < SP_NSOUND; k++)
        if (k != pad % SP_NSOUND && sp_sound[k].wave == w) return -1;
    return (int)(w - KIT_NWAVE);
}

/* the largest free run, in whole 4 KiB sectors (an erase must not touch a sample beside it): a sector is taken
 * when a factory wave that plays or an own sample has a byte in it (bit s & 31 of smp_busy[s >> 5]: sector s) */
static uint32_t smp_busy[8];
static void smp_mark(uint32_t off, uint32_t bytes)
{
    uint32_t a;
    for (a = off & ~0xFFFu; a < off + bytes && a < 0x100000u; a += 0x1000u)
        smp_busy[a >> 17] |= 1u << ((a >> 12) & 31u);
}
static void smp_find(uint32_t *off, uint32_t *end)
{
    uint32_t r[5][2], nr = smp_rooms(r), k, a, run = 0, best = 0;
    memset(smp_busy, 0, sizeof smp_busy);
    for (k = 0; k < KIT_NWAVE; k++)
        if (!zu_kit[k]) smp_mark(ZK_LO + KIT_WAVE[k].off, ZU_BYTES(KIT_WAVE[k].n));
    for (k = 0; k < SP_NUSER; k++)
        if (smp_slot_used(k)) smp_mark(zu_dir.s[k].off, smp_slot_bytes(k));
    *off = *end = 0;
    for (k = 0; k < nr; k++)
        for (a = r[k][0], run = 0; a < r[k][1]; a += 0x1000u) {
            run = (smp_busy[a >> 17] >> ((a >> 12) & 31u)) & 1u ? 0u : run + 0x1000u;
            if (run > best) { best = run; *off = a + 0x1000u - run; *end = a + 0x1000u; }
        }
}

static int smp_free_slot(void)
{
    uint32_t i;
    for (i = 0; i < SP_NUSER; i++)
        if (!smp_slot_used(i)) return (int)i;
    return -1;
}

/* the longest take that fits now, in samples at RATE (the TIME knob's end) */
static uint32_t smp_room_samples(void)
{
    uint32_t off, end;
    smp_reuse = smp_replaceable(ui.sel);         /* (the pad's own sample counts as room: the take replaces it) */
    smp_find(&off, &end);
    smp_reuse = -1;
    return (end - off) / 3u * 2u;
}

static void smp_stop(const char *why)
{
    smp.state = SM_IDLE;
    smp_reuse = -1;
    if (why) ui_say(why);
    ui.force = 1;
}

/* REC on the SAMPLE page: start (the room erased first), or end the take */
static void smp_press(void)
{
    uint32_t want, rate = SMP_RATE[smp.rate % SMP_NRATE];
    int slot;
    if (smp.state == SM_REC) { smp.want = smp.n + smp_has_hold; return; }   /* (it ends with what is in hand) */
    if (smp.state != SM_IDLE) { smp_stop("SAMPLE OFF"); return; }
    if (!flash_ok) { ui_say("NO FLASH"); return; }
    if (!UAI_LIVE()) { ui_say("PLAY INTO USB"); return; }
    smp_reuse = smp_replaceable(ui.sel);         /* REC on a pad with its own sample: that one is replaced */
    slot = smp_reuse >= 0 ? smp_reuse : smp_free_slot();
    if (slot < 0) { ui_say("24 SAMPLES: FULL"); return; }
    smp_find(&smp.off, &smp.end);
    want = (uint32_t)smp.len10 * rate / 10u;
    if (want > (smp.end - smp.off) / 3u * 2u) want = (smp.end - smp.off) / 3u * 2u;
    if (want < rate / 10u) { smp_reuse = -1; ui_say("NO ROOM: EDITOR"); return; }
    smp.slot = (uint8_t)slot;
    smp.want = want;
    if (smp_reuse >= 0) {                        /* the sample replaced: gone from the pads before its flash is */
        uint32_t k;
        sp_wave[KIT_NWAVE + (uint32_t)smp_reuse].n = 0;
        for (k = 0; k < SP_NCH; k++)
            if (sp_ch[k].w == &sp_wave[KIT_NWAVE + (uint32_t)smp_reuse]) sp_ch[k].on = 0;
    }
    smp.n = 0;
    smp.erased = smp.off;
    smp.state = SM_ERASE;
    ui.force = 1;
}

static void smp_put12(int32_t v)                  /* one 12-bit sample into the take, packed 2 in 3 bytes */
{
    if (!smp_has_hold) { smp_hold = v; smp_has_hold = 1; return; }
    {
        uint32_t a = (uint32_t)smp_hold & 0xFFFu, b = (uint32_t)v & 0xFFFu, k;
        uint8_t t[3] = {(uint8_t)a, (uint8_t)(a >> 8 | (b << 4 & 0xF0u)), (uint8_t)(b >> 4)};
        for (k = 0; k < 3u; k++) {
            smp_q[smp_qw % SMP_NQ][smp_bytes % 256u] = t[k];
            if (++smp_bytes % 256u == 0u) smp_qw++;
        }
    }
    smp_has_hold = 0;
}

static void smp_frame(int32_t x)                  /* one input frame (mono, 16 bit) of the take */
{
    int32_t a = SMP_LP[smp.rate % SMP_NRATE];
    smp_z1 += ((x - smp_z1) * a) >> 15;
    smp_z2 += ((smp_z1 - smp_z2) * a) >> 15;
    while (smp_ph < 65536u && smp.n + smp_has_hold < smp.want) {   /* the outputs between the last frame and this one */
        int32_t y = smp_prev + (int32_t)(((int64_t)(smp_z2 - smp_prev) * (int32_t)smp_ph) >> 16);
        y = (y + 8) >> 4;
        smp_put12(y < -2048 ? -2048 : y > 2047 ? 2047 : y);
        if (!smp_has_hold) smp.n += 2u;
        smp_ph += smp_step;
    }
    smp_ph -= 65536u;
    smp_prev = smp_z2;
}

static void smp_end_take(void)                    /* the take's last pair and page, then DONE */
{
    if (smp_has_hold) { smp_put12(0); smp.n += 1u; }   /* (an odd take: its last pair padded) */
    if (smp_bytes % 256u) {                       /* the last page: the rest left erased */
        uint32_t k;
        for (k = smp_bytes % 256u; k < 256u; k++) smp_q[smp_qw % SMP_NQ][k] = 0xFF;
        smp_qw++;
    }
    smp.state = SM_DONE;
}

/* a slot set (z, its data's CRC-32 crc) or emptied (z == 0): the directory's next generation, into its older copy */
static int smp_dir_put(uint32_t slot, const zu_slot_t *z, uint32_t crc)
{
    static zu_dir_t d;
    if (zu_dir.magic == ZU_MAGIC) d = zu_dir;
    else memset(&d, 0, sizeof d);
    if (z) d.s[slot] = *z;
    else memset(&d.s[slot], 0, sizeof d.s[slot]);
    d.scrc[slot] = z ? crc : 0u;
    return zu_write(&d);
}

/* EDIT > WAVE > DELETE: the pad's own sample gone from the directory (its room free again); the pads that played
 * it get their factory sound back. 3.0 (27.11.2026): on a factory sample, that one deleted (see above) */
static void smp_delete_pad(uint32_t pad)
{
    uint32_t w = sp_sound[pad % SP_NSOUND].wave, k;
    char m[24], *p;
    if (smp.state != SM_IDLE) return;
    if (w < KIT_NWAVE && !zu_kit[w]) {           /* 3.0: a factory sample: deleted (its kdel bit), its room free for own
                                                  * samples; its pads keep it, silent (the editor restores the kit) */
        static zu_dir_t d;
        if (zu_dir.magic == ZU_MAGIC) d = zu_dir;
        else memset(&d, 0, sizeof d);
        d.kdel |= 1u << w;
        p = cat(m, KIT_WAVE[w].name);
        if (zu_write(&d)) { ui_say("DIR ERROR"); return; }
        zu_load();                               /* (its voices stop there) */
        cat(p, " DELETED");
        ui_say(m);
        return;
    }
    if (w < KIT_NWAVE || w >= KIT_NWAVE + SP_NUSER || zu_dir.magic != ZU_MAGIC || !zu_dir.s[w - KIT_NWAVE].off) {
        ui_say("NOT AN OWN SAMPLE");
        return;
    }
    p = cat(m, ui_uname[w - KIT_NWAVE]);
    for (k = 0; k < SP_NCH; k++)
        if (sp_ch[k].w == &sp_wave[w]) sp_ch[k].on = 0;
    if (smp_dir_put(w - KIT_NWAVE, 0, 0)) { ui_say("DIR ERROR"); return; }
    zu_load();
    for (k = 0; k < SP_NSOUND; k++)
        if (sp_sound[k].wave == w) sp_sound[k].wave = KIT_PADS[k].wave;
    cat(p, " DELETED");
    ui_say(m);
    ui.save_req = 1;
}

static int smp_dir_write(uint32_t n)              /* the take into the directory (a new generation, the older copy) */
{
    zu_slot_t z;
    memset(&z, 0, sizeof z);
    z.off = smp.off;
    z.n = n;
    z.rate = SMP_RATE[smp.rate % SMP_NRATE];
    z.name[0] = 'S'; z.name[1] = 'M'; z.name[2] = 'P';
    z.name[3] = (char)('0' + (smp.slot + 1u) / 10u); z.name[4] = (char)('0' + (smp.slot + 1u) % 10u);
    return smp_dir_put(smp.slot, &z, zs_crc((const uint8_t *)FL_XIP(smp.off), ZU_BYTES(n)));   /* (as written: read back) */
}

/* main loop: one step of the take (an erase, or up to ~20 ms of input and pages) */
static void smp_service(void)
{
    uint32_t t0 = fm1_ms;
    if (smp.state == SM_IDLE)
        return;
    if (!UAI_LIVE() && smp.state != SM_ERASE) {   /* the host stopped playing (1.5 s without a packet) */
        if (smp.state == SM_REC && smp.n >= 2u) smp.want = smp.n + smp_has_hold;
        else { smp_stop("NO INPUT"); return; }
    }
    if (smp.state == SM_ERASE) {
        uint32_t need = (smp.off + (smp.want + 1u) / 2u * 3u + 0xFFFu) & ~0xFFFu, took;
        if (smp.erased < need) {
            if (fl_erase4k_quiet(smp.erased, &took)) { smp_stop("ERASE ERROR"); return; }
            smp.erased += 0x1000u;
            return;
        }
        smp_qw = smp_qr = smp_bytes = 0;
        smp_has_hold = 0;
        smp_z1 = smp_z2 = smp_prev = 0;
        smp_ph = 0;
        smp_step = (44100u << 16) / SMP_RATE[smp.rate % SMP_NRATE];   /* (fits 32 bits: no 64-bit division here) */
        smp_r = uai_w;                            /* (what came in while erasing is gone) */
        smp.state = smp.thr ? SM_WAIT : SM_REC;
        ui.force = 1;
        return;
    }
    for (;;) {
        uint32_t w = uai_w;
        while (smp_r != w && smp.state != SM_DONE && smp_qw - smp_qr < SMP_NQ - 1u) {
            uint32_t f = uai_ring[smp_r % UAI_N];
            int32_t x = ((int32_t)(int16_t)(f & 0xFFFFu) + (int32_t)(int16_t)(f >> 16)) >> 1;
            smp_r++;
            if (smp.state == SM_WAIT) {
                if ((uint32_t)(x < 0 ? -x : x) < SMP_THR[smp.thr % 7u]) continue;
                smp.state = SM_REC;
                ui.force = 1;
            }
            smp_frame(x);
            if (smp.n + smp_has_hold >= smp.want)
                smp_end_take();
        }
        if (smp.state == SM_REC && smp.n + smp_has_hold >= smp.want && smp_qw - smp_qr < SMP_NQ - 1u)
            smp_end_take();                       /* (REC again, or the host stopped: no frame brings the end) */
        if (smp_qr != smp_qw && uai.pkts != smp_pk_last) {   /* a page, just after a packet */
            smp_pk_last = uai.pkts;
            if (fl_write(smp.off + smp_qr * 256u, smp_q[smp_qr % SMP_NQ], 256u)) { smp_stop("WRITE ERROR"); return; }
            smp_qr++;
        } else if (smp_qr != smp_qw && !UAI_LIVE()) {        /* (no packets any more: write the rest now) */
            if (fl_write(smp.off + smp_qr * 256u, smp_q[smp_qr % SMP_NQ], 256u)) { smp_stop("WRITE ERROR"); return; }
            smp_qr++;
        }
        if (smp.state == SM_DONE && smp_qr == smp_qw) {
            uint32_t n = smp.want < smp.n ? smp.want : smp.n, k;
            char m[24], *p;
            sp_sound_t *s = &sp_sound[ui.sel];
            if (smp_dir_write(n)) { smp_stop("DIR ERROR"); return; }
            zu_load();
            s->wave = (uint8_t)(KIT_NWAVE + smp.slot);
            s->tune = 0; s->fine = 0; s->start = 0; s->end = 1000;
            s->flags = (uint8_t)(s->flags & ~(SPF_33 | SPF_REVERSE));
            p = cat(m, "");
            pad_label(p, ui.sel);
            while (*p) p++;
            p = cat(p, " ");
            for (k = 0; k < 8u && ui_uname[smp.slot][k]; k++) *p++ = ui_uname[smp.slot][k];
            *p = 0;
            smp.state = SM_IDLE;
            smp_reuse = -1;
            ui.save_req = 1;                      /* (the pad's new sound into the save) */
            ui_say(m);
            ui.force = 1;
            SP_HIT(ui.sel, 110, 0);
            return;
        }
        if ((uint32_t)(fm1_ms - t0) >= 20u)
            return;
        if (smp_r == uai_w && smp_qr == smp_qw)  /* nothing in hand: the main loop goes on */
            return;
    }
}

/* the audio ISR: the input mixed into the output at MON (else nothing heard: the computer plays into the FM-1) */
static uint32_t smp_mr, smp_mlast;
static void smp_monitor(int32_t *o, uint32_t n)
{
    uint32_t i, w = uai_w, g = smp.mon;
    if (uai.mute) g = 0;
    else if (uai.vol < 0)                        /* the computer's slider: 6 dB a halving, roughly (it sets what you hear) */
        g = g * (uint32_t)(256 + (uai.vol % 1536) / 12) >> 8 >> (uint32_t)(-uai.vol / 1536);
    if (!UAI_LIVE() || !g) { smp_mr = w; return; }
    if ((uint32_t)(w - smp_mr) > 1024u)           /* far behind (a stall, a new stream): close up, a little in hand */
        smp_mr = w - 192u;
    for (i = 0; i < n; i++) {
        if (smp_mr != w) smp_mlast = uai_ring[smp_mr++ % UAI_N];   /* (the I2S runs a little fast: now and then one twice) */
        o[2u * i] += ((int32_t)(int16_t)(smp_mlast & 0xFFFFu) * (int32_t)g) >> 7;
        o[2u * i + 1u] += ((int32_t)(int16_t)(smp_mlast >> 16) * (int32_t)g) >> 7;
    }
}
