#include "Engine.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace nong
{
namespace
{
const double kPi = 3.14159265358979323846;
const int kCtlEvery = 32;          // 每 32 個取樣點更新一次 LFO
const int kEnvSize = 2048;
const double kJitterHz = 6.0;      // Jitter 一秒換幾次方向
const int kTapeTail = 9600;       // 鎖住的帶子後面多留多長給接縫用（48k 約 0.2 秒）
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

// 四分之一圈的 sin（0..1 → 0..1），查表：粒子很多時每個取樣點都要算
struct QuarterSine
{
    float t[514];
    QuarterSine() { for (int i = 0; i < 514; ++i) t[i] = (float) std::sin (0.5 * kPi * std::min (512, i) / 512.0); }
    float operator() (float u) const { const float x = u * 512.0f; const int i = (int) x; return t[i] + (t[i + 1] - t[i]) * (x - (float) i); }
};
const QuarterSine kQSin;

// 交疊時新舊兩邊各多大聲。a：1 = 還沒開始，0 = 換完。
// 直線：兩邊是同一段聲音時音量才會平；不相干的兩段會在中間凹 3 dB，所以接口用等音量的（cos／sin），再照兩邊有多像修正。
inline void fadeGains (float a, bool pow, float inK, float rho, float& gi, float& go)
{
    if (! pow) { gi = 1.0f - a; go = a; return; }
    a = std::clamp (a, 0.0f, 1.0f);
    go = kQSin (a); gi = kQSin (std::min (1.0f, (1.0f - a) * inK));   // cos (x) = sin (90° - x)
    if (rho != 0.0f)
    {
        const float e = gi * gi + go * go, k = std::sqrt (e / std::max (0.05f, e + 2.0f * rho * gi * go));
        gi *= k; go *= k;
    }
}
} // namespace

ViewState::ViewState()
{
    for (int t = 0; t < kTracks; ++t)
    {
        playhead[t] = 0.0f; skipping[t] = false; levelDb[t] = 0.0f; winStart[t] = 0.0f; winLen[t] = 1.0f; level[t] = 0.0f; filtFreq[t] = 1000.0f;
        for (int b = 0; b < kBands; ++b) share[t][b] = 0.0f;
    }
    dealPhase = 0.0f;
    for (int t = 0; t < kTracks; ++t) ballSpin[t] = ballPull[t] = ballLfo[t] = 0.0f;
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
    for (int k = 0; k < kTapes; ++k) { tapeFrom[k] = 0; for (int i = 0; i < kLiveCols; ++i) { liveMn[k][i] = 0.0f; liveMx[k][i] = 0.0f; } }
    for (auto& v : tapeOf) v = -1;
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
    for (auto& f : lvl) f.prepare (sampleRate);
    for (auto& f : echo) f.prepare (sampleRate);
    room.prepare (sampleRate);
    for (auto& t : trk) for (auto& c : t) c.assign (kBins, {});
    for (auto& t : trkOla) for (auto& c : t) c.assign (kFFT, 0.0f);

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
    if (tape[0].ch[0] == nullptr || liveSr != sampleRate)
    {
        for (auto& k : tape) for (auto& c : k.ch) c.reset (static_cast<float*> (std::calloc ((size_t) kLiveLen, sizeof (float))));
        for (int k = 0; k < kTapes; ++k) { tapeOn[k] = false; tapeFrom[k] = 0; view.tapeFrom[k] = 0; }
        liveWritten = tapeEnd = 0;
        tailLeft = 0;
        liveSr = sampleRate;
    }
    for (auto& b : gb) for (auto& c : b.rp) c.assign (kRpLen, 0.0f);
    fxK = 1.0 - std::exp (-1.0 / (0.002 * sr));
    reset();
}

void Engine::reset()
{
    for (auto& tr : inRing)
        for (auto& c : tr) std::fill (c.begin(), c.end(), 0.0f);
    for (auto& c : ola) std::fill (c.begin(), c.end(), 0.0f);
    for (auto& g : grains) g.active = false;
    for (auto& s : st) { s.needsSeek = true; s.fade = 0.0f; s.gainL = s.gainR = 0.0f; s.filtSnap = true; s.filtX = 0.0f; s.cont = false; s.in = 1.0f; s.srcHold = 0; s.slip = 0.0; s.fPow = false; s.lsOk = false; }
    for (auto& x : tail) x.left = 0;
    started = wasGrain = false; grainTail = 0;
    ringPos = hopCount = olaPos = ctlCount = 0;
    lastGrainK = -1; lastGrain = -1; grainJumped = false;
    lfoResync = true;
    grainResync = dealResync = true;
    for (int t = 0; t < kTracks; ++t) { tapeOf[t] = -1; eff[t] = src[t]; }
    for (auto& r : bandE) for (auto& v : r) v = 0.0f;
    for (auto& r : bandNow) for (auto& v : r) v = 0.0f;
    for (auto& v : driftAcc) v = 0.0;
    orbit.reset();
    holdWas = holdJump = false;
    grainWaiting = false;
    smearStale = true;
    for (auto& f : fx) f.reset();
    for (auto& f : lvl) f.reset();
    for (auto& f : echo) f.reset();
    room.reset();
    for (int t = 0; t < kTracks; ++t) { sendOn[t] = false; sendDrain[t] = 0; dMix[t] = rMix[t] = 0.0f; for (auto& c : trkOla[t]) std::fill (c.begin(), c.end(), 0.0f); }
    rpActive = false; rpFade = 1.0f; rpW = 0;
    onLP = onHP = onBT = onSR = false;
    mLP = mHP = mBT = mSR = 0.0;
    for (auto& b : gb)
    {
        b.from = 0;
        for (auto& c : b.zLP) for (auto& k : c) k[0] = k[1] = 0.0;
        for (auto& c : b.zHP) for (auto& k : c) k[0] = k[1] = 0.0;
    }
    envStage = EnvIdle;
    envLvl = seqMix = 0.0;
    wetZ = 1.0;
    seqLast = kNoStep;
}

// Live 停了、聲音也淡完了：延遲、空間、粒子、還沒播完的全部清掉，下次開始才不會先冒出上一次的尾巴。
// 帶子和 LEVEL 學到的音量留著（不然每次開始的第一秒都會忽大忽小）
void Engine::hush()
{
    Leveler keep[kTracks];
    for (int t = 0; t < kTracks; ++t) keep[t] = lvl[t];
    reset();
    for (int t = 0; t < kTracks; ++t) lvl[t] = keep[t];
}

void Engine::setSource (int t, const Source& s)
{
    src[t] = s;
    if (tapeOf[t] >= 0) return;   // 正在用 Audio In：檔案先放著，不打斷正在響的
    letGo (t, true, true, false);
    if (tail[t].left > 0 || started) st[t].srcHold = swapLen() + 1;
    eff[t] = s;
    st[t].needsSeek = true;
    st[t].fade = 0.0f;
    ctlCount = 0;            // 下一個取樣點就用新來源的窗，不要拿舊的位置去讀新的檔
}

// 這條軌道現在的聲音要換掉：連續的那條記下來淡出、粒子各自淡完，接下來的淡入
// inLoop：在取樣迴圈裡叫的（這個取樣點的現場輸入已經寫進帶子了）；否則是在 block 開頭。差這一格就會多讀或少讀一個取樣點。
void Engine::letGo (int t, bool withTail, bool cutGrains, bool inLoop)
{
    auto& s = st[t];
    if (withTail && s.cont && ! s.needsSeek && eff[t].length >= 4)
    {
        auto& x = tail[t];
        const double rel = eff[t].live && recording ? 1.0 : 0.0;   // 沒鎖的帶子：位置是相對於一直在走的「現在」
        const double base = (eff[t].live ? (double) tapeEnd : 0.0) + (inLoop ? 0.0 : rel);
        x.s = eff[t];
        x.rate = s.rate * s.pitchRatio; x.head = base + s.head + s.slip + x.rate - rel;
        x.old = base + s.oldHead; x.oldRate = s.oldRate + rel;
        x.fade = s.fade; x.fadeLen = s.fadeLen; x.fPow = s.fPow; x.fInK = s.fInK; x.fRho = s.fRho; x.g = s.in >= 1.0f ? 1.0f : s.in * s.in * (3.0f - 2.0f * s.in);
        x.left = swapLen();
    }
    if (cutGrains)
        for (auto& g : grains)
            if (g.active && g.track == t) { if (g.cut > 0) continue; if (s.needsSeek) g.active = false; else g.cut = swapLen(); }
    if (started) s.in = 0.0f;
}

void Engine::renderTail (int t, float* out)
{
    auto& x = tail[t];
    float l = readOn (x.s, 0, x.head), r = readOn (x.s, 1, x.head);
    if (x.fade > 0.0f)
    {
        float gi, go;
        fadeGains (x.fade / x.fadeLen, x.fPow, x.fInK, x.fRho, gi, go);
        l = l * gi + readOn (x.s, 0, x.old) * go;
        r = r * gi + readOn (x.s, 1, x.old) * go;
        x.old += x.oldRate; x.fade -= 1.0f;
    }
    const float u = (float) x.left / (float) swapLen(), g = x.g * u * u * (3.0f - 2.0f * u);
    out[0] += l * g; out[1] += r * g;
    x.head += x.rate; --x.left;
}

float Engine::read (const Source& s, int c, double pos)
{
    if (s.live)   // 一圈一直在寫的緩衝：太新（還沒寫到）或太舊（已經被蓋掉）的地方都是靜音
    {
        const double newest = (double) *s.written;
        if (pos > newest - 3.0 || pos < newest - (double) (s.length - 8) || pos < (double) *s.from + 1.0) return 0.0f;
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

void findLoopEnds (Source& s)
{
    s.loopA = 0.0; s.loopB = 0.0;
    const int blk = (int) (0.05 * s.sampleRate);
    const int n = blk > 0 ? s.length / blk : 0;           // 50 ms 一格
    if (s.live || s.ch[0] == nullptr || n < 60) return;   // 不到 3 秒的不管
    std::vector<float> e ((size_t) n);
    for (int i = 0; i < n; ++i)
    {
        double x = 0.0;
        for (int c = 0; c < 2; ++c) for (int k = i * blk; k < (i + 1) * blk; ++k) x += (double) s.ch[c][k] * s.ch[c][k];
        e[(size_t) i] = (float) (x / (2.0 * blk));
    }
    const int edge = std::min (80, n / 5);                // 最長認到 4 秒、或整個檔的五分之一。更長的是慢慢長起來的音樂，不是淡入
    std::vector<float> body (e.begin() + edge, e.end() - edge);
    std::nth_element (body.begin(), body.begin() + (long) (body.size() / 10), body.end());
    const float low = body[body.size() / 10];             // 檔案中間「安靜的時候」有多大聲
    if (low < 1.0e-8f) return;                            // 中間本來就有靜音（-80 dB）：這是句子，不是一整片聲音
    auto quiet = [&] (int a, int b) { return e[(size_t) a] < 0.16f * low && e[(size_t) b] < 0.4f * low; };   // 最邊邊低 8 dB 以上，旁邊那格也低
    int a = 0, b = n;
    if (quiet (0, 1))         while (a < edge && e[(size_t) a] < low) ++a;
    if (quiet (n - 1, n - 2)) while (b > n - edge && e[(size_t) (b - 1)] < low) --b;
    if (a >= edge) a = 0;                                 // 安靜得太久：不是淡入，是內容
    if (b <= n - edge) b = n;
    if (a == 0 && b == n) return;
    s.loopA = (double) a * blk; s.loopB = b == n ? (double) s.length : (double) b * blk;
}

// ---------- 接口：窗尾接回窗頭 ----------
// 以前：直線淡接 30 ms，而且窗到檔尾時後面沒有東西可讀，舊的那邊是空白，所以聽起來像淡出再淡入。
// 現在：舊的走到盡頭就折回來繼續響；兩邊用等音量交疊；新的先偏幾毫秒，讓長音的波形對得上，不會互相抵消。

float Engine::readOn (const Source& s, int c, double pos) const
{
    double lo = 0.0, hi = (double) s.length - 1.001;
    if (s.live)
    {
        if (recording || tailLeft > 0) return read (s, c, pos);   // 還在寫：後面馬上就有東西
        lo = std::max ((double) *s.from + 2.0, (double) (liveWritten - s.length + 9));
        hi = (double) (liveWritten - tapeEnd > 2 * kRecFade ? liveWritten - kRecFade : tapeEnd) - 4.0;
    }
    if (pos < lo || pos > hi)
    {
        if (hi <= lo) return 0.0f;
        pos = pos < lo ? 2.0 * lo - pos : 2.0 * hi - pos;
        pos = std::clamp (pos, lo, hi);
    }
    return read (s, c, pos);
}

double Engine::wrapIn (int t, double rel) const
{
    const auto& s = st[t];
    double x = std::fmod (rel - s.winStart, s.winLen);
    if (x < 0.0) x += s.winLen;
    return s.winStart + x;
}

// 找新的那邊要偏多少（最多 ±6 ms），在交疊正中間（at 個取樣點之後）兩邊的波形最接得上；順便量兩邊有多像
void Engine::align (const Source& so, double base, double from, double to, double rate, double at, Seam& q) const
{
    constexpr int kSeg = 360, kLag = 72;                 // 12 kHz 看 30 ms，前後各找 6 ms
    float a[kSeg], b[kSeg + 2 * kLag];
    const double d = rate * sr / 12000.0, a0 = base + from + rate * at - d * (kSeg / 2), b0 = base + to + rate * at - d * (kSeg / 2 + kLag);
    float ea = 1.0e-9f;
    for (int i = 0; i < kSeg; ++i) { const double x = a0 + d * i; a[i] = readOn (so, 0, x) + readOn (so, 1, x); ea += a[i] * a[i]; }
    for (int i = 0; i < kSeg + 2 * kLag; ++i) { const double x = b0 + d * i; b[i] = readOn (so, 0, x) + readOn (so, 1, x); }
    float eb = 1.0e-9f, best = -9.0f, bestQ = 0.0f, zero = 0.0f;
    for (int i = 0; i < kSeg; ++i) eb += b[i] * b[i];
    int bestL = 0;
    for (int l = 0; l <= 2 * kLag; ++l)
    {
        float c = 0.0f;
        for (int i = 0; i < kSeg; ++i) c += a[i] * b[l + i];
        const float v = c / std::sqrt (ea * std::max (1.0e-9f, eb)), pen = v - 0.1f * (float) std::abs (l - kLag) / (float) kLag;
        if (l == kLag) zero = v;
        if (pen > best) { best = pen; bestQ = v; bestL = l - kLag; }
        if (l < 2 * kLag) eb += b[l + kSeg] * b[l + kSeg] - b[l] * b[l];
    }
    if (best < zero + 0.15f) { bestL = 0; bestQ = zero; }   // 差不多就不要動
    q.slip = d * bestL;
    q.rho = std::clamp (bestQ, -0.3f, 1.0f);
}

// 這個接口該怎麼接。from：舊的從哪裡繼續走；to：新的從哪裡開始；want：最長交疊幾個取樣點
Engine::Seam Engine::makeSeam (const Source& so, double base, double from, double to, double rate, double want, bool isLoop) const
{
    Seam q;
    q.len = std::max (16.0, want);
    if (std::abs (rate) < 1.0e-4 || want < 0.0299 * sr || (so.live && tailLeft > 0)) return q;
    const double f0 = base + from, t0 = base + to, h = rate > 0.0 ? 1.0 : -1.0;
    if (isLoop)
    {
        // 本來就剪得剛好的 loop：頭尾的波形直接連得起來、兩邊一樣大聲 → 不要多此一舉
        const double fa = f0 - (rate > 0.0 ? 1.0 : 0.0), tb = t0 - (rate > 0.0 ? 0.0 : 1.0);
        bool ok = true;
        float ef = 1.0e-9f, et = 1.0e-9f;
        for (int c = 0; c < 2 && ok; ++c)
        {
            const float a1 = readOn (so, c, fa), a2 = readOn (so, c, fa - h), b1 = readOn (so, c, tb), b2 = readOn (so, c, tb + h);
            float md = 0.0f;
            for (int i = 0; i < 32; ++i) md += std::abs (readOn (so, c, fa - h * i) - readOn (so, c, fa - h * (i + 1))) + std::abs (readOn (so, c, tb + h * i) - readOn (so, c, tb + h * (i + 1)));
            md /= 64.0f;
            ok = md > 1.0e-6f && std::abs (b1 - (2.0f * a1 - a2)) < 1.5f * md && std::abs ((b2 - b1) - (a1 - a2)) < 1.5f * md;
            for (int i = 0; i < 100; ++i) { const float x = readOn (so, c, fa - h * i * 0.0002 * sr), y = readOn (so, c, tb + h * i * 0.0002 * sr); ef += x * x; et += y * y; }
        }
        if (ok && ef < 4.0f * et && et < 4.0f * ef) { q.len = 64.0; q.pow = false; q.tight = true; return q; }
    }
    // 接口上有一下重音：舊的在它自己的下一下之前收完，新的在第一下之前就要全開，不然鼓點會被磨軟
    constexpr int kMax = 20, kPts = 40;
    const int n = std::clamp ((int) (want / (0.01 * sr)), 3, kMax);
    float eo[kMax], en[kMax];
    for (int i = 0; i < n; ++i)
    {
        float x = 0.0f, y = 0.0f;
        for (int k = 0; k < kPts; ++k)
        {
            const double at = rate * ((double) i + (double) k / kPts) * 0.01 * sr;
            for (int c = 0; c < 2; ++c) { const float u = readOn (so, c, f0 + at), v = readOn (so, c, t0 + at); x += u * u; y += v * v; }
        }
        eo[i] = x + 1.0e-7f; en[i] = y + 1.0e-7f;
    }
    auto onset = [&] (const float* e) -> double
    {
        float late = 0.0f, mx = 0.0f; int m = 0;
        for (int i = n / 2; i < n; ++i) { late += e[i]; ++m; }
        for (int i = 0; i < n; ++i) mx = std::max (mx, e[i]);
        const float head = n > 6 ? (e[0] + e[1] + e[2]) / 3.0f : e[0];
        if (head > 6.0f * late / (float) std::max (1, m)) return 0.005 * sr;
        float sum = e[0];
        for (int i = 1; i < n; ++i) { if (e[i] > 6.0f * sum / (float) i && e[i] > 0.25f * mx) return 0.01 * sr * i; sum += e[i]; }
        return want;
    };
    const double out = std::min (want, onset (eo)), in = std::min (out, onset (en));
    q.len = std::max (16.0, out);
    q.inK = (float) (out / std::max (16.0, in));
    if (in >= out && out >= 0.0299 * sr) align (so, base, from, to, rate, 0.5 * out, q);
    return q;
}

// 窗的接口（尾接頭；倒著播 = 頭接尾）。窗和速度沒變，答案就一樣，記著不重算。
const Engine::Seam& Engine::loopSeam (int t, const Params& p)
{
    auto& s = st[t];
    const auto& so = eff[t];
    const bool grain = isGrain (p, t), tidy = grain && s.coh > 0.5f;
    const double rate = grain && ! tidy ? s.pitchRatio * so.sampleRate / sr : grain ? s.rate : s.rate * s.pitchRatio;
    const double base = so.live ? (double) tapeEnd : 0.0, size = grain ? (double) p.grainSizeMs * 0.001 * sr : 0.0;
    const double key[6] = { s.winStart, s.winLen, rate, base, size, tidy ? 1.0 : 0.0 };
    if (s.lsOk && s.lsSrc == so.ch[0] && std::memcmp (key, s.lsKey, sizeof (key)) == 0) return s.ls;
    const double e = s.winStart + s.winLen, from = rate > 0.0 ? e : s.winStart, to = rate > 0.0 ? s.winStart : e;
    const double period = s.winLen / std::max (1.0e-4, std::abs (rate));
    const bool atEnd = rate > 0.0 && e >= (so.live ? 0.0 : (double) so.length) - 2.0;
    if (tidy && ! atEnd)
    {   // 窗後面還有聲音：上一批粒子會自己讀過去、自己淡完，這裡只要把下一批對齊
        s.ls = Seam();
        align (so, base, from, to, rate, 0.5 * size, s.ls);
    }
    else
    {
        s.ls = makeSeam (so, base, from, to, rate, std::clamp (0.25 * period, 0.03 * sr, (grain && ! tidy ? 0.04 : 0.2) * sr), true);
        if (grain && ! tidy) { s.ls.slip = 0.0; s.ls.rho = 0.0f; }
    }
    s.lsSrc = so.ch[0];
    std::memcpy (s.lsKey, key, sizeof (key));
    s.lsOk = ! (so.live && tailLeft > 0);
    return s.ls;
}

void Engine::beginFade (int t, double old, double oldRate, const Seam& q)
{
    auto& s = st[t];
    s.oldHead = old; s.oldRate = oldRate;
    s.fadeLen = (float) std::max (16.0, q.len); s.fade = s.fadeLen;
    s.fPow = q.pow; s.fInK = q.inK; s.fRho = q.rho;
}

void Engine::beginFade (int t, double old, double oldRate, double len)
{
    Seam q; q.len = len; q.pow = false;
    beginFade (t, old, oldRate, q);
}

// 跳過去的地方就是現在的地方（差不到 10 ms）：不用再接一次，照現在讀的位置走
bool Engine::sameSpot (int t, double old, double rate)
{
    auto& s = st[t];
    if (std::abs (old - s.head) > 0.01 * sr * std::abs (rate)) return false;
    s.slip = old - s.head;
    return true;
}

void Engine::turnGen (int t, const Params& p, double old, bool mayAlign)
{
    auto& s = st[t];
    ++s.gen;
    s.slip = 0.0; s.genRho = 0.0f;
    if (! mayAlign || s.coh <= 0.5f) return;
    Seam q;
    align (eff[t], eff[t].live ? (double) tapeEnd : 0.0, old, s.head, s.rate, 0.5 * p.grainSizeMs * 0.001 * sr, q);
    s.slip = q.slip; s.genRho = q.rho;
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
    { "grainSize", "Grain Size",    5.0f,     10000.0f, 4.0f,    true  },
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
    { "lvlAmt",    "Level Amount",  0.0f,     1.0f,     0.5f,    false },
    { "dlyMs",     "Delay Time",    10.0f,    2000.0f,  3.0f,    true  },
    { "dlyFb",     "Delay Feedback", 0.0f,    1.0f,     0.5f,    false },
    { "dlyMix",    "Delay",         0.0f,     1.0f,     0.5f,    false },
    { "revMix",    "Reverb",        0.0f,     1.0f,     0.5f,    false },
    { "revDecay",  "Reverb Decay",  0.2f,     20.0f,    3.0f,    true  },
    { "revTone",   "Reverb Tone",   0.0f,     1.0f,     0.5f,    false },
    { "spin",      "Spin",          -2.0f,    0.75f,    1.0f,    false },
    { "dealRoam",  "Roam",          0.0f,     1.0f,     0.5f,    false },
    { "dealPull",  "Interplay",     0.0f,     1.0f,     1.0f,    false },
    { "dealKick",  "Kick",          0.0f,     1.0f,     0.5f,    false },
    { "seqWet",    "Seq Mix",       0.0f,     1.0f,     1.0f,    false },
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
    bool solo = false;
    for (const auto& d : in.track) solo = solo || d.solo;
    for (int t = 0; t < kTracks; ++t)
    {
        homePhase[t] = in.track[t].phase;
        if (solo) mp.track[t].mute = ! in.track[t].solo;
    }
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
        push (MFxAmt, d.fxAmt, t); push (MFxMix, d.fxMix, t); push (MFiltGain, d.filtGain, t); push (MSpin, d.spin, t);
        push (MLevelAmt, d.levelAmt, t); push (MDlyMs, d.dlyMs, t); push (MDlyFb, d.dlyFb, t); push (MDlyMix, d.dlyMix, t); push (MRevMix, d.revMix, t);
        // 沒鎖的 Audio In：窗貼著「現在」的話，長度被推時動的是左邊，右邊還是現在（不然一推就變成在聽過去）
        if (d.live && recording && m[MLength][t] != 0.0f && in.track[t].start + in.track[t].length >= 0.999f) d.start += in.track[t].length - d.length;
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
    push (MRevDecay, mp.revDecay); push (MRevTone, mp.revTone);
    push (MDealListen, mp.dealListen); push (MDealCross, mp.dealCross); push (MDealDrift, mp.dealDrift); push (MDealSmear, mp.dealSmear); push (MDealSpace, mp.dealSpace);
    push (MRoam, mp.dealRoam); push (MInterplay, mp.dealPull); push (MKick, mp.dealKick); push (MSeqWet, mp.seqWet);
    if (m[MMaster][0] != 0.0f) mp.master = std::min (2.0f, mp.master * std::pow (10.0f, m[MMaster][0] * modSpec (MMaster).span / 20.0f));
}

static bool retrigAt (const TrackParams& tp, double beat, double sec, double bpm, long long& k, double& elapsed);
// 每 32 個取樣點：算每軌實際的窗、速度、濾波器（參數已經被 LFO 推過了）
void Engine::control (const Params& p, double beat, double sec)
{
    for (int t = 0; t < kTracks; ++t)
    {
        const auto& tp = p.track[t];
        auto& s = st[t];
        const auto& so = eff[t];
        if (so.length < 4) { view.level[t] = 0.0f; view.skipping[t] = false; continue; }

        // 現場輸入：窗和讀取頭用「離錄音帶最新的地方多遠」來算（0 = 最新，-liveSpan = 最舊），窗的右邊 = 比較新
        const double L = so.live ? liveSpan : (double) so.length;
        double len = (double) tp.length;
        len = std::clamp (len, std::min (1.0, 0.002 * so.sampleRate / L), 1.0);
        double start = (double) tp.start;
        start = std::clamp (start, 0.0, 1.0 - len);
        const double oldStart = s.winStart;
        s.winStart = start * L - (so.live ? L : 0.0);
        s.winLen = std::max (8.0, len * L);
        {
            // 檔案自己的淡入淡出不算在 loop 裡。一樣長的檔多半是同一次錄的，要剪就一起剪，不然幾條會互相跑掉
            double fa = 0.0, fb = 0.0;
            bool any = false, off = so.live;
            for (int u = 0; u < kTracks && ! off; ++u)
            {
                const auto& o = eff[u];
                if (o.live || o.length != so.length || o.sampleRate != so.sampleRate) continue;
                off = ! p.track[u].skipFades;
                if (o.loopB <= 0.0) continue;
                fa = any ? std::max (fa, o.loopA) : o.loopA; fb = any ? std::min (fb, o.loopB) : o.loopB;
                any = true;
            }
            if (off || ! any) fa = fb = 0.0;
            const double a = std::max (s.winStart, fa), b = std::min (s.winStart + s.winLen, fb);
            const bool cut = fb > 0.0 && b - a > 0.5 * s.winLen && b - a < s.winLen;   // 窗就是開在那一小段上的話，照他開的
            if ((cut || s.cut) && (fa != s.fa || fb != s.fb) && ! s.needsSeek)
            {   // 邊界換了（開關、旁邊載了同一次錄的檔）：重新對到歌的位置，幾條才會還在一起
                const bool busy = s.cont && s.fade > 0.0f;
                if (busy) letGo (t, true, false, true);
                s.soft = ! busy; s.needsSeek = true;
            }
            s.fa = fa; s.fb = fb; s.cut = cut;
            if (cut) { s.winStart = a; s.winLen = b - a; }
        }
        // 粒子模式：窗移到哪，讀取頭跟到哪。所以拖窗、或用 LFO 推位置，就是在刷這段聲音。
        if (isGrain (p, t) && ! s.needsSeek) s.head += s.winStart - oldStart;
        s.rate = (double) tp.speed * so.sampleRate / sr;
        s.pitchRatio = std::pow (2.0, (double) tp.pitch / 12.0);
        float tidy = 0.0f;
        if (isGrain (p, t) && s.rate > 0.0 && p.grainPitchRnd < 0.01f && p.grainRev <= 0.0f && s.winLen / s.rate >= (double) p.grainSizeMs * 0.001 * sr)
        {   // 相鄰兩顆讀的時刻差多少（毫秒以下才算整齊）
            const double gap = p.grainSync ? (double) p.grainBeats * 60.0 / std::max (1.0, bpmNow) : 1.0 / std::max (0.01, (double) p.grainHz);
            tidy = (float) std::clamp (1.0 - (std::abs ((double) tp.speed - s.pitchRatio) * gap + p.sprayMs * 0.001) / 0.0003, 0.0, 1.0);
        }
        s.coh = s.needsSeek ? tidy : s.coh + 0.08f * (tidy - s.coh);   // 補的音量不能一格一格跳
        if (s.coh < 1.0e-3f) s.coh = 0.0f;

        // 沒鎖：讀取頭貼著「現在」（窗的右緣）。粒子直接跟；連續的在 renderContinuous 裡用淡接跟。
        if (so.live && recording && ! s.needsSeek)
        {
            const bool grain = isGrain (p, t);
            if (s.toNow)
            {
                s.head = nowSpot (t, grain);
                s.fadeLen = (float) std::max (16.0, 0.01 * sr); s.fade = grain ? 0.0f : s.fadeLen; s.fPow = false; s.slip = 0.0;
            }
            else if (grain && std::abs (s.rate - 1.0) < 1.0e-4) s.head = nowSpot (t, true);
        }
        s.toNow = false;

        // 濾波器：頻率（含 LFO）、Q、增益都稍微平滑，轉的時候不會有階梯聲
        if (tp.filtType != s.filtType && s.filtX <= 0.0f)
        {
            if (! s.needsSeek && started)   // 正在響：舊的那一組留著淡出
            {
                std::copy (std::begin (s.bq), std::end (s.bq), std::begin (s.bqOld));
                std::memcpy (s.zOld, s.z, sizeof (s.z));
                s.stagesOld = s.stages; s.filtX = 1.0f;
            }
            s.filtType = tp.filtType; s.filtSnap = true;
        }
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

        // Retrig：到了時間就跳回窗的開頭（倒著播 = 窗尾），舊位置 5 ms 淡出
        {
            long long k = 0; double el = 0.0;
            const bool rt = retrigAt (tp, beat, sec, bpmNow, k, el);
            if (! s.needsSeek && ! (so.live && recording) && ((rt && k != s.retrigK) || tp.cueSerial != s.cueSerial))
            {
                const bool cue = tp.cueSerial != s.cueSerial;
                const double oldHead = s.head, oldSlip = s.slip, old = oldHead + oldSlip, rate = s.rate * s.pitchRatio;
                const float left = s.fade;
                seek (t, p, sec, beat);
                if (isGrain (p, t)) { if (cue || ! sameSpot (t, old, s.rate)) turnGen (t, p, old, ! cue); }
                else if (! cue && sameSpot (t, old, rate)) s.fade = left;   // 窗剛好跟重播一樣長：人已經在那裡了，不要再接一次
                else if (left > 0.0f)
                {   // 上一次還沒接完：整個混好的聲音一起 10 ms 換掉
                    const double now = s.head;
                    s.head = oldHead; s.slip = oldSlip; s.fade = left;
                    letGo (t, true, false, true);
                    s.head = now; s.slip = 0.0; s.fade = 0.0f;
                }
                else
                {
                    // 半秒以內的 Retrig 是節奏，要俐落；一小節、兩小節的是 loop，接口要自然
                    const double T = tp.retrigBeats > 0.0f ? (double) tp.retrigBeats * 60.0 / std::max (1.0, bpmNow) : (double) tp.retrigMs * 0.001;
                    if (cue || T <= 0.51) beginFade (t, old, rate, 0.005 * sr);
                    else
                    {
                        const Seam q = makeSeam (so, so.live ? (double) tapeEnd : 0.0, old, s.head, rate, std::min (0.2, 0.05 * T) * sr, false);
                        beginFade (t, old, rate, q); s.slip = q.slip;
                    }
                }
            }
            s.retrigK = k; s.cueSerial = tp.cueSerial;
        }
        view.winStart[t] = (float) ((s.winStart + (so.live ? L : 0.0)) / L);
        view.winLen[t] = (float) (s.winLen / L);
        view.skipping[t] = s.cut;
        view.playhead[t] = (float) ((s.head + (so.live ? L : 0.0)) / L);
        view.level[t] = s.peak;
        s.peak *= 0.85f;
    }
    (void) sec; (void) beat;
}

// 位置不連續時，把讀取頭放到「從頭播到現在應該在的地方」，這樣同一小節每次都一樣
// Retrig：現在是第幾次、這一次已經播了幾秒。沒開回傳 false。
static bool retrigAt (const TrackParams& tp, double beat, double sec, double bpm, long long& k, double& elapsed)
{
    if (tp.retrigBeats > 0.0f)
    {
        const double pb = (double) tp.retrigBeats, q = std::floor (beat / pb + 1.0e-9);
        k = (long long) q; elapsed = std::max (0.0, beat - q * pb) * 60.0 / std::max (1.0, bpm); return true;
    }
    if (tp.retrigBeats < 0.0f)
    {
        const double ps = std::max (0.005, (double) tp.retrigMs * 0.001), q = std::floor (sec / ps + 1.0e-9);
        k = (long long) q; elapsed = std::max (0.0, sec - q * ps); return true;
    }
    return false;
}

void Engine::seek (int t, const Params& p, double sec, double beat)
{
    auto& s = st[t];
    const double old = s.head + s.slip;
    s.fade = 0.0f;
    s.slip = 0.0;
    s.needsSeek = false;
    const bool soft = s.soft;
    s.soft = false;
    if (eff[t].live && recording) { s.head = nowSpot (t, isGrain (p, t)); return; }   // 沒鎖：從現在開始。鎖住之後就跟音檔一樣算。
    const double perSec = s.rate * (isGrain (p, t) ? 1.0 : s.pitchRatio) * sr;
    // 鎖住的帶子：從鎖住那一刻的位置接著算，停了再播也還是對在同一拍上
    const auto& tp = p.track[t];
    // cue 點：按下 cue 的那一刻在 cue 點上，之後照速度往下走（到窗尾一樣繞回窗的開頭）
    const bool cued = tp.cuePos >= 0.0f || tp.cueAt != 0.0;
    double cueRel = 0.0;
    if (tp.cuePos >= 0.0f)
    {
        const double L = eff[t].live ? liveSpan : (double) eff[t].length;
        cueRel = std::clamp ((double) tp.cuePos * L - (eff[t].live ? L : 0.0) - s.winStart, 0.0, std::max (0.0, s.winLen - 1.0));
    }
    double rel = eff[t].live && ! cued ? std::fmod (s.lockRel + (sec - lockSec) * perSec, s.winLen) : std::fmod (cueRel + (sec - tp.cueAt) * perSec, s.winLen);
    double el = 0.0;
    if (retrigAt (tp, beat, sec, bpmNow, s.retrigK, el)) rel = std::fmod (cueRel + el * perSec, s.winLen);   // 從這一次重播的開頭（cue 點）算
    if (rel < 0.0) rel += s.winLen;
    s.head = s.winStart + rel;
    if (! soft) return;
    // 歌跳了位置（Live 的 loop 回頭也是）：跟窗的接口一樣接
    const double rate = perSec / sr;
    if (isGrain (p, t)) { if (! sameSpot (t, old, rate)) turnGen (t, p, old, true); }
    else if (std::abs (rate) < 1.0e-4) beginFade (t, old, rate, 0.01 * sr);
    else if (! sameSpot (t, old, rate))
    {
        const Seam q = makeSeam (eff[t], eff[t].live ? (double) tapeEnd : 0.0, old, s.head, rate, 0.1 * sr, false);
        beginFade (t, old, rate, q); s.slip = q.slip;
    }
}

// 沒鎖的時候讀取頭該在哪：窗的右緣。連續播放又比原速快的，要退一段，不然馬上就追過現在。
static double pitchSpan (double adv, double sr) { return std::max (0.06, 0.03 * adv) * sr; }

double Engine::nowSpot (int t, bool grain) const
{
    const auto& s = st[t];
    const double now = s.winStart + std::max (0.0, s.winLen - 8.0);
    const double adv = grain ? s.rate - 1.0 : s.rate * s.pitchRatio - 1.0;
    if (grain || adv < 1.0e-4) return now;
    return std::abs (s.rate - 1.0) < 1.0e-4 ? now - pitchSpan (adv, sr) : s.winStart;   // 只動 Pitch：貼著現在；動了 Speed：從窗頭追上來
}

// 移調時每隔幾十毫秒要跳一次。跳到波形對得上的地方，淡接才不會一下大一下小。
double Engine::matchSpot (const Source& s, double from, double to, int back) const
{
    constexpr int kMaxSeg = 4096;
    float ref[kMaxSeg], cand[2 * kMaxSeg];
    const int seg = std::min (kMaxSeg, (int) (0.01 * sr));
    back = std::min (back, kMaxSeg);
    const long long f0 = tapeEnd + (long long) from - seg, c0 = tapeEnd + (long long) to - back - seg, m = kLiveLen - 1;
    if (f0 < 1 || c0 < 1) return to;
    for (int i = 0; i < seg; ++i) ref[i] = s.ch[0][(size_t) ((f0 + i) & m)] + s.ch[1][(size_t) ((f0 + i) & m)];
    for (int i = 0; i < seg + back; ++i) cand[i] = s.ch[0][(size_t) ((c0 + i) & m)] + s.ch[1][(size_t) ((c0 + i) & m)];
    const int si = std::max (1, (int) (sr / 16000.0)), sj = std::max (1, (int) (sr / 24000.0));
    double best = 0.0; int bestJ = back;
    for (int j = back; j >= 0; j -= sj)
    {
        float c = 0.0f, e = 1.0e-9f;
        for (int i = 0; i < seg; i += si) { c += ref[i] * cand[j + i]; e += cand[j + i] * cand[j + i]; }
        const double q = c > 0.0f ? (double) c * c / e : 0.0;
        if (q > best * 1.0001) { best = q; bestJ = j; }
    }
    return to - (double) (back - bestJ);
}

void Engine::renderContinuous (int t, float* out)
{
    auto& s = st[t];
    const auto& so = eff[t];
    const double rate = s.rate * s.pitchRatio;
    if (std::abs (rate) < 1.0e-4) { out[0] = out[1] = 0.0f; return; }

    // 現場輸入：緩衝自己每個取樣點往前一格，所以原速播放時讀取頭相對於「現在」是不動的
    const bool liveNow = so.live && recording;
    double adv = liveNow ? rate - 1.0 : rate;
    const double base = so.live ? (double) tapeEnd : 0.0;
    if (liveNow && std::abs (s.rate - 1.0) < 1.0e-4)
    {
        // 沒鎖、Speed 沒動：一直改「現在」的聲音。讀取頭不離開窗的右緣；Pitch 用一小段來回跳著讀，跳的地方對齊波形。
        if (std::abs (adv) < 1.0e-4) adv = 0.0;
        s.head += adv;
        if (s.fade <= 0.0f)
        {
            const double now = s.winStart + std::max (0.0, s.winLen - 8.0), span = pitchSpan (adv, sr), fl = 0.015 * sr;
            bool jump = false;
            if (adv == 0.0)     jump = std::abs (s.head - now) > 1.0;
            else if (adv > 0.0) jump = s.head + adv * fl > now || s.head < now - 2.0 * span;
            else                jump = s.head < now - span || s.head > now;
            if (jump)
            {
                s.oldHead = s.head;
                s.oldRate = adv;
                s.head = adv == 0.0 ? now : matchSpot (so, s.head, adv > 0.0 ? now - span : now, (int) (0.012 * sr));
                s.fade = s.fadeLen = (float) fl;
                s.fPow = false;
            }
        }
    }
    else if (! liveNow && s.winLen / std::abs (rate) >= 0.06 * sr)
    {
        // 音檔、鎖住的帶子：走出窗外就接回另一頭（見「接口」）
        s.head += adv;
        const double e = s.winStart + s.winLen;
        if (s.head < s.winStart || s.head >= e)
        {
            if (s.fade > 0.0f)
            {   // 上一次還沒接完（窗正在被拖，或剛跳過位置）：剩下的 5 ms 內接完再說。head 照走，所以拍點不會跑掉
                const float left = std::min (s.fade, (float) (0.005 * sr)), a = s.fade / s.fadeLen;
                s.fadeLen = left / a; s.fade = left;
            }
            else
            {
                const double over = adv > 0.0 ? s.head - e : s.winStart - s.head, old = s.head + s.slip;
                Seam q;
                q.len = 0.03 * sr;
                if (over >= 0.0 && over <= std::abs (adv) * (1.0 + 0.006 * sr)) q = loopSeam (t, mp);   // 自己走到底的；不然就是窗被移走了
                s.head = wrapIn (t, s.head);
                s.slip = q.slip;
                beginFade (t, old, adv, q);
            }
        }
    }
    else
    {
        s.head += adv;
        // 走出窗外（走到底，或窗被移走了）→ 繞回窗內，舊位置淡出、新位置淡入，不會爆音
        double fl = std::min (0.03 * sr, 0.5 * s.winLen / std::abs (rate)), win = s.winLen;
        if (liveNow && adv > 0.0) { fl = std::min (0.03 * sr, 0.25 * s.winLen / adv); win = std::max (8.0, s.winLen - 8.0 - adv * fl); }   // 淡出的那段也不能追過現在
        if (s.head < s.winStart || s.head >= s.winStart + win)
        {
            if (s.fade > 0.0f && s.fadeLen > 16.5f)
            {   // 窗正在被推，上一次還沒接完：先在 5 ms 內接完，不要中途丟掉（會爆）
                const float left = std::min (s.fade, (float) (0.005 * sr)), a = s.fade / s.fadeLen;
                s.fadeLen = std::max (17.0f, left / a); s.fade = a * s.fadeLen;
            }
            else
            {
            s.oldHead = s.head + s.slip;
            s.oldRate = adv;
            double rel = std::fmod (s.head - s.winStart, win);
            if (rel < 0.0) rel += win;
            s.head = s.winStart + rel;
            s.slip = 0.0;
            s.fadeLen = (float) std::max (16.0, fl);
            s.fade = s.fadeLen;
            s.fPow = liveNow && fl >= 0.02 * sr; s.fInK = 1.0f; s.fRho = 0.0f;
            }
        }
    }

    const double at = base + s.head + s.slip;
    float l = readOn (so, 0, at), r = readOn (so, 1, at);
    if (s.fade > 0.0f)
    {
        float gi, go;
        fadeGains (s.fade / s.fadeLen, s.fPow, s.fInK, s.fRho, gi, go);
        l = l * gi + readOn (so, 0, base + s.oldHead) * go;
        r = r * gi + readOn (so, 1, base + s.oldHead) * go;
        s.oldHead += s.oldRate;
        s.fade -= 1.0f;
    }
    out[0] = l;
    out[1] = r;
}

// 第 k 格：照「幾配幾」決定這格給哪條軌道
void Engine::spawnGrain (const Params& p, long long k)
{
    lastGrain = -1;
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
    lastGrain = (int) (g - grains.data());
    g->src = so;
    g->active = true;
    g->cut = 0;
    g->track = t;
    g->gen = st[t].gen;
    g->xf = 0;
    g->calm = 0;
    g->loop = ! so.live || ! recording;
    g->pos = st[t].head + st[t].slip + (double) (hash01 (p.seed, k, 3) * 2.0f - 1.0f) * p.sprayMs * 0.001 * so.sampleRate;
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
    if (g->loop && (g->pos < (so.live ? -liveSpan : 0.0) || g->pos >= (so.live ? 0.0 : (double) so.length))) g->pos = wrapIn (t, g->pos);   // Spray 抽到檔外面：接到窗的另一頭
    double viewPos = g->pos / (double) so.length;
    if (so.live && ! recording) { viewPos = (g->pos + liveSpan) / liveSpan; g->pos += (double) tapeEnd; }
    else if (so.live)
    {
        // 這一格播完之前不能追過「現在」（還沒錄到），也不能掉到緩衝外面（已經被蓋掉）
        const double w = 1.0;   // 錄音帶自己每個取樣點往前多少
        const double hi = -8.0 - std::max (0.0, g->rate - w) * g->len;
        const double lo = -liveSpan + std::max (0.0, w - g->rate) * g->len + 8.0;
        const double rel = std::min (hi, std::max (lo, g->pos));
        viewPos = (rel + liveSpan) / liveSpan;
        g->pos = (double) tapeEnd + rel;
    }
    // 倒著播：從這一段的尾巴往回讀（讀到的是同一段聲音，所以上面算好的邊界照樣成立）
    if (p.grainRev > 0.0f && hash01 (p.seed, k, 6) < p.grainRev) { g->pos += g->rate * (double) (g->len - 1); g->rate = -g->rate; }
    if (g->loop)
    {
        const double b = so.live ? (double) tapeEnd : 0.0;
        if (g->pos - b >= (so.live ? 0.0 : (double) so.length)) g->pos = b + wrapIn (t, g->pos - b);
    }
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

int Engine::calmRun (const Grain& g) const
{
    double lo = 0.0, hi = (double) g.src.length - 3.0;
    if (g.src.live) { hi = (double) tapeEnd - 5.0; lo = std::max ((double) tapeEnd - liveSpan, std::max ((double) *g.src.from + 2.0, (double) (liveWritten - g.src.length + 10))); }
    const double room = g.rate > 0.0 ? hi - g.pos : g.pos - lo;
    return (int) std::clamp (room / std::max (1.0e-6, std::abs (g.rate)) - 2.0, 0.0, 1.0e6);
}

// 粒子讀到檔（帶子）的盡頭：接到窗的另一頭繼續讀
void Engine::turnGrain (Grain& g, const Params& p)
{
    const auto& so = eff[g.track];
    const double b = g.src.live ? (double) tapeEnd : 0.0, lo = g.src.live ? b - liveSpan : 0.0, hi = g.src.live ? b : (double) g.src.length;
    if (g.rate > 0.0 ? g.pos < hi : g.pos >= lo) return;
    if (g.src.ch[0] != so.ch[0] || g.src.length != so.length) return;   // 音檔已經換掉了：這顆正在淡出，折回來就好
    const auto& s = st[g.track];
    const double to = b + wrapIn (g.track, g.pos - b), period = s.winLen / std::max (1.0e-4, std::abs (g.rate));
    Seam q;
    q.len = 0.04 * sr;
    if (g.rate > 0.0 && b + s.winStart + s.winLen >= hi - 2.0) q = loopSeam (g.track, p);
    g.alt = g.pos;
    g.pos = to + q.slip;
    g.xfLen = g.xf = std::max (16, (int) std::min (q.len, 0.25 * period));
    g.xPow = q.pow; g.xInK = q.inK; g.xRho = q.rho;
    const double head = b + s.head + s.slip;
    g.gen = std::abs (g.pos - head) <= std::abs (g.alt - head) ? s.gen : s.gen + 1;   // 讀取頭可能差一個取樣點才繞回去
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
    const double turns = ph;
    ph += (double) p.dealOffset;
    view.dealPhase = (float) (ph - std::floor (ph));

    // 球自己動：每條軌道的相位 = 旋鈕的位置，減掉球現在離家多遠（球畫在 0.5 − 相位）
    double phase[kTracks];
    {
        Orbit::In q;
        for (int t = 0; t < kTracks; ++t)
        {
            q.home[t] = 0.5 - (double) p.track[t].phase;
            q.speed[t] = p.track[t].spin;
            for (int u = 0; u < kTracks; ++u) q.line[t][u] = p.dealLine[t][u];
        }
        q.roam = p.dealRoam; q.pull = p.dealPull; q.kick = p.dealKick;
        q.needle = ph; q.turns = turns; q.beat = beat;
        q.perBeat = p.dealSync ? 1.0 / std::max (0.01, (double) p.dealBeats) : (double) p.dealHz * 60.0 / std::max (1.0, bpmNow);
        q.backBeats = (double) p.dealBack;
        q.hold = p.dealHold; q.held = p.ballHeld; q.seed = p.seed;
        // HOLD 按著的時候歌跳了位置：球先不動，放開那一刻才對回去
        holdJump = p.dealHold && (holdJump || dealJump);
        q.jump = (dealJump && ! p.dealHold) || (holdWas && ! p.dealHold && (p.dealSync || holdWasJump));
        holdWas = p.dealHold; holdWasJump = holdJump;
        if (p.homeSerial != homeSeen) { homeSeen = p.homeSerial; orbit.goHome(); }
        orbit.frame (q);
        for (int t = 0; t < kTracks; ++t)
        {
            const double lfo = (double) homePhase[t] - (double) p.track[t].phase;
            phase[t] = (double) p.track[t].phase - orbit.spin[t] - orbit.off[t];
            view.ballSpin[t] = (float) (orbit.spin[t] - std::floor (orbit.spin[t]));
            view.ballPull[t] = (float) orbit.off[t];
            view.ballLfo[t] = (float) (lfo - std::floor (lfo));
        }
    }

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
            const double x = ph + phase[t] + (double) off + driftAcc[b];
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
    // Smear 關著、這條軌道沒在播：把留著的東西清掉，不然重開時會噴出舊聲音。歌跳位置（loop 回頭）不清，尾巴要拖過去
    for (int t = 0; t < kTracks; ++t)
    {
        bool on = p.dealSmear > 0.0f && ! smearStale;
        if (on) { on = false; for (int i = 0; i < K; ++i) on = on || act[i] == t; }
        if (! on && smearLive[t])
        {
            smearLive[t] = false;
            for (auto& v : gainSlow[t]) v = 0.0f;
            for (auto& ch : smearMag[t]) std::fill (ch.begin(), ch.end(), 0.0f);
        }
    }
    smearStale = false;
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

    // 有開延遲或空間的軌道：換手之後的聲音單獨留一份，不進加總
    for (int t = 0; t < kTracks; ++t)
    {
        sendOn[t] = p.track[t].dlyMix > 0.0f || p.track[t].revMix > 0.0f || dMix[t] > 0.0f || rMix[t] > 0.0f;
        if (! sendOn[t]) continue;
        if (sendDrain[t] <= 0) gb[t].from = rpW;
        sendDrain[t] = kFFT + kHop;
        for (auto& c : trk[t]) std::fill (c.begin(), c.end(), std::complex<float> {});
    }

    for (int c = 0; c < 2; ++c)
    {
        auto& sum = acc[c];
        std::fill (sum.begin(), sum.end(), std::complex<float> {});
        for (int i = 0; i < K; ++i)
        {
            const int t = act[i];
            auto& A = sendOn[t] ? trk[t][c] : sum;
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
        for (int k = 1; k < kFFT / 2; ++k) sum[(size_t) (kFFT - k)] = std::conj (sum[(size_t) k]);
        fft (sum.data(), true);
        const float norm = 0.5f / (float) kFFT;   // 反轉換的 1/N，加上四層重疊的 1/2
        auto& o = ola[(size_t) c];
        for (int n = 0; n < kFFT; ++n)
            o[(size_t) ((olaPos + n) % kFFT)] += sum[(size_t) n].real() * window[(size_t) n] * norm;
    }
    for (int t = 0; t < kTracks; ++t)
    {
        if (! sendOn[t]) continue;
        // 左右都是實數，塞在同一次反轉換裡（實部 = 左、虛部 = 右），一條只多花一次 FFT
        const auto& L = trk[t][0]; const auto& R = trk[t][1];
        const std::complex<float> j (0.0f, 1.0f);
        work[0] = { L[0].real(), R[0].real() };
        work[kFFT / 2] = { L[kFFT / 2].real(), R[kFFT / 2].real() };
        for (int k = 1; k < kFFT / 2; ++k)
        {
            work[(size_t) k] = L[(size_t) k] + j * R[(size_t) k];
            work[(size_t) (kFFT - k)] = std::conj (L[(size_t) k]) + j * std::conj (R[(size_t) k]);
        }
        fft (work.data(), true);
        const float norm = 0.5f / (float) kFFT;
        for (int n = 0; n < kFFT; ++n)
        {
            const size_t at = (size_t) ((olaPos + n) % kFFT);
            const float w = window[(size_t) n] * norm;
            trkOla[t][0][at] += work[(size_t) n].real() * w;
            trkOla[t][1][at] += work[(size_t) n].imag() * w;
        }
    }
}

// 一個取樣點：每條軌道（換手、glitch 之後）→ 閘門 → 自己的延遲 → 大家共用的空間。回傳有沒有聲音要加
bool Engine::sends (const Params& p, float (*bus)[2], const bool* use, float gate, double bps, float* out)
{
    bool any = false;
    float in[2] = {};
    out[0] = out[1] = 0.0f;
    const float k = (float) fxK * 0.25f;   // 約 8 ms
    auto glide = [k] (float& z, float want) { z += k * (want - z); if (std::abs (want - z) < 1.0e-4f) z = want; };
    for (int t = 0; t < kTracks; ++t)
    {
        if (! use[t] && ! echo[t].ringing()) continue;
        any = true;
        const auto& d = p.track[t];
        glide (dMix[t], std::clamp (d.dlyMix, 0.0f, 1.0f));
        glide (rMix[t], std::clamp (d.revMix, 0.0f, 1.0f));
        float y[2] = { bus[t][0] * gate, bus[t][1] * gate };
        if (dMix[t] > 0.0f || echo[t].ringing())
        {
            double len = d.dlyBeats > 0.0f ? (double) d.dlyBeats / bps : (double) d.dlyMs * 0.001 * sr;
            while (len > (double) (Echo::kLen - 16)) len *= 0.5;   // 很慢的歌放不下一小節：砍半，還是在拍子上
            const float wet = kQSin (dMix[t]), dry = kQSin (1.0f - dMix[t]);
            const float x[2] = { y[0] * wet, y[1] * wet };
            float e[2];
            echo[t].process (x, len, d.dlyFb, e);
            y[0] = y[0] * dry + e[0]; y[1] = y[1] * dry + e[1];
        }
        const float wet = kQSin (rMix[t]), dry = kQSin (1.0f - rMix[t]);
        for (int c = 0; c < 2; ++c) { in[c] += y[c] * wet; out[c] += y[c] * dry; }
    }
    if (any || room.ringing())
    {
        if (in[0] != 0.0f || in[1] != 0.0f || room.ringing())
        {
            float w[2];
            room.process (in, p.revDecay, p.revTone, w);
            out[0] += w[0]; out[1] += w[1];
        }
        any = true;
    }
    return any;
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

void Engine::glitch (float (*xs)[2], const bool* use, const Params& p)
{
    const long long mask = kRpLen - 1, now = rpW;

    // 重複：第一段照常播（同時錄著），之後一直重播那一段；每段的頭尾很短地收一下
    float g = 1.0f;
    long long from = -1;
    if (rpActive)
    {
        const int k = rpCount % rpSlice;
        const float f = (float) std::min (64, rpSlice / 4);
        g = std::min (1.0f, (float) (rpSlice - k) / f);
        if (rpCount >= rpSlice) { g = std::min (g, (float) (k + 1) / f); from = rpStart + k; }
        ++rpCount;
    }
    else if (rpFade < 1.0f) { g = rpFade; rpFade += 1.0f / 64.0f; }
    ++rpW;

    auto smooth = [this] (double& m, bool on) { m += ((on ? 1.0 : 0.0) - m) * fxK; if (! on && m < 1.0e-4) m = 0.0; };
    smooth (mLP, onLP); smooth (mHP, onHP); smooth (mBT, onBT); smooth (mSR, onSR);
    const float q = mBT > 0.0 ? std::exp2 (std::clamp (p.seqBits, 1.0f, 16.0f) - 1.0f) : 1.0f;
    bool latch = false;
    if (mSR > 0.0)
    {
        srPhase += std::clamp ((double) p.seqSR, 100.0, sr) / sr;
        if (srPhase >= 1.0) { srPhase -= std::floor (srPhase); latch = true; }
    }
    else srPhase = 1.0;

    auto filt = [] (const Biquad& bq, double z[2][2], double v)
    {
        for (int k = 0; k < 2; ++k)   // 同一段跑兩次 = 24 dB
        {
            const double y = bq.b0 * v + z[k][0];
            z[k][0] = bq.b1 * v - bq.a1 * y + z[k][1];
            z[k][1] = bq.b2 * v - bq.a2 * y;
            v = y;
        }
        return v;
    };
    for (int n = 0; n <= kTracks; ++n)
    {
        if (! use[n]) continue;
        auto& b = gb[n];
        float* x = xs[n];
        for (int c = 0; c < 2; ++c)
        {
            b.rp[c][(size_t) (now & mask)] = x[c];
            if (from >= 0) x[c] = from >= b.from ? b.rp[c][(size_t) (from & mask)] : 0.0f;
            x[c] *= g;
            if (mLP > 0.0) x[c] += (float) (mLP * (filt (gLP[0], b.zLP[c], x[c]) - x[c]));
            if (mHP > 0.0) x[c] += (float) (mHP * (filt (gHP[0], b.zHP[c], x[c]) - x[c]));
            if (mBT > 0.0) x[c] += (float) mBT * (std::round (x[c] * q) / q - x[c]);
            if (mSR > 0.0)
            {
                if (latch) b.srHold[c] = x[c];
                x[c] += (float) mSR * (b.srHold[c] - x[c]);
            }
        }
    }
}

// 鎖住：記下這一刻在歌的哪裡、每軌讀取頭在哪（之後跳位置才對得回來）。
// 帶子的長度停在這一刻，但緩衝再多寫一小段：正在響的粒子本來就在讀「現在」，要有東西讓它讀完，不然一鎖就破一個洞。
void Engine::lockTape (double sec)
{
    recording = false;
    lockSec = sec;
    tapeEnd = liveWritten;
    view.liveWritten = tapeEnd;
    double need = kTapeTail;
    for (const auto& g : grains)
        if (g.active && g.src.live && g.pos + g.rate * (double) (g.len - g.age) > (double) tapeEnd - 8.0) need = std::max (need, (double) (g.len - g.age + kRecFade));
    tailLeft = tapeEnd < 64 ? 0 : (int) std::clamp (need, 0.0, std::max (0.0, (double) kLiveLen - 64.0 - liveSpan));   // 不能寫到把帶子的開頭蓋掉
    for (int t = 0; t < kTracks; ++t)
    {
        auto& s = st[t];
        const double rate = s.rate * s.pitchRatio;
        if (eff[t].live && s.fade > 0.0f) s.oldRate += 1.0;   // 淡出到一半：「現在」不再往前走了，換算成同樣的速度
        else if (eff[t].live && ! s.needsSeek && rate > 1.0001)
        {   // 讀得比錄得快：再走下去會追過正在寫的尾巴，所以現在就接回窗的開頭
            s.oldHead = s.head; s.oldRate = rate; s.fPow = false;
            s.head = s.winStart;
            s.fade = s.fadeLen = (float) std::max (16.0, 0.015 * sr);
        }
        s.lockRel = s.head - s.winStart;
    }
    view.tapeGen = view.tapeGen.load() + 1;
}

int Engine::copyTape (std::vector<float>& l, std::vector<float>& r, TapeAnchor& a, int which) const
{
    const long long len = std::min ((long long) liveSpan, tapeEnd), n = len + std::clamp (liveWritten - tapeEnd, 0LL, (long long) kTapeTail);
    a.tail = (int) (n - len);
    l.resize ((size_t) std::max (0LL, n)); r.resize (l.size());
    for (long long i = 0; i < n; ++i)
    {
        const size_t k = (size_t) ((tapeEnd - len + i) & (kLiveLen - 1));
        const bool there = tapeEnd - len + i >= tapeFrom[which];
        l[(size_t) i] = there ? tape[which].ch[0][k] : 0.0f; r[(size_t) i] = there ? tape[which].ch[1][k] : 0.0f;
    }
    if (liveWritten - tapeEnd > a.tail)   // 尾巴只存前面一段：截斷的地方磨到 0
        for (int k = 0; k < std::min (kRecFade, a.tail); ++k) { l[(size_t) (n - 1 - k)] *= (float) k / (float) kRecFade; r[(size_t) (n - 1 - k)] *= (float) k / (float) kRecFade; }
    a.sec = lockSec;
    for (int t = 0; t < kTracks; ++t) a.rel[t] = st[t].lockRel;
    return (int) n;
}

void Engine::setTapes (const float* const* l, const float* const* r, int n, const TapeAnchor& a)
{
    n = std::clamp (n, 0, kLiveUse);
    for (int k = 0; k < kTapes; ++k)
    {
        tapeOn[k] = k > 0 && l[k] != nullptr;
        tapeFrom[k] = 0; view.tapeFrom[k] = 0;
        if (l[k] != nullptr) { std::copy (l[k], l[k] + n, tape[k].ch[0].get()); std::copy (r[k], r[k] + n, tape[k].ch[1].get()); }
        else if (k == 0) for (auto& c : tape[k].ch) std::fill (c.get(), c.get() + n, 0.0f);
    }
    const int tail = std::clamp (a.tail, 0, std::max (0, n - 64));
    liveWritten = n;
    tapeEnd = n - tail;
    tailLeft = 0;
    liveSpan = (double) std::max (64LL, tapeEnd);
    recording = false;
    lockPending = false;
    recFade = kRecFade;
    lockSec = a.sec;
    for (int t = 0; t < kTracks; ++t) { st[t].lockRel = a.rel[t]; st[t].needsSeek = true; }
    for (auto& g : grains) g.active = false;
    const int per = kLiveLen / kLiveCols;   // 畫波形用的那一份也補上
    for (int k = 0; k < kTapes; ++k)
        for (int c = 0; c * per < n && (l[k] != nullptr || k == 0); ++c)
        {
            float lo = 1.0f, hi = -1.0f;
            for (int i = c * per; i < std::min (n, (c + 1) * per); ++i) { const float m = l[k] != nullptr ? 0.5f * (l[k][i] + r[k][i]) : 0.0f; lo = std::min (lo, m); hi = std::max (hi, m); }
            view.liveMn[k][c & (kLiveCols - 1)] = lo; view.liveMx[k][c & (kLiveCols - 1)] = hi;
        }
    view.liveWritten = tapeEnd;
    view.liveSpan = (float) liveSpan;
    view.liveRec = false;
}

void Engine::process (const Params& pin, const Transport& tr, float* outL, float* outR, int numSamples,
                      const float* inL, const float* inR, const SendIn* sendIn)
{
    const double bps = tr.bpm / 60.0 / sr;
    bpmNow = tr.bpm;
    const float* env = hannTable();

    // 哪幾軌有 Nong Send。鎖住的時候不動：拔掉 Send，鎖在手上的那段還在
    if (recording || pin.recOn)
        for (int k = 1; k < kTapes; ++k)
        {
            const bool on = sendIn != nullptr && sendIn->l[k - 1] != nullptr;
            if (on && ! tapeOn[k]) { tapeFrom[k] = liveWritten; view.tapeFrom[k] = liveWritten; tape[k].colLo = 1.0f; tape[k].colHi = -1.0f; }   // 剛接上：之前的都不算
            tapeOn[k] = on;
        }

    // 軌道在「音檔」和「現場輸入」之間切換。IN 按著：這一軌有 Send 就聽 Send，沒有就聽 Nong 自己的輸入
    for (int t = 0; t < kTracks; ++t)
        if (const int want = ! pin.track[t].live ? -1 : tapeOn[t + 1] ? t + 1 : 0; want != tapeOf[t])
        {
            letGo (t, true, true, false);
            ctlCount = 0;
            tapeOf[t] = want;
            if (want >= 0)
            {
                Source s;
                s.ch[0] = tape[want].ch[0].get(); s.ch[1] = tape[want].ch[1].get();
                s.length = kLiveLen; s.sampleRate = sr; s.live = true; s.written = &liveWritten; s.from = &tapeFrom[want];
                eff[t] = s;
            }
            else eff[t] = src[t];
            st[t].needsSeek = true;
            st[t].fade = 0.0f;
        }
    for (int t = 0; t < kTracks; ++t) view.tapeOf[t] = tapeOf[t];

    // 錄音帶：長度跟著小節數和速度走（鎖住的時候不動）；鎖住和放開的那一刻把接縫磨掉
    if (pin.recOn) liveSpan = std::clamp ((double) pin.recBars * 240.0 / std::max (20.0, tr.bpm) * sr, 0.05 * sr, (double) kLiveUse);
    if (pin.recOn)
    {
        lockPending = false;
        if (! recording)   // 放開：每條都回到「現在」，正在響的那段淡出
        {
            recording = true;
            recFade = tailLeft > kRecFade ? kRecFade : 0;   // 尾巴還沒寫完就放開 = 緩衝沒斷過，不用淡入
            tailLeft = 0;
            const double moved = (double) (liveWritten - tapeEnd);
            tapeEnd = liveWritten;
            for (int t = 0; t < kTracks; ++t)
            {
                auto& s = st[t];
                if (! eff[t].live || s.needsSeek) continue;
                s.oldHead = s.head + s.slip - moved;
                s.slip = 0.0;
                s.oldRate = s.rate * s.pitchRatio - 1.0;
                s.toNow = true;
            }
            ctlCount = 0;   // 這個 block 的第一個取樣點就搬
        }
    }
    else if (recording && ! lockPending)
    {
        if (pin.recQuant) lockPending = true;   // 等小節線
        else lockTape (tr.seconds + (double) kFFT / sr);
    }
    view.liveSpan = (float) liveSpan;

    if (tr.jumped)
    {
        // 歌跳了位置：正在響的淡過去，不要硬切（以前會爆一聲）。沒鎖的 Audio In 跟歌的位置無關，完全不動。
        // 正在響的粒子不砍：它們自己淡完，剛好跟新的一批長起來互補。砍掉的話，loop 每次回頭都會有一個洞
        for (int t = 0; t < kTracks; ++t)
        {
            auto& s = st[t];
            const bool sounding = ! s.needsSeek;
            if (sounding && eff[t].live && recording) continue;
            for (auto& g : grains)
                if (g.active && g.track == t && ! sounding) g.active = false;
            const bool busy = sounding && s.cont && s.fade > 0.0f;
            if (busy) letGo (t, true, false, false);   // 正接到一半又跳：整個混好的聲音一起 10 ms 換掉
            s.soft = sounding && ! busy;
            s.needsSeek = true;
            if (! sounding) s.filtSnap = true;
        }

        // 序列：跳到格線上就馬上打這一格；跳到一格的中間就等下一格
        const double pos = tr.beat / std::max (1.0e-4, (double) pin.seqBeats);
        seqLast = pos - std::floor (pos) < 0.02 ? kNoStep : (long long) std::floor (pos);
        if (envStage != EnvIdle) envStage = EnvRelease;
        rpActive = false;
        lfoResync = true;
        grainResync = dealResync = true;
        grainJumped = started;
    }
    const double seqSmooth = 1.0 - std::exp (-1.0 / (0.005 * sr));

    const Params& p = mp;   // 迴圈裡用的都是 LFO 推過的參數
    const float swapStep = 1.0f / (float) swapLen();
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
        // 現場輸入先錄進緩衝，這個取樣點馬上就讀得到。鎖住的時候不寫（除了剛鎖住時的那一小段尾巴）。
        if (recording || tailLeft > 0)
        {
            float fIn = 1.0f, fOut = 1.0f;
            if (recFade < kRecFade) fIn = (float) recFade++ / (float) kRecFade;
            if (! recording) { if (tailLeft < kRecFade) fOut = (float) tailLeft / (float) kRecFade; --tailLeft; }
            const long long w = liveWritten & (kLiveLen - 1);
            const bool col = ((liveWritten + 1) & (kLiveLen / kLiveCols - 1)) == 0;
            for (int k = 0; k < kTapes; ++k)
            {
                if (k > 0 && ! tapeOn[k]) continue;
                const float* il = k == 0 ? inL : sendIn != nullptr ? sendIn->l[k - 1] : nullptr;
                const float* ir = k == 0 ? inR : sendIn != nullptr ? sendIn->r[k - 1] : nullptr;
                float a = il != nullptr ? il[i] : 0.0f, b = ir != nullptr ? ir[i] : a;
                a *= fIn; b *= fIn; a *= fOut; b *= fOut;
                auto& tp = tape[k];
                tp.ch[0][(size_t) w] = a;
                tp.ch[1][(size_t) w] = b;
                const float m = 0.5f * (a + b);
                tp.colLo = std::min (tp.colLo, m); tp.colHi = std::max (tp.colHi, m);
                if (col)
                {
                    const int c = (int) (((liveWritten + 1) / (kLiveLen / kLiveCols) - 1) & (kLiveCols - 1));
                    view.liveMn[k][c] = tp.colLo; view.liveMx[k][c] = tp.colHi;
                    tp.colLo = 1.0f; tp.colHi = -1.0f;
                }
            }
            ++liveWritten;
            if (recording) tapeEnd = liveWritten;
            if (col) view.liveWritten = tapeEnd;
        }

        if (ctlCount-- <= 0)
        {
            ctlCount = kCtlEvery - 1;
            applyMods (pin, beat, sec);
            // 開關粒子、Count 變 0、Speed 停住：連續播和粒子之間對著淡
            for (int t = 0; t < kTracks; ++t)
            {
                auto& s = st[t];
                const bool c = eff[t].length >= 4 && ! isGrain (p, t) && std::abs (p.track[t].speed) >= 1.0e-4f;
                if (c != s.cont && ! s.needsSeek) letGo (t, ! c, c && ! p.grainOn, true);
                s.cont = c;
            }
            if (! p.grainOn && wasGrain) { grainTail = swapLen() + 1; for (auto& g : grains) if (g.active && g.cut <= 0) g.cut = swapLen(); }
            wasGrain = p.grainOn;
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
                if (st[t].needsSeek && eff[t].length >= 4) seek (t, p, sec, beat);
        }

        float bus[kTracks][2] = {};
        auto renderIn = [&] (int t)   // 連續播；剛換過來的前 10 ms 淡入
        {
            renderContinuous (t, bus[t]);
            float& u = st[t].in;
            if (u >= 1.0f) return;
            const float g = u * u * (3.0f - 2.0f * u);
            bus[t][0] *= g; bus[t][1] *= g;
            u = std::min (1.0f, u + swapStep);
        };

        if (p.grainOn)
        {
            for (int t = 0; t < kTracks; ++t)
            {
                auto& s = st[t];
                if (eff[t].length < 4) continue;
                if (p.track[t].count <= 0) { renderIn (t); continue; }   // Count 0：這條不切，當連續的底
                s.head += eff[t].live && recording ? s.rate - 1.0 : s.rate;
                if (s.head < s.winStart || s.head >= s.winStart + s.winLen)
                {
                    const double e = s.winStart + s.winLen, over = s.head - e, old = s.head + s.slip;
                    s.head = wrapIn (t, s.head);
                    turnGen (t, p, old, false);
                    if (s.coh > 0.5f && over >= 0.0 && over <= 2.0 * s.rate) { const auto& q = loopSeam (t, p); s.slip = q.slip; s.genRho = q.rho; }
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
                else
                {
                    grainWaiting = false;
                    const int before = lastGrain;
                    spawnGrain (p, k);
                    if (grainJumped && before >= 0 && lastGrain >= 0 && before != lastGrain)
                    {
                        // 跳到一格的中間（loop 回頭都是這樣，因為引擎提前一個視窗算）：這一格的粒子剛剛已經出過了，
                        // 接著它往下走、內容換成新位置的，不要再疊一顆（會大聲一下）
                        auto& o = grains[(size_t) before]; auto& nu = grains[(size_t) lastGrain];
                        const double el = (g - (double) k) * (p.grainSync ? (double) p.grainBeats / bps : sr / std::max (0.01, (double) p.grainHz));
                        if (o.active && o.track == nu.track && o.age < nu.len && std::abs ((double) o.age - el) < 64.0)
                        {
                            if (! nu.loop) { nu.active = false; lastGrain = before; }   // 沒鎖的 Audio In 跟歌的位置無關：原本那顆就是對的
                            else
                            {
                                nu.age = o.age; nu.alt = o.pos;
                                nu.xf = nu.xfLen = std::max (16, (int) (0.01 * sr)); nu.xPow = true; nu.xInK = 1.0f; nu.xRho = 0.0f;
                                o.active = false;
                            }
                        }
                    }
                }
                grainJumped = false;
            }
            if (grainWaiting && g - (double) grainWaitK >= grainWaitAt) { grainWaiting = false; spawnGrain (p, grainWaitK); }
        }
        else
        {
            for (int t = 0; t < kTracks; ++t)
                if (eff[t].length >= 4) renderIn (t);
        }

        if (p.grainOn || grainTail > 0)
        {
            if (grainTail > 0) --grainTail;
            float wg[kTracks][3] = {};   // 這一批、上一批、更早的，各疊了多少
            for (auto& gr : grains)
            {
                if (! gr.active) continue;
                const auto& so = gr.src;
                float w;
                if (gr.atk == 0.5f && gr.rel == 0.5f) w = env[(int) ((long long) gr.age * kEnvSize / gr.len)];
                else
                {   // 起頭和尾巴各自拉長或壓短，中間是平的（Attack 或 Release = 0 就是硬切）
                    const float u = (float) gr.age / (float) gr.len;
                    if (u < gr.atk) w = env[(int) (0.5f * u / gr.atk * (float) kEnvSize)];
                    else if (u > 1.0f - gr.rel) w = env[std::min (kEnvSize - 1, (int) ((0.5f + 0.5f * (u - (1.0f - gr.rel)) / gr.rel) * (float) kEnvSize))];
                    else w = 1.0f;
                }
                float l, r;
                if (! gr.loop || gr.calm > 0 || (so.live && recording)) { --gr.calm; l = read (so, 0, gr.pos); r = read (so, 1, gr.pos); }
                else
                {
                    if (gr.xf == 0) { turnGrain (gr, p); if (gr.xf == 0) gr.calm = calmRun (gr); }
                    l = readOn (so, 0, gr.pos); r = readOn (so, 1, gr.pos);
                    if (gr.xf > 0)
                    {
                        float gi, go;
                        fadeGains ((float) gr.xf / (float) gr.xfLen, gr.xPow, gr.xInK, gr.xRho, gi, go);
                        l = l * gi + readOn (so, 0, gr.alt) * go;
                        r = r * gi + readOn (so, 1, gr.alt) * go;
                        gr.alt += gr.rate; --gr.xf;
                    }
                }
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
                if (gr.cut > 0) { w *= (float) gr.cut / (float) std::max (16, (int) (0.01 * sr)); if (--gr.cut == 0) gr.active = false; }
                const float m = 0.5f * (l + r);
                l = (l + (m - l) * gr.mono) * gr.gl;
                r = (r + (m - r) * gr.mono) * gr.gr;
                bus[gr.track][0] += l * w;
                bus[gr.track][1] += r * w;
                wg[gr.track][std::clamp ((int) (st[gr.track].gen - gr.gen), 0, 2)] += w;
                gr.pos += gr.rate;
                if (++gr.age >= gr.len) gr.active = false;
            }
            // 粒子整齊疊在一起時，前後兩批各自是「振幅相加」，兩批之間卻不相干，中間會凹 3 dB：補回來
            for (int t = 0; t < kTracks; ++t)
                if (st[t].coh > 0.0f && wg[t][1] + wg[t][2] > 0.0f)
                {
                    const float a = wg[t][0], b = wg[t][1], c = wg[t][2], e = a * a + b * b + c * c + 2.0f * st[t].genRho * a * b;
                    const float g = 1.0f + ((a + b + c) / std::sqrt (std::max (1.0e-12f, e)) - 1.0f) * st[t].coh;
                    bus[t][0] *= g; bus[t][1] *= g;
                }
        }
        for (int t = 0; t < kTracks; ++t)
            if (tail[t].left > 0) renderTail (t, bus[t]);

        for (int t = 0; t < kTracks; ++t)
        {
            auto& s = st[t];
            const auto& tp = p.track[t];
            lvl[t].process (tp.level, tp.levelAmt, eff[t].live && recording ? 12.0f : 30.0f, bus[t][0], bus[t][1]);   // 最前面：後面每一段吃到的音量才穩
            fx[t].process (tp.fxType, tp.fxAmt, tp.fxMix, bus[t][0], bus[t][1]);   // 先把頻譜撐開，再濾、再進發牌
            const float dry[2] = { bus[t][0], bus[t][1] };
            auto filt = [] (float in, const Biquad* bq, double (*zz)[2], int stages)
            {
                double x = in;
                for (int k = 0; k < stages; ++k)
                {
                    const auto& q = bq[k];
                    double* z = zz[k];
                    const double y = q.b0 * x + z[0];
                    z[0] = q.b1 * x - q.a1 * y + z[1];
                    z[1] = q.b2 * x - q.a2 * y;
                    x = y;
                }
                if (! std::isfinite (x))   // 濾波器算爆了：清掉重來，不要讓壞值一路流到輸出
                {
                    for (int k = 0; k < kMaxStages; ++k) zz[k][0] = zz[k][1] = 0.0;
                    x = 0.0;
                }
                return (float) x;
            };
            for (int c = 0; c < 2 && s.stages > 0; ++c) bus[t][c] = filt (dry[c], s.bq, s.z[c], s.stages);
            if (s.filtX > 0.0f)   // 剛換種類：舊的那一組淡出
            {
                const float g = s.filtX * s.filtX * (3.0f - 2.0f * s.filtX);
                for (int c = 0; c < 2; ++c)
                {
                    const float o = s.stagesOld > 0 ? filt (dry[c], s.bqOld, s.zOld[c], s.stagesOld) : dry[c];
                    bus[t][c] += (o - bus[t][c]) * g;
                }
                s.filtX -= swapStep;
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
        float gate = (float) (1.0 - seqMix * (double) p.seqDepth * (1.0 - envLvl));
        // Mix：序列整個的乾濕。關掉序列時等它淡完才放回 1；用 MIDI 按住的重複在序列關著時照樣聽得到
        if (p.seqOn || seqMix < 0.002)
        {
            const double want = p.seqOn ? (double) p.seqWet : 1.0;
            const bool still = seqMix < 0.002 && ! rpActive && rpFade >= 1.0f && mLP <= 0.0 && mHP <= 0.0 && mBT <= 0.0 && mSR <= 0.0;   // 現在乾的濕的一樣：直接到位
            wetZ += (want - wetZ) * (still ? 1.0 : seqSmooth);
            if (std::abs (want - wetZ) < 1.0e-4) wetZ = want;
        }

        float xs[kTracks + 1][2] = {};
        bool use[kTracks + 1] = {};
        float* x = xs[kTracks];
        x[0] = ola[0][(size_t) olaPos]; x[1] = ola[1][(size_t) olaPos];
        use[kTracks] = true;
        for (int t = 0; t < kTracks; ++t)
        {
            if (sendDrain[t] <= 0) continue;
            --sendDrain[t];
            use[t] = true;
            for (int c = 0; c < 2; ++c) { float& o = trkOla[t][c][(size_t) olaPos]; xs[t][c] = o; o = 0.0f; }
        }
        const bool part = wetZ < 1.0;
        float dry[kTracks + 1][2];
        if (part) std::memcpy (dry, xs, sizeof (xs));
        if (p.seqOn || rpActive || rpFade < 1.0f || mLP > 0.0 || mHP > 0.0 || mBT > 0.0 || mSR > 0.0) glitch (xs, use, p);
        if (part)
        {   // 直線混：濕的那邊多半就是乾的乘上閘門，用等音量的混法中間反而會變大聲
            for (int n = 0; n <= kTracks; ++n)
                for (int c = 0; c < 2; ++c) xs[n][c] = dry[n][c] + (float) wetZ * (xs[n][c] * gate - dry[n][c]);
            gate = 1.0f;
        }
        float yl = x[0] * p.master * gate, yr = x[1] * p.master * gate;
        if (float w[2]; sends (p, xs, use, gate, bps, w)) { yl += w[0] * p.master; yr += w[1] * p.master; }   // 尾巴不過閘門：格子關了還在響
        if (! std::isfinite (yl) || ! std::isfinite (yr)) yl = yr = 0.0f;
        outPk = std::max (outPk, std::max (std::abs (yl), std::abs (yr)));
        outL[i] = softClip (yl);
        outR[i] = softClip (yr);
        ola[0][(size_t) olaPos] = 0.0f;
        ola[1][(size_t) olaPos] = 0.0f;
        olaPos = (olaPos + 1) % kFFT;
    }
    started = started || numSamples > 0;
    for (int t = 0; t < kTracks; ++t) view.levelDb[t] = lvl[t].shownDb();
    for (auto& s : st) s.srcHold = std::max (0, s.srcHold - numSamples);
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
