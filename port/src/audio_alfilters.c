/* PC port: libaudio's filter chain - sample loader (ADPCM / raw16), resampler, envelope mixer, buses, output
 * save and the reverb (FX) unit. Functional C written from the ROM's libaudio 2.0 code; each pull function
 * appends audio commands for port/src/audio_rsp.c, as the N64 version does for the RSP. */
#include "audio_al.h"
#include "romdata.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#define LFSAMPLES 4
#define ADPCMFBYTES 9
#define EQPOWER_LENGTH 128
#define MIN(a, b) ((a) < (b) ? (a) : (b))

Acmd *alAdpcmPull(void *filter, s16 *outp, s32 outCount, s32 sampleOffset, Acmd *p);
Acmd *alRaw16Pull(void *filter, s16 *outp, s32 outCount, s32 sampleOffset, Acmd *p);
Acmd *alResamplePull(void *filter, s16 *outp, s32 outCount, s32 sampleOffset, Acmd *p);
Acmd *alEnvmixerPull(void *filter, s16 *outp, s32 outCount, s32 sampleOffset, Acmd *p);
Acmd *alAuxBusPull(void *filter, s16 *outp, s32 outCount, s32 sampleOffset, Acmd *p);
Acmd *alFxPull(void *filter, s16 *outp, s32 outCount, s32 sampleOffset, Acmd *p);

/* the equal-power pan / FX-send table (the ROM's, at 80095470) */
static s16 eqpower[EQPOWER_LENGTH];
static void _initEqpower(void) {
    static int done = 0;
    const u8 *t;
    s32 i;
    if (done) return;
    done = 1;
    t = xg2_image(0x80095470, EQPOWER_LENGTH * 2);
    for (i = 0; i < EQPOWER_LENGTH; i++) {
        eqpower[i] = t ? (s16)((t[i * 2] << 8) | t[i * 2 + 1]) : (s16)(32767.0 * cos(i * 3.14159265358979 / 256.0));
    }
}

void alFilterNew(ALFilter *f, ALCmdHandler h, ALSetParam s, s32 type) { /* 80084EF8 */
    f->source = 0;
    f->handler = h;
    f->setParam = s;
    f->inp = 0;
    f->outp = 0;
    f->type = type;
}

/* ================================================================ loader */
extern unsigned char D_8005BDF0[];
s32 func_8005BDF0(s32 addr, s32 len, void *state);

void alLoadNew(ALLoadFilter *f, ALDMANew dmaNew, ALHeap *hp) { /* 8008300C */
    alFilterNew(&f->filter, alAdpcmPull, alLoadParam, AL_ADPCM);
    f->state = (ADPCM_STATE *)alHeapAlloc(hp, 1, sizeof(ADPCM_STATE));
    f->lstate = (ADPCM_STATE *)alHeapAlloc(hp, 1, sizeof(ADPCM_STATE));
    f->dma = dmaNew(&f->dmaState);
    /* the game's DMA-new returns its DMA routine as a data label (D_8005BDF0): use the function */
    if ((void *)f->dma == (void *)D_8005BDF0) f->dma = func_8005BDF0;
    f->lastsam = 0;
    f->first = 1;
    f->memin = 0;
}

static Acmd *_decodeChunk(Acmd *ptr, ALLoadFilter *f, s32 tsam, s32 nbytes, s16 outp, s16 inp, u32 flags) { /* 80083BB8 */
    s32 dramAlign, dramLoc;
    if (nbytes > 0) {
        dramLoc = (PC_FN(f->dma))(f->memin, nbytes, f->dmaState);
        dramAlign = dramLoc & 0x7;
        nbytes += dramAlign;
        ptr = aSetBuffer(ptr, 0, inp, 0, nbytes + 8 - (nbytes & 0x7));
        ptr = aLoadBuffer(ptr, (uintptr_t)(dramLoc - dramAlign));
    } else {
        dramAlign = 0;
    }
    if (flags & A_LOOP) ptr = aSetLoop(ptr, f->lstate);
    ptr = aSetBuffer(ptr, 0, inp + dramAlign, outp, tsam << 1);
    ptr = aADPCMdec(ptr, flags, f->state);
    f->first = 0;
    return ptr;
}

