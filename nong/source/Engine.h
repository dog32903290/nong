// 弄 — 聲音引擎（不依賴 JUCE，可以離線測）
//
// 訊號流：
//   四條軌道（各一個音檔）→ 連續播放 或 粒子 → 每軌濾波器 → 每軌音量/pan
//   → 發牌（一顆換手 LFO，每軌一個相位，每個頻段再錯開）→ 加總
//   → 序列（16 格，每格自己的包絡，切在加總之後的輸出上）→ 軟限幅
#pragma once

#include <array>
#include <atomic>
#include <complex>
#include <cstdint>
#include <limits>
#include <vector>

namespace nong
{
constexpr int kTracks = 4;
constexpr int kBands = 24;
constexpr int kFFT = 1024;
constexpr int kHop = 256;
constexpr int kBins = kFFT / 2 + 1;
constexpr int kMaxGrains = 128;
constexpr int kViewGrains = 64;
constexpr int kSteps = 16;

enum Wave { Sine = 0, Triangle, Saw, Square, SmoothRandom, StepRandom, kNumWaves };

// 每軌一個濾波器，種類照 EQ Eight 的順序
enum FilterType { FiltOff = 0, LowCut48, LowCut12, LowShelf, Bell, Notch, HighShelf, HighCut12, HighCut48, kNumFilterTypes };
constexpr int kMaxStages = 4;   // 48 dB = 四段串起來

struct Biquad { double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0; };

// 算出濾波器的係數，回傳用了幾段（0 = 沒有濾波）。引擎和介面畫曲線都用這個。
int designFilter (int type, double freq, double q, double gainDb, double sampleRate, Biquad* out);
// 某個頻率通過濾波器之後剩多少（功率，1 = 原樣）
double filterPower (const Biquad* bq, int stages, double freq, double sampleRate);

// 一個已載入的音檔（引擎不擁有記憶體）
struct Source
{
    const float* ch[2] = { nullptr, nullptr };
    int length = 0;
    double sampleRate = 48000.0;
};

struct TrackParams
{
    float start = 0.0f;      // 窗的起點，0..1（佔整個檔的比例）
    float length = 1.0f;     // 窗的長度，0..1
    float speed = 1.0f;      // 掃描速度（負的是倒著走）
    float pitch = 0.0f;      // 半音
    float gain = 1.0f;       // 線性音量
    float pan = 0.0f;        // -1..1
    float phase = 0.0f;      // 換手相位（圈）
    int count = 1;           // 幾配幾：這軌連續幾格
    bool mute = false;

    // 濾波器
    int filtType = FiltOff;
    float filtFreq = 1000.0f;   // Hz
    float filtQ = 0.71f;
    float filtGain = 0.0f;      // dB，只有鐘形和架式用得到

    // 這軌自己的 LFO，推窗
    float lfoBeats = 16.0f;  // 一圈幾拍
    int lfoWave = Sine;
    float lfoPhase = 0.0f;
    float lfoToPos = 0.0f;   // -1..1
    float lfoToLen = 0.0f;
    float lfoToSpeed = 0.0f;
    float lfoToFilt = 0.0f;  // 推濾波器頻率，±1 = ±4 個八度
};

// 序列的一格。時間是秒；gate 是「按住多久」，以一格的長度為單位（0.5 = 半格）。
struct StepEnv
{
    bool on = false;
    float a = 0.002f, d = 0.15f, s = 0.3f, r = 0.08f, gate = 0.5f;
};

struct Params
{
    TrackParams track[kTracks];

    // 換手（發牌）
    bool dealSync = true;
    float dealBeats = 16.0f;   // 一圈幾拍
    float dealHz = 0.125f;     // 不 sync 時的速度
    int dealWave = Sine;
    float hardness = 0.0f;     // 0 溶接 … 1 硬切
    float spread = 0.0f;       // 頻段展開
    int spreadMode = 0;        // 0 斜（低到高依序）、1 散（固定亂數）
    float dealDepth = 1.0f;    // 0 = 不發牌，四軌直接疊

    // 粒子
    bool grainOn = false;
    bool grainSync = true;
    float grainBeats = 0.25f;  // 幾拍一格
    float grainHz = 20.0f;
    float grainSizeMs = 120.0f;
    float chaos = 0.0f;        // 0 照排、1 抽籤
    float sprayMs = 0.0f;      // 位置抖動
    float scatter = 0.0f;      // 每格散在左右

