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
const double kJitterHz = 6.0;      // Jitter 一秒換幾次方向
const int kRecFade = 128;          // 鎖住／放開錄音帶時，接縫淡出淡入幾個取樣點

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
    for (int l = 0; l < kLfos; ++l) { lfoPhase[l] = 0.0f; for (auto& v : lfo[l]) v = 0.0f; }
    seqStep = -1;
    seqEnv = 0.0f;
    liveWritten = 0;
    liveSpan = (float) kLiveUse;
    liveRec = true;
    liveWait = false;
    tapeGen = 0;
    outPeak = 0.0f;
    grainsNow = 0;
    for (int i = 0; i < kLiveCols; ++i) { liveMn[i] = 0.0f; liveMx[i] = 0.0f; }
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
    for (auto& f : fx) f.prepare (sampleRate);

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
    for (auto& tr : spec) for (auto& v : tr) v.assign (kFFT, {});
    for (auto& tr : smearMag) for (auto& v : tr) v.assign (kBins, 0.0f);
    for (auto& r : bandE) for (auto& v : r) v = 0.0f;
    for (auto& r : gainSlow) for (auto& v : r) v = 0.0f;
    scatterSeed = 0;
    // 錄音帶：只有第一次、或取樣率變了才清空。Live 重新準備播放時，鎖住的那段聲音要留著。
    if (liveBuf[0].size() != (size_t) kLiveLen || liveSr != sampleRate)
    {
        for (auto& c : liveBuf) c.assign (kLiveLen, 0.0f);
        liveWritten = 0;
        liveSr = sampleRate;
    }
    for (auto& c : rpBuf) c.assign (kRpLen, 0.0f);
    fxK = 1.0 - std::exp (-1.0 / (0.002 * sr));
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
    lfoResync = true;
    grainResync = dealResync = true;
    for (int t = 0; t < kTracks; ++t) { liveOn[t] = false; eff[t] = src[t]; }
    for (auto& r : bandE) for (auto& v : r) v = 0.0f;
    for (auto& r : bandNow) for (auto& v : r) v = 0.0f;
    for (auto& v : driftAcc) v = 0.0;
    grainWaiting = false;
    for (auto& f : fx) f.reset();
    rpActive = false; rpFade = 1.0f; rpW = 0;
    onLP = onHP = onBT = onSR = false;
    mLP = mHP = mBT = mSR = 0.0;
    for (auto& c : zLP) for (auto& k : c) k[0] = k[1] = 0.0;
    for (auto& c : zHP) for (auto& k : c) k[0] = k[1] = 0.0;
    envStage = EnvIdle;
    envLvl = seqMix = 0.0;
    seqLast = kNoStep;
}

void Engine::setSource (int t, const Source& s)
{
    src[t] = s;
    if (! liveOn[t]) eff[t] = s;
    st[t].needsSeek = true;
    st[t].fade = 0.0f;
    for (auto& g : grains)
        if (g.track == t) g.active = false;
}