Acmd *alAdpcmPull(void *filter, s16 *outp, s32 outCount, s32 sampleOffset, Acmd *p) { /* 80083CE4 */
    Acmd *ptr = p;
    s16 inp;
    s32 tsam, nframes, nbytes, overFlow, startZero, nOver, nSam, op, nLeft, bEnd;
    s32 decoded = 0, looped;
    ALLoadFilter *f = (ALLoadFilter *)filter;
    (void)sampleOffset;

    if (outCount == 0) return ptr;

    inp = AL_DECODER_IN;
    ptr = aLoadADPCM(ptr, f->bookSize, f->table->waveInfo.adpcmWave.book->book);

    looped = (outCount + f->sample > (s32)f->loop.end) && (f->loop.count != 0);
    if (looped) {
        nSam = f->loop.end - f->sample;
    } else {
        nSam = outCount;
    }
    nLeft = f->lastsam ? ADPCMFSIZE - f->lastsam : 0;
    tsam = nSam - nLeft;
    if (tsam < 0) tsam = 0;
    nframes = (tsam + ADPCMFSIZE - 1) >> LFSAMPLES;
    nbytes = nframes * ADPCMFBYTES;

    if (looped) {
        ptr = _decodeChunk(ptr, f, tsam, nbytes, *outp, inp, f->first);
        /* the next module reads from here */
        if (f->lastsam) {
            *outp += (f->lastsam << 1);
        } else {
            *outp += (ADPCMFSIZE << 1);
        }
        /* continue from the loop start */
        f->lastsam = f->loop.start & 0xF;
        f->memin = (s32)xg2_p32_encode(f->table->base) + ADPCMFBYTES * ((s32)(f->loop.start >> LFSAMPLES) + 1);
        f->sample = f->loop.start;

        bEnd = *outp;
        while (outCount > nSam) {
            outCount -= nSam;
            op = (bEnd + ((nframes + 1) << (LFSAMPLES + 1))) & ~0x1F;
            bEnd += nSam << 1;
            if ((f->loop.count != (u32)-1) && (f->loop.count != 0)) f->loop.count--;
            nSam = MIN(outCount, (s32)(f->loop.end - f->loop.start));
            tsam = nSam - ADPCMFSIZE + f->lastsam;
            if (tsam < 0) tsam = 0;
            nframes = (tsam + ADPCMFSIZE - 1) >> LFSAMPLES;
            nbytes = nframes * ADPCMFBYTES;
            ptr = _decodeChunk(ptr, f, tsam, nbytes, op, inp, f->first | A_LOOP);
            /* move the decoded samples to the end of the output */
            ptr = aDMEMMove(ptr, op + (f->lastsam << 1), bEnd, nSam << 1);
        }
        f->lastsam = (outCount + f->lastsam) & 0xF;
        f->sample += outCount;
        f->memin += ADPCMFBYTES * nframes;
        return ptr;
    }

    /* not looping: zero what lies past the end of the wave */
    nSam = nframes << LFSAMPLES;
    overFlow = f->memin + nbytes - ((s32)xg2_p32_encode(f->table->base) + f->table->len);
    if (overFlow < 0) overFlow = 0;
    nOver = (overFlow / ADPCMFBYTES) << LFSAMPLES;
    if (nOver > nSam + nLeft) nOver = nSam + nLeft;
    nbytes -= overFlow;

    if ((nOver - (nOver & 0xF)) < outCount) {
        decoded = 1;
        ptr = _decodeChunk(ptr, f, nSam - nOver, nbytes, *outp, inp, f->first);
        if (f->lastsam) {
            *outp += (f->lastsam << 1);
        } else {
            *outp += (ADPCMFSIZE << 1);
        }
        f->lastsam = (outCount + f->lastsam) & 0xF;
        f->sample += outCount;
        f->memin += ADPCMFBYTES * nframes;
    } else {
        f->lastsam = 0;
        f->memin += ADPCMFBYTES * nframes;
    }

    if (nOver) {
        f->lastsam = 0;
        startZero = decoded ? (nLeft + nSam - nOver) << 1 : 0;
        ptr = aClearBuffer(ptr, startZero + *outp, nOver << 1);
    }
    return ptr;
}

/* (the PC version's sound effects, port/src/pcsfx.cpp: its samples are in memory already, so they are not
   read through the game's sample cache, which is too small for raw samples) */
int xg2_pcsfx_has(u32 addr);
#define RAW16_AT(f, n) \
    (xg2_pcsfx_has((u32)(f)->memin) ? (f)->memin : (s32)(PC_FN((f)->dma))((f)->memin, (n), (f)->dmaState))
/* raw 16-bit waves: the samples are big-endian ROM bytes, so the PC loads them with a byte-swapping load */
Acmd *alRaw16Pull(void *filter, s16 *outp, s32 outCount, s32 sampleOffset, Acmd *p) { /* 8008380C */
    Acmd *ptr = p;
    s32 nbytes, dramLoc, dramAlign, dmemAlign, overFlow, startZero, nSam, op;
    ALLoadFilter *f = (ALLoadFilter *)filter;
    (void)sampleOffset;

    if (outCount == 0) return ptr;

    if ((outCount + f->sample > (s32)f->loop.end) && (f->loop.count != 0)) {
        nSam = f->loop.end - f->sample;
        nbytes = nSam << 1;
        if (nSam > 0) {
            dramLoc = RAW16_AT(f, nbytes);
            dramAlign = dramLoc & 0x7;
            nbytes += dramAlign;
            ptr = aSetBuffer(ptr, 0, *outp, 0, nbytes + 8 - (nbytes & 0x7));
            ptr = aLoadBufferSwap(ptr, (uintptr_t)(dramLoc - dramAlign));
        } else {
            dramAlign = 0;
        }
        *outp += dramAlign;
        f->memin = (s32)xg2_p32_encode(f->table->base) + (f->loop.start << 1);
        f->sample = f->loop.start;
        op = *outp;
        while (outCount > nSam) {
            op += (nSam << 1);
            outCount -= nSam;
            if ((f->loop.count != (u32)-1) && (f->loop.count != 0)) f->loop.count--;
            nSam = MIN(outCount, (s32)(f->loop.end - f->loop.start));
            nbytes = nSam << 1;
            dramLoc = RAW16_AT(f, nbytes);
            dramAlign = dramLoc & 0x7;
            nbytes += dramAlign;
            if ((op & 0x7) <= dramAlign) {
                dmemAlign = dramAlign - (op & 0x7);
            } else {
                dmemAlign = 8 + dramAlign - (op & 0x7);
            }
            ptr = aSetBuffer(ptr, 0, op - dmemAlign, 0, nbytes + 8 - (nbytes & 0x7));
            ptr = aLoadBufferSwap(ptr, (uintptr_t)(dramLoc - dramAlign));
            if (dmemAlign) ptr = aDMEMMove(ptr, op - dmemAlign + dramAlign, op, nSam << 1);
        }
        f->sample += outCount;
        f->memin += (outCount << 1);
        return ptr;
    }

    nbytes = outCount << 1;
    overFlow = f->memin + nbytes - ((s32)xg2_p32_encode(f->table->base) + f->table->len);
    if (overFlow < 0) overFlow = 0;
    if (overFlow > nbytes) overFlow = nbytes;
    if (overFlow < nbytes) {
        if (outCount > 0) {
            nbytes -= overFlow;
            dramLoc = RAW16_AT(f, nbytes);
            dramAlign = dramLoc & 0x7;
            nbytes += dramAlign;
            ptr = aSetBuffer(ptr, 0, *outp, 0, nbytes + 8 - (nbytes & 0x7));
            ptr = aLoadBufferSwap(ptr, (uintptr_t)(dramLoc - dramAlign));
        } else {
            dramAlign = 0;
        }
        *outp += dramAlign;
        f->sample += outCount;
        f->memin += outCount << 1;
    } else {
        f->memin += outCount << 1;
    }
    if (overFlow) {
        startZero = (outCount << 1) - overFlow;
        if (startZero < 0) startZero = 0;
        ptr = aClearBuffer(ptr, startZero + *outp, overFlow);
    }
    return ptr;
}

