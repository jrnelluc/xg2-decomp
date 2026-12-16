// port/src/pcsfx.cpp: the PC version's sound effects in the N64 ones' place (Options > Audio > Experimental).
//
// The 1999 PC version has most of the game's sound effects as WAV files (WAVS/ in the player's own copy), and 126
// of the N64 game's 140 are the same recordings, there compressed about 4:1 (found by comparing the waveforms:
// tools/sfx_match.py, docs/ROADMAP.md). The gain is small: the user, 2026-12-11, could hardly hear it in a race,
// and asked for it as an experimental option all the same. Nothing of either game is in the port: the list
// (pcsfx_table.inc) holds names and numbers, the files are read from the player's copy when the option is on.
//
// How: each matched PC file is laid on its N64 sample's own timeline (so the bank's loop points still fit; where
// the PC file does not reach, the decoded N64 sample stays) and kept in memory as a raw 16-bit sample, with a wave
// table of its own beside the bank's. Turning the option on or off only changes which wave table each sound points
// at, so it takes effect at once for every sound started from then on; one that is playing keeps the wave table
// it started with (a looping one, such as an engine, until it is next started).
// The sample loader takes these samples straight from this memory (xg2_pcsfx_has, alRaw16Pull): the game's own
// sample cache has 95 buffers of 768 bytes, sized for compressed samples, and ran out with raw ones (the first
// test build crashed there in a race).
// Never in a replay test: the wave table pointers are game memory, so fingerprints would differ.
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "p32.h"
#include "pcmusic.h"
#include "pcsfx.h"

extern "C" const unsigned char* xg2_rom(unsigned* size);
extern "C" int xg2_test_mode(void);

namespace {
namespace fs = std::filesystem;

struct Match { int sound; const char* file; int lag, pcLen, n64Len, gain; };
const Match kMatches[] = {
#include "pcsfx_table.inc"
};
const int kSounds = 140;  // in the N64 game's sound-effect bank

// (in the program itself, so below 4 GB: the game's pointers and sample addresses are 32-bit)
uint8_t sSamples[6 * 1024 * 1024];
uint8_t sTables[kSounds][20];  // ALWaveTable: base, len, type, flags, loop (raw 16-bit)
size_t sUsed = 0;

std::mutex sLock;
uint8_t* sSound[kSounds];   // the bank's ALSound, once the game has loaded the bank
uint32_t sOwn[kSounds];     // its own wave table
bool sHas[kSounds];         // a PC sample is ready for it
int sBank = 0;              // how many sounds the bank has (0: not loaded yet)
int sLoaded = 0;            // 0 not tried, 1 done, -1 nothing usable
int sReady = 0;             // how many sounds have a PC sample
bool sWant = false, sOn = false;

uint32_t Get32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}
uint8_t* Ptr(const uint8_t* field) {
    const uint32_t v = Get32(field);
    return v ? (uint8_t*)xg2_p32_decode(v) : nullptr;
}

std::string Lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

// the PC version's WAVS folder: beside (above) the folder its music was found in
std::string WavsDir() {
    std::error_code ec;
    fs::path at = Xg2PcMusicDir();
    for (int up = 0; up < 5 && !at.empty(); up++, at = at.parent_path()) {
        if (!fs::is_directory(at, ec)) continue;
        for (auto& ent : fs::directory_iterator(at, ec)) {
            try {
                if (ent.is_directory(ec) && Lower(ent.path().filename().string()) == "wavs") return ent.path().string();
            } catch (const std::system_error&) {  // Windows: a name the code page cannot hold (not ours)
            }
        }
        if (at == at.parent_path()) break;
    }
    return "";
}

// a 16-bit mono PCM WAV file's samples
bool ReadWav(const std::string& path, std::vector<int16_t>& out) {
    std::ifstream f(path, std::ios::binary);
    std::vector<uint8_t> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (d.size() < 44 || std::memcmp(d.data(), "RIFF", 4) != 0 || std::memcmp(d.data() + 8, "WAVE", 4) != 0) return false;
    bool fmt = false;
    for (size_t at = 12; at + 8 <= d.size();) {
        const uint32_t size = Get32(d.data() + at + 4);
        const size_t body = at + 8;
        if (body + size > d.size() && std::memcmp(d.data() + at, "data", 4) != 0) return false;
        if (std::memcmp(d.data() + at, "fmt ", 4) == 0 && size >= 16) {
            uint16_t tag, ch, bits;
            std::memcpy(&tag, d.data() + body, 2);
            std::memcpy(&ch, d.data() + body + 2, 2);
            std::memcpy(&bits, d.data() + body + 14, 2);
            if (tag != 1 || ch != 1 || bits != 16) return false;
            fmt = true;
        } else if (std::memcmp(d.data() + at, "data", 4) == 0) {
            if (!fmt) return false;
            const size_t n = std::min<size_t>(size, d.size() - body) / 2;
            out.resize(n);
            for (size_t i = 0; i < n; i++) out[i] = (int16_t)(d[body + i * 2] | (d[body + i * 2 + 1] << 8));
            return true;
        }
        at = body + size + (size & 1);
    }
    return false;
}

