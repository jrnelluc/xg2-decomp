/* PC port: the N64 SDK audio library (libaudio 2.0) as the game uses it, rebuilt as functional C from the
 * ROM's own code (port/src/audio_*.c). Layouts are the 32-bit N64 ones: the game allocates these objects
 * itself and reads some fields, so every struct keeps its N64 size and offsets.
 * The "RSP" side (the audio microcode the command lists are written for) is port/src/audio_rsp.c. */
#ifndef XG2_AUDIO_AL_H
#define XG2_AUDIO_AL_H

#include <stdint.h>
#include "p32.h" /* pointers in these structures are 4 bytes (they live in the game's memory) */

typedef int8_t s8;
typedef uint8_t u8;
typedef int16_t s16;
typedef uint16_t u16;
typedef int32_t s32;
typedef uint32_t u32;
typedef float f32;
typedef double f64;
typedef s32 ALMicroTime;
typedef u8 ALPan;

#define AL_FX_BUFFER_SIZE 8192
#define AL_FRAME_INIT -1
#define AL_USEC_PER_FRAME 16000
#define AL_MAX_PRIORITY 127
#define AL_GAIN_CHANGE_TIME 1000
#define AL_DEFAULT_PRIORITY 5
#define AL_DEFAULT_VOICE 0
#define AL_MAX_CHANNELS 4
#define AL_STOPPED 0
#define AL_PLAYING 1
#define AL_STOPPING 2
#define AL_ADPCM_WAVE 0
#define AL_RAW16_WAVE 1
#define AL_PAN_CENTER 64
#define AL_VOL_FULL 0x7FFF
#define AL_KEY_MIN 0
#define AL_KEY_MAX 127
#define AL_CACHE_ALIGN 15
#define AL_PHASE_ATTACK 0
#define AL_PHASE_NOTEON 0
#define AL_PHASE_DECAY 1
#define AL_PHASE_SUSTAIN 2
#define AL_PHASE_RELEASE 3
#define AL_PHASE_SUSTREL 4
#define UNITY_PITCH 0x8000
#define MAX_RATIO 1.99996f
#define AL_FX_NONE 0
#define AL_FX_SMALLROOM 1
#define AL_FX_BIGROOM 2
#define AL_FX_CHORUS 3
#define AL_FX_FLANGE 4
#define AL_FX_ECHO 5
#define AL_FX_CUSTOM 6

/* DMEM buffers of the audio task (byte offsets; the values this ROM's library uses) */
#define AL_DECODER_IN 0
#define AL_RESAMPLER_OUT 0
#define AL_TEMP_0 0
#define AL_DECODER_OUT 0x140
#define AL_TEMP_1 0x140
#define AL_TEMP_2 0x280
#define AL_MAIN_L_OUT 0x440
#define AL_MAIN_R_OUT 0x580
#define AL_AUX_L_OUT 0x6C0
#define AL_AUX_R_OUT 0x800
#define AL_MAX_RSP_SAMPLES 160
enum { AL_ADPCM, AL_RESAMPLE, AL_BUFFER, AL_SAVE, AL_ENVMIX, AL_FX, AL_AUXBUS, AL_MAINBUS }; /* filter types */
#define FIXED_SAMPLE 16
#define ADPCMFSIZE 16
#define ADPCMVSIZE 8

/* ---------------------------------------------------------------- audio command list (aspMain ABI) */
typedef struct { u32 w0, w1; } Acmd;
enum {
    A_SPNOOP = 0, A_ADPCM = 1, A_CLEARBUFF = 2, A_ENVMIXER = 3, A_LOADBUFF = 4, A_RESAMPLE = 5, A_SAVEBUFF = 6,
    A_SEGMENT = 7, A_SETBUFF = 8, A_SETVOL = 9, A_DMEMMOVE = 10, A_LOADADPCM = 11, A_MIXER = 12,
    A_INTERLEAVE = 13, A_POLEF = 14, A_SETLOOP = 15,
    A_LOADBUFF_SWAP = 0x80 /* PC only: load big-endian 16-bit samples (raw16 waves straight from the ROM) */
};
#define A_INIT 0x01
#define A_CONTINUE 0x00
#define A_LOOP 0x02
#define A_OUT 0x02
#define A_LEFT 0x02
#define A_RIGHT 0x00
#define A_VOL 0x04
#define A_RATE 0x00
#define A_AUX 0x08
#define A_NOAUX 0x00
#define A_MAIN 0x00
#define A_MIX 0x10