s32 alLoadParam(void *filter, s32 paramID, void *param) { /* 80083638 */
    ALLoadFilter *a = (ALLoadFilter *)filter;
    ALFilter *f = (ALFilter *)filter;
    ALWaveTable *t;

    switch (paramID) {
        case AL_FILTER_SETUP: /* set the wave table */
            a->table = t = (ALWaveTable *)param;
            a->sample = 0;
            a->memin = (s32)xg2_p32_encode(t->base);
            switch (t->type) {
                case AL_ADPCM_WAVE:
                    f->handler = alAdpcmPull;
                    t->len = ADPCMFBYTES * (t->len / ADPCMFBYTES);
                    a->bookSize = 2 * t->waveInfo.adpcmWave.book->order * t->waveInfo.adpcmWave.book->npredictors * ADPCMVSIZE;
                    if (t->waveInfo.adpcmWave.loop) {
                        a->loop.start = t->waveInfo.adpcmWave.loop->start;
                        a->loop.end = t->waveInfo.adpcmWave.loop->end;
                        a->loop.count = t->waveInfo.adpcmWave.loop->count;
                        alCopy(t->waveInfo.adpcmWave.loop->state, a->lstate, sizeof(ADPCM_STATE));
                    } else {
                        a->loop.start = a->loop.end = a->loop.count = 0;
                    }
                    break;
                case AL_RAW16_WAVE:
                    f->handler = alRaw16Pull;
                    if (t->waveInfo.rawWave.loop) {
                        a->loop.start = t->waveInfo.rawWave.loop->start;
                        a->loop.end = t->waveInfo.rawWave.loop->end;
                        a->loop.count = t->waveInfo.rawWave.loop->count;
                    } else {
                        a->loop.start = a->loop.end = a->loop.count = 0;
                    }
                    break;
            }
            break;
        case AL_FILTER_RESET:
            a->lastsam = 0;
            a->first = 1;
            a->sample = 0;
            if ((t = a->table) != 0) {
                a->memin = (s32)xg2_p32_encode(t->base);
                if (t->type == AL_ADPCM_WAVE) {
                    if (t->waveInfo.adpcmWave.loop) a->loop.count = t->waveInfo.adpcmWave.loop->count;
                } else if (t->type == AL_RAW16_WAVE) {
                    if (t->waveInfo.rawWave.loop) a->loop.count = t->waveInfo.rawWave.loop->count;
                }
            }
            break;
        default:
            break;
    }
    return 0;
}

/* ================================================================ resampler */
void alResampleNew(ALResampler *r, ALHeap *hp) { /* 80082F84 */
    alFilterNew(&r->filter, alResamplePull, alResampleParam, AL_RESAMPLE);
    r->state = (RESAMPLE_STATE *)alHeapAlloc(hp, 1, sizeof(RESAMPLE_STATE));
    r->delta = 0.0f;
    r->first = 1;
    r->motion = AL_STOPPED;
    r->ratio = 1.0f;
    r->upitch = 0;
    r->ctrlList = 0;
    r->ctrlTail = 0;
}

Acmd *alResamplePull(void *filter, s16 *outp, s32 outCount, s32 sampleOffset, Acmd *p) { /* 80085154 */
    ALResampler *f = (ALResampler *)filter;
    Acmd *ptr = p;
    s16 inp = AL_DECODER_OUT;
    s32 inCount, incr;
    ALFilter *source = f->filter.source;
    f32 finCount;

    if (!outCount) return ptr;

    if (f->upitch) {
        ptr = (*PC_FN(source->handler))(source, &inp, outCount, sampleOffset, p);
        ptr = aDMEMMove(ptr, inp, *outp, outCount << 1);
    } else {
        if (f->ratio > MAX_RATIO) f->ratio = MAX_RATIO;
        f->ratio = (f32)(s32)(f->ratio * UNITY_PITCH);
        f->ratio = f->ratio / UNITY_PITCH;
        finCount = f->delta + (f->ratio * (f32)outCount);
        inCount = (s32)finCount;
        f->delta = finCount - (f32)inCount;
        ptr = (*PC_FN(source->handler))(source, &inp, inCount, sampleOffset, p);
        incr = (s32)(f->ratio * UNITY_PITCH);
        ptr = aSetBuffer(ptr, 0, inp, *outp, outCount << 1);
        ptr = aResample(ptr, f->first, incr, f->state);
        f->first = 0;
    }
    return ptr;
}

s32 alResampleParam(void *filter, s32 paramID, void *param) { /* 80085068 */
    ALFilter *f = (ALFilter *)filter;
    ALResampler *r = (ALResampler *)filter;
    union { f32 f; s32 i; } data;

    switch (paramID) {
        case AL_FILTER_SET_SOURCE:
            f->source = (ALFilter *)param;
            break;
        case AL_FILTER_RESET:
            r->delta = 0.0f;
            r->first = 1;
            r->motion = AL_STOPPED;
            r->upitch = 0;
            if (f->source) (*PC_FN(f->source->setParam))(f->source, AL_FILTER_RESET, 0);
            break;
        case AL_FILTER_START:
            r->motion = AL_PLAYING;
            if (f->source) (*PC_FN(f->source->setParam))(f->source, AL_FILTER_START, 0);
            break;
        case AL_FILTER_SET_PITCH:
            data.i = (s32)(intptr_t)param;
            r->ratio = data.f;
            break;
        case AL_FILTER_SET_UNITY_PITCH:
            r->upitch = 1;
            break;
        default:
            if (f->source) (*PC_FN(f->source->setParam))(f->source, paramID, param);
            break;
    }
    return 0;
}