int16_t Clamp16(int32_t v) { return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }

// the N64 sample of an ADPCM wave table, decoded as the game's own decoder does (port/src/audio_rsp.c: adpcm)
bool DecodeN64(const uint8_t* wt, std::vector<int16_t>& out) {
    unsigned romSize = 0;
    const unsigned char* rom = xg2_rom(&romSize);
    const uint32_t base = Get32(wt) & 0x0FFFFFFF;
    const int32_t len = (int32_t)Get32(wt + 4);
    const uint8_t* bookAt = Ptr(wt + 16);
    if (rom == nullptr || wt[8] != 0 || bookAt == nullptr || len < 9 || base + (uint32_t)len > romSize) return false;
    const int32_t order = (int32_t)Get32(bookAt), npred = (int32_t)Get32(bookAt + 4);
    if (order != 2 || npred < 1 || npred > 16) return false;
    std::vector<int16_t> book((size_t)npred * 16);
    std::memcpy(book.data(), bookAt + 8, book.size() * 2);
    int16_t last[16] = {};
    const int frames = len / 9;
    out.resize((size_t)frames * 16);
    for (int f = 0; f < frames; f++) {
        const uint8_t* in = rom + base + f * 9;
        const unsigned scale = in[0] >> 4, pred = in[0] & 15;
        const unsigned rshift = scale < 12 ? 12 - scale : 0;
        const int16_t* book1 = book.data() + (pred < (unsigned)npred ? pred : 0) * 16;
        const int16_t* book2 = book1 + 8;
        int16_t frame[16];
        for (int i = 0; i < 8; i++) {
            const uint8_t b = in[1 + i];
            frame[i * 2] = (int16_t)((int16_t)((b & 0xF0) << 8) >> rshift);
            frame[i * 2 + 1] = (int16_t)((int16_t)((b & 0x0F) << 12) >> rshift);
        }
        for (int half = 0; half < 2; half++) {
            const int16_t l1 = half ? last[6] : last[14], l2 = half ? last[7] : last[15];
            const int16_t* fr = frame + half * 8;
            int16_t now[8];
            for (int i = 0; i < 8; i++) {
                int32_t accu = (int32_t)fr[i] << 11;
                accu += book1[i] * l1 + book2[i] * l2;
                for (int k = 0; k < i; k++) accu += book2[k] * fr[i - 1 - k];
                now[i] = Clamp16(accu >> 11);
            }
            std::memcpy(last + half * 8, now, sizeof now);
        }
        std::memcpy(out.data() + (size_t)f * 16, last, sizeof last);
    }
    return true;
}