/* RDRAM addresses in RSP audio commands are 4-byte encoded host addresses (PORT_64BIT.md). Command builders receive
 * both 64-bit host pointers (f->state, book) and already-encoded 32-bit addresses returned by the game's s32 DMA
 * callback (possibly sign-extended via `dramLoc - dramAlign`). On AArch64 (__PAGEZERO is 4 GB), 64-bit host pointers
 * always have upper 32 bits != 0 and != 0xFFFFFFFF. */
static inline u32 xg2_p32_al_addr(uintptr_t v) {
#ifdef __aarch64__
    u32 hi = (u32)(v >> 32);
    if (hi == 0u || hi == 0xFFFFFFFFu) return (u32)v;
    return xg2_p32_encode((const void *)v);
#else
    return (u32)v;
#endif
}
#define AL_ADDR(p) xg2_p32_al_addr((uintptr_t)(p))

static inline Acmd* aCmd(Acmd* c, u32 w0, u32 w1) { c->w0 = w0; c->w1 = w1; return c + 1; }
#define aADPCMdec(c, f, s) aCmd(c, (A_ADPCM << 24) | (((f) & 0xFF) << 16), AL_ADDR(s))
#define aPoleFilter(c, f, g, s) aCmd(c, (A_POLEF << 24) | (((f) & 0xFF) << 16) | ((g) & 0xFFFF), AL_ADDR(s))
#define aClearBuffer(c, d, n) aCmd(c, (A_CLEARBUFF << 24) | ((d) & 0xFFFF), (n) & 0xFFFF)
#define aEnvMixer(c, f, s) aCmd(c, (A_ENVMIXER << 24) | (((f) & 0xFF) << 16), AL_ADDR(s))
#define aInterleave(c, l, r) aCmd(c, A_INTERLEAVE << 24, ((l) << 16) | ((r) & 0xFFFF))
#define aLoadBuffer(c, s) aCmd(c, A_LOADBUFF << 24, AL_ADDR(s))
#define aLoadBufferSwap(c, s) aCmd(c, (u32)A_LOADBUFF_SWAP << 24, AL_ADDR(s))
#define aMix(c, f, g, i, o) aCmd(c, (A_MIXER << 24) | (((f) & 0xFF) << 16) | ((g) & 0xFFFF), ((i) << 16) | ((o) & 0xFFFF))
#define aResample(c, f, p, s) aCmd(c, (A_RESAMPLE << 24) | (((f) & 0xFF) << 16) | ((p) & 0xFFFF), AL_ADDR(s))
#define aSaveBuffer(c, s) aCmd(c, A_SAVEBUFF << 24, AL_ADDR(s))
#define aSegment(c, s, b) aCmd(c, A_SEGMENT << 24, ((s) << 24) | ((b) & 0xFFFFFF))
#define aSetBuffer(c, f, i, o, n) aCmd(c, (A_SETBUFF << 24) | (((f) & 0xFF) << 16) | ((i) & 0xFFFF), ((o) << 16) | ((n) & 0xFFFF))
#define aSetVolume(c, f, v, t, r) aCmd(c, (A_SETVOL << 24) | (((f) & 0xFF) << 16) | ((v) & 0xFFFF), ((t) << 16) | ((r) & 0xFFFF))
#define aSetLoop(c, a) aCmd(c, A_SETLOOP << 24, AL_ADDR(a))
#define aDMEMMove(c, i, o, n) aCmd(c, (A_DMEMMOVE << 24) | ((i) & 0xFFFF), ((o) << 16) | ((n) & 0xFFFF))
#define aLoadADPCM(c, n, d) aCmd(c, (A_LOADADPCM << 24) | ((n) & 0xFFFFFF), AL_ADDR(d))