/* ================================================================ envelope mixer */
void alEnvmixerNew(ALEnvMixer *e, ALHeap *hp) { /* 800830B4 */
    _initEqpower();
    alFilterNew(&e->filter, alEnvmixerPull, alEnvmixerParam, AL_ENVMIX);
    e->state = (ENVMIX_STATE *)alHeapAlloc(hp, 1, sizeof(ENVMIX_STATE));
    e->first = 1;
    e->motion = AL_STOPPED;
    e->volume = 1;
    e->ltgt = 1;
    e->rtgt = 1;
    e->cvolL = 1;
    e->cvolR = 1;
    e->dryamt = 0;
    e->wetamt = 0;
    e->lratm = 1;
    e->lratl = 0;
    e->rratm = 1;
    e->rratl = 0;
    e->delta = 0;
    e->segEnd = 0;
    e->pan = 0;
    e->ctrlList = 0;
    e->ctrlTail = 0;
    e->sources = 0;
}

s32 alEnvmixerParam(void *filter, s32 paramID, void *param) { /* 800843AC */
    ALFilter *f = (ALFilter *)filter;
    ALEnvMixer *e = (ALEnvMixer *)filter;

    switch (paramID) {
        case AL_FILTER_ADD_UPDATE:
            if (e->ctrlTail) {
                e->ctrlTail->next = (ALParam *)param;
            } else {
                e->ctrlList = (ALParam *)param;
            }
            e->ctrlTail = (ALParam *)param;
            break;
        case AL_FILTER_RESET:
            e->first = 1;
            e->motion = AL_STOPPED;
            e->volume = 1;
            if (f->source) (*PC_FN(f->source->setParam))(f->source, AL_FILTER_RESET, param);
            break;
        case AL_FILTER_START:
            e->motion = AL_PLAYING;
            if (f->source) (*PC_FN(f->source->setParam))(f->source, AL_FILTER_START, param);
            break;
        case AL_FILTER_SET_SOURCE:
            f->source = (ALFilter *)param;
            break;
        default:
            if (f->source) (*PC_FN(f->source->setParam))(f->source, paramID, param);
            break;
    }
    return 0;
}

/* MIPS trunc.w: toward zero; a value no s32 holds stopped the N64 (libultra enables the invalid-operation trap),
 * here it gives the trap's default result instead of C's undefined behaviour */
static s32 _truncW(f64 x) {
    return (x > -2147483649.0 && x < 2147483648.0) ? (s32)x : 0x7FFFFFFF;
}

/* frexp as the ROM's library does it (800842C0): halve or double into [0.5, 1), counting the exponent */
static f64 _frexpN64(f64 x, s32 *ex) {
    f64 m;
    *ex = 0;
    if (x == 0.0) return x;
    m = 0.0 < x ? x : -x;
    while (1.0 <= m) {
        m *= 0.5;
        (*ex)++;
    }
    while (m < 0.5) {
        m += m;
        (*ex)--;
    }
    return 0.0 < x ? m : -m;
}

/* The ucode multiplies the volume by a 16.16 rate every 8 samples: the rate that takes vol to tgt in count
 * samples, computed as the ROM does (8008448C), not with pow() (whose last bits differ from the N64's, and between
 * C libraries): log2 of the ratio from an 8-entry table of the mantissa (log2 of each sixteenth's midpoint, to 6
 * places) plus the exponent; e^(ln(ratio) / count) as (1 + ln(ratio) / 2^30)^(2^30 / count), by squaring; then
 * to the 8th power. The fraction is scaled by 65535 (sic) */
static s16 _getRate(f64 vol, f64 tgt, s32 count, u16 *ratel) {
    static const f64 logtab[8] = { -0.912537, -0.752072, -0.607683, -0.476438,
                                   -0.356144, -0.245112, -0.142019, -0.045804 };
    f64 mant, a, r;
    s32 n, ex, indx;
    s16 s;
    if (count == 0) {
        if (tgt >= vol) {
            *ratel = 0xFFFF;
            return 0x7FFF;
        }
        *ratel = 0;
        return 0;
    }
    if (tgt < 1.0) tgt = 1.0;
    if (vol <= 0) vol = 1;
    n = _truncW(1.0 / count * 1073741824.0);
    mant = _frexpN64(tgt / vol, &ex);
    indx = _truncW(mant * 16.0);
    a = 1.0 + (logtab[indx - 8] + ex) * 0.6931471805599453 / 1073741824.0;
    r = 1.0;
    while (n > 0) {  /* (the ROM tests n != 0: a negative count never ends there, so the game never passes one) */
        if (n & 1) r *= a;
        a *= a;
        n >>= 1;
    }
    r *= r;
    r *= r;
    r *= r;
    s = (s16)_truncW(r);
    *ratel = (u16)_truncW((r - s) * 65535.0);
    return s;
}

/* the volume after `samples` of a segment (800848F4): in single precision, the rate to the power samples / 8 by
 * squaring (at most 32 steps); the caller keeps the low 16 bits of the truncated result (800849A4) */
static s16 _getVol(s16 ivol, s32 samples, s16 ratem, u16 ratel) {
    s32 n = samples >> 3, i;
    f32 r, a, v;
    if (n == 0) return ivol;
    r = ((f32)(s32)((u32)(u16)ratem << 16) + (f32)ratel) / 65536.0f;
    a = 1.0f;
    for (i = 0; i < 32; i++) {
        if (n & 1) a *= r;
        n >>= 1;
        if (n == 0) break;
        r *= r;
    }
    v = (f32)ivol * a;
    return (s16)_truncW(v);
}

