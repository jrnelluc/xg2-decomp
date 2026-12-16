/* PC port: runs an audio task's command list - the job of the N64's audio microcode on the RSP.
 * DMEM is a byte array; 16-bit samples in it are in PC byte order. ADPCM data is loaded as the bytes the
 * ROM holds (it is read a byte at a time); raw 16-bit samples are swapped on load (A_LOADBUFF_SWAP).
 * Addresses in commands are host addresses (port/src/audio_al.h, AL_ADDR). */
#include "audio_al.h"
#include "p32.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DMEM_SIZE 0x2000
static u8 sDmem[DMEM_SIZE + 64];

static struct {
    u16 in, out, count;           /* SETBUFF */
    u16 dryRight, wetLeft, wetRight; /* SETBUFF with A_AUX */
    s16 vol[2], target[2];
    s32 rate[2];
    s16 dry, wet;
    s16 table[16 * 16]; /* LOADADPCM: ADPCM codebook / pole filter coefficients */
    void *loop;         /* SETLOOP */
} A;

static s16 sResampleLut[64][4];

static inline s16 *S16(u32 dmem) { return (s16 *)(sDmem + (dmem & (DMEM_SIZE - 1))); }
static inline u8 *U8(u32 dmem) { return sDmem + (dmem & (DMEM_SIZE - 1)); }
static inline s16 clamp16(s32 v) { return (s16)(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }
static inline u32 align(u32 v, u32 a) { return (v + a - 1) & ~(a - 1); }
static inline void *HOST(u32 w1) { return xg2_p32_decode(w1); }

static void initLut(void) {
    static int done = 0;
    s32 i;
    if (done) return;
    done = 1;
    /* 4-tap cubic (Catmull-Rom) weights between taps 1 and 2 for 64 fractional positions, Q15 */
    for (i = 0; i < 64; i++) {
        f64 t = i / 64.0, t2 = t * t, t3 = t2 * t;
        sResampleLut[i][0] = (s16)lrint(32767.0 * 0.5 * (-t3 + 2 * t2 - t));
        sResampleLut[i][1] = (s16)lrint(32767.0 * 0.5 * (3 * t3 - 5 * t2 + 2));
        sResampleLut[i][2] = (s16)lrint(32767.0 * 0.5 * (-3 * t3 + 4 * t2 + t));
        sResampleLut[i][3] = (s16)lrint(32767.0 * 0.5 * (t3 - t2));
    }
}

static s32 rdot(s32 n, const s16 *x, const s16 *y) {
    s32 accu = 0;
    y += n;
    while (n-- > 0) accu += *(x++) * *(--y);
    return accu;
}

static void adpcm(u8 flags, void *stateAddr) {
    s16 *state = (s16 *)stateAddr;
    s16 last[16];
    u32 dmemi = A.in, dmemo = A.out, count = align(A.count, 32);
    s32 i;

    if (flags & A_INIT) {
        memset(last, 0, sizeof last);
    } else {
        memcpy(last, (flags & A_LOOP) ? A.loop : state, sizeof last);
    }
    for (i = 0; i < 16; i++, dmemo += 2) *S16(dmemo) = last[i];

    while (count != 0) {
        s16 frame[16];
        u8 code = *U8(dmemi++);
        u32 scale = (code & 0xF0) >> 4;
        u32 rshift = scale < 12 ? 12 - scale : 0;
        const s16 *book1 = A.table + ((code & 0xF) << 4), *book2 = book1 + 8;
        for (i = 0; i < 8; i++) {
            u8 b = *U8(dmemi++);
            frame[i * 2] = (s16)((s16)((b & 0xF0) << 8) >> rshift);
            frame[i * 2 + 1] = (s16)((s16)((b & 0x0F) << 12) >> rshift);
        }
        {
            s16 l1 = last[14], l2 = last[15];
            for (i = 0; i < 8; i++) {
                s32 accu = (s32)frame[i] << 11;
                accu += book1[i] * l1 + book2[i] * l2 + rdot(i, book2, frame);
                last[i] = clamp16(accu >> 11);
            }
            l1 = last[6];
            l2 = last[7];
            for (i = 0; i < 8; i++) {
                s32 accu = (s32)frame[8 + i] << 11;
                accu += book1[i] * l1 + book2[i] * l2 + rdot(i, book2, frame + 8);
                last[8 + i] = clamp16(accu >> 11);
            }
        }
        for (i = 0; i < 16; i++, dmemo += 2) *S16(dmemo) = last[i];
        count -= 32;
    }
    memcpy(state, last, sizeof last);
}

static void resample(u8 flags, u32 pitch, void *stateAddr) {
    s16 *state = (s16 *)stateAddr;
    u32 ipos = (A.in >> 1) - 4, opos = A.out >> 1, count = align(A.count, 16) >> 1, accu, k;
    initLut();
    if (flags & A_INIT) {
        for (k = 0; k < 4; k++) *S16((ipos + k) * 2) = 0;
        accu = 0;
    } else {
        for (k = 0; k < 4; k++) *S16((ipos + k) * 2) = state[k];
        accu = (u16)state[4];
    }
    while (count != 0) {
        const s16 *lut = sResampleLut[(accu & 0xFC00) >> 10];
        s32 v = *S16(ipos * 2) * lut[0] + *S16((ipos + 1) * 2) * lut[1] + *S16((ipos + 2) * 2) * lut[2] +
                *S16((ipos + 3) * 2) * lut[3];
        *S16(opos++ * 2) = clamp16(v >> 15);
        accu += pitch;
        ipos += accu >> 16;
        accu &= 0xFFFF;
        count--;
    }
    for (k = 0; k < 4; k++) state[k] = *S16((ipos + k) * 2);
    state[4] = (s16)accu;
}

typedef struct { s32 value, target, step; } Ramp;

static s16 rampStep(Ramp *r) {
    s32 reached;
    r->value += r->step;
    reached = r->step <= 0 ? r->value <= r->target : r->value >= r->target;
    if (reached) {
        r->value = r->target;
        r->step = 0;
    }
    return (s16)(r->value >> 16);
}

int xg2_pcm_voice_muted(const void *state);
static void envmixer(u8 flags, void *stateAddr) {
    s16 *save = (s16 *)stateAddr; /* ENVMIX_STATE: 40 halfwords */
    /* PC port: one of the music's voices while a PC track plays in the tune's place (pcmusic.cpp): its envelope
       runs and its state is kept as always, but it is not added to the mix */
    const s32 silent = xg2_pcm_voice_muted(stateAddr);
    s32 aux = (flags & A_AUX) != 0, n = aux ? 4 : 2;
    s16 *in = S16(A.in), *dl = S16(A.out), *dr = S16(A.dryRight), *wl = S16(A.wetLeft), *wr = S16(A.wetRight);
    Ramp ramps[2];
    s32 expSeq[2], expRates[2], x, y, i, ptr = 0, count = A.count;
    s16 dry = A.dry, wet = A.wet;

    if (flags & A_INIT) {
        ramps[0].value = A.vol[0] << 16;
        ramps[1].value = A.vol[1] << 16;
        ramps[0].target = A.target[0] << 16;
        ramps[1].target = A.target[1] << 16;
        expRates[0] = A.rate[0];
        expRates[1] = A.rate[1];
        expSeq[0] = A.vol[0] * A.rate[0];
        expSeq[1] = A.vol[1] * A.rate[1];
    } else {
        wet = save[0];
        dry = save[2];
        memcpy(&ramps[0].target, save + 4, 4);
        memcpy(&ramps[1].target, save + 6, 4);
        memcpy(&expRates[0], save + 8, 4);
        memcpy(&expRates[1], save + 10, 4);
        memcpy(&expSeq[0], save + 12, 4);
        memcpy(&expSeq[1], save + 14, 4);
        memcpy(&ramps[0].value, save + 16, 4);
        memcpy(&ramps[1].value, save + 18, 4);
    }
    ramps[0].step = ramps[0].target - ramps[0].value;
    ramps[1].step = ramps[1].target - ramps[1].value;

    for (y = 0; y < count; y += 16) {
        for (i = 0; i < 2; i++) {
            if (ramps[i].step != 0) {
                expSeq[i] = (s32)(((int64_t)expSeq[i] * (int64_t)expRates[i]) >> 16);
                ramps[i].step = (expSeq[i] - ramps[i].value) >> 3;
            }
        }
        for (x = 0; x < 8; x++, ptr++) {
            s16 lv = rampStep(&ramps[0]), rv = rampStep(&ramps[1]);
            s16 gains[4];
            s16 *dst[4];
            s32 k;
            s16 src = in[ptr];
            gains[0] = clamp16((lv * dry + 0x4000) >> 15);
            gains[1] = clamp16((rv * dry + 0x4000) >> 15);
            gains[2] = clamp16((lv * wet + 0x4000) >> 15);
            gains[3] = clamp16((rv * wet + 0x4000) >> 15);
            dst[0] = dl + ptr;
            dst[1] = dr + ptr;
            dst[2] = wl + ptr;
            dst[3] = wr + ptr;
            if (silent) continue;
            for (k = 0; k < n; k++) *dst[k] = clamp16(*dst[k] + ((src * gains[k]) >> 15));
        }
    }

    save[0] = wet;
    save[2] = dry;
    memcpy(save + 4, &ramps[0].target, 4);
    memcpy(save + 6, &ramps[1].target, 4);
    memcpy(save + 8, &expRates[0], 4);
    memcpy(save + 10, &expRates[1], 4);
    memcpy(save + 12, &expSeq[0], 4);
    memcpy(save + 14, &expSeq[1], 4);
    memcpy(save + 16, &ramps[0].value, 4);
    memcpy(save + 18, &ramps[1].value, 4);
}

static void polef(u8 flags, u16 gain, void *stateAddr) {
    s16 *state = (s16 *)stateAddr;
    s16 *dst = S16(A.out);
    const s16 *h1 = A.table;
    s16 *h2 = A.table + 8;
    s16 h2before[8], l1, l2;
    u32 dmemi = A.in, count = align(A.count, 16);
    s32 i;
    if (A.count == 0) return;
    if (flags & A_INIT) {
        l1 = l2 = 0;
    } else {
        l1 = state[2];
        l2 = state[3];
    }
    for (i = 0; i < 8; i++) {
        h2before[i] = h2[i];
        h2[i] = (s16)(((s32)h2[i] * (s16)gain) >> 14);
    }
    do {
        s16 frame[8];
        for (i = 0; i < 8; i++, dmemi += 2) frame[i] = *S16(dmemi);
        for (i = 0; i < 8; i++) {
            s32 accu = frame[i] * (s16)gain;
            accu += h1[i] * l1 + h2before[i] * l2 + rdot(i, h2, frame);
            dst[i] = clamp16(accu >> 14);
        }
        l1 = dst[6];
        l2 = dst[7];
        dst += 8;
        count -= 16;
    } while (count != 0);
    memcpy(state, dst - 4, 8);
}

s32 gAudioDbgStarts, gAudioDbgPlayers;
void xg2_audio_run_task(const Acmd *list, s32 count) {
    s32 n;
    static s32 sStats = -1, sTasks, sHist[16];
    if (sStats < 0) sStats = getenv("XG2_AUDIO_STATS") != 0;
    if (sStats) {
        for (n = 0; n < count; n++) sHist[(list[n].w0 >> 24) & 15]++;
        if (++sTasks % 300 == 0) {
            fprintf(stderr, "[xg2] audio tasks %d: %d cmds; adpcm %d env %d res %d load %d mix %d save %d; voice starts %d, players %d\n",
                    sTasks, count, sHist[1], sHist[3], sHist[5], sHist[4], sHist[12], sHist[6], gAudioDbgStarts,
                    gAudioDbgPlayers);
            memset(sHist, 0, sizeof sHist);
        }
    }
    for (n = 0; n < count; n++) {
        u32 w0 = list[n].w0, w1 = list[n].w1;
        u8 flags = (u8)(w0 >> 16);
        switch (w0 >> 24) {
            case A_SPNOOP:
            case A_SEGMENT:
                break;
            case A_ADPCM:
                adpcm(flags, HOST(w1));
                break;
            case A_CLEARBUFF:
                memset(U8(w0 & 0xFFFF), 0, align(w1 & 0xFFFF, 16));
                break;
            case A_ENVMIXER:
                envmixer(flags, HOST(w1));
                break;
            case A_LOADBUFF:
                if (A.count) memcpy(U8(A.in), HOST(w1), align(A.count, 8));
                break;
            case A_LOADBUFF_SWAP:
                if (A.count) {
                    const u8 *src = (const u8 *)HOST(w1);
                    u8 *dst = U8(A.in);
                    u32 i, c = align(A.count, 8);
                    for (i = 0; i < c; i += 2) {
                        dst[i] = src[i + 1];
                        dst[i + 1] = src[i];
                    }
                }
                break;
            case A_RESAMPLE:
                resample(flags, (w0 & 0xFFFF) << 1, HOST(w1));
                break;
            case A_SAVEBUFF:
                if (A.count) memcpy(HOST(w1), U8(A.out), align(A.count, 8));
                break;
            case A_SETBUFF:
                if (flags & A_AUX) {
                    A.dryRight = (u16)w0;
                    A.wetLeft = (u16)(w1 >> 16);
                    A.wetRight = (u16)w1;
                } else {
                    A.in = (u16)w0;
                    A.out = (u16)(w1 >> 16);
                    A.count = (u16)w1;
                }
                break;
            case A_SETVOL:
                if (flags & A_AUX) {
                    A.dry = (s16)w0;
                    A.wet = (s16)w1;
                } else {
                    s32 lr = (flags & A_LEFT) ? 0 : 1;
                    if (flags & A_VOL) {
                        A.vol[lr] = (s16)w0;
                    } else {
                        A.target[lr] = (s16)w0;
                        A.rate[lr] = (s32)w1;
                    }
                }
                break;
            case A_DMEMMOVE: {
                u32 i, c = align(w1 & 0xFFFF, 16), from = w0 & 0xFFFF, to = w1 >> 16;
                for (i = 0; i < c; i++) *U8(to + i) = *U8(from + i); /* forward byte copy, as the ucode */
                break;
            }
            case A_LOADADPCM: {
                u32 c = w0 & 0xFFFFFF;
                if (c > sizeof A.table) c = sizeof A.table;
                memcpy(A.table, HOST(w1), c);
                break;
            }
            case A_MIXER: {
                s16 gain = (s16)w0;
                s16 *dst = S16(w1 & 0xFFFF), *src = S16(w1 >> 16);
                u32 i, c;
                if (A.count == 0) break;
                c = align(A.count, 32) >> 1;
                for (i = 0; i < c; i++) dst[i] = clamp16(dst[i] + ((src[i] * gain) >> 15));
                break;
            }
            case A_INTERLEAVE: {
                const s16 *l = S16(w1 >> 16), *r = S16(w1 & 0xFFFF);
                s16 tmp[2 * AL_MAX_RSP_SAMPLES * 2];
                u32 i, c = A.count >> 1;
                if (c > AL_MAX_RSP_SAMPLES * 2) c = AL_MAX_RSP_SAMPLES * 2;
                for (i = 0; i < c; i++) {
                    tmp[i * 2] = l[i];
                    tmp[i * 2 + 1] = r[i];
                }
                memcpy(S16(A.out), tmp, c * 4);
                break;
            }
            case A_POLEF:
                polef(flags, (u16)w0, HOST(w1));
                break;
            case A_SETLOOP:
                A.loop = HOST(w1);
                break;
            default:
                break;
        }
    }
}