typedef s16 ADPCM_STATE[16];
typedef s16 POLEF_STATE[4];
typedef s16 RESAMPLE_STATE[16];
typedef s16 ENVMIX_STATE[40];

/* ---------------------------------------------------------------- basics */
typedef struct ALLink_s { struct ALLink_s *P32 next, *P32 prev; } ALLink;
typedef struct { u8 *P32 base, *P32 cur; s32 len, count; } ALHeap;

/* bank data (converted to PC byte order by alBnkfNew, port/src/assets.cpp) */
typedef struct { ALMicroTime attackTime, decayTime, releaseTime; u8 attackVolume, decayVolume; } ALEnvelope;
typedef struct { u8 velocityMin, velocityMax, keyMin, keyMax, keyBase; s8 detune; } ALKeyMap;
typedef struct { u32 start, end, count; ADPCM_STATE state; } ALADPCMloop;
typedef struct { u32 start, end, count; } ALRawLoop;
typedef struct { s32 order, npredictors; s16 book[1]; } ALADPCMBook;
typedef struct ALWaveTable_s {
    u8 *P32 base; /* PC port: a ROM address, for the game's DMA callback */
    s32 len;
    u8 type, flags;
    union {
        struct { ALADPCMloop *P32 loop; ALADPCMBook *P32 book; } adpcmWave;
        struct { ALRawLoop *P32 loop; } rawWave;
    } waveInfo;
} ALWaveTable;
typedef struct ALSound_s { ALEnvelope *P32 envelope; ALKeyMap *P32 keyMap; ALWaveTable *P32 wavetable; ALPan samplePan; u8 sampleVolume, flags; } ALSound;
typedef struct {
    u8 volume; ALPan pan; u8 priority, flags;
    u8 tremType, tremRate, tremDepth, tremDelay;
    u8 vibType, vibRate, vibDepth, vibDelay;
    s16 bendRange, soundCount;
    ALSound *P32 soundArray[1];
} ALInstrument;
typedef struct { s16 instCount; u8 flags, pad; s32 sampleRate; ALInstrument *P32 percussion; ALInstrument *P32 instArray[1]; } ALBank;