static Acmd *_pullSubFrame(void *filter, s16 *inp, s16 *outp, s32 outCount, s32 sampleOffset, Acmd *p) { /* 8008465C */
    Acmd *ptr = p;
    ALEnvMixer *e = (ALEnvMixer *)filter;
    ALFilter *source = e->filter.source;

    if (e->motion != AL_PLAYING || !outCount) return ptr;

    ptr = (*PC_FN(source->handler))(source, inp, outCount, sampleOffset, p);

    ptr = aSetBuffer(ptr, A_MAIN, *inp, AL_MAIN_L_OUT + *outp, outCount << 1);
    ptr = aSetBuffer(ptr, A_AUX, AL_MAIN_R_OUT + *outp, AL_AUX_L_OUT + *outp, AL_AUX_R_OUT + *outp);

    if (e->first) {
        e->first = 0;
        e->ltgt = (e->volume * eqpower[e->pan]) >> 15;
        e->lratm = _getRate((f64)e->cvolL, (f64)e->ltgt, e->segEnd, &e->lratl);
        e->rtgt = (e->volume * eqpower[EQPOWER_LENGTH - e->pan - 1]) >> 15;
        e->rratm = _getRate((f64)e->cvolR, (f64)e->rtgt, e->segEnd, &e->rratl);
        ptr = aSetVolume(ptr, A_LEFT | A_VOL, e->cvolL, 0, 0);
        ptr = aSetVolume(ptr, A_RIGHT | A_VOL, e->cvolR, 0, 0);
        ptr = aSetVolume(ptr, A_LEFT | A_RATE, e->ltgt, e->lratm, e->lratl);
        ptr = aSetVolume(ptr, A_RIGHT | A_RATE, e->rtgt, e->rratm, e->rratl);
        ptr = aSetVolume(ptr, A_AUX, e->dryamt, 0, e->wetamt);
        ptr = aEnvMixer(ptr, A_INIT | A_AUX, e->state);
    } else {
        ptr = aEnvMixer(ptr, A_CONTINUE | A_AUX, e->state);
    }

    *inp += outCount << 1;
    e->delta += outCount;
    return ptr;
}

/* PC port: a voice starts in this envelope mixer: is it one of the music's (the sequence player's)? pcmusic.cpp
   leaves those out of the mix while a PC track plays in the tune's place (audio_rsp.c, by the state block). */
extern const u8 *gXg2MusicVoices, *gXg2MusicVoicesEnd;
void xg2_pcm_voice(const void *state, int music);
static void xg2NoteVoice(ALEnvMixer *e) {
    const PVoice *pv = (const PVoice *)((const u8 *)e - offsetof(PVoice, envmixer));
    const u8 *vv = (const u8 *)pv->vvoice;
    xg2_pcm_voice((const void *)e->state, vv >= gXg2MusicVoices && vv < gXg2MusicVoicesEnd);
}

Acmd *alEnvmixerPull(void *filter, s16 *outp, s32 outCount, s32 sampleOffset, Acmd *p) { /* 800849A4 */
    Acmd *ptr = p;
    ALEnvMixer *e = (ALEnvMixer *)filter;
    s16 inp = AL_RESAMPLER_OUT;
    s32 lastOffset, thisOffset = sampleOffset, samples, fVol;
    s16 loutp = 0;
    ALParam *thisParam;
    (void)outp;

    while (e->ctrlList != 0) {
        lastOffset = thisOffset;
        thisOffset = e->ctrlList->delta;
        samples = thisOffset - lastOffset;
        if (samples > outCount) break;

        switch (e->ctrlList->type) {
            case AL_FILTER_START_VOICE_ALT: {
                ALStartParamAlt *param = (ALStartParamAlt *)e->ctrlList;
                ALFilter *f = (ALFilter *)e;
                s32 tmp;
                union { f32 f; s32 i; } data;

                if (param->unity) (*PC_FN(f->source->setParam))(f->source, AL_FILTER_SET_UNITY_PITCH, 0);
                (*PC_FN(f->source->setParam))(f->source, AL_FILTER_SETUP, param->wave);
                (*PC_FN(f->setParam))(f, AL_FILTER_START, 0); /* own: sets motion, then passes it on */
                xg2NoteVoice(e);

                e->first = 1;
                e->delta = 0;
                e->segEnd = param->samples;
                tmp = ((s32)param->volume * (s32)param->volume) >> 15;
                e->volume = (s16)tmp;
                e->pan = param->pan;
                e->dryamt = eqpower[param->fxMix];
                e->wetamt = eqpower[EQPOWER_LENGTH - param->fxMix - 1];
                if (param->samples) {
                    e->cvolL = 1;
                    e->cvolR = 1;
                } else {
                    /* no attack: start at the volume */
                    e->cvolL = (e->volume * eqpower[e->pan]) >> 15;
                    e->cvolR = (e->volume * eqpower[EQPOWER_LENGTH - e->pan - 1]) >> 15;
                }
                data.f = param->pitch;
                (*PC_FN(f->source->setParam))(f->source, AL_FILTER_SET_PITCH, (void *)(intptr_t)data.i);
                break;
            }

            case AL_FILTER_SET_FXAMT:
            case AL_FILTER_SET_PAN:
            case AL_FILTER_SET_VOLUME:
                ptr = _pullSubFrame(e, &inp, &loutp, samples, sampleOffset, ptr);
                if (e->delta >= e->segEnd) {
                    /* the segment is over: clamp to its targets */
                    e->ltgt = (e->volume * eqpower[e->pan]) >> 15;
                    e->rtgt = (e->volume * eqpower[EQPOWER_LENGTH - e->pan - 1]) >> 15;
                    e->delta = e->segEnd;
                    e->cvolL = e->ltgt;
                    e->cvolR = e->rtgt;
                } else {
                    e->cvolL = _getVol(e->cvolL, e->delta, e->lratm, e->lratl);
                    e->cvolR = _getVol(e->cvolR, e->delta, e->rratm, e->rratl);
                }
                /* a volume of zero could never ramp up again */
                if (e->cvolL == 0) e->cvolL = 1;
                if (e->cvolR == 0) e->cvolR = 1;

                if (e->ctrlList->type == AL_FILTER_SET_PAN) e->pan = (s16)e->ctrlList->data.i;
                if (e->ctrlList->type == AL_FILTER_SET_VOLUME) {
                    e->delta = 0;
                    fVol = e->ctrlList->data.i;
                    fVol = (fVol * fVol) >> 15;
                    e->volume = (s16)fVol;
                    e->segEnd = e->ctrlList->moredata.i;
                }
                if (e->ctrlList->type == AL_FILTER_SET_FXAMT) {
                    e->dryamt = eqpower[e->ctrlList->data.i];
                    e->wetamt = eqpower[EQPOWER_LENGTH - e->ctrlList->data.i - 1];
                }
                e->first = 1;
                break;

            case AL_FILTER_START_VOICE: {
                ALStartParam *sp = (ALStartParam *)e->ctrlList;
                if (sp->unity) (*PC_FN(e->filter.source->setParam))(e->filter.source, AL_FILTER_SET_UNITY_PITCH, 0);
                (*PC_FN(e->filter.source->setParam))(e->filter.source, AL_FILTER_SETUP, sp->wave);
                (*PC_FN(e->filter.setParam))(e, AL_FILTER_START, 0);
                xg2NoteVoice(e);
                break;
            }

            case AL_FILTER_STOP_VOICE:
                ptr = _pullSubFrame(e, &inp, &loutp, samples, sampleOffset, ptr);
                (*PC_FN(e->filter.setParam))(e, AL_FILTER_RESET, 0);
                break;

            case AL_FILTER_FREE_VOICE: {
                ALSynth *drvr = &alGlobals->drvr;
                ALFreeParam *param = (ALFreeParam *)e->ctrlList;
                param->pvoice->offset = 0;
                _freePVoice(drvr, param->pvoice);
                break;
            }

            default:
                ptr = _pullSubFrame(e, &inp, &loutp, samples, sampleOffset, ptr);
                (*PC_FN(e->filter.source->setParam))(e->filter.source, e->ctrlList->type, (void *)(intptr_t)e->ctrlList->data.i);
                break;
        }
        loutp += (samples << 1);
        outCount -= samples;

        thisParam = e->ctrlList;
        e->ctrlList = e->ctrlList->next;
        if (e->ctrlList == 0) e->ctrlTail = 0;
        __freeParam(thisParam);
    }

    ptr = _pullSubFrame(e, &inp, &loutp, outCount, sampleOffset, ptr);
    if (e->delta > e->segEnd) e->delta = e->segEnd;
    return ptr;
}

