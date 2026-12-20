#include "Engine.h"

#include <algorithm>
#include <cmath>

namespace nong
{
namespace
{
const double kPi = 3.14159265358979323846;
const int kCtlEvery = 32;          // 每 32 個取樣點更新一次 LFO
const int kEnvSize = 2048;

// 固定的亂數：同樣的（編號、第幾個、用途）永遠得到同一個值，所以每次播放都一樣
inline uint64_t mix64 (uint64_t x)
{
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

inline float hash01 (uint32_t seed, long long k, uint32_t salt)
{
    const uint64_t h = mix64 (mix64 ((uint64_t) seed * 0x100000001B3ull + salt) ^ (uint64_t) k);
    return (float) (h >> 40) * (1.0f / 16777216.0f);
}

const float* hannTable()
{
    static float t[kEnvSize + 1];
    static bool done = false;
    if (! done)
    {
        for (int i = 0; i <= kEnvSize; ++i)
            t[i] = (float) (0.5 - 0.5 * std::cos (2.0 * kPi * i / kEnvSize));
        done = true;
    }
    return t;
}

inline float softClip (float x)
{
    const float t = 0.7f;
    const float a = std::abs (x);
    if (a <= t) return x;
    const float y = t + (1.0f - t) * std::tanh ((a - t) / (1.0f - t));
    return x < 0 ? -y : y;
}
} // namespace

ViewState::ViewState()
{
    for (int t = 0; t < kTracks; ++t)
    {
        playhead[t] = 0.0f; winStart[t] = 0.0f; winLen[t] = 1.0f; level[t] = 0.0f; filtFreq[t] = 1000.0f;
        for (int b = 0; b < kBands; ++b) share[t][b] = 0.0f;
    }
    dealPhase = 0.0f;
    seqStep = -1;
    seqEnv = 0.0f;
    for (auto& g : grains) { g.pos = 0.0f; g.track = -1; g.stamp = 0; }
    grainCount = 0;
}

float waveShape (int wave, double phase, uint32_t seed)
{
    const double fl = std::floor (phase);
    const double f = phase - fl;
    switch (wave)
    {
        case Triangle:     return (float) (1.0 - std::abs (2.0 * f - 1.0));
        case Saw:          return (float) (1.0 - f);
        case Square:       return f < 0.5 ? 1.0f : 0.0f;
        case SmoothRandom:
        {
            const float a = hash01 (seed, (long long) fl, 77), b = hash01 (seed, (long long) fl + 1, 77);
            const float s = (float) (f * f * (3.0 - 2.0 * f));
            return a + (b - a) * s;
        }
        case StepRandom:   return hash01 (seed, (long long) fl, 77);
        default:           return (float) (0.5 - 0.5 * std::cos (2.0 * kPi * f));
    }
}

// 濾波器係數（RBJ 的標準公式）。48 dB 的版本是四段串接，前三段固定成最平的形狀，
// 最後一段的 Q 跟著旋鈕走，所以 Q = 0.71 時是平的，往上轉才在截止頻率長出一個峰。
int designFilter (int type, double freq, double q, double gainDb, double sampleRate, Biquad* out)
{
    if (type <= FiltOff || type >= kNumFilterTypes) return 0;
    freq = std::clamp (freq, 10.0, 0.45 * sampleRate);
    q = std::clamp (q, 0.1, 18.0);
    const double w = 2.0 * kPi * freq / sampleRate, cs = std::cos (w), sn = std::sin (w);
    const double A = std::pow (10.0, gainDb / 40.0);

    auto set = [] (Biquad& o, double b0, double b1, double b2, double a0, double a1, double a2)
    {
        o.b0 = b0 / a0; o.b1 = b1 / a0; o.b2 = b2 / a0; o.a1 = a1 / a0; o.a2 = a2 / a0;
    };
    auto pass = [&] (Biquad& o, bool lowCut, double Q)
    {
        const double al = sn / (2.0 * Q);
        if (lowCut) set (o, (1.0 + cs) * 0.5, -(1.0 + cs), (1.0 + cs) * 0.5, 1.0 + al, -2.0 * cs, 1.0 - al);
        else        set (o, (1.0 - cs) * 0.5, 1.0 - cs, (1.0 - cs) * 0.5, 1.0 + al, -2.0 * cs, 1.0 - al);
    };

    const double al = sn / (2.0 * q);
    const double sq = 2.0 * std::sqrt (A) * al;
    switch (type)
    {
        case LowCut12:  pass (out[0], true, q); return 1;
        case HighCut12: pass (out[0], false, q); return 1;
        case LowCut48:
        case HighCut48:
        {
            const double qs[kMaxStages] = { 0.5098, 0.6013, 0.9000, 2.5629 * q / 0.7071 };
            for (int i = 0; i < kMaxStages; ++i) pass (out[i], type == LowCut48, qs[i]);
            return kMaxStages;
        }
        case Bell:  set (out[0], 1.0 + al * A, -2.0 * cs, 1.0 - al * A, 1.0 + al / A, -2.0 * cs, 1.0 - al / A); return 1;
        case Notch: set (out[0], 1.0, -2.0 * cs, 1.0, 1.0 + al, -2.0 * cs, 1.0 - al); return 1;
        case LowShelf:
            set (out[0], A * ((A + 1.0) - (A - 1.0) * cs + sq), 2.0 * A * ((A - 1.0) - (A + 1.0) * cs), A * ((A + 1.0) - (A - 1.0) * cs - sq),
                 (A + 1.0) + (A - 1.0) * cs + sq, -2.0 * ((A - 1.0) + (A + 1.0) * cs), (A + 1.0) + (A - 1.0) * cs - sq);
            return 1;
        case HighShelf:
            set (out[0], A * ((A + 1.0) + (A - 1.0) * cs + sq), -2.0 * A * ((A - 1.0) + (A + 1.0) * cs), A * ((A + 1.0) + (A - 1.0) * cs - sq),
                 (A + 1.0) - (A - 1.0) * cs + sq, 2.0 * ((A - 1.0) - (A + 1.0) * cs), (A + 1.0) - (A - 1.0) * cs - sq);
            return 1;
        default: return 0;
    }
}

double filterPower (const Biquad* bq, int stages, double freq, double sampleRate)
{
    const double w = 2.0 * kPi * std::min (freq, 0.499 * sampleRate) / sampleRate;
    const double c1 = std::cos (w), c2 = 2.0 * c1 * c1 - 1.0;
    double p = 1.0;
    for (int i = 0; i < stages; ++i)
    {
        const auto& q = bq[i];
        const double num = q.b0 * q.b0 + q.b1 * q.b1 + q.b2 * q.b2 + 2.0 * (q.b0 * q.b1 + q.b1 * q.b2) * c1 + 2.0 * q.b0 * q.b2 * c2;
        const double den = 1.0 + q.a1 * q.a1 + q.a2 * q.a2 + 2.0 * (q.a1 + q.a1 * q.a2) * c1 + 2.0 * q.a2 * c2;
        p *= std::max (0.0, num) / std::max (1.0e-18, den);
    }
    return p;
}

Engine::Engine()
{
    prepare (48000.0);
}

void Engine::prepare (double sampleRate)
{
    sr = sampleRate;

    window.resize (kFFT);
    for (int i = 0; i < kFFT; ++i)
        window[(size_t) i] = (float) std::sqrt (0.5 - 0.5 * std::cos (2.0 * kPi * i / kFFT));

    tw.resize (kFFT / 2);
    for (int k = 0; k < kFFT / 2; ++k)
        tw[(size_t) k] = std::polar (1.0f, (float) (-2.0 * kPi * k / kFFT));

    rev.resize (kFFT);
    int bits = 0;
    while ((1 << bits) < kFFT) ++bits;
    for (int i = 0; i < kFFT; ++i)
    {
        int r = 0;
        for (int b = 0; b < bits; ++b)
            if (i & (1 << b)) r |= 1 << (bits - 1 - b);
        rev[(size_t) i] = r;
    }

    // 頻段：50Hz–20kHz 對數等分。每個頻點的增益由相鄰兩個頻段內插，邊界不會有接縫。
    binBand.resize (kBins);
    binFrac.resize (kBins);
    const double e0 = std::log (50.0), e1 = std::log (20000.0);
    const double c0 = e0 + (e1 - e0) * 0.5 / kBands, c1 = e0 + (e1 - e0) * (kBands - 0.5) / kBands;
    for (int i = 0; i < kBins; ++i)
    {
        const double f = std::max (1.0, i * sr / kFFT);
        double pos = (std::log (f) - c0) / (c1 - c0) * (kBands - 1);
        pos = std::clamp (pos, 0.0, (double) kBands - 1.0001);
        binBand[(size_t) i] = (int) pos;
        binFrac[(size_t) i] = (float) (pos - (int) pos);
    }

    for (int b = 0; b < kBands; ++b)
        bandHz[b] = std::exp (e0 + (e1 - e0) * (b + 0.5) / kBands);

    for (auto& tr : inRing)
        for (auto& c : tr) c.assign (kFFT, 0.0f);
    for (auto& c : ola) c.assign (kFFT, 0.0f);
    work.assign (kFFT, {});
    for (auto& a : acc) a.assign (kFFT, {});
    scatterSeed = 0;
    reset();
}

void Engine::reset()
{
    for (auto& tr : inRing)
        for (auto& c : tr) std::fill (c.begin(), c.end(), 0.0f);
    for (auto& c : ola) std::fill (c.begin(), c.end(), 0.0f);
    for (auto& g : grains) g.active = false;
    for (auto& s : st) { s.needsSeek = true; s.fade = 0.0f; s.gainL = s.gainR = 0.0f; s.filtSnap = true; }
    ringPos = hopCount = olaPos = ctlCount = 0;
    lastGrainK = -1;
    envStage = EnvIdle;
    envLvl = seqMix = 0.0;
    seqLast = kNoStep;
}

void Engine::setSource (int t, const Source& s)
{
    src[t] = s;
    st[t].needsSeek = true;
    st[t].fade = 0.0f;
    for (auto& g : grains)
        if (g.track == t) g.active = false;
}

float Engine::read (const Source& s, int c, double pos)
{
    if (pos < 0.0 || pos >= (double) (s.length - 1)) return 0.0f;
    const int i = (int) pos;
    const float f = (float) (pos - i);
    const float* d = s.ch[c];
    const float y0 = d[i > 0 ? i - 1 : 0], y1 = d[i], y2 = d[i + 1];
    const float y3 = d[i + 2 < s.length ? i + 2 : s.length - 1];
    const float c1 = 0.5f * (y2 - y0);
    const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
    const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
    return ((c3 * f + c2) * f + c1) * f + y1;
}

void Engine::fft (std::complex<float>* a, bool inverse) const
{
    for (int i = 0; i < kFFT; ++i)
    {
        const int j = rev[(size_t) i];
        if (j > i) std::swap (a[i], a[j]);
    }
    for (int len = 2, step = kFFT / 2; len <= kFFT; len <<= 1, step >>= 1)
        for (int i = 0; i < kFFT; i += len)
            for (int j = 0; j < len / 2; ++j)
            {
                auto w = tw[(size_t) (j * step)];
                if (inverse) w = std::conj (w);
                const auto u = a[i + j], v = a[i + j + len / 2] * w;
                a[i + j] = u + v;
                a[i + j + len / 2] = u - v;
            }
}

// 每 32 個取樣點：算每軌的 LFO、實際的窗、速度、音量
void Engine::control (const Params& p, double beat, double sec)
{
    for (int t = 0; t < kTracks; ++t)
    {
        const auto& tp = p.track[t];
        auto& s = st[t];
        const auto& so = src[t];
        if (so.length < 4) { view.level[t] = 0.0f; continue; }

        const float bip = 2.0f * waveShape (tp.lfoWave, beat / std::max (0.01f, tp.lfoBeats) + tp.lfoPhase, p.seed + 100 + (uint32_t) t) - 1.0f;
        const double L = (double) so.length;
        double len = (double) tp.length * std::pow (2.0, (double) (tp.lfoToLen * bip) * 2.0);
        len = std::clamp (len, std::min (1.0, 0.002 * so.sampleRate / L), 1.0);
        double start = (double) tp.start + (double) (tp.lfoToPos * bip) * 0.5;
        start = std::clamp (start, 0.0, 1.0 - len);
        s.winStart = start * L;
        s.winLen = std::max (8.0, len * L);
        s.rate = ((double) tp.speed + (double) (tp.lfoToSpeed * bip) * 2.0) * so.sampleRate / sr;
        s.pitchRatio = std::pow (2.0, (double) tp.pitch / 12.0);

        // 濾波器：頻率（含 LFO）、Q、增益都稍微平滑，轉的時候不會有階梯聲
        if (tp.filtType != s.filtType) { s.filtType = tp.filtType; s.filtSnap = true; }
        if (s.filtType == FiltOff)
        {
            s.stages = 0;
            view.filtFreq[t] = tp.filtFreq;
        }
        else
        {
            const double lo = std::log2 (20.0), hi = std::log2 (std::min (20000.0, 0.45 * sr));
            const double target = std::clamp (std::log2 (std::max (20.0, (double) tp.filtFreq)) + (double) (tp.lfoToFilt * bip) * 4.0, lo, hi);
            if (s.filtSnap)
            {
                s.fLog = target; s.fQ = tp.filtQ; s.fGain = tp.filtGain;
                for (auto& c : s.z)
                    for (auto& k : c) k[0] = k[1] = 0.0;
                s.filtSnap = false;
            }
            else
            {
                s.fLog += 0.3 * (target - s.fLog);
                s.fQ += 0.3 * ((double) tp.filtQ - s.fQ);
                s.fGain += 0.3 * ((double) tp.filtGain - s.fGain);
            }
            s.stages = designFilter (s.filtType, std::exp2 (s.fLog), s.fQ, s.fGain, sr, s.bq);
            view.filtFreq[t] = (float) std::exp2 (s.fLog);
        }

        view.winStart[t] = (float) start;
        view.winLen[t] = (float) len;
        view.playhead[t] = (float) (s.head / L);
        view.level[t] = s.peak;
        s.peak *= 0.85f;
    }
    (void) sec;
}

// 位置不連續時，把讀取頭放到「從頭播到現在應該在的地方」，這樣同一小節每次都一樣
void Engine::seek (int t, const Params& p, double sec)
{
    auto& s = st[t];
    const double perSec = s.rate * (p.grainOn ? 1.0 : s.pitchRatio) * sr;
    double rel = std::fmod (sec * perSec, s.winLen);
    if (rel < 0.0) rel += s.winLen;
    s.head = s.winStart + rel;
    s.fade = 0.0f;
    s.needsSeek = false;
}

void Engine::renderContinuous (int t, float* out)
{
    auto& s = st[t];
    const auto& so = src[t];
    const double rate = s.rate * s.pitchRatio;
    if (std::abs (rate) < 1.0e-4) { out[0] = out[1] = 0.0f; return; }

    s.head += rate;
    // 走出窗外（走到底，或窗被移走了）→ 繞回窗內，舊位置淡出、新位置淡入，不會爆音
    if (s.head < s.winStart || s.head >= s.winStart + s.winLen)
    {
        s.oldHead = s.head;
        s.oldRate = rate;
        double rel = std::fmod (s.head - s.winStart, s.winLen);
        if (rel < 0.0) rel += s.winLen;
        s.head = s.winStart + rel;
        s.fadeLen = (float) std::max (16.0, std::min (0.03 * sr, 0.5 * s.winLen / std::abs (rate)));
        s.fade = s.fadeLen;
    }

    float l = read (so, 0, s.head), r = read (so, 1, s.head);
    if (s.fade > 0.0f)
    {
        const float a = s.fade / s.fadeLen;
        l = l * (1.0f - a) + read (so, 0, s.oldHead) * a;
        r = r * (1.0f - a) + read (so, 1, s.oldHead) * a;
        s.oldHead += s.oldRate;
        s.fade -= 1.0f;
    }
    out[0] = l;
    out[1] = r;
}

// 第 k 格：照「幾配幾」決定這格給哪條軌道
void Engine::spawnGrain (const Params& p, long long k)
{
    int total = 0;
    for (int t = 0; t < kTracks; ++t)
        if (src[t].length >= 4) total += std::max (0, p.track[t].count);
    if (total <= 0) return;

    long long idx = ((k % total) + total) % total;
    if (hash01 (p.seed, k, 1) < p.chaos)
        idx = std::min ((long long) total - 1, (long long) (hash01 (p.seed, k, 2) * (float) total));

    int t = 0;
    for (; t < kTracks; ++t)
    {
        if (src[t].length < 4) continue;
        const int c = std::max (0, p.track[t].count);
        if (idx < c) break;
        idx -= c;
    }
    if (t >= kTracks) return;

    Grain* g = nullptr;
    for (auto& x : grains)
        if (! x.active) { g = &x; break; }
    if (g == nullptr)
    {
        g = &grains[0];
        for (auto& x : grains)
            if (x.len - x.age < g->len - g->age) g = &x;   // 滿了就換掉快結束的那格
    }

    const auto& so = src[t];
    g->active = true;
    g->track = t;
    g->pos = st[t].head + (double) (hash01 (p.seed, k, 3) * 2.0f - 1.0f) * p.sprayMs * 0.001 * so.sampleRate;
    g->rate = st[t].pitchRatio * so.sampleRate / sr;
    g->len = std::max (16, (int) (p.grainSizeMs * 0.001 * sr));
    g->age = 0;
    const float x = (hash01 (p.seed, k, 4) * 2.0f - 1.0f) * p.scatter;
    g->gl = (float) (std::cos ((x + 1.0f) * kPi / 4.0) * std::sqrt (2.0));
    g->gr = (float) (std::sin ((x + 1.0f) * kPi / 4.0) * std::sqrt (2.0));
    g->mono = p.scatter;
    g->amp = (float) grainGain;

    const uint32_t n = view.grainCount.load (std::memory_order_relaxed);
    auto& vg = view.grains[n % kViewGrains];
    vg.pos = (float) (g->pos / (double) so.length);
    vg.track = t;
    vg.stamp = n + 1;
    view.grainCount = n + 1;
}

// 每 256 個取樣點：把四軌轉到頻譜，照換手 LFO 發牌，加總後轉回來
void Engine::frame (const Params& p, double beat, double sec)
{
    if (p.seed != scatterSeed)
    {
        scatterSeed = p.seed;
        for (int b = 0; b < kBands; ++b) bandOffScatter[b] = hash01 (p.seed, b, 9);
    }

    int act[kTracks], K = 0;
    for (int t = 0; t < kTracks; ++t)
        if (src[t].length >= 4 && ! p.track[t].mute) act[K++] = t;

    const double ph = p.dealSync ? beat / std::max (0.01, (double) p.dealBeats) : sec * (double) p.dealHz;
    view.dealPhase = (float) (ph - std::floor (ph));
    const float hard = 1.0f + 60.0f * p.hardness * p.hardness * p.hardness;

    // 每軌的濾波器在每個頻段留下多少（功率，最多 1）
    float keep[kTracks][kBands];
    for (int i = 0; i < K; ++i)
    {
        const int t = act[i];
        for (int b = 0; b < kBands; ++b)
            keep[t][b] = st[t].stages > 0 ? (float) std::min (1.0, filterPower (st[t].bq, st[t].stages, bandHz[b], sr)) : 1.0f;
    }

    float gain[kTracks][kBands];
    for (int b = 0; b < kBands; ++b)
    {
        const float off = p.spread * (p.spreadMode == 0 ? (float) b / (float) kBands : bandOffScatter[b]);
        float raw[kTracks], sum = 0.0f;
        for (int i = 0; i < K; ++i)
        {
            const int t = act[i];
            raw[t] = std::pow (waveShape (p.dealWave, ph + (double) p.track[t].phase + (double) off, p.seed), hard);
            sum += raw[t];
        }
        for (int t = 0; t < kTracks; ++t) { gain[t][b] = 1.0f; }

        // 輪到某條軌道、但它這個頻段被自己的濾波器濾掉了 → 它用不到的份讓給這個頻段還有聲音的軌道，
        // 所以濾波器不會在輪替裡挖出一個洞。沒開濾波器時 keep 全是 1，這段什麼都不改。
        float share[kTracks] = {}, used = 0.0f, present = 0.0f;
        for (int i = 0; i < K; ++i)
        {
            const int t = act[i];
            share[t] = sum > 1.0e-9f ? raw[t] / sum : 1.0f / (float) K;   // 同一頻段各軌加起來 = 1
            used += share[t] * keep[t][b];
            present += keep[t][b];
        }
        for (int i = 0; i < K; ++i)
        {
            const int t = act[i];
            if (present > 1.0e-6f) share[t] = share[t] * keep[t][b] + (1.0f - used) * keep[t][b] / present;
            gain[t][b] = (1.0f - p.dealDepth) + p.dealDepth * std::sqrt (share[t] * (float) K);
            view.share[t][b] = share[t];
        }
        for (int t = 0; t < kTracks; ++t)
        {
            bool on = false;
            for (int i = 0; i < K; ++i) on = on || act[i] == t;
            if (! on) view.share[t][b] = 0.0f;
        }
    }

    for (int c = 0; c < 2; ++c)
    {
        auto& A = acc[c];
        std::fill (A.begin(), A.end(), std::complex<float> {});
        for (int i = 0; i < K; ++i)
        {
            const int t = act[i];
            const auto& ring = inRing[(size_t) t][(size_t) c];
            for (int n = 0; n < kFFT; ++n)
                work[(size_t) n] = { ring[(size_t) ((ringPos + n) % kFFT)] * window[(size_t) n], 0.0f };
            fft (work.data(), false);
            for (int k = 0; k < kBins; ++k)
            {
                const int b = binBand[(size_t) k];
                const float f = binFrac[(size_t) k];
                A[(size_t) k] += work[(size_t) k] * (gain[t][b] * (1.0f - f) + gain[t][b + 1] * f);
            }
        }
        for (int k = 1; k < kFFT / 2; ++k) A[(size_t) (kFFT - k)] = std::conj (A[(size_t) k]);
        fft (A.data(), true);
        const float norm = 0.5f / (float) kFFT;   // 反轉換的 1/N，加上四層重疊的 1/2
        auto& o = ola[(size_t) c];
        for (int n = 0; n < kFFT; ++n)
            o[(size_t) ((olaPos + n) % kFFT)] += A[(size_t) n].real() * window[(size_t) n] * norm;
    }
}

void Engine::process (const Params& p, const Transport& tr, float* outL, float* outR, int numSamples)
{
    const double bps = tr.bpm / 60.0 / sr;
    const float* env = hannTable();

    if (tr.jumped)
    {
        for (auto& s : st) { s.needsSeek = true; s.filtSnap = true; }
        for (auto& g : grains) g.active = false;

        // 序列：跳到格線上就馬上打這一格；跳到一格的中間就等下一格
        const double pos = tr.beat / std::max (1.0e-4, (double) p.seqBeats);
        seqLast = pos - std::floor (pos) < 0.02 ? kNoStep : (long long) std::floor (pos);
        if (envStage != EnvIdle) envStage = EnvRelease;
    }
    const double seqSmooth = 1.0 - std::exp (-1.0 / (0.005 * sr));

    // 粒子疊太多層時把音量壓回來
    {
        const double interval = p.grainSync ? (double) p.grainBeats / bps : sr / std::max (0.01, (double) p.grainHz);
        const double overlap = (double) p.grainSizeMs * 0.001 * sr / std::max (1.0, interval);
        grainGain = 1.0 / std::sqrt (std::max (1.0, overlap * 0.5));
    }

    for (int i = 0; i < numSamples; ++i)
    {
        // 頻譜處理會晚一個視窗才出聲，所以整個引擎提前一個視窗算，出來剛好對在拍子上
        const double beat = tr.beat + (double) (i + kFFT) * bps;
        const double sec = tr.seconds + (double) (i + kFFT) / sr;

        if (ctlCount-- <= 0)
        {
            ctlCount = kCtlEvery - 1;
            control (p, beat, sec);
            for (int t = 0; t < kTracks; ++t)
                if (st[t].needsSeek && src[t].length >= 4) seek (t, p, sec);
        }

        float bus[kTracks][2] = {};

        if (p.grainOn)
        {
            for (int t = 0; t < kTracks; ++t)
            {
                auto& s = st[t];
                if (src[t].length < 4) continue;
                s.head += s.rate;
                if (s.head < s.winStart || s.head >= s.winStart + s.winLen)
                {
                    double rel = std::fmod (s.head - s.winStart, s.winLen);
                    if (rel < 0.0) rel += s.winLen;
                    s.head = s.winStart + rel;
                }
            }

            const double g = p.grainSync ? beat / std::max (1.0e-4, (double) p.grainBeats) : sec * (double) p.grainHz;
            const long long k = (long long) std::floor (g);
            if (k != lastGrainK)
            {
                lastGrainK = k;
                spawnGrain (p, k);
            }

            for (auto& gr : grains)
            {
                if (! gr.active) continue;
                const auto& so = src[gr.track];
                const float w = env[(int) ((long long) gr.age * kEnvSize / gr.len)] * gr.amp;
                float l = read (so, 0, gr.pos), r = read (so, 1, gr.pos);
                const float m = 0.5f * (l + r);
                l = (l + (m - l) * gr.mono) * gr.gl;
                r = (r + (m - r) * gr.mono) * gr.gr;
                bus[gr.track][0] += l * w;
                bus[gr.track][1] += r * w;
                gr.pos += gr.rate;
                if (++gr.age >= gr.len) gr.active = false;
            }
        }
        else
        {
            for (int t = 0; t < kTracks; ++t)
                if (src[t].length >= 4) renderContinuous (t, bus[t]);
        }

        for (int t = 0; t < kTracks; ++t)
        {
            auto& s = st[t];
            const auto& tp = p.track[t];
            for (int c = 0; c < 2 && s.stages > 0; ++c)
            {
                double x = bus[t][c];
                for (int k = 0; k < s.stages; ++k)
                {
                    const auto& q = s.bq[k];
                    double* z = s.z[c][k];
                    const double y = q.b0 * x + z[0];
                    z[0] = q.b1 * x - q.a1 * y + z[1];
                    z[1] = q.b2 * x - q.a2 * y;
                    x = y;
                }
                bus[t][c] = (float) x;
            }
            const float g = tp.mute ? 0.0f : tp.gain;
            const float tl = g * (float) (std::cos ((tp.pan + 1.0f) * kPi / 4.0) * std::sqrt (2.0));
            const float trg = g * (float) (std::sin ((tp.pan + 1.0f) * kPi / 4.0) * std::sqrt (2.0));
            s.gainL += 0.002f * (tl - s.gainL);
            s.gainR += 0.002f * (trg - s.gainR);
            const float l = bus[t][0] * s.gainL, r = bus[t][1] * s.gainR;
            s.peak = std::max (s.peak, std::max (std::abs (l), std::abs (r)));
            inRing[(size_t) t][0][(size_t) ringPos] = l;
            inRing[(size_t) t][1][(size_t) ringPos] = r;
        }
        ringPos = (ringPos + 1) % kFFT;

        if (++hopCount >= kHop)
        {
            hopCount = 0;
            frame (p, beat - (double) (kFFT / 2) * bps, sec - (double) (kFFT / 2) / sr);
        }

        // 序列：照輸出的拍子走（不是提前算的那個拍子），所以每一下準準落在格線上
        seqMix += ((p.seqOn ? 1.0 : 0.0) - seqMix) * seqSmooth;
        if (p.seqOn)
        {
            const double beatOut = tr.beat + (double) i * bps;
            const double sb = std::max (1.0e-4, (double) p.seqBeats);
            const long long idx = (long long) std::floor (beatOut / sb);
            if (idx != seqLast)
            {
                seqLast = idx;
                const int len = std::clamp (p.seqLen, 1, kSteps);
                const int n = (int) (((idx % len) + len) % len);
                view.seqStep = n;
                const auto& e = p.step[n];
                if (e.on)   // 從包絡現在的高度接著往上，不會爆音
                {
                    envStage = EnvAttack;
                    envInc = 1.0 / (std::max (0.0005, (double) e.a) * sr);
                    envDec = std::exp (-4.6 / (std::max (0.001, (double) e.d) * sr));
                    envRel = std::exp (-4.6 / (std::max (0.001, (double) e.r) * sr));
                    envSus = std::clamp ((double) e.s, 0.0, 1.0);
                    envGateEnd = ((double) idx + std::max (0.02, (double) e.gate)) * sb;
                }
            }
            if (envStage == EnvAttack)
            {
                envLvl += envInc;
                if (envLvl >= 1.0) { envLvl = 1.0; envStage = EnvDecay; }
            }
            else if (envStage == EnvDecay)
                envLvl = envSus + (envLvl - envSus) * envDec;
            if ((envStage == EnvAttack || envStage == EnvDecay) && beatOut >= envGateEnd) envStage = EnvRelease;
            if (envStage == EnvRelease)
            {
                envLvl *= envRel;
                if (envLvl < 1.0e-5) { envLvl = 0.0; envStage = EnvIdle; }
            }
        }
        else if (seqLast != kNoStep)
        {
            seqLast = kNoStep;   // 關掉時包絡停在原地，由 seqMix 淡回原本的聲音
            view.seqStep = -1;
        }
        const float gate = (float) (1.0 - seqMix * (double) p.seqDepth * (1.0 - envLvl));

        outL[i] = softClip (ola[0][(size_t) olaPos] * p.master * gate);
        outR[i] = softClip (ola[1][(size_t) olaPos] * p.master * gate);
        ola[0][(size_t) olaPos] = 0.0f;
        ola[1][(size_t) olaPos] = 0.0f;
        olaPos = (olaPos + 1) % kFFT;
    }
    view.seqEnv = (float) envLvl;
}
} // namespace nong