/* ---------------------------------------------------------------- events */
typedef struct { s32 ticks; u8 status, byte1, byte2; u32 duration; } ALMIDIEvent;
typedef struct { s32 ticks; u8 status, type, len, byte1, byte2, byte3; } ALTempoEvent;
typedef struct { s32 ticks; u8 status, type, len; } ALEndEvent;
typedef struct { struct ALVoice_s *P32 voice; } ALNoteEvent;
typedef struct { struct ALVoice_s *P32 voice; ALMicroTime delta; u8 vol; } ALVolumeEvent;
typedef struct { s16 vol; } ALSeqpVolEvent;
typedef struct { struct ALSeqMarker_s *P32 start, *P32 end; s32 count; } ALSeqpLoopEvent;
typedef struct { u8 chan, priority; } ALSeqpPriorityEvent;
typedef struct { void *P32 seq; } ALSeqpSeqEvent;
typedef struct { ALBank *P32 bank; } ALSeqpBankEvent;
typedef struct { struct ALVoiceState_s *P32 vs; void *P32 oscState; u8 chan; } ALOscEvent;
typedef struct {
    s16 type;
    union {
        ALMIDIEvent midi;
        ALTempoEvent tempo;
        ALEndEvent end;
        ALNoteEvent note;
        ALVolumeEvent vol;
        ALSeqpLoopEvent loop;
        ALSeqpVolEvent spvol;
        ALSeqpPriorityEvent sppriority;
        ALSeqpSeqEvent spseq;
        ALSeqpBankEvent spbank;
        ALOscEvent osc;
        struct { struct ALSoundState_s *P32 state; s32 data; } snd;
    } msg;
} ALEvent;
enum {
    AL_SEQ_REF_EVT, AL_SEQ_MIDI_EVT, AL_SEQP_MIDI_EVT, AL_TEMPO_EVT, AL_SEQ_END_EVT, AL_NOTE_END_EVT,
    AL_SEQP_ENV_EVT, AL_SEQP_META_EVT, AL_SEQP_PROG_EVT, AL_SEQP_API_EVT, AL_SEQP_VOL_EVT, AL_SEQP_LOOP_EVT,
    AL_SEQP_PRIORITY_EVT, AL_SEQP_SEQ_EVT, AL_SEQP_BANK_EVT, AL_SEQP_PLAY_EVT, AL_SEQP_STOP_EVT,
    AL_SEQP_STOPPING_EVT, AL_TRACK_END, AL_CSP_LOOPSTART, AL_CSP_LOOPEND, AL_CSP_NOTEOFF_EVT, AL_TREM_OSC_EVT,
    AL_VIB_OSC_EVT
};
typedef struct { ALLink node; ALMicroTime delta; ALEvent evt; } ALEventListItem;
typedef struct { ALLink freeList, allocList; s32 eventCount; } ALEventQueue;

/* ---------------------------------------------------------------- synthesizer */
typedef ALMicroTime (*P32 ALVoiceHandler)(void *);
typedef struct ALPlayer_s { struct ALPlayer_s *P32 next; void *P32 clientData; ALVoiceHandler handler; ALMicroTime callTime; s32 samplesLeft; } ALPlayer;
typedef struct ALVoice_s { ALLink node; struct PVoice_s *P32 pvoice; ALWaveTable *P32 table; void *P32 clientPrivate; s16 state, priority, fxBus, unityPitch; } ALVoice;
typedef struct { s16 priority; s16 fxBus; s16 unityPitch; } ALVoiceConfig;

typedef s32 (*P32 ALDMAproc)(s32 addr, s32 len, void *state);
typedef ALDMAproc (*P32 ALDMANew)(void *state);

typedef struct {
    s32 maxVVoices, maxPVoices, maxUpdates, maxFXbusses;
    ALDMANew dmaproc;
    ALHeap *P32 heap;
    s32 outputRate;
    u8 fxType; /* the game stores a byte here (src/funcs/8005C0BC.c) */
    s32 *P32 params;
} ALSynConfig;

typedef struct ALParam_s {
    struct ALParam_s *P32 next;
    s32 delta;
    s16 type;
    union { f32 f; s32 i; } data;
    union { f32 f; s32 i; } moredata;
    union { f32 f; s32 i; } stillmoredata;
    union { f32 f; s32 i; } yetstillmoredata;
} ALParam;
typedef struct { struct ALParam_s *P32 next; s32 delta; s16 type, unity; f32 pitch; s16 volume; ALPan pan; u8 fxMix; s32 samples; ALWaveTable *P32 wave; } ALStartParamAlt;
typedef struct { struct ALParam_s *P32 next; s32 delta; s16 type, unity; ALWaveTable *P32 wave; } ALStartParam;
typedef struct { struct ALParam_s *P32 next; s32 delta; s16 type; struct PVoice_s *P32 pvoice; } ALFreeParam;
enum { /* filter parameter IDs (alSynNew passes 1 / 2 for set / add source, alAudioFrame 6 for the output address) */
    AL_FILTER_FREE_VOICE, AL_FILTER_SET_SOURCE, AL_FILTER_ADD_SOURCE, AL_FILTER_ADD_UPDATE, AL_FILTER_RESET,
    AL_FILTER_SETUP, AL_FILTER_SET_DRAM, AL_FILTER_SET_PITCH, AL_FILTER_SET_UNITY_PITCH, AL_FILTER_START,
    AL_FILTER_SET_STATE, AL_FILTER_SET_VOLUME, AL_FILTER_SET_PAN, AL_FILTER_START_VOICE_ALT,
    AL_FILTER_START_VOICE, AL_FILTER_STOP_VOICE, AL_FILTER_SET_FXAMT
};