/* ================================================================ buses and output */
void alMainBusNew(ALMainBus *m, void *ptr, s32 len) { /* 80082EDC */
    alFilterNew(&m->filter, alMainBusPull, alMainBusParam, AL_MAINBUS);
    m->sourceCount = 0;
    m->maxSources = len;
    m->sources = (ALFilter *P32 *)ptr;
}

s32 alMainBusParam(void *filter, s32 paramID, void *param) { /* 80084F18 */
    ALMainBus *m = (ALMainBus *)filter;
    if (paramID == AL_FILTER_ADD_SOURCE) m->sources[m->sourceCount++] = (ALFilter *)param;
    return 0;
}

Acmd *alMainBusPull(void *filter, s16 *outp, s32 outCount, s32 sampleOffset, Acmd *p) { /* 80084F48 */
    Acmd *ptr = p;
    ALMainBus *m = (ALMainBus *)filter;
    s32 i;
    ptr = aClearBuffer(ptr, AL_MAIN_L_OUT, outCount << 1);
    ptr = aClearBuffer(ptr, AL_MAIN_R_OUT, outCount << 1);
    for (i = 0; i < m->sourceCount; i++) {
        ptr = (PC_FN(m->sources[i]->handler))(m->sources[i], outp, outCount, sampleOffset, ptr);
        ptr = aSetBuffer(ptr, 0, 0, 0, outCount << 1);
        ptr = aMix(ptr, 0, 0x7FFF, AL_AUX_L_OUT, AL_MAIN_L_OUT);
        ptr = aMix(ptr, 0, 0x7FFF, AL_AUX_R_OUT, AL_MAIN_R_OUT);
    }
    return ptr;
}

void alAuxBusNew(ALAuxBus *m, void *ptr, s32 len) { /* 80082F30 */
    alFilterNew(&m->filter, alAuxBusPull, alAuxBusParam, AL_AUXBUS);
    m->sourceCount = 0;
    m->maxSources = len;
    m->sources = (ALFilter *P32 *)ptr;
}

s32 alAuxBusParam(void *filter, s32 paramID, void *param) { /* 80084188 */
    ALAuxBus *m = (ALAuxBus *)filter;
    if (paramID == AL_FILTER_ADD_SOURCE) m->sources[m->sourceCount++] = (ALFilter *)param;
    return 0;
}

Acmd *alAuxBusPull(void *filter, s16 *outp, s32 outCount, s32 sampleOffset, Acmd *p) { /* 800841B8 */
    Acmd *ptr = p;
    ALAuxBus *m = (ALAuxBus *)filter;
    s32 i;
    ptr = aClearBuffer(ptr, AL_AUX_L_OUT, outCount << 1);
    ptr = aClearBuffer(ptr, AL_AUX_R_OUT, outCount << 1);
    for (i = 0; i < m->sourceCount; i++) {
        ptr = (PC_FN(m->sources[i]->handler))(m->sources[i], outp, outCount, sampleOffset, ptr);
    }
    return ptr;
}

void alSaveNew(ALSave *f) { /* 80082E98 */
    alFilterNew(&f->filter, alSavePull, alSaveParam, AL_SAVE);
    f->dramout = 0;
    f->first = 1;
}

s32 alSaveParam(void *filter, s32 paramID, void *param) { /* 80085FB8 */
    ALSave *a = (ALSave *)filter;
    ALFilter *f = (ALFilter *)filter;
    switch (paramID) {
        case AL_FILTER_SET_SOURCE:
            f->source = (ALFilter *)param;
            break;
        case AL_FILTER_SET_DRAM:
            a->dramout = (s32)xg2_p32_al_addr((uintptr_t)param);
            break;
    }
    return 0;
}

Acmd *alSavePull(void *filter, s16 *outp, s32 outCount, s32 sampleOffset, Acmd *p) { /* 80085FEC */
    Acmd *ptr = p;
    ALSave *f = (ALSave *)filter;
    ALFilter *source = f->filter.source;
    ptr = (*PC_FN(source->handler))(source, outp, outCount, sampleOffset, ptr);
    ptr = aSetBuffer(ptr, 0, 0, 0, outCount << 1);
    ptr = aInterleave(ptr, AL_MAIN_L_OUT, AL_MAIN_R_OUT);
    ptr = aSetBuffer(ptr, 0, 0, 0, outCount << 2);
    ptr = aSaveBuffer(ptr, (uintptr_t)f->dramout);
    return ptr;
}

