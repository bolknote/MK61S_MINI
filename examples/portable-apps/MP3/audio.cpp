#include "audio.hpp"
#include <cstring>

namespace mp3 {
namespace {
uint32_t stereo(int left, int right) {
    return (uint16_t)left | (uint32_t)(uint16_t)right << 16;
}

// Q14 windowed sinc. The only downward ratio is 48 -> 44.1 kHz.
// For each phase p: x = tap - 7 - p/64, w = .42 + .5 cos(pi x/8)
// + .08 cos(pi x/4). Normalize w sin(.91 pi x)/(pi x) to unit DC.
// Phases 33..64 use the reversed window. Each row's absolute sum is
// below 32768, so even full-scale samples fit a signed 32-bit accumulator.
constexpr int16_t taps[33][16] = {
    {10, -57, 177, -401, 723, -1081, 1366, 14910, 1366, -1081, 723, -401, 177, -57, 10, 0},
    {10, -56, 173, -387, 686, -992, 1134, 14905, 1602, -1170, 760, -414, 181, -58, 10, 0},
    {10, -55, 169, -373, 648, -903, 909, 14888, 1844, -1258, 796, -427, 185, -59, 10, 0},
    {9, -54, 164, -358, 610, -814, 689, 14863, 2091, -1346, 830, -439, 188, -59, 10, 0},
    {9, -53, 159, -343, 571, -726, 475, 14829, 2342, -1433, 864, -451, 191, -60, 10, 0},
    {9, -52, 154, -327, 532, -638, 267, 14781, 2599, -1519, 897, -462, 193, -60, 10, 0},
    {9, -50, 149, -311, 493, -551, 65, 14723, 2859, -1605, 929, -472, 196, -60, 10, 0},
    {8, -49, 143, -295, 454, -465, -130, 14658, 3123, -1688, 959, -481, 197, -60, 10, 0},
    {8, -48, 138, -279, 414, -379, -319, 14580, 3391, -1770, 988, -489, 199, -60, 10, 0},
    {8, -46, 132, -263, 375, -295, -501, 14494, 3663, -1851, 1015, -497, 200, -60, 10, 0},
    {7, -44, 126, -246, 336, -213, -676, 14397, 3938, -1929, 1041, -504, 200, -59, 10, 0},
    {7, -43, 120, -229, 296, -131, -845, 14291, 4215, -2006, 1066, -509, 201, -59, 10, 0},
    {7, -41, 114, -212, 258, -52, -1006, 14175, 4496, -2080, 1088, -514, 200, -58, 9, 0},
    {7, -39, 108, -195, 219, 26, -1161, 14050, 4778, -2151, 1109, -518, 199, -57, 9, 0},
    {6, -38, 102, -179, 181, 102, -1308, 13917, 5063, -2220, 1128, -521, 198, -56, 9, 0},
    {6, -36, 96, -162, 144, 177, -1448, 13770, 5350, -2285, 1144, -522, 196, -54, 8, 0},
    {6, -34, 89, -145, 107, 249, -1582, 13619, 5637, -2347, 1159, -523, 194, -53, 8, 0},
    {5, -32, 83, -129, 70, 319, -1708, 13459, 5926, -2406, 1172, -522, 191, -51, 7, 0},
    {5, -30, 77, -112, 35, 386, -1826, 13287, 6216, -2462, 1182, -520, 188, -49, 7, 0},
    {5, -29, 71, -96, 0, 452, -1938, 13110, 6506, -2513, 1190, -517, 184, -47, 6, 0},
    {4, -27, 65, -80, -34, 514, -2042, 12924, 6797, -2560, 1196, -513, 180, -45, 5, 0},
    {4, -25, 59, -64, -68, 575, -2139, 12729, 7087, -2603, 1199, -508, 175, -42, 5, 0},
    {4, -23, 53, -49, -100, 633, -2229, 12528, 7376, -2642, 1200, -501, 169, -39, 4, 0},
    {3, -22, 47, -34, -131, 688, -2312, 12322, 7665, -2676, 1198, -493, 163, -37, 3, 0},
    {3, -20, 41, -19, -162, 740, -2387, 12106, 7952, -2706, 1194, -484, 157, -33, 2, 0},
    {3, -18, 35, -5, -191, 790, -2456, 11884, 8238, -2730, 1186, -473, 150, -30, 1, 0},
    {3, -17, 29, 10, -219, 837, -2517, 11654, 8522, -2749, 1177, -461, 142, -27, 0, 0},
    {2, -15, 24, 23, -246, 881, -2572, 11420, 8803, -2763, 1164, -448, 134, -23, -1, 1},
    {2, -13, 18, 36, -272, 922, -2620, 11181, 9082, -2771, 1148, -434, 125, -19, -2, 1},
    {2, -12, 13, 49, -296, 961, -2661, 10932, 9358, -2773, 1130, -418, 116, -15, -3, 1},
    {2, -10, 8, 62, -320, 996, -2696, 10682, 9631, -2770, 1109, -401, 106, -11, -5, 1},
    {1, -9, 3, 73, -342, 1029, -2724, 10427, 9900, -2761, 1085, -383, 96, -6, -6, 1},
    {1, -7, -2, 85, -363, 1058, -2745, 10165, 10165, -2745, 1058, -363, 85, -2, -7, 1},
};

int pcm16(int sample) {
    const int v = (sample + 8192) >> 14;
    return v < -32768 ? -32768 : v > 32767 ? 32767 : v;
}
}

void Decoder::reset(File source, uint32_t begin, uint32_t stop) {
    mad_stream_init(&stream);
    mad_frame_init(&frame);
    mad_synth_init(&synth);
    stream.main_data = &reservoir;
    frame.overlap = &overlap;
    std::memset(overlap, 0, sizeof(overlap));
    file = source;
    next = begin;
    end = stop;
    length = pcm_at = 0;
    synth.pcm.length = 0;
    padded = eof = failed = false;
}

bool Decoder::refill() {
    unsigned keep = 0;
    if (stream.next_frame) {
        keep = (unsigned)(stream.bufend - stream.next_frame);
        if (keep >= 4096) { failed = true; return false; }
        std::memmove(input, stream.next_frame, keep);
    }
    const unsigned room = 4096 - keep;
    const unsigned count = end - next < room ? end - next : room;
    if (count && !file.read(file.context, next, input + keep, count)) { failed = true; return false; }
    next += count;
    length = keep + count;
    if (next == end) {
        if (!length) return false;
        std::memset(input + length, 0, MAD_BUFFER_GUARD);
        length += MAD_BUFFER_GUARD;
        padded = true;
    }
    mad_stream_buffer(&stream, input, length);
    stream.error = MAD_ERROR_NONE;
    return true;
}

bool Decoder::step(bool full) {
    if (pcm_at < synth.pcm.length) return true;
    if (eof) return false;
    pcm_at = synth.pcm.length = 0;
    if (!length || stream.error == MAD_ERROR_BUFLEN) {
        if (padded || !refill()) { eof = true; return false; }
    }
    if (mad_frame_decode(&frame, &stream) < 0) {
        if (stream.error != MAD_ERROR_BUFLEN && !MAD_RECOVERABLE(stream.error)) eof = failed = true;
        return false;
    }

    if (!full && !(frame.header.flags & MAD_FLAG_LSF_EXT)) {
        // synth_half takes every other PCM sample. Subbands 16–31 would fold
        // into the audible band, so remove them before the synthesis bank.
        for (unsigned ch = 0; ch < MAD_NCHANNELS(&frame.header); ++ch)
            for (auto& slot : frame.sbsample[ch])
                std::memset(slot + 16, 0, 16 * sizeof(*slot));
        frame.options |= MAD_OPTION_HALFSAMPLERATE;
    }
    mad_synth_frame(&synth, &frame);
    return synth.pcm.length != 0;
}

uint32_t Decoder::source_sample() const {
    const int16_t left = synth.pcm.samples[0][pcm_at];
    const int16_t right = synth.pcm.channels == 1 ? left : synth.pcm.samples[1][pcm_at];
    return stereo(left, right);
}

void Resampler::reset() {
    rate = phase = previous = head = 0;
    have_previous = false;
    std::memset(history, 0, sizeof(history));
}

bool Resampler::output(uint32_t, uint32_t& frame, unsigned target) {
    if (!have_previous || phase >= target) return false;
    // A 44.1 kHz source in full-rate mode needs no interpolation.
    if (rate == target) frame = previous;
    else {
        const unsigned p = (phase * 64 + target / 2) / target;
        const int16_t* coeff = taps[p <= 32 ? p : 64 - p];
        const uint32_t* samples = history + head;
        int left = 0, right = 0;
        for (unsigned i = 0; i < 16; ++i) {
            const uint32_t s = samples[p <= 32 ? i : 15 - i];
            left += (int16_t)s * coeff[i];
            right += (int16_t)(s >> 16) * coeff[i];
        }
        frame = stereo(pcm16(left), pcm16(right));
    }
    phase += rate;
    return true;
}

void Resampler::advance(uint32_t current, unsigned source_rate, unsigned target) {
    if (have_previous && rate == source_rate) phase -= target;
    else phase = 0;
    rate = source_rate;
    if (source_rate != target) {
        history[head] = history[head + 16] = current;
        head = (head + 1) & 15;
    }
    previous = current;
    have_previous = true;
}

uint32_t Loudness::process(uint32_t sample, bool speakers, unsigned rate) {
    int left = (int16_t)sample, right = (int16_t)(sample >> 16);
    if (speakers) {
        // One-pole high pass around 180 Hz, with the low-pass state in Q5.
        const int coefficient = rate == full_rate ? 415 : 725;
        const auto high_pass = [coefficient](int value, int& state) {
            value *= 32;
            state += ((value - state) * coefficient) >> 14;
            return (value - state) / 32;
        };
        left = high_pass(left, low[0]);
        right = high_pass(right, low[1]);
    }
    const unsigned left_peak = left < 0 ? -left : left;
    const unsigned right_peak = right < 0 ? -right : right;
    const unsigned peak = left_peak > right_peak ? left_peak : right_peak;
    // Allow up to +6 dB. A shared envelope preserves the stereo balance.
    // A louder sample can reduce gain immediately; recovery takes hundreds of ms.
    const unsigned decay = rate == full_rate ? 14 : 13;
    envelope -= (envelope + (1u << decay) - 1) >> decay;
    if (peak > envelope) envelope = peak;
    constexpr unsigned unity = 256;
    const unsigned limit = (speakers ? 27000 : 32767) * unity;
    if (!step || peak * gain > limit)
        gain = envelope < limit / (2 * unity) ? 2 * unity : limit / envelope;
    step = (step + 1) & 31;
    return stereo(left * (int)gain / (int)unity, right * (int)gain / (int)unity);
}

// RP2040 needs only aligned atomic loads/stores on this SPSC queue. The IRQ
// is the sole reader and must finish before read/write indices are reset.
void StereoQueue::reset() {
    __atomic_store_n(&underruns, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&rendered, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&separated, 0, __ATOMIC_RELAXED);
    clear_pending();
}
void StereoQueue::clear_pending() {
    __atomic_store_n(&write, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&read, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&finished, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&state, MUTED, __ATOMIC_RELAXED);
    __atomic_store_n(&level, 0, __ATOMIC_RELAXED);
}
unsigned StereoQueue::queued() const {
    return __atomic_load_n(&write, __ATOMIC_RELAXED) - __atomic_load_n(&read, __ATOMIC_ACQUIRE);
}
bool StereoQueue::ready() const {
    return __atomic_load_n(&state, __ATOMIC_ACQUIRE) != DISCARD;
}
void StereoQueue::play() {
    __atomic_store_n(&state, PLAYING, __ATOMIC_RELEASE);
}
void StereoQueue::mute() {
    if (ready()) __atomic_store_n(&state, MUTED, __ATOMIC_RELEASE);
}
void StereoQueue::discard() {
    // Let the consumer drop old audio before the producer reuses its slots.
    __atomic_store_n(&state, DISCARD, __ATOMIC_RELEASE);
    __atomic_store_n(&finished, 0, __ATOMIC_RELAXED);
}
void StereoQueue::finish() {
    __atomic_store_n(&finished, 1, __ATOMIC_RELEASE);
}
bool StereoQueue::push(uint32_t sample) {
    const unsigned at = __atomic_load_n(&write, __ATOMIC_RELAXED);
    if (at - __atomic_load_n(&read, __ATOMIC_ACQUIRE) >= capacity) return false;
    samples[at & (capacity - 1)] = sample;
    __atomic_store_n(&write, at + 1, __ATOMIC_RELEASE);
    return true;
}
void StereoQueue::volume(unsigned percent) {
    __atomic_store_n(&gain, percent * 256 / 100, __ATOMIC_RELAXED);
}
uint32_t StereoQueue::consume(void* context) {
    auto& queue = *(StereoQueue*)context;
    const unsigned mode = __atomic_load_n(&queue.state, __ATOMIC_ACQUIRE);
    if (mode == DISCARD) {
        const unsigned written = __atomic_load_n(&queue.write, __ATOMIC_RELAXED);
        __atomic_store_n(&queue.read, written, __ATOMIC_RELEASE);
        __atomic_store_n(&queue.state, MUTED, __ATOMIC_RELEASE);
    }
    if (mode != PLAYING) return 0;

    const unsigned at = __atomic_load_n(&queue.read, __ATOMIC_RELAXED);
    if (at == __atomic_load_n(&queue.write, __ATOMIC_ACQUIRE)) {
        if (!__atomic_load_n(&queue.finished, __ATOMIC_ACQUIRE)) {
            // No read-modify-write helper: the IRQ is the only writer.
            const unsigned lost = __atomic_load_n(&queue.underruns, __ATOMIC_RELAXED);
            __atomic_store_n(&queue.underruns, lost + 1, __ATOMIC_RELAXED);
        }
        return 0;
    }
    const uint32_t sample = queue.samples[at & (capacity - 1)];
    __atomic_store_n(&queue.read, at + 1, __ATOMIC_RELEASE);
    const unsigned rendered = __atomic_load_n(&queue.rendered, __ATOMIC_RELAXED);
    __atomic_store_n(&queue.rendered, rendered + 1, __ATOMIC_RELAXED);
    const int volume = (int)__atomic_load_n(&queue.gain, __ATOMIC_RELAXED);
    const int left = (int16_t)sample * volume >> 8;
    const int right = (int16_t)(sample >> 16) * volume >> 8;
    if (left != right) {
        const unsigned separated = __atomic_load_n(&queue.separated, __ATOMIC_RELAXED);
        __atomic_store_n(&queue.separated, separated + 1, __ATOMIC_RELAXED);
    }
    const auto output = stereo(left, right);
    if (!(rendered & 31)) __atomic_store_n(&queue.level, output, __ATOMIC_RELAXED);
    return output;
}
}