typedef Acmd *(*P32 ALCmdHandler)(void *, s16 *, s32, s32, Acmd *);
typedef s32 (*P32 ALSetParam)(void *, s32, void *);
typedef struct ALFilter_s { struct ALFilter_s *P32 source; ALCmdHandler handler; ALSetParam setParam; s16 inp, outp; s32 type; } ALFilter;

typedef struct {
    ALFilter filter;
    ADPCM_STATE *P32 state, *P32 lstate;
    ALRawLoop loop;
    ALWaveTable *P32 table;
    s32 bookSize;
    ALDMAproc dma;
    void *P32 dmaState;
    s32 sample, lastsam, first, memin;
} ALLoadFilter;
typedef struct {
    ALFilter filter;
    RESAMPLE_STATE *P32 state;
    f32 ratio;
    s32 upitch;
    f32 delta;
    s32 first;
    ALParam *P32 ctrlList, *P32 ctrlTail;
    s32 motion;
} ALResampler;
typedef struct {
    ALFilter filter;
    ENVMIX_STATE *P32 state;
    s16 pan, volume, cvolL, cvolR, dryamt, wetamt;
    u16 lratl; s16 lratm, ltgt;
    u16 rratl; s16 rratm, rtgt;
    s32 delta, segEnd, first;
    ALParam *P32 ctrlList, *P32 ctrlTail;
    ALFilter *P32 *P32 sources;
    s32 motion;
} ALEnvMixer;
typedef struct { ALFilter filter; s32 sourceCount, maxSources; ALFilter *P32 *P32 sources; } ALMainBus;
typedef struct { ALFilter filter; s32 sourceCount, maxSources; ALFilter *P32 *P32 sources; u8 pad[0x4C - 0x20]; } ALAuxBus;
typedef struct { ALFilter filter; s32 dramout, first; } ALSave;

typedef struct { s16 fc, fgain; s16 fccoef[16]; POLEF_STATE *P32 fstate; s32 first; } ALLowPass;
typedef struct {
    u32 input, output;
    s16 ffcoef, fbcoef, gain;
    f32 rsinc;
    f32 rsval;
    s32 rsdelta;
    f32 rsgain;
    ALLowPass *P32 lp;
    ALResampler *P32 rs;
} ALDelay;
typedef s32 (*P32 ALSetFXParam)(void *, s32, void *);
typedef struct {
    ALFilter filter;
    s16 *P32 base, *P32 input;
    u32 length;
    ALDelay *P32 delay;
    u8 section_count;
    ALSetFXParam paramHdl;
} ALFx;

typedef struct PVoice_s {
    ALLink node;
    struct ALVoice_s *P32 vvoice;
    ALFilter *P32 channelKnob;
    ALLoadFilter decoder;
    ALResampler resampler;
    ALEnvMixer envmixer;
    s32 offset;
} PVoice;

typedef struct {
    ALPlayer *P32 head;
    ALLink pFreeList, pAllocList, pLameList;
    s32 paramSamples, curSamples;
    ALDMANew dma;
    ALHeap *P32 heap;
    ALParam *P32 paramList;
    ALMainBus *P32 mainBus;
    ALAuxBus *P32 auxBus;
    ALFilter *P32 outputFilter;
    s32 numPVoices, maxAuxBusses, outputRate, maxOutSamples;
} ALSynth;
typedef struct { ALSynth drvr; } ALGlobals;