/* ================================================================ reverb */
#define RANGE 2.0f
#define CONVERT 173123.404906676f
#define SCALE 16384

static void _init_lpfilter(ALLowPass *lp) { /* 80083158 */
    s32 i, temp;
    s16 fc;
    f64 ffc, fcoef;
    temp = lp->fc * SCALE;
    fc = (s16)(temp >> 15);
    lp->fgain = SCALE - fc;
    lp->first = 1;
    for (i = 0; i < 8; i++) lp->fccoef[i] = 0;
    lp->fccoef[i++] = fc;
    fcoef = ffc = (f64)fc / SCALE;
    for (; i < 16; i++) {
        fcoef *= ffc;
        lp->fccoef[i] = (s16)(fcoef * SCALE);
    }
}

void alFxNew(ALFx *r, ALSynConfig *c, ALHeap *hp) { /* 800831F8 */
    u16 i, j, k;
    s32 *param = c->params;
    ALFilter *f = (ALFilter *)r;
    ALDelay *d;
    static s32 nullParams[] = { 0, 0 };

    alFilterNew(f, 0, alFxParam, AL_FX);
    f->handler = alFxPull;
    r->paramHdl = alFxParamHdl;
    /* the game always asks for its own reverb (AL_FX_CUSTOM); the SDK's preset rooms are not used */
    if (c->fxType != AL_FX_CUSTOM || !param) param = nullParams;

    j = 0;
    r->section_count = (u8)param[j++];
    r->length = param[j++];
    r->delay = (ALDelay *)alHeapAlloc(hp, r->section_count, sizeof(ALDelay));
    r->base = (s16 *)alHeapAlloc(hp, r->length, sizeof(s16));
    r->input = r->base;
    for (k = 0; k < r->length; k++) r->base[k] = 0;

    for (i = 0; i < r->section_count; i++) {
        d = &r->delay[i];
        d->input = param[j++];
        d->output = param[j++];
        d->fbcoef = (s16)param[j++];
        d->ffcoef = (s16)param[j++];
        d->gain = (s16)param[j++];
        if (param[j]) {
            d->rsinc = ((((f32)param[j++]) / 1000) * RANGE) / c->outputRate;
            d->rsgain = (((f32)param[j++]) / CONVERT) * (f32)(s32)(d->output - d->input);
            d->rsval = 1.0f;
            d->rsdelta = 0;
            d->rs = (ALResampler *)alHeapAlloc(hp, 1, sizeof(ALResampler));
            d->rs->state = (RESAMPLE_STATE *)alHeapAlloc(hp, 1, sizeof(RESAMPLE_STATE));
            d->rs->delta = 0.0f;
            d->rs->first = 1;
        } else {
            d->rs = 0;
            j += 2;
        }
        if (param[j]) {
            d->lp = (ALLowPass *)alHeapAlloc(hp, 1, sizeof(ALLowPass));
            d->lp->fstate = (POLEF_STATE *)alHeapAlloc(hp, 1, sizeof(POLEF_STATE));
            d->lp->fc = (s16)param[j++];
            _init_lpfilter(d->lp);
        } else {
            d->lp = 0;
            j++;
        }
    }
}

s32 alFxParam(void *filter, s32 paramID, void *param) { /* 80085C5C */
    if (paramID == AL_FILTER_SET_SOURCE) ((ALFilter *)filter)->source = (ALFilter *)param;
    return 0;
}

s32 alFxParamHdl(void *filter, s32 paramID, void *param) { /* 80085A00 */
    ALFx *f = (ALFx *)filter;
    s32 p = (paramID - 2) % 8, s = (paramID - 2) / 8, val = *(s32 *)param;
    switch (p) {
        case 0: f->delay[s].input = (u32)val & 0xFFFFFFF8; break;
        case 1: f->delay[s].output = (u32)val & 0xFFFFFFF8; break;
        case 2: f->delay[s].fbcoef = (s16)val; break;
        case 3: f->delay[s].ffcoef = (s16)val; break;
        case 4: f->delay[s].gain = (s16)val; break;
        case 5: f->delay[s].rsinc = ((((f32)val) / 1000) * RANGE) / alGlobals->drvr.outputRate; break;
        case 6: f->delay[s].rsgain = (((f32)val) / CONVERT) * (f32)(s32)(f->delay[s].output - f->delay[s].input); break;
        case 7:
            if (f->delay[s].lp) {
                f->delay[s].lp->fc = (s16)val;
                _init_lpfilter(f->delay[s].lp);
            }
            break;
    }
    return 0;
}

static Acmd *_saveBuffer(ALFx *r, s16 *curr_ptr, s32 buff, s32 count, Acmd *p) { /* 800854C8 */
    Acmd *ptr = p;
    s32 after_end, before_end;
    s16 *updated_ptr, *delay_end = &r->base[r->length];
    if (curr_ptr < r->base) curr_ptr += r->length;
    updated_ptr = curr_ptr + count;
    if (updated_ptr > delay_end) {
        after_end = (s32)(updated_ptr - delay_end);
        before_end = (s32)(delay_end - curr_ptr);
        ptr = aSetBuffer(ptr, 0, 0, buff, before_end << 1);
        ptr = aSaveBuffer(ptr, curr_ptr);
        ptr = aSetBuffer(ptr, 0, 0, buff + (before_end << 1), after_end << 1);
        ptr = aSaveBuffer(ptr, r->base);
        ptr = aSetBuffer(ptr, 0, 0, 0, count << 1);
    } else {
        ptr = aSetBuffer(ptr, 0, 0, buff, count << 1);
        ptr = aSaveBuffer(ptr, curr_ptr);
    }
    return ptr;
}