    // 序列
    bool seqOn = false;
    float seqBeats = 0.25f;    // 一格幾拍
    int seqLen = kSteps;       // 用前面幾格
    float seqDepth = 1.0f;     // 1 = 兩下之間完全沒聲音，0 = 沒作用
    StepEnv step[kSteps];

    uint32_t seed = 1;
    float master = 1.0f;
};

// 現在在歌的哪裡。停止播放時由外殼自己往前數。
struct Transport
{
    double beat = 0.0;
    double seconds = 0.0;
    double bpm = 120.0;
    bool jumped = false;   // 位置不連續（開始播、跳位置、loop 回頭）
};

// 引擎 → 介面（只讀來畫圖，不用鎖）
struct ViewState
{
    std::atomic<float> playhead[kTracks];   // 0..1
    std::atomic<float> winStart[kTracks];   // LFO 推過之後實際的窗
    std::atomic<float> winLen[kTracks];
    std::atomic<float> level[kTracks];
    std::atomic<float> filtFreq[kTracks];   // LFO 推過之後實際的濾波頻率
    std::atomic<float> share[kTracks][kBands];
    std::atomic<float> dealPhase;
    struct Grain { std::atomic<float> pos; std::atomic<int> track; std::atomic<uint32_t> stamp; };
    Grain grains[kViewGrains];
    std::atomic<uint32_t> grainCount;
    std::atomic<int> seqStep;     // 現在走到第幾格（-1 = 序列沒開）
    std::atomic<float> seqEnv;    // 包絡現在的高度
    ViewState();
};

float waveShape (int wave, double phase, uint32_t seed);

class Engine
{
public:
    Engine();
    void prepare (double sampleRate);
    void setSource (int track, const Source& s);   // 只能在音訊執行緒（或還沒開始處理時）叫
    void process (const Params& p, const Transport& tr, float* outL, float* outR, int numSamples);
    void reset();

    ViewState view;

private:
    struct TrackState
    {
        double head = 0.0;       // 讀取位置（音檔取樣點，絕對位置）
        double oldHead = 0.0;    // 繞回時淡出的舊位置
        double oldRate = 0.0;
        float fade = 0.0f, fadeLen = 1.0f;
        double winStart = 0.0, winLen = 1.0;   // 取樣點
        double rate = 1.0;       // 掃描速度（已含取樣率換算）
        double pitchRatio = 1.0;
        float gainL = 0.0f, gainR = 0.0f;      // 平滑後
        float peak = 0.0f;
        bool needsSeek = true;

        Biquad bq[kMaxStages];
        int stages = 0, filtType = FiltOff;
        double z[2][kMaxStages][2] = {};
        double fLog = 10.0, fQ = 0.71, fGain = 0.0;   // 平滑後的頻率（log2）、Q、增益
        bool filtSnap = true;
    };

    struct Grain
    {
        bool active = false;
        int track = 0;
        double pos = 0.0, rate = 1.0;
        int age = 0, len = 1;
        float gl = 1.0f, gr = 1.0f, mono = 0.0f, amp = 1.0f;
    };

    void control (const Params& p, double beat, double sec);
    void seek (int t, const Params& p, double sec);
    void renderContinuous (int t, float* out);
    void spawnGrain (const Params& p, long long k);
    void frame (const Params& p, double beat, double sec);
    void fft (std::complex<float>* a, bool inverse) const;
    static float read (const Source& s, int c, double pos);

    double sr = 48000.0;
    Source src[kTracks];
    TrackState st[kTracks];
    std::array<Grain, kMaxGrains> grains;
    long long lastGrainK = -1;
    double grainGain = 1.0;
    int ctlCount = 0;

    // 頻譜處理
    std::vector<float> window;
    std::vector<std::complex<float>> tw;
    std::vector<int> rev;
    std::vector<int> binBand;
    std::vector<float> binFrac;
    float bandOffScatter[kBands];
    double bandHz[kBands];
    uint32_t scatterSeed = 0;
    std::array<std::array<std::vector<float>, 2>, kTracks> inRing;
    std::array<std::vector<float>, 2> ola;
    std::vector<std::complex<float>> work, acc[2];
    int ringPos = 0, hopCount = 0, olaPos = 0;

    // 序列
    enum { EnvIdle, EnvAttack, EnvDecay, EnvRelease };
    static constexpr long long kNoStep = std::numeric_limits<long long>::min();
    int envStage = EnvIdle;
    double envLvl = 0.0, envGateEnd = 0.0, envInc = 0.0, envDec = 0.0, envRel = 0.0, envSus = 0.0, seqMix = 0.0;
    long long seqLast = kNoStep;
};
} // namespace nong