/* ---------------------------------------------------------------- compact sequences and their player */
typedef struct { s32 trackOffset[16]; s32 division; } ALCMidiHdr;
typedef struct {
    ALCMidiHdr *P32 base;
    u32 validTracks;
    f32 qnpt;
    u32 lastTicks, lastDeltaTicks, deltaFlag;
    u8 *P32 curLoc[16], *P32 curBUPtr[16];
    u8 curBULen[16], lastStatus[16];
    u32 evtDeltaTicks[16];
} ALCSeq;
typedef struct ALSeqMarker_s {
    u8 *P32 curLoc[16], *P32 curBUPtr[16];
    u8 curBULen[16], lastStatus[16];
    u32 evtDeltaTicks[16];
    u32 lastTicks;
} ALCSeqMarker;

typedef ALMicroTime (*P32 ALOscInit)(void *P32 *oscState, f32 *initVal, u8 oscType, u8 oscRate, u8 oscDepth, u8 oscDelay);
typedef ALMicroTime (*P32 ALOscUpdate)(void *oscState, f32 *updateVal);
typedef void (*P32 ALOscStop)(void *oscState);
typedef struct {
    s32 maxVoices, maxEvents;
    u8 maxChannels, debugFlags;
    ALHeap *P32 heap;
    ALOscInit initOsc;
    ALOscUpdate updateOsc;
    ALOscStop stopOsc;
} ALSeqpConfig;

typedef struct {
    ALInstrument *P32 instrument;
    s16 bendRange;
    u8 fxId;
    ALPan pan;
    u8 priority, vol, fxmix, sustain;
    f32 pitchBend;
} ALChanState;
typedef struct ALVoiceState_s {
    struct ALVoiceState_s *P32 next;
    ALVoice voice;
    ALSound *P32 sound;
    ALMicroTime envEndTime;
    f32 pitch, vibrato;
    u8 envGain, channel, key, velocity, envPhase, phase, tremelo, flags;
} ALVoiceState;
typedef struct {
    ALPlayer node;
    ALSynth *P32 drvr;
    ALCSeq *P32 target;
    ALMicroTime curTime;
    ALBank *P32 bank;
    s32 uspt, nextDelta, state;
    u16 chanMask;
    s16 vol;
    u8 maxChannels, debugFlags;
    ALEvent nextEvent;
    ALEventQueue evtq;
    ALMicroTime frameTime;
    ALChanState *P32 chanState;
    ALVoiceState *P32 vAllocHead, *P32 vAllocTail, *P32 vFreeList;
    ALOscInit initOsc;
    ALOscUpdate updateOsc;
    ALOscStop stopOsc;
} ALCSPlayer;

/* ---------------------------------------------------------------- sound player */
typedef struct { s32 maxSounds, maxEvents; ALHeap *P32 heap; } ALSndpConfig;
typedef struct ALSoundState_s {
    ALVoice voice;
    ALSound *P32 sound;
    s16 priority;
    f32 pitch;
    s32 state;
    s16 vol;
    ALPan pan;
    u8 fxMix;
} ALSoundState;
typedef struct {
    ALPlayer node;
    ALEventQueue evtq;
    ALEvent nextEvent;
    ALSynth *P32 drvr;
    s32 target;
    void *P32 sndState;
    s32 maxSounds;
    ALMicroTime frameTime, nextDelta, curTime;
} ALSndPlayer;

/* shared entry points */
extern ALGlobals *P32 alGlobals;
void alLink(ALLink *element, ALLink *after);
void alUnlink(ALLink *element);
void *alHeapDBAlloc(u8 *file, s32 line, ALHeap *hp, s32 num, s32 size);
#define alHeapAlloc(hp, num, size) alHeapDBAlloc(0, 0, (hp), (num), (size))
void alCopy(void *src, void *dest, s32 len);
void alEvtqNew(ALEventQueue *evtq, ALEventListItem *items, s32 itemCount);
ALMicroTime alEvtqNextEvent(ALEventQueue *evtq, ALEvent *evt);
void alEvtqPostEvent(ALEventQueue *evtq, ALEvent *evt, ALMicroTime delta);
void alEvtqFlush(ALEventQueue *evtq);
void alEvtqFlushType(ALEventQueue *evtq, s16 type);
f32 alCents2Ratio(s32 cents);