static Acmd *_loadBuffer(ALFx *r, s16 *curr_ptr, s32 buff, s32 count, Acmd *p) { /* 80085650 */
    Acmd *ptr = p;
    s32 after_end, before_end;
    s16 *updated_ptr, *delay_end = &r->base[r->length];
    if (curr_ptr < r->base) curr_ptr += r->length;
    updated_ptr = curr_ptr + count;
    if (updated_ptr > delay_end) {
        after_end = (s32)(updated_ptr - delay_end);
        before_end = (s32)(delay_end - curr_ptr);
        ptr = aSetBuffer(ptr, 0, buff, 0, before_end << 1);
        ptr = aLoadBuffer(ptr, curr_ptr);
        ptr = aSetBuffer(ptr, 0, buff + (before_end << 1), 0, after_end << 1);
        ptr = aLoadBuffer(ptr, r->base);
        ptr = aSetBuffer(ptr, 0, 0, 0, count << 1);
    } else {
        ptr = aSetBuffer(ptr, 0, buff, 0, count << 1);
        ptr = aLoadBuffer(ptr, curr_ptr);
    }
    return ptr;
}

static f32 _doModFunc(ALDelay *d, s32 count) { /* 80085368 */
    f32 val;
    d->rsval += d->rsinc * count;
    d->rsval = (d->rsval > RANGE) ? d->rsval - (RANGE * 2) : d->rsval;
    val = d->rsval;
    val = (val < 0) ? -val : val;
    val -= RANGE / 2;
    return d->rsgain * val;
}

static Acmd *_filterBuffer(ALLowPass *lp, s32 buff, s32 count, Acmd *p) { /* 80085410 */
    Acmd *ptr = p;
    ptr = aSetBuffer(ptr, 0, buff, buff, count << 1);
    ptr = aLoadADPCM(ptr, 32, lp->fccoef);
    ptr = aPoleFilter(ptr, lp->first, lp->fgain, lp->fstate);
    lp->first = 0;
    return ptr;
}

static Acmd *_loadOutputBuffer(ALFx *r, ALDelay *d, s32 buff, s32 incount, Acmd *p) { /* 800857DC */
    Acmd *ptr = p;
    s32 ratio, count, rbuff = AL_TEMP_2, ramalign = 0, length;
    s16 *out_ptr;
    f32 fincount, fratio, delta;

    if (d->rs) {
        length = d->output - d->input;
        delta = _doModFunc(d, incount);
        delta /= length;
        delta = (f32)(s32)(delta * UNITY_PITCH);
        delta = delta / UNITY_PITCH;
        fratio = 1.0f - delta;
        fincount = d->rs->delta + (fratio * (f32)incount);
        count = (s32)fincount;
        d->rs->delta = fincount - (f32)count;
        out_ptr = &r->input[-((s32)d->output - d->rsdelta)];
        ramalign = (s32)(((uintptr_t)out_ptr & 0x7) >> 1);
        ptr = _loadBuffer(r, out_ptr - ramalign, rbuff, count + ramalign, ptr);
        ratio = (s32)(fratio * UNITY_PITCH);
        ptr = aSetBuffer(ptr, 0, rbuff + (ramalign << 1), buff, incount << 1);
        ptr = aResample(ptr, d->rs->first, ratio, d->rs->state);
        d->rs->first = 0;
        d->rsdelta += count - incount;
    } else {
        out_ptr = &r->input[-(s32)d->output];
        ptr = _loadBuffer(r, out_ptr, buff, incount, ptr);
    }
    return ptr;
}

Acmd *alFxPull(void *filter, s16 *outp, s32 outCount, s32 sampleOffset, Acmd *p) { /* 80085C74 */
    Acmd *ptr = p;
    ALFx *r = (ALFx *)filter;
    ALFilter *source = r->filter.source;
    s16 i, buff1, buff2, input, output, tmp;
    s16 *in_ptr, *out_ptr, *prev_out_ptr = 0;
    ALDelay *d;

    ptr = (*PC_FN(source->handler))(source, outp, outCount, sampleOffset, p);

    input = AL_AUX_L_OUT;
    output = AL_AUX_R_OUT;
    buff1 = AL_TEMP_0;
    buff2 = AL_TEMP_1;

    ptr = aSetBuffer(ptr, 0, 0, 0, outCount << 1);
    ptr = aMix(ptr, 0, 0xDA83, AL_AUX_L_OUT, input); /* .707L = L - .293L */
    ptr = aMix(ptr, 0, 0x5A82, AL_AUX_R_OUT, input); /* + .707R */
    ptr = _saveBuffer(r, r->input, input, outCount, ptr);
    ptr = aClearBuffer(ptr, output, outCount << 1);

    for (i = 0; i < r->section_count; i++) {
        d = &r->delay[i];
        in_ptr = &r->input[-(s32)d->input];
        out_ptr = &r->input[-(s32)d->output];
        if (in_ptr == prev_out_ptr) {
            tmp = buff1;
            buff1 = buff2;
            buff2 = tmp;
        } else {
            ptr = _loadBuffer(r, in_ptr, buff1, outCount, ptr);
        }
        ptr = _loadOutputBuffer(r, d, buff2, outCount, ptr);
        if (d->ffcoef) {
            ptr = aMix(ptr, 0, (u16)d->ffcoef, buff1, buff2);
            if (!d->rs && !d->lp) ptr = _saveBuffer(r, out_ptr, buff2, outCount, ptr);
        }
        if (d->fbcoef) {
            ptr = aMix(ptr, 0, (u16)d->fbcoef, buff2, buff1);
            ptr = _saveBuffer(r, in_ptr, buff1, outCount, ptr);
        }
        if (d->lp) ptr = _filterBuffer(d->lp, buff2, outCount, ptr);
        if (!d->rs) ptr = _saveBuffer(r, out_ptr, buff2, outCount, ptr);
        if (d->gain) ptr = aMix(ptr, 0, (u16)d->gain, buff2, output);
        prev_out_ptr = &r->input[d->output];
    }

    r->input += outCount;
    if (r->input > &r->base[r->length]) r->input -= r->length;

    ptr = aDMEMMove(ptr, output, AL_AUX_L_OUT, outCount << 1);
    return ptr;
}