float Engine::read (const Source& s, int c, double pos)
{
    if (s.live)   // 一圈一直在寫的緩衝：太新（還沒寫到）或太舊（已經被蓋掉）的地方都是靜音
    {
        const double newest = (double) *s.written;
        if (pos > newest - 3.0 || pos < newest - (double) (s.length - 8) || pos < 1.0) return 0.0f;
        const long long i = (long long) pos;
        const float f = (float) (pos - (double) i);
        const long long m = s.length - 1;
        const float* d = s.ch[c];
        const float y0 = d[(i - 1) & m], y1 = d[i & m], y2 = d[(i + 1) & m], y3 = d[(i + 2) & m];
        const float c1 = 0.5f * (y2 - y0);
        const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
        const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
        return ((c3 * f + c2) * f + c1) * f + y1;
    }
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

namespace
{
const ModSpec kModSpecs[kNumTargets] = {
    { "",          "-",             0.0f,     1.0f,     0.0f,    false },
    { "start",     "Position",      0.0f,     1.0f,     0.5f,    false },
    { "length",    "Length",        1.0e-5f,  1.0f,     4.0f,    true  },
    { "speed",     "Speed",         -8.0f,    8.0f,     4.0f,    false },
    { "pitch",     "Pitch",         -24.0f,   24.0f,    24.0f,   false },
    { "gain",      "Volume",        -60.0f,   12.0f,    36.0f,   false },
    { "pan",       "Pan",           -1.0f,    1.0f,     1.0f,    false },
    { "phase",     "Handoff Phase", 0.0f,     1.0f,     0.5f,    false },
    { "count",     "Count",         0.0f,     8.0f,     4.0f,    false },
    { "filtFreq",  "Filter Freq",   20.0f,    20000.0f, 5.0f,    true  },
    { "filtQ",     "Filter Q",      0.1f,     18.0f,    3.0f,    true  },
    { "hardness",  "Hardness",      0.0f,     1.0f,     0.5f,    false },
    { "spread",    "Band Spread",   0.0f,     1.0f,     0.5f,    false },
    { "dealDepth", "Handoff Depth", 0.0f,     1.0f,     0.5f,    false },
    { "grainHz",   "Grain Rate",    0.5f,     500.0f,   4.0f,    true  },
    { "grainSize", "Grain Size",    5.0f,     2000.0f,  4.0f,    true  },
    { "chaos",     "Chaos",         0.0f,     1.0f,     0.5f,    false },
    { "spray",     "Spray",         0.0f,     2000.0f,  1000.0f, false },
    { "scatter",   "Scatter",       0.0f,     1.0f,     0.5f,    false },
    { "master",    "Master",        -60.0f,   6.0f,     33.0f,   false },
    { "seqDepth",  "Seq Depth",     0.0f,     1.0f,     0.5f,    false },
    { "seqLP",     "Seq LP",        80.0f,    18000.0f, 4.0f,    true  },
    { "seqHP",     "Seq HP",        40.0f,    12000.0f, 4.0f,    true  },
    { "seqBits",   "Seq Bits",      1.0f,     12.0f,    5.5f,    false },
    { "seqSR",     "Seq SR",        300.0f,   24000.0f, 4.0f,    true  },
    { "dealOffset","Handoff Offset", 0.0f,    1.0f,     0.5f,    false },
    { "grainRev",  "Grain Reverse", 0.0f,     1.0f,     0.5f,    false },
    { "grainShape","Grain Shape",   0.0f,     1.0f,     0.5f,    false },
    { "grainPitchRnd", "Grain Pitch Rnd", 0.0f, 24.0f,  12.0f,   false },
    { "seqA",      "Seq Attack",    0.0005f,  0.5f,     5.0f,    true  },
    { "seqD",      "Seq Decay",     0.001f,   2.0f,     5.0f,    true  },
    { "seqS",      "Seq Sustain",   0.0f,     1.0f,     1.0f,    false },
    { "seqR",      "Seq Release",   0.001f,   4.0f,     5.0f,    true  },
    { "seqGate",   "Seq Gate",      0.02f,    4.0f,     3.0f,    true  },
    { "grainAtk",  "Grain Attack",  0.0f,     1.0f,     0.5f,    false },
    { "grainRel",  "Grain Release", 0.0f,     1.0f,     0.5f,    false },
    { "grainJitter","Grain Jitter", 0.0f,     1.0f,     0.5f,    false },
    { "grainDens", "Grain Density", 0.0f,     1.0f,     0.5f,    false },
    { "grainSizeRnd","Grain Size Rnd", 0.0f,  1.0f,     0.5f,    false },
    { "grainLevelRnd","Grain Level Rnd", 0.0f, 1.0f,    0.5f,    false },
    { "grainFiltHz","Grain Filter", 20.0f,    20000.0f, 4.0f,    true  },
    { "grainFiltRnd","Grain Filter Rnd", 0.0f, 4.0f,    2.0f,    false },
    { "grainFiltEnv","Grain Filter Env", -5.0f, 5.0f,   5.0f,    false },
    { "dealListen","Handoff Listen", -1.0f,   1.0f,     1.0f,    false },
    { "dealCross", "Handoff Cross", 0.0f,     1.0f,     0.5f,    false },
    { "dealDrift", "Handoff Drift", 0.0f,     1.0f,     0.5f,    false },
    { "dealSmear", "Handoff Smear", 0.0f,     1.0f,     0.5f,    false },
    { "dealSpace", "Handoff Space", 0.0f,     1.0f,     0.5f,    false },
    { "fxAmt",     "Colour Amount", 0.0f,     1.0f,     0.5f,    false },
    { "fxMix",     "Colour Mix",    0.0f,     1.0f,     0.5f,    false },
    { "filtGain",  "Filter Gain",   -15.0f,   15.0f,    15.0f,   false },
    { "dealHz",    "Handoff Rate",  0.01f,    40.0f,    4.0f,    true  },
    { "grainFiltQ","Grain Filter Q", 0.3f,    12.0f,    3.0f,    true  },
    { "seqSwing",  "Seq Swing",     0.0f,     1.0f,     0.5f,    false },
};
}

const ModSpec& modSpec (int target) { return kModSpecs[target > MNone && target < kNumTargets ? target : MNone]; }

float modValue (int target, float base, float m)
{
    const auto& s = modSpec (target);
    if (target == MPhase || target == MDealOffset) { const float v = base + m * s.span; return v - std::floor (v); }   // 相位是一圈，繞回來
    const float v = s.log ? base * std::exp2 (m * s.span) : base + m * s.span;
    return std::clamp (target == MCount ? std::round (v) : v, s.lo, s.hi);
}

// 每 32 個取樣點：四顆 LFO 走一步，把它們推的參數算好放進 mp
void Engine::applyMods (const Params& in, double beat, double sec)
{
    mp = in;
    float val[kLfos][kTracks + 1];
    const double dt = (double) kCtlEvery / sr;
    for (int l = 0; l < kLfos; ++l)
    {
        const auto& L = in.lfo[l];
        // Hz 模式自己往前數：轉速度旋鈕時波形不會亂跳。開始播、跳位置時對回歌的位置，所以同一段每次一樣。
        if (lfoResync) lfoAcc[l] = sec * (double) L.hz;
        const double ph = (L.sync ? beat / std::max (0.01, (double) L.beats) : lfoAcc[l]) + (double) L.phase;
        lfoAcc[l] += (double) L.hz * dt;
        const float k = L.smoothMs <= 0.0f ? 1.0f : (float) (1.0 - std::exp (-dt / ((double) L.smoothMs * 0.001)));
        for (int t = 0; t <= kTracks; ++t)
        {
            const double off = t < kTracks ? (double) L.spread * (double) in.track[t].phase : 0.0;
            float raw = 2.0f * waveShape (L.wave, ph + off, in.seed + 100 + (uint32_t) l) - 1.0f;
            if (L.jitter > 0.0f)
                raw = std::clamp (raw + L.jitter * (2.0f * waveShape (SmoothRandom, sec * kJitterHz, in.seed + 300 + (uint32_t) (l * 8 + t)) - 1.0f), -1.0f, 1.0f);
            if (L.steps >= 2)
                raw = std::round ((raw + 1.0f) * 0.5f * (float) (L.steps - 1)) / (float) (L.steps - 1) * 2.0f - 1.0f;
            float& z = lfoZ[l][t];
            if (! L.hold) z = lfoResync ? raw : z + k * (raw - z);   // Hold：值凍住，底下的相位照走，放開就接回去
            val[l][t] = z * L.depth;
            view.lfo[l][t] = val[l][t];
        }
        view.lfoPhase[l] = (float) (ph - std::floor (ph));
    }

    float m[kNumTargets][kTracks] = {};
    bool any = false;
    // Macro 和場景漸變：外殼一個 block 才給一次值，這裡磨成約 15 ms 的斜坡，轉的時候沒有階梯聲
    for (int g = MNone + 1; g < kNumTargets; ++g)
        for (int t = 0; t < kTracks; ++t)
        {
            float& z = extZ[g][t];
            const float want = in.ext[g][t];
            if (z == want) { if (z == 0.0f) continue; }
            else { z += 0.045f * (want - z); if (std::abs (want - z) < 1.0e-5f) z = want; }
            m[g][t] = z;
            any = true;
        }
    for (int l = 0; l < kLfos; ++l)
        for (const auto& sl : in.lfo[l].slot)
        {
            if (sl.target <= MNone || sl.target >= kNumTargets || sl.amt == 0.0f) continue;
            any = true;
            if (perTrackTarget (sl.target))
            {
                for (int t = 0; t < kTracks; ++t)
                    if (sl.track < 0 || sl.track == t) m[sl.target][t] += sl.amt * val[l][t];
            }
            else m[sl.target][0] += sl.amt * val[l][kTracks];
        }
    lfoResync = false;
    if (! any) { for (auto& v : seqEnvMod) v = 0.0f; return; }

    auto push = [&] (int target, float& v, int t = 0) { if (m[target][t] != 0.0f) v = modValue (target, v, m[target][t]); };
    for (int t = 0; t < kTracks; ++t)
    {
        auto& d = mp.track[t];
        push (MStart, d.start, t); push (MLength, d.length, t); push (MSpeed, d.speed, t); push (MPitch, d.pitch, t);
        push (MPan, d.pan, t); push (MPhase, d.phase, t); push (MFiltFreq, d.filtFreq, t); push (MFiltQ, d.filtQ, t);
        push (MFxAmt, d.fxAmt, t); push (MFxMix, d.fxMix, t); push (MFiltGain, d.filtGain, t);
        if (m[MGain][t] != 0.0f) d.gain = std::min (4.0f, d.gain * std::pow (10.0f, m[MGain][t] * modSpec (MGain).span / 20.0f));
        if (m[MCount][t] != 0.0f) d.count = (int) modValue (MCount, (float) d.count, m[MCount][t]);
    }
    push (MHardness, mp.hardness); push (MBandSpread, mp.spread); push (MDealDepth, mp.dealDepth);
    push (MGrainHz, mp.grainHz); push (MGrainSize, mp.grainSizeMs); push (MChaos, mp.chaos); push (MSpray, mp.sprayMs);
    push (MScatter, mp.scatter); push (MSeqDepth, mp.seqDepth); push (MSeqLP, mp.seqLP); push (MSeqHP, mp.seqHP);
    push (MSeqBits, mp.seqBits); push (MSeqSR, mp.seqSR); push (MDealOffset, mp.dealOffset);
    for (int k = 0; k < 5; ++k) seqEnvMod[k] = m[MSeqA + k][0];
    push (MGrainRev, mp.grainRev); push (MGrainShape, mp.grainShape); push (MGrainPitchRnd, mp.grainPitchRnd);
    push (MGrainAtk, mp.grainAtk); push (MGrainRel, mp.grainRel); push (MGrainJitter, mp.grainJitter); push (MGrainDens, mp.grainDens);
    push (MGrainSizeRnd, mp.grainSizeRnd); push (MGrainLevelRnd, mp.grainLevelRnd);
    push (MGrainFiltHz, mp.grainFiltHz); push (MGrainFiltRnd, mp.grainFiltRnd); push (MGrainFiltEnv, mp.grainFiltEnv);
    push (MDealHz, mp.dealHz); push (MGrainFiltQ, mp.grainFiltQ); push (MSeqSwing, mp.seqSwing);
    push (MDealListen, mp.dealListen); push (MDealCross, mp.dealCross); push (MDealDrift, mp.dealDrift); push (MDealSmear, mp.dealSmear); push (MDealSpace, mp.dealSpace);
    if (m[MMaster][0] != 0.0f) mp.master = std::min (2.0f, mp.master * std::pow (10.0f, m[MMaster][0] * modSpec (MMaster).span / 20.0f));
}

// 每 32 個取樣點：算每軌實際的窗、速度、濾波器（參數已經被 LFO 推過了）
void Engine::control (const Params& p, double beat, double sec)
{
    for (int t = 0; t < kTracks; ++t)
    {
        const auto& tp = p.track[t];
        auto& s = st[t];
        const auto& so = eff[t];
        if (so.length < 4) { view.level[t] = 0.0f; continue; }

        // 現場輸入：窗和讀取頭用「離錄音帶最新的地方多遠」來算（0 = 最新，-liveSpan = 最舊），窗的右邊 = 比較新
        const double L = so.live ? liveSpan : (double) so.length;
        double len = (double) tp.length;
        len = std::clamp (len, std::min (1.0, 0.002 * so.sampleRate / L), 1.0);
        double start = (double) tp.start;
        start = std::clamp (start, 0.0, 1.0 - len);
        const double oldStart = s.winStart;
        s.winStart = start * L - (so.live ? L : 0.0);
        // 粒子模式：窗移到哪，讀取頭跟到哪。所以拖窗、或用 LFO 推位置，就是在刷這段聲音。
        if (isGrain (p, t) && ! s.needsSeek) s.head += s.winStart - oldStart;
        s.winLen = std::max (8.0, len * L);
        s.rate = (double) tp.speed * so.sampleRate / sr;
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
            const double target = std::clamp (std::log2 (std::max (20.0, (double) tp.filtFreq)), lo, hi);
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
        view.playhead[t] = (float) ((s.head + (so.live ? L : 0.0)) / L);
        view.level[t] = s.peak;
        s.peak *= 0.85f;
    }
    (void) sec; (void) beat;
}

// 位置不連續時，把讀取頭放到「從頭播到現在應該在的地方」，這樣同一小節每次都一樣
void Engine::seek (int t, const Params& p, double sec)
{
    auto& s = st[t];
    if (eff[t].live && recording)   // 還在錄：從窗裡最新的地方開始（窗拉到最右邊 = 幾乎是直通）。鎖住之後就跟音檔一樣算。
    {
        s.head = s.winStart + std::max (0.0, s.winLen - 8.0);
        s.fade = 0.0f;
        s.needsSeek = false;
        return;
    }
    const double perSec = s.rate * (isGrain (p, t) ? 1.0 : s.pitchRatio) * sr;
    // 鎖住的帶子：從鎖住那一刻的位置接著算，停了再播也還是對在同一拍上
    double rel = eff[t].live ? std::fmod (s.lockRel + (sec - lockSec) * perSec, s.winLen) : std::fmod (sec * perSec, s.winLen);
    if (rel < 0.0) rel += s.winLen;
    s.head = s.winStart + rel;
    s.fade = 0.0f;
    s.needsSeek = false;
}

void Engine::renderContinuous (int t, float* out)
{
    auto& s = st[t];
    const auto& so = eff[t];
    const double rate = s.rate * s.pitchRatio;
    if (std::abs (rate) < 1.0e-4) { out[0] = out[1] = 0.0f; return; }

    // 現場輸入：緩衝自己每個取樣點往前一格，所以原速播放時讀取頭相對於「現在」是不動的
    const double adv = so.live && recording ? rate - 1.0 : rate;
    const double base = so.live ? (double) liveWritten : 0.0;
    s.head += adv;
    // 走出窗外（走到底，或窗被移走了）→ 繞回窗內，舊位置淡出、新位置淡入，不會爆音
    if (s.head < s.winStart || s.head >= s.winStart + s.winLen)
    {
        s.oldHead = s.head;
        s.oldRate = adv;
        double rel = std::fmod (s.head - s.winStart, s.winLen);
        if (rel < 0.0) rel += s.winLen;
        s.head = s.winStart + rel;
        s.fadeLen = (float) std::max (16.0, std::min (0.03 * sr, 0.5 * s.winLen / std::abs (rate)));
        s.fade = s.fadeLen;
    }

    float l = read (so, 0, base + s.head), r = read (so, 1, base + s.head);
    if (s.fade > 0.0f)
    {
        const float a = s.fade / s.fadeLen;
        l = l * (1.0f - a) + read (so, 0, base + s.oldHead) * a;
        r = r * (1.0f - a) + read (so, 1, base + s.oldHead) * a;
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
        if (eff[t].length >= 4) total += std::max (0, p.track[t].count);   // Count 0 的軌道不參加
    if (total <= 0) return;
    if (p.grainDens < 0.999f && hash01 (p.seed, k, 8) >= p.grainDens) return;   // 這一格抽到不出聲（同一個 Seed、同一格，每次一樣）

    long long idx = ((k % total) + total) % total;
    if (hash01 (p.seed, k, 1) < p.chaos)
        idx = std::min ((long long) total - 1, (long long) (hash01 (p.seed, k, 2) * (float) total));

    int t = 0;
    for (; t < kTracks; ++t)
    {
        if (eff[t].length < 4) continue;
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

    const auto& so = eff[t];
    g->active = true;
    g->track = t;
    g->pos = st[t].head + (double) (hash01 (p.seed, k, 3) * 2.0f - 1.0f) * p.sprayMs * 0.001 * so.sampleRate;
    g->rate = st[t].pitchRatio * so.sampleRate / sr;
    if (p.grainPitchRnd > 0.01f)
    {
        // 每顆粒子自己的音高偏移。有選音階就只落在音階的音上（一團聲音會變成和弦，不是一團糊）
        static const int kScaleNotes[7][8] = { {}, { 0, 1, 2, 3, 4, 5, 6, 7 }, { 0, 2, 4, 5, 7, 9, 11, -1 }, { 0, 2, 3, 5, 7, 8, 10, -1 }, { 0, 2, 4, 7, 9, -1 }, { 0, 7, -1 }, { 0, -1 } };
        double off = (double) (hash01 (p.seed, k, 5) * 2.0f - 1.0f) * (double) p.grainPitchRnd;
        const int sc = std::clamp (p.grainScale, 0, 6);
        if (sc == 1) off = std::round (off);
        else if (sc >= 2)
        {
            double best = 0.0, bestD = 1.0e9;
            for (int oct = -3; oct <= 3; ++oct)
                for (int j = 0; j < 8 && kScaleNotes[sc][j] >= 0; ++j)
                {
                    if (j > 0 && kScaleNotes[sc][j] == 0) break;
                    const double note = oct * 12.0 + kScaleNotes[sc][j], d = std::abs (note - off);
                    if (d < bestD) { bestD = d; best = note; }
                }
            off = best;
        }
        g->rate *= std::exp2 (off / 12.0);
    }
    g->len = std::max (16, (int) (p.grainSizeMs * 0.001 * sr));
    if (p.grainSizeRnd > 0.001f) g->len = std::max (16, (int) ((double) g->len * (1.0 - 0.95 * (double) (p.grainSizeRnd * hash01 (p.seed, k, 9)))));
    double viewPos = g->pos / (double) so.length;
    if (so.live)
    {
        // 這一格播完之前不能追過「現在」（還沒錄到），也不能掉到緩衝外面（已經被蓋掉）
        const double w = recording ? 1.0 : 0.0;   // 錄音帶自己每個取樣點往前多少
        const double hi = -8.0 - std::max (0.0, g->rate - w) * g->len;
        const double lo = -liveSpan + std::max (0.0, w - g->rate) * g->len + 8.0;
        const double rel = std::min (hi, std::max (lo, g->pos));
        viewPos = (rel + liveSpan) / liveSpan;
        g->pos = (double) liveWritten + rel;
    }
    // 倒著播：從這一段的尾巴往回讀（讀到的是同一段聲音，所以上面算好的邊界照樣成立）
    if (p.grainRev > 0.0f && hash01 (p.seed, k, 6) < p.grainRev) { g->pos += g->rate * (double) (g->len - 1); g->rate = -g->rate; }
    {
        // 包絡：Attack、Release 各佔多少，中間是平的。舊的 Shape 留著當「往前或往後歪」（0.5 = 不歪），舊專案聲音不變
        if (p.grainAtk == 0.5f && p.grainRel == 0.5f) { g->atk = std::clamp (p.grainShape, 0.03f, 0.97f); g->rel = 1.0f - g->atk; }
        else
        {
            float a = std::clamp (p.grainAtk + (p.grainShape - 0.5f), 0.0f, 1.0f), r = std::clamp (p.grainRel - (p.grainShape - 0.5f), 0.0f, 1.0f);
            if (a + r > 1.0f) { const float sc = 1.0f / (a + r); a *= sc; r *= sc; }
            g->atk = a; g->rel = r;
        }
        g->fType = std::clamp (p.grainFiltType, 0, 3);
        if (g->fType > 0)
        {
            g->fLog = std::log2 (std::clamp (p.grainFiltHz, 20.0f, 20000.0f)) + (hash01 (p.seed, k, 11) * 2.0f - 1.0f) * p.grainFiltRnd;
            g->fEnv = p.grainFiltEnv;
            g->fK = 1.0f / std::clamp (p.grainFiltQ, 0.3f, 20.0f);
            g->fG = (float) std::tan (kPi * std::clamp (std::exp2 ((double) g->fLog), 20.0, 0.45 * sr) / sr);
            g->fz[0][0] = g->fz[0][1] = g->fz[1][0] = g->fz[1][1] = 0.0f;
        }
    }
    g->age = 0;
    const float x = (hash01 (p.seed, k, 4) * 2.0f - 1.0f) * p.scatter;
    g->gl = (float) (std::cos ((x + 1.0f) * kPi / 4.0) * std::sqrt (2.0));
    g->gr = (float) (std::sin ((x + 1.0f) * kPi / 4.0) * std::sqrt (2.0));
    g->mono = p.scatter;
    g->amp = (float) grainGain;
    if (p.grainLevelRnd > 0.001f) g->amp *= 1.0f - p.grainLevelRnd * hash01 (p.seed, k, 10);

    const uint32_t n = view.grainCount.load (std::memory_order_relaxed);
    auto& vg = view.grains[n % kViewGrains];
    vg.pos = (float) viewPos;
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
        if (eff[t].length >= 4 && ! p.track[t].mute) act[K++] = t;

    // Hz 模式自己往前數（轉速度時針不會亂跳）；開始播、跳位置、切模式時對回歌的位置
    const bool dealJump = dealResync || p.dealSync != lastDealSync;
    if (dealResync || p.dealSync != lastDealSync) { dealAcc = sec * (double) p.dealHz; dealResync = false; lastDealSync = p.dealSync; }
    else if (! p.dealHold) dealAcc += (double) p.dealHz * (double) kHop / sr;
    // Hold：針停在原地（放開後 Sync 模式回到歌的位置，Hz 模式從停的地方接著走）。Offset：再往前撥多少圈。
    double ph = p.dealSync ? beat / std::max (0.01, (double) p.dealBeats) : dealAcc;
    if (p.dealHold) ph = dealHeld; else dealHeld = ph;
    // Drift：每個頻段的輪子自己多走或少走一點（照頻段高低，最多 ±30 %）。開始播或跳位置時對回歌的位置，所以重播一樣
    {
        const double dph = ph - lastDealPh;
        const bool jump = dealJump || std::abs (dph) > 0.5;
        for (int b = 0; b < kBands; ++b)
        {
            const double kb = ((double) b / (double) (kBands - 1) - 0.5) * 0.6;
            if (p.dealDrift <= 0.0f) { driftAcc[b] *= 0.9737; if (std::abs (driftAcc[b]) < 1.0e-4) driftAcc[b] = 0.0; }   // 轉回 0：約 200 ms 滑回去，不要一格跳回
            else if (jump) driftAcc[b] = (double) p.dealDrift * kb * ph;
            else driftAcc[b] += (double) p.dealDrift * kb * dph;
        }
        lastDealPh = ph;
    }
    ph += (double) p.dealOffset;
    view.dealPhase = (float) (ph - std::floor (ph));

    // 要聽聲音的幾種（Listen、Cross、Smear）：先把每條軌道的頻譜算好，量每個頻段有多少能量
    const bool needSpec = p.dealListen != 0.0f || p.dealCross > 0.0f || p.dealSmear > 0.0f;
    const bool useSpace = p.dealSpace > 0.0f;
    if (needSpec)
    {
        const float sm = (float) std::exp (-(double) kHop / (sr * 0.06));   // 能量磨 60 ms，不然切太快會沙沙響
        for (int i = 0; i < K; ++i)
        {
            const int t = act[i];
            float e[kBands + 1] = {};
            for (int c = 0; c < 2; ++c)
            {
                auto& S = spec[t][c];
                const auto& ring = inRing[(size_t) t][(size_t) c];
                for (int n = 0; n < kFFT; ++n)
                    S[(size_t) n] = { ring[(size_t) ((ringPos + n) % kFFT)] * window[(size_t) n], 0.0f };
                fft (S.data(), false);
                for (int k = 0; k < kBins; ++k)
                {
                    const float pw = std::norm (S[(size_t) k]), f = binFrac[(size_t) k];
                    const int b = binBand[(size_t) k];
                    e[b] += pw * (1.0f - f); e[b + 1] += pw * f;
                }
            }
            for (int b = 0; b <= kBands; ++b)
            {
                const float en = std::isfinite (e[b]) ? e[b] : 0.0f;   // 一個壞取樣點不能讓能量永遠卡在 NaN
                bandNow[t][b] = en;
                bandE[t][b] = en + (bandE[t][b] - en) * sm;
                if (! std::isfinite (bandE[t][b])) bandE[t][b] = 0.0f;
            }
        }
    }
    float chg[2][kTracks][kBands + 1];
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
        float eSum = 0.0f;
        if (p.dealListen != 0.0f) for (int i = 0; i < K; ++i) eSum += bandE[act[i]][b];
        for (int i = 0; i < K; ++i)
        {
            const int t = act[i];
            const double x = ph + (double) p.track[t].phase + (double) off + driftAcc[b];
            raw[t] = std::pow (waveShape (p.dealWave, x, p.seed), hard);
            if (useSpace)
            {
                // 接手時從左邊進來、最大聲時在中間、交出去時往右邊走。每種波形最大聲的位置不一樣，公式跟著換
                const double fx = x - std::floor (x);
                const float dir = p.dealWave == 3 ? (float) -std::cos (2.0 * kPi * fx)     // Square：前半圈有份
                                : p.dealWave == 2 ? (float) (2.0 * fx - 1.0)               // Saw
                                : (float) -std::sin (2.0 * kPi * (fx - 0.5));              // Sine、Triangle（最大聲在半圈）和亂數
                const float pan = p.dealSpace * dir;
                chg[0][t][b] = (float) (std::cos ((pan + 1.0f) * kPi / 4.0) * std::sqrt (2.0));
                chg[1][t][b] = (float) (std::sin ((pan + 1.0f) * kPi / 4.0) * std::sqrt (2.0));
            }
            sum += raw[t];
        }
        if (p.dealListen != 0.0f)
        {
            // 輪子給的份（先正規化，Hardness 才不會被吃掉）和「這個頻段誰比較大聲」照旋鈕混（幾何平均）
            const float L = std::min (1.0f, std::abs (p.dealListen));
            float s2 = 0.0f;
            for (int i = 0; i < K; ++i)
            {
                const int t = act[i];
                const float sh = sum > 1.0e-9f ? raw[t] / sum : 1.0f / (float) K;
                float w = eSum > 1.0e-12f ? bandE[t][b] / eSum : 1.0f / (float) K;
                if (p.dealListen < 0.0f) w = 0.03f / (w + 0.03f);   // 反過來：越安靜拿越多
                raw[t] = std::pow (sh + 1.0e-4f, 1.0f - L) * std::pow (w * w + 1.0e-6f, L);
                s2 += raw[t];
            }
            sum = s2;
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
            // share 會因為捨入變成極小的負數，開根號就是 NaN，整格被清成靜音（以前每圈會掉 21 ms）
            share[t] = std::max (0.0f, share[t]);
            gain[t][b] = (1.0f - p.dealDepth) + p.dealDepth * std::sqrt (share[t] * (float) K);
            // Listen 往正的轉：每個頻段都給最大聲的那條，等於每條都拿到自己最響的部分再乘 √K，整體會大 5 dB 左右，壓回來
            if (p.dealListen > 0.0f) gain[t][b] *= std::pow ((float) K, -0.4f * std::min (1.0f, 2.0f * p.dealListen) * p.dealDepth);
            view.share[t][b] = share[t];
        }
        for (int t = 0; t < kTracks; ++t)
        {
            bool on = false;
            for (int i = 0; i < K; ++i) on = on || act[i] == t;
            if (! on) view.share[t][b] = 0.0f;
        }
    }

    // Cross：每條軌道的頻譜輪廓往「其他軌道的平均」靠（自己的細節、別人的形狀），整條的總能量不變
    float xg[kTracks][kBands + 1];
    const bool useCross = p.dealCross > 0.0f && K >= 2;
    if (useCross)
        for (int i = 0; i < K; ++i)
        {
            const int t = act[i];
            float cg[kBands + 1], e0 = 0.0f, e1 = 0.0f;
            for (int b = 0; b <= kBands; ++b)
            {
                float oth = 0.0f;
                for (int j = 0; j < K; ++j) if (act[j] != t) oth += bandE[act[j]][b];
                oth /= (float) (K - 1);
                // 自己的能量取「磨過的」和「這一格的」比較大的那個：聲音突然出現時不會被還沒跟上的舊數字放大
                const float self = std::max (bandE[t][b], bandNow[t][b]);
                const float ratio = std::clamp ((oth + 1.0e-9f) / (self + 1.0e-9f), 1.0e-3f, 1.0e3f);
                cg[b] = std::pow (ratio, 0.5f * p.dealCross);
                e0 += bandE[t][b]; e1 += bandE[t][b] * cg[b] * cg[b];
            }
            const float nrm = e1 > 1.0e-12f ? std::sqrt (e0 / e1) : 1.0f;
            for (int b = 0; b <= kBands; ++b) xg[t][b] = std::min (8.0f, cg[b] * nrm);   // 連正規化算進去最多 +18 dB（再多只是把底噪抬出來）
        }
    // Smear：份掉下來的時候，慢慢掉的那份和現在的份差多少 = 尾巴有多大聲
    float tail[kTracks][kBands + 1] = {};
    const float smRel = p.dealSmear > 0.0f ? (float) std::exp (-(double) kHop / (sr * (0.1 + 2.9 * (double) p.dealSmear))) : 0.0f;
    // Smear 關著、這條軌道沒在播、或跳了位置：把留著的東西清掉，不然重開時會噴出舊聲音
    for (int t = 0; t < kTracks; ++t)
    {
        bool on = p.dealSmear > 0.0f && ! dealJump;
        if (on) { on = false; for (int i = 0; i < K; ++i) on = on || act[i] == t; }
        if (! on && smearLive[t])
        {
            smearLive[t] = false;
            for (auto& v : gainSlow[t]) v = 0.0f;
            for (auto& ch : smearMag[t]) std::fill (ch.begin(), ch.end(), 0.0f);
        }
    }
    if (dealJump) smearRng = 12345u + (uint32_t) p.seed * 2654435761u;   // 從同一個位置開始播，尾巴的亂數也一樣
    if (p.dealSmear > 0.0f)
        for (int i = 0; i < K; ++i)
        {
            const int t = act[i];
            smearLive[t] = true;
            for (int b = 0; b < kBands; ++b)
            {
                // 用還沒乘 Cross 的份來算尾巴：Cross 的瞬間大增益不能被留住再乘上留住的頻譜（兩個峰值不同時，相乘會爆）
                gainSlow[t][b] = std::max (gain[t][b], gainSlow[t][b] * smRel);
                tail[t][b] = (gainSlow[t][b] - gain[t][b]) * p.dealSmear;
            }
        }
    if (useCross)
        for (int i = 0; i < K; ++i)
            for (int b = 0; b < kBands; ++b) gain[act[i]][b] *= xg[act[i]][b];
    static const auto kCS = [] { std::array<std::complex<float>, 256> a {}; for (int n = 0; n < 256; ++n) a[(size_t) n] = std::polar (1.0f, (float) (2.0 * kPi * n / 256.0)); return a; }();

    for (int c = 0; c < 2; ++c)
    {
        auto& A = acc[c];
        std::fill (A.begin(), A.end(), std::complex<float> {});
        for (int i = 0; i < K; ++i)
        {
            const int t = act[i];
            if (needSpec)
            {
                const auto& S = spec[t][c];
                auto& M = smearMag[t][c];
                for (int k = 0; k < kBins; ++k)
                {
                    const int b = binBand[(size_t) k];
                    const float f = binFrac[(size_t) k];
                    float g = gain[t][b] * (1.0f - f) + gain[t][b + 1] * f;
                    if (useSpace) g *= chg[c][t][b] * (1.0f - f) + chg[c][t][std::min (b + 1, kBands - 1)] * f;
                    A[(size_t) k] += S[(size_t) k] * g;
                    if (p.dealSmear > 0.0f)
                    {
                        // 留住這個頻率的大小，相位每次亂抽：聽起來是凍住又糊開的一片
                        const float mg = std::sqrt (std::norm (S[(size_t) k])) * (useCross ? xg[t][b] * (1.0f - f) + xg[t][b + 1] * f : 1.0f);
                        M[(size_t) k] = std::max (mg, M[(size_t) k] * smRel);
                        const float tg = tail[t][b] * (1.0f - f) + tail[t][b + 1] * f;
                        if (tg > 1.0e-6f) { smearRng = smearRng * 1664525u + 1013904223u; A[(size_t) k] += kCS[(size_t) (smearRng >> 24)] * (M[(size_t) k] * tg); }
                    }
                }
                continue;
            }
            const auto& ring = inRing[(size_t) t][(size_t) c];
            for (int n = 0; n < kFFT; ++n)
                work[(size_t) n] = { ring[(size_t) ((ringPos + n) % kFFT)] * window[(size_t) n], 0.0f };
            fft (work.data(), false);
            for (int k = 0; k < kBins; ++k)
            {
                const int b = binBand[(size_t) k];
                const float f = binFrac[(size_t) k];
                float g = gain[t][b] * (1.0f - f) + gain[t][b + 1] * f;
                if (useSpace) g *= chg[c][t][b] * (1.0f - f) + chg[c][t][std::min (b + 1, kBands - 1)] * f;
                A[(size_t) k] += work[(size_t) k] * g;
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

// 一個取樣點的 glitch。每種效果開關時用 2 ms 淡入淡出，不會爆音；全部關著時聲音原樣通過。
// 走到（或用手打到）第 n 格：套這一格的 glitch，開它的包絡。gateEndBeat = 門開到第幾拍。
void Engine::fireStep (const Params& p, int n, long long idx, double gateEndBeat, double bps)
{
    StepEnv e = p.step[n];
    if (idx >= 0)
    {
        // glitch 各排照自己的長度繞（跟 GATE 那排錯開，樣子就不會每圈一樣）
        auto at = [&] (int r) -> const StepEnv& { const int L = p.rowLen[r] > 0 ? std::min (p.rowLen[r], kSteps) : std::clamp (p.seqLen, 1, kSteps); return p.step[(int) (((idx % L) + L) % L)]; };
        e.rp = at (0).rp; e.lp = at (1).lp; e.hp = at (2).hp; e.bt = at (3).bt; e.sr = at (4).sr;
        // 機率：沒抽中 = 這一格整個當作空的
        if (e.prob < 0.999f && hash01 (p.seed, idx, 1234) >= e.prob) { e.on = false; e.rp = 0; e.lp = e.hp = e.bt = e.sr = false; }
    }
    // 包絡被 LFO／Macro 推：每一格在自己的值上被推
    if (seqEnvMod[0] != 0.0f) e.a = modValue (MSeqA, e.a, seqEnvMod[0]);
    if (seqEnvMod[1] != 0.0f) e.d = modValue (MSeqD, e.d, seqEnvMod[1]);
    if (seqEnvMod[2] != 0.0f) e.s = modValue (MSeqS, e.s, seqEnvMod[2]);
    if (seqEnvMod[3] != 0.0f) e.r = modValue (MSeqR, e.r, seqEnvMod[3]);
    onLP = e.lp; onHP = e.hp; onBT = e.bt; onSR = e.sr;
    if (! midiRp)
    {
        if (e.rp > 0)
        {
            rpActive = true;
            rpStart = rpW;
            rpCount = 0;
            rpSlice = std::clamp ((int) (std::max (1.0e-4, (double) p.seqBeats) / bps / kRpDiv[std::clamp (e.rp, 0, 4)]), 32, kRpLen / 2);
        }
        else if (rpActive) { rpActive = false; rpFade = 0.0f; }
    }
    // GATE 亮著的格子開門。GATE 沒亮、但有 glitch 的格子也開門（不然畫了聽不到）。
    if (idx < 0 || e.on || e.rp > 0 || e.lp || e.hp || e.bt || e.sr)   // 從包絡現在的高度接著往上，不會爆音
    {
        envStage = EnvAttack;
        envInc = 1.0 / (std::max (0.0005, (double) e.a) * sr);
        envDec = std::exp (-4.6 / (std::max (0.001, (double) e.d) * sr));
        envRel = std::exp (-4.6 / (std::max (0.001, (double) e.r) * sr));
        envSus = std::clamp ((double) e.s, 0.0, 1.0);
        envGateEnd = gateEndBeat;
    }
}

void Engine::glitch (float* x, const Params& p)
{
    const long long mask = kRpLen - 1;
    rpBuf[0][(size_t) (rpW & mask)] = x[0];
    rpBuf[1][(size_t) (rpW & mask)] = x[1];

    // 重複：第一段照常播（同時錄著），之後一直重播那一段；每段的頭尾很短地收一下
    if (rpActive)
    {
        const int k = rpCount % rpSlice;
        const float f = (float) std::min (64, rpSlice / 4);
        float g = std::min (1.0f, (float) (rpSlice - k) / f);
        if (rpCount >= rpSlice)
        {
            g = std::min (g, (float) (k + 1) / f);
            x[0] = rpBuf[0][(size_t) ((rpStart + k) & mask)] * g;
            x[1] = rpBuf[1][(size_t) ((rpStart + k) & mask)] * g;
        }
        else { x[0] *= g; x[1] *= g; }
        ++rpCount;
    }
    else if (rpFade < 1.0f)
    {
        x[0] *= rpFade; x[1] *= rpFade;
        rpFade += 1.0f / 64.0f;
    }
    ++rpW;

    auto smooth = [this] (double& m, bool on) { m += ((on ? 1.0 : 0.0) - m) * fxK; if (! on && m < 1.0e-4) m = 0.0; };
    smooth (mLP, onLP); smooth (mHP, onHP); smooth (mBT, onBT); smooth (mSR, onSR);

    auto filt = [] (const Biquad& q, double z[2][2], double v)
    {
        for (int k = 0; k < 2; ++k)   // 同一段跑兩次 = 24 dB
        {
            const double y = q.b0 * v + z[k][0];
            z[k][0] = q.b1 * v - q.a1 * y + z[k][1];
            z[k][1] = q.b2 * v - q.a2 * y;
            v = y;
        }
        return v;
    };
    for (int c = 0; c < 2; ++c)
    {
        if (mLP > 0.0) x[c] += (float) (mLP * (filt (gLP[0], zLP[c], x[c]) - x[c]));
        if (mHP > 0.0) x[c] += (float) (mHP * (filt (gHP[0], zHP[c], x[c]) - x[c]));
        if (mBT > 0.0)
        {
            const float q = std::exp2 (std::clamp (p.seqBits, 1.0f, 16.0f) - 1.0f);
            x[c] += (float) mBT * (std::round (x[c] * q) / q - x[c]);
        }
    }
    if (mSR > 0.0)
    {
        srPhase += std::clamp ((double) p.seqSR, 100.0, sr) / sr;
        if (srPhase >= 1.0) { srPhase -= std::floor (srPhase); srHold[0] = x[0]; srHold[1] = x[1]; }
        x[0] += (float) mSR * (srHold[0] - x[0]);
        x[1] += (float) mSR * (srHold[1] - x[1]);
    }
    else srPhase = 1.0;
}

// 鎖住：記下這一刻在歌的哪裡、每軌讀取頭在哪（之後跳位置才對得回來），把帶子最後一小段淡掉
void Engine::lockTape (double sec)
{
    recording = false;
    lockSec = sec;
    for (auto& s : st) s.lockRel = s.head - s.winStart;
    for (int k = 0; k < kRecFade && k < liveWritten; ++k)
        for (auto& c : liveBuf) c[(size_t) ((liveWritten - 1 - k) & (kLiveLen - 1))] *= (float) k / (float) kRecFade;
    view.tapeGen = view.tapeGen.load() + 1;
}

int Engine::copyTape (std::vector<float>& l, std::vector<float>& r, TapeAnchor& a) const
{
    const long long n = std::min ((long long) liveSpan, liveWritten);
    l.resize ((size_t) std::max (0LL, n)); r.resize (l.size());
    for (long long i = 0; i < n; ++i)
    {
        const size_t k = (size_t) ((liveWritten - n + i) & (kLiveLen - 1));
        l[(size_t) i] = liveBuf[0][k]; r[(size_t) i] = liveBuf[1][k];
    }
    a.sec = lockSec;
    for (int t = 0; t < kTracks; ++t) a.rel[t] = st[t].lockRel;
    return (int) n;
}

void Engine::setTape (const float* l, const float* r, int n, const TapeAnchor& a)
{
    n = std::clamp (n, 0, kLiveUse);
    std::copy (l, l + n, liveBuf[0].begin());
    std::copy (r, r + n, liveBuf[1].begin());
    liveWritten = n;
    liveSpan = std::max (64, n);
    recording = false;
    lockPending = false;
    recFade = kRecFade;
    lockSec = a.sec;
    for (int t = 0; t < kTracks; ++t) { st[t].lockRel = a.rel[t]; st[t].needsSeek = true; }
    for (auto& g : grains) g.active = false;
    const int per = kLiveLen / kLiveCols;   // 畫波形用的那一份也補上
    for (int c = 0; c * per < n; ++c)
    {
        float lo = 1.0f, hi = -1.0f;
        for (int i = c * per; i < std::min (n, (c + 1) * per); ++i) { const float m = 0.5f * (l[i] + r[i]); lo = std::min (lo, m); hi = std::max (hi, m); }
        view.liveMn[c & (kLiveCols - 1)] = lo; view.liveMx[c & (kLiveCols - 1)] = hi;
    }
    view.liveWritten = n;
    view.liveSpan = (float) liveSpan;
    view.liveRec = false;
}

void Engine::process (const Params& pin, const Transport& tr, float* outL, float* outR, int numSamples,
                      const float* inL, const float* inR)
{
    const double bps = tr.bpm / 60.0 / sr;
    const float* env = hannTable();

    // 軌道在「音檔」和「現場輸入」之間切換
    for (int t = 0; t < kTracks; ++t)
        if (pin.track[t].live != liveOn[t])
        {
            liveOn[t] = pin.track[t].live;
            if (liveOn[t])
            {
                Source s;
                s.ch[0] = liveBuf[0].data(); s.ch[1] = liveBuf[1].data();
                s.length = kLiveLen; s.sampleRate = sr; s.live = true; s.written = &liveWritten;
                eff[t] = s;
            }
            else eff[t] = src[t];
            st[t].needsSeek = true;
            st[t].fade = 0.0f;
            for (auto& g : grains)
                if (g.track == t) g.active = false;
        }

    // 錄音帶：長度跟著小節數和速度走（鎖住的時候不動）；鎖住和放開的那一刻把接縫磨掉
    if (pin.recOn) liveSpan = std::clamp ((double) pin.recBars * 240.0 / std::max (20.0, tr.bpm) * sr, 0.05 * sr, (double) kLiveUse);
    if (pin.recOn)
    {
        lockPending = false;
        if (! recording) { recording = true; recFade = 0; }
    }
    else if (recording && ! lockPending)
    {
        if (pin.recQuant) lockPending = true;   // 等小節線
        else lockTape (tr.seconds + (double) kFFT / sr);
    }
    view.liveSpan = (float) liveSpan;

    if (tr.jumped)
    {
        for (auto& s : st) { s.needsSeek = true; s.filtSnap = true; }
        for (auto& g : grains) g.active = false;

        // 序列：跳到格線上就馬上打這一格；跳到一格的中間就等下一格
        const double pos = tr.beat / std::max (1.0e-4, (double) pin.seqBeats);
        seqLast = pos - std::floor (pos) < 0.02 ? kNoStep : (long long) std::floor (pos);
        if (envStage != EnvIdle) envStage = EnvRelease;
        rpActive = false;
        lfoResync = true;
        grainResync = dealResync = true;
    }
    const double seqSmooth = 1.0 - std::exp (-1.0 / (0.005 * sr));

    const Params& p = mp;   // 迴圈裡用的都是 LFO 推過的參數
    int evNext = 0;
    for (int i = 0; i < numSamples; ++i)
    {
        // 頻譜處理會晚一個視窗才出聲，所以整個引擎提前一個視窗算，出來剛好對在拍子上
        const double beat = tr.beat + (double) (i + kFFT) * bps;
        const double sec = tr.seconds + (double) (i + kFFT) / sr;

        if (lockPending)   // 等到下一個小節線（四拍）才鎖
        {
            const double bo = tr.beat + (double) i * bps;
            if (std::floor (bo / 4.0) != std::floor ((bo - bps) / 4.0)) { lockTape (sec); lockPending = false; }
        }
        // 現場輸入先錄進緩衝，這個取樣點馬上就讀得到。鎖住的時候不寫。
        if (recording)
        {
            float a = inL != nullptr ? inL[i] : 0.0f, b = inR != nullptr ? inR[i] : a;
            if (recFade < kRecFade) { const float f = (float) recFade++ / (float) kRecFade; a *= f; b *= f; }
            const long long w = liveWritten & (kLiveLen - 1);
            liveBuf[0][(size_t) w] = a;
            liveBuf[1][(size_t) w] = b;
            const float m = 0.5f * (a + b);
            colLo = std::min (colLo, m); colHi = std::max (colHi, m);
            ++liveWritten;
            if ((liveWritten & (kLiveLen / kLiveCols - 1)) == 0)
            {
                const int col = (int) ((liveWritten / (kLiveLen / kLiveCols) - 1) & (kLiveCols - 1));
                view.liveMn[col] = colLo; view.liveMx[col] = colHi;
                colLo = 1.0f; colHi = -1.0f;
                view.liveWritten = liveWritten;
            }
        }

        if (ctlCount-- <= 0)
        {
            ctlCount = kCtlEvery - 1;
            applyMods (pin, beat, sec);
            control (p, beat, sec);
            if (p.seqOn)
            {
                designFilter (HighCut12, std::clamp ((double) p.seqLP, 30.0, 0.45 * sr), 1.0, 0.0, sr, gLP);
                designFilter (LowCut12, std::clamp ((double) p.seqHP, 20.0, 0.45 * sr), 1.0, 0.0, sr, gHP);
            }
            // 粒子疊太多層時把音量壓回來
            const double interval = p.grainSync ? (double) p.grainBeats / bps : sr / std::max (0.01, (double) p.grainHz);
            const double overlap = (double) p.grainSizeMs * 0.001 * sr / std::max (1.0, interval);
            grainGain = 1.0 / std::sqrt (std::max (1.0, overlap * 0.5));
            for (int t = 0; t < kTracks; ++t)
                if (st[t].needsSeek && eff[t].length >= 4) seek (t, p, sec);
        }

        float bus[kTracks][2] = {};

        if (p.grainOn)
        {
            for (int t = 0; t < kTracks; ++t)
            {
                auto& s = st[t];
                if (eff[t].length < 4) continue;
                if (p.track[t].count <= 0) { renderContinuous (t, bus[t]); continue; }   // Count 0：這條不切，當連續的底
                s.head += eff[t].live && recording ? s.rate - 1.0 : s.rate;
                if (s.head < s.winStart || s.head >= s.winStart + s.winLen)
                {
                    double rel = std::fmod (s.head - s.winStart, s.winLen);
                    if (rel < 0.0) rel += s.winLen;
                    s.head = s.winStart + rel;
                }
            }

            if (grainResync || p.grainSync != lastGrainSync) { grainAcc = sec * (double) p.grainHz; grainResync = false; lastGrainSync = p.grainSync; }
            else grainAcc += (double) p.grainHz / sr;
            const double g = p.grainSync ? beat / std::max (1.0e-4, (double) p.grainBeats) : grainAcc;
            const long long k = (long long) std::floor (g);
            if (k != lastGrainK)
            {
                lastGrainK = k;
                // 時間抖動：這一格不在格線上出，往後等一段（照 Seed 和格數抽，重播一樣）
                if (p.grainJitter > 0.001f) { grainWaitK = k; grainWaitAt = 0.97 * (double) (p.grainJitter * hash01 (p.seed, k, 7)); grainWaiting = true; }
                else { grainWaiting = false; spawnGrain (p, k); }
            }
            if (grainWaiting && g - (double) grainWaitK >= grainWaitAt) { grainWaiting = false; spawnGrain (p, grainWaitK); }

            for (auto& gr : grains)
            {
                if (! gr.active) continue;
                const auto& so = eff[gr.track];
                float w;
                if (gr.atk == 0.5f && gr.rel == 0.5f) w = env[(int) ((long long) gr.age * kEnvSize / gr.len)];
                else
                {   // 起頭和尾巴各自拉長或壓短，中間是平的（Attack 或 Release = 0 就是硬切）
                    const float u = (float) gr.age / (float) gr.len;
                    if (u < gr.atk) w = env[(int) (0.5f * u / gr.atk * (float) kEnvSize)];
                    else if (u > 1.0f - gr.rel) w = env[std::min (kEnvSize - 1, (int) ((0.5f + 0.5f * (u - (1.0f - gr.rel)) / gr.rel) * (float) kEnvSize))];
                    else w = 1.0f;
                }
                float l = read (so, 0, gr.pos), r = read (so, 1, gr.pos);
                if (gr.fType > 0)
                {
                    // 每顆粒子自己的濾波器；頻率可以跟著這顆的包絡開合（每 16 個取樣點更新一次）
                    if (gr.fEnv != 0.0f && (gr.age & 15) == 0)
                        gr.fG = (float) std::tan (kPi * std::clamp (std::exp2 ((double) (gr.fLog + gr.fEnv * w)), 20.0, 0.45 * sr) / sr);
                    const float a1 = 1.0f / (1.0f + gr.fG * (gr.fG + gr.fK)), a2 = gr.fG * a1, a3 = gr.fG * a2;
                    for (int c = 0; c < 2; ++c)
                    {
                        float& x = c == 0 ? l : r;
                        const float v3 = x - gr.fz[c][1], v1 = a1 * gr.fz[c][0] + a2 * v3, v2 = gr.fz[c][1] + a2 * gr.fz[c][0] + a3 * v3;
                        gr.fz[c][0] = 2.0f * v1 - gr.fz[c][0]; gr.fz[c][1] = 2.0f * v2 - gr.fz[c][1];
                        x = gr.fType == 1 ? v2 : gr.fType == 2 ? v1 : x - gr.fK * v1 - v2;
                    }
                }
                w *= gr.amp;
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
                if (eff[t].length >= 4) renderContinuous (t, bus[t]);
        }

        for (int t = 0; t < kTracks; ++t)
        {
            auto& s = st[t];
            const auto& tp = p.track[t];
            if (tp.fxType > 0) fx[t].process (tp.fxType, tp.fxAmt, tp.fxMix, bus[t][0], bus[t][1]);   // 先把頻譜撐開，再濾、再進發牌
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
                if (! std::isfinite (x))   // 濾波器算爆了：清掉重來，不要讓壞值一路流到輸出
                {
                    for (auto& z : s.z[c]) z[0] = z[1] = 0.0;
                    x = 0.0;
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

        // MIDI 音符：落在這個取樣點上的就現在做
        while (evNext < p.numEv && p.ev[evNext].offset <= i)
        {
            const auto ev = p.ev[evNext++];
            if (ev.kind == 0 && p.seqOn)
            {
                midiStep = std::clamp (ev.val, 0, kSteps - 1);
                view.seqStep = midiStep;
                fireStep (p, midiStep, -1, 1.0e300, bps);          // 按住 = 門一直開著，放開才收（空的格子用手打也開門）
            }
            else if (ev.kind == 1 && ev.val == midiStep)
            {
                midiStep = -1;
                if (envStage == EnvAttack || envStage == EnvDecay) envStage = EnvRelease;
                onLP = onHP = onBT = onSR = false;
                if (rpActive && ! midiRp) { rpActive = false; rpFade = 0.0f; }
            }
            else if (ev.kind == 2)
            {
                midiRp = true;
                rpActive = true;
                rpStart = rpW;
                rpCount = 0;
                rpSlice = std::clamp ((int) (std::max (1.0e-4, (double) p.seqBeats) / bps / kRpDiv[std::clamp (ev.val, 1, 4)]), 32, kRpLen / 2);
            }
            else if (ev.kind == 3 && midiRp)
            {
                midiRp = false;
                rpActive = false;
                rpFade = 0.0f;
            }
        }

        // 序列：照輸出的拍子走（不是提前算的那個拍子），所以每一下準準落在格線上
        seqMix += ((p.seqOn ? 1.0 : 0.0) - seqMix) * seqSmooth;
        if (p.seqOn)
        {
            const double beatOut = tr.beat + (double) i * bps;
            const double sb = std::max (1.0e-4, (double) p.seqBeats);
            long long idx = (long long) std::floor (beatOut / sb);
            double stepStart = (double) idx * sb, stepLen = sb;
            if (p.seqSwing > 0.001f)
            {   // Swing：兩格一組，第二格的起點往後推
                const double pair = beatOut / (2.0 * sb), base = std::floor (pair), split = 0.5 + 0.25 * (double) p.seqSwing;
                const bool second = pair - base >= split;
                idx = 2 * (long long) base + (second ? 1 : 0);
                stepStart = (base + (second ? split : 0.0)) * 2.0 * sb;
                stepLen = (second ? 1.0 - split : split) * 2.0 * sb;
            }
            if (idx != seqLast)
            {
                seqLast = idx;
                const int len = std::clamp (p.seqLen, 1, kSteps);
                const int n = (int) (((idx % len) + len) % len);
                view.seqStep = n;
                if (midiStep < 0)   // 手正按著一格的時候，序列先讓給手
                    fireStep (p, n, idx, stepStart + std::max (0.02, (double) (seqEnvMod[4] != 0.0f ? modValue (MSeqGate, p.step[n].gate, seqEnvMod[4]) : p.step[n].gate)) * stepLen, bps);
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
            onLP = onHP = onBT = onSR = false;
            if (rpActive && ! midiRp) { rpActive = false; rpFade = 0.0f; }
            midiStep = -1;
        }
        const float gate = (float) (1.0 - seqMix * (double) p.seqDepth * (1.0 - envLvl));

        float x[2] = { ola[0][(size_t) olaPos], ola[1][(size_t) olaPos] };
        if (p.seqOn || rpActive || rpFade < 1.0f || mLP > 0.0 || mHP > 0.0 || mBT > 0.0 || mSR > 0.0) glitch (x, p);
        float yl = x[0] * p.master * gate, yr = x[1] * p.master * gate;
        if (! std::isfinite (yl) || ! std::isfinite (yr)) yl = yr = 0.0f;
        outPk = std::max (outPk, std::max (std::abs (yl), std::abs (yr)));
        outL[i] = softClip (yl);
        outR[i] = softClip (yr);
        ola[0][(size_t) olaPos] = 0.0f;
        ola[1][(size_t) olaPos] = 0.0f;
        olaPos = (olaPos + 1) % kFFT;
    }
    view.seqEnv = (float) envLvl;
    view.liveRec = recording;
    view.liveWait = lockPending;
    if (outPk > view.outPeak.load (std::memory_order_relaxed)) view.outPeak = outPk;   // 介面讀完會歸零
    outPk = 0.0f;
    int active = 0;
    for (const auto& g : grains) active += g.active ? 1 : 0;
    view.grainsNow = active;
}
} // namespace nong