void alSynNew(ALSynth *drvr, ALSynConfig *c);
Acmd *alAudioFrame(Acmd *cmdList, s32 *cmdLen, s16 *outBuf, s32 outLen);
void alSynAddPlayer(ALSynth *drvr, ALPlayer *client);
s32 alSynAllocVoice(ALSynth *drvr, ALVoice *voice, ALVoiceConfig *vc);
void alSynFreeVoice(ALSynth *drvr, ALVoice *voice);
void alSynStartVoice(ALSynth *drvr, ALVoice *voice, ALWaveTable *table);
void alSynStartVoiceParams(ALSynth *s, ALVoice *v, ALWaveTable *w, f32 pitch, s16 vol, ALPan pan, u8 fxmix, ALMicroTime t);
void alSynStopVoice(ALSynth *drvr, ALVoice *voice);
void alSynSetVol(ALSynth *drvr, ALVoice *voice, s16 vol, ALMicroTime delta);
void alSynSetPitch(ALSynth *drvr, ALVoice *voice, f32 ratio);
void alSynSetPan(ALSynth *drvr, ALVoice *voice, ALPan pan);
void alSynSetFXMix(ALSynth *drvr, ALVoice *voice, u8 fxmix);
void alSynSetPriority(ALSynth *drvr, ALVoice *voice, s16 priority);
s16 alSynGetPriority(ALSynth *drvr, ALVoice *voice);
ALFx *alSynAllocFX(ALSynth *s, s16 bus, ALSynConfig *c, ALHeap *hp);

ALParam *__allocParam(void);
void __freeParam(ALParam *param);
void _freePVoice(ALSynth *drvr, PVoice *pvoice);
void _collectPVoices(ALSynth *drvr);
s32 _timeToSamples(ALSynth *drvr, s32 micros);
ALMicroTime _samplesToTime(ALSynth *synth, s32 samples);

/* filters (audio_alfilters.c) */
void alFilterNew(ALFilter *f, ALCmdHandler h, ALSetParam s, s32 type);
void alLoadNew(ALLoadFilter *f, ALDMANew dma, ALHeap *hp);
void alResampleNew(ALResampler *r, ALHeap *hp);
void alEnvmixerNew(ALEnvMixer *e, ALHeap *hp);
void alMainBusNew(ALMainBus *m, void *ptr, s32 len);
void alAuxBusNew(ALAuxBus *m, void *ptr, s32 len);
void alSaveNew(ALSave *f);
void alFxNew(ALFx *r, ALSynConfig *c, ALHeap *hp);
s32 alLoadParam(void *filter, s32 paramID, void *param);
s32 alResampleParam(void *filter, s32 paramID, void *param);
s32 alEnvmixerParam(void *filter, s32 paramID, void *param);
s32 alMainBusParam(void *filter, s32 paramID, void *param);
s32 alAuxBusParam(void *filter, s32 paramID, void *param);
s32 alSaveParam(void *filter, s32 paramID, void *param);
s32 alFxParam(void *filter, s32 paramID, void *param);
s32 alFxParamHdl(void *filter, s32 paramID, void *param);
Acmd *alSavePull(void *filter, s16 *outp, s32 outCount, s32 sampleOffset, Acmd *p);
Acmd *alMainBusPull(void *filter, s16 *outp, s32 outCount, s32 sampleOffset, Acmd *p);

/* audio_rsp.c: runs an audio task's command list (the aspMain microcode's job) */
void xg2_audio_run_task(const Acmd *list, s32 count);

#endif