// read the player's files and make the samples (once; the lock is held)
void Load() {
    if (sLoaded != 0 || sBank == 0) return;
    sLoaded = -1;
    const std::string dir = WavsDir();
    if (dir.empty()) return;
    const uint8_t* const sEnd = sSamples + sizeof(sSamples) - 1;
    const uint8_t* const tBeg = &sTables[0][0];
    const uint8_t* const tEnd = &sTables[kSounds - 1][sizeof(sTables[0]) - 1];
    if (xg2_p32_decode(xg2_p32_encode(sSamples)) != sSamples || xg2_p32_decode(xg2_p32_encode(sEnd)) != sEnd ||
        xg2_p32_decode(xg2_p32_encode(tBeg)) != tBeg || xg2_p32_decode(xg2_p32_encode(tEnd)) != tEnd) {
        std::fprintf(stderr, "[xg2] PC sound effects: this program's memory is not in the 32-bit arena; left off\n");
        return;
    }
    std::map<std::string, std::string> files;  // (names as they are on disk: Linux tells case apart)
    std::error_code ec;
    for (auto& ent : fs::directory_iterator(dir, ec)) {
        try {
            files[Lower(ent.path().filename().string())] = ent.path().string();
        } catch (const std::system_error&) {  // Windows: a name the code page cannot hold (not one of the WAVs)
        }
    }
    std::vector<int16_t> pc, n64;
    for (const Match& m : kMatches) {
        if (m.sound < 0 || m.sound >= sBank || sSound[m.sound] == nullptr || sHas[m.sound]) continue;
        const uint8_t* wt = sOwn[m.sound] ? (const uint8_t*)xg2_p32_decode(sOwn[m.sound]) : nullptr;
        auto it = files.find(m.file);
        if (wt == nullptr || it == files.end() || !ReadWav(it->second, pc) || (int)pc.size() != m.pcLen) continue;
        if (!DecodeN64(wt, n64) || (int)n64.size() != m.n64Len) continue;  // (another ROM or PC release: not ours)
        const int from = std::max(0, -m.lag), to = std::min(m.n64Len, m.pcLen - m.lag);
        if (to - from < 256) continue;
        double mean = 0;
        for (int16_t v : pc) mean += v;
        mean /= (double)pc.size();
        for (int i = from; i < to; i++)
            n64[i] = Clamp16((int32_t)std::lround((pc[i + m.lag] - mean) * (m.gain / 1000.0)));
        const size_t at = (sUsed + 31) & ~(size_t)15;  // (room between two: the loader reads in eights)
        const size_t bytes = n64.size() * 2;
        if (at + bytes + 32 > sizeof sSamples) break;
        for (size_t i = 0; i < n64.size(); i++) {  // big-endian, as a raw sample in the ROM is
            sSamples[at + i * 2] = (uint8_t)((uint16_t)n64[i] >> 8);
            sSamples[at + i * 2 + 1] = (uint8_t)n64[i];
        }
        sUsed = at + bytes;
        uint8_t* t = sTables[m.sound];
        const uint32_t base = xg2_p32_encode(sSamples + at);
        const int32_t len = (int32_t)bytes;
        std::memset(t, 0, 20);
        std::memcpy(t, &base, 4);
        std::memcpy(t + 4, &len, 4);
        t[8] = 1;                       // AL_RAW16_WAVE
        t[9] = wt[9];                   // flags
        std::memcpy(t + 12, wt + 12, 4);  // the loop (a raw loop is the first three fields of an ADPCM one)
        sHas[m.sound] = true;
        sReady++;
        if (const char* dump = std::getenv("XG2_PCSFX_DUMP")) {  // developer check: against tools/sfx_match.py --cut
            char path[600];
            std::snprintf(path, sizeof path, "%s/%03d.raw", dump, m.sound);
            if (FILE* f = std::fopen(path, "wb")) {
                std::fwrite(sSamples + at, 1, bytes, f);
                std::fclose(f);
            }
        }
    }
    if (sReady) sLoaded = 1;
    std::fprintf(stderr, "[xg2] PC sound effects: %d of %d sounds ready from %s\n", sReady, sBank, dir.c_str());
}

void Apply() {  // (the lock is held)
    const bool on = sWant && sBank != 0 && xg2_test_mode() == 0;
    if (on) Load();
    if (on == sOn || sBank == 0) return;
    if (on && sLoaded != 1) return;
    int n = 0;
    for (int i = 0; i < sBank; i++) {
        if (!sHas[i]) continue;
        const uint32_t to = on ? xg2_p32_encode(sTables[i]) : sOwn[i];
        std::memcpy(sSound[i] + 8, &to, 4);  // ALSound.wavetable: read when a sound is started
        n++;
    }
    sOn = on;
    std::fprintf(stderr, "[xg2] PC sound effects: %s (%d sounds)\n", on ? "on" : "off", n);
}
}  // namespace

bool Xg2PcSfxAvailable() {
    static int have = -1;  // (looked for once: the menu asks every frame)
    static std::string forDir = "\x01";
    const std::string music = Xg2PcMusicDir();
    std::lock_guard<std::mutex> g(sLock);
    if (have < 0 || music != forDir) {
        forDir = music;
        have = WavsDir().empty() ? 0 : 1;
    }
    return have != 0;
}

void Xg2PcSfxSet(bool on) {
    std::lock_guard<std::mutex> g(sLock);
    sWant = on;
    Apply();
}

extern "C" {
// called when the game has loaded a sound bank (alBnkfNew, assets.cpp), its fields already in PC form
void xg2_pcsfx_bank(uint8_t* file) {
    uint8_t* bank = Ptr(file + 4);
    uint8_t* inst = bank ? Ptr(bank + 12) : nullptr;
    if (inst == nullptr) return;
    int16_t count;
    std::memcpy(&count, inst + 14, 2);
    if (count != kSounds) return;  // (the music's bank: not this one)
    std::lock_guard<std::mutex> g(sLock);
    if (sBank != 0) return;
    for (int i = 0; i < count; i++) {
        sSound[i] = Ptr(inst + 16 + i * 4);
        sOwn[i] = sSound[i] ? Get32(sSound[i] + 8) : 0;
    }
    sBank = count;
    Apply();
}

// is this sample address one of ours (in memory already: no cartridge read)?
int xg2_pcsfx_has(uint32_t addr) {
    const uint32_t lo = xg2_p32_encode(sSamples);
    return addr >= lo && addr - lo < sizeof sSamples;
}
}
