// 弄 — 聲音引擎（不依賴 JUCE，可以離線測）
//
// 訊號流：
//   四顆總 LFO（每顆四個去處，可以推幾乎每一顆旋鈕）先把參數推好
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
#include "TrackFx.h"

namespace nong
{
constexpr int kTracks = 4;
constexpr int kBands = 24;
constexpr int kFFT = 1024;
constexpr int kHop = 256;
constexpr int kBins = kFFT / 2 + 1;
constexpr int kMaxGrains = 512;
constexpr int kLfos = 4;                     // 總 LFO 有幾顆
constexpr int kSlots = 4;                    // 每顆 LFO 可以推幾個地方
constexpr int kViewGrains = 64;
constexpr int kSteps = 16;
constexpr int kLiveLen = 1 << 22;            // 現場輸入最多留多久（取樣點）：48k 時約 87 秒
constexpr int kLiveUse = kLiveLen - 64;      // 錄音帶最長能設到多長
constexpr int kLiveCols = 16384;              // 畫波形用，一欄 = kLiveLen / kLiveCols 個取樣點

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
    // 現場輸入：ch 指到一圈一直在寫的緩衝，位置用「從開始到現在寫了幾個取樣點」來算
    bool live = false;
    const long long* written = nullptr;
};

// LFO 可以推的地方。前半是每條軌道各有一份的，後半是整個插件只有一份的。
enum ModTarget
{
    MNone = 0,
    MStart, MLength, MSpeed, MPitch, MGain, MPan, MPhase, MCount, MFiltFreq, MFiltQ,
    kFirstGlobal,
    MHardness = kFirstGlobal, MBandSpread, MDealDepth, MGrainHz, MGrainSize, MChaos, MSpray, MScatter, MMaster,
    MSeqDepth, MSeqLP, MSeqHP, MSeqBits, MSeqSR,
    MDealOffset,   // 新的去處一律加在最後面（存檔記的是編號）
    MGrainRev, MGrainShape, MGrainPitchRnd,
    MSeqA, MSeqD, MSeqS, MSeqR, MSeqGate,   // 序列每一格的包絡：推的是所有格子（各格在自己的值上被推）
    MGrainAtk, MGrainRel, MGrainJitter, MGrainDens, MGrainSizeRnd, MGrainLevelRnd, MGrainFiltHz, MGrainFiltRnd, MGrainFiltEnv,
    MDealListen, MDealCross, MDealDrift, MDealSmear, MDealSpace,
    MFxAmt, MFxMix, MFiltGain,   // 每軌的（後來才加的每軌去處排在這裡，用 perTrackTarget 判斷，不看編號大小）
    MDealHz, MGrainFiltQ, MSeqSwing,
    kNumTargets
};
inline bool perTrackTarget (int t) { return (t > MNone && t < kFirstGlobal) || (t >= MFxAmt && t <= MFiltGain); }
// id = 參數的名字（每軌的前面還要加 t1_）；span = 量開到 100% 時推多遠（log 的單位是八度，其他是參數自己的單位）
struct ModSpec { const char* id; const char* name; float lo, hi, span; bool log; };
const ModSpec& modSpec (int target);
// base 被推了 m（-1..1 乘上量）之後變多少。引擎和介面（畫旋鈕上的範圍）都用這個。音量類的單位是 dB。
float modValue (int target, float base, float m);

struct LfoParams
{
    bool sync = true;
    float beats = 16.0f;     // sync：一圈幾拍
    float hz = 1.0f;         // 不 sync：一秒幾圈
    int wave = 0;
    float phase = 0.0f;      // 圈
    float depth = 1.0f;      // 這顆 LFO 整體的量
    float spread = 0.0f;     // 四條軌道錯開多少：0 = 一起動，1 = 照每軌的換手相位錯開
    float smoothMs = 0.0f;   // 把方波、階梯的邊緣磨圓
    float jitter = 0.0f;     // 在波形上加不規則的抖動（四條軌道各抖各的；跟 Seed 和歌的位置綁在一起，所以每次一樣）
    int steps = 0;           // 把波形切成幾階（小於 2 = 不切）
    bool hold = false;       // 凍在現在的值
    struct Slot { int target = MNone; int track = -1; float amt = 0.0f; };   // track：-1 = 四條都推
    Slot slot[kSlots];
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
    int count = 1;           // 幾配幾：這軌連續幾格。0 = 開粒子時這條不切，照常連續播（當底）
    bool mute = false;
    bool live = false;       // 聲音來源：false = 音檔，true = 現場輸入（Live 送進來的聲音）

    // 濾波器
    int filtType = FiltOff;
    float filtFreq = 1000.0f;   // Hz
    float filtQ = 0.71f;
    float filtGain = 0.0f;      // dB，只有鐘形和架式用得到
    // 長出新頻率的效果器（在濾波器前面）：0 關、1 Drive、2 Fold、3 Octave、4 Sub、5 Shift、6 Ring
    int fxType = 0;
    float fxAmt = 0.5f, fxMix = 0.5f;
};

// 序列的一格。時間是秒；gate 是「按住多久」，以一格的長度為單位（0.5 = 半格）。
struct StepEnv
{
    bool on = false;
    float a = 0.002f, d = 0.15f, s = 0.3f, r = 0.08f, gate = 0.5f;
    // 這一格的 glitch：rp = 重複（0 關，1..4 = 把這格切成 2、3、4、8 段，一直重播第一段）
    int rp = 0;
    bool lp = false, hp = false, bt = false, sr = false;   // 低通、高通、降位元、降取樣率
    float prob = 1.0f;   // 這一格出現的機率（1 = 每次都有）。同一個 Seed、同一個歌曲位置，結果每次一樣
};
constexpr int kRpDiv[5] = { 1, 2, 3, 4, 8 };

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
    bool dealHold = false;     // 換手的針停住
    float dealOffset = 0.0f;   // 針往前撥多少圈（0..1）。拖相位環中間就是在改這個

    // 換手的其他方式（全部 0 = 只有輪子，跟以前一樣）
    float dealListen = 0.0f;   // 聽聲音：+ = 頻段給那裡最大聲的軌道，− = 給最安靜的（補洞）。0 = 只看輪子
    float dealCross = 0.0f;    // 每條軌道的頻譜輪廓換成別條的（自己的細節、別人的形狀）
    float dealDrift = 0.0f;    // 每個頻段的輪子轉得不一樣快（最多差 ±30 %），圖案很久才重複
    float dealSmear = 0.0f;    // 交出去的頻段不是淡出，是凍住糊開拖一條尾巴
    float dealSpace = 0.0f;    // 頻段換手時從一邊進來、另一邊出去

    // 粒子
    bool grainOn = false;
    bool grainSync = true;
    float grainBeats = 0.25f;  // 幾拍一格
    float grainHz = 20.0f;     // 不 sync 時一秒幾格
    float grainSizeMs = 120.0f;
    float chaos = 0.0f;        // 0 照排、1 抽籤
    float sprayMs = 0.0f;      // 位置抖動
    float scatter = 0.0f;      // 每格散在左右
    float grainRev = 0.0f;     // 每顆粒子倒著播的機率
    float grainShape = 0.5f;   // 粒子的包絡：0 = 一開始就最大聲再慢慢收（敲擊），0.5 = 對稱，1 = 慢慢長大再突然斷（倒帶感）
    float grainPitchRnd = 0.0f; // 每顆粒子的音高隨機偏多少（半音，正負）
    float grainAtk = 0.5f;     // 每顆粒子起頭佔它長度的多少（0 = 硬切進來）
    float grainRel = 0.5f;     // 尾巴佔多少（0 = 硬切掉）。兩個加起來不到 1 的部分是平的
    float grainJitter = 0.0f;  // 出現的時間點往後亂跳多少（佔一格的比例）：0 = 在格線上，1 = 像雨
    float grainDens = 1.0f;    // 每一格出聲的機率
    float grainSizeRnd = 0.0f; // 每顆隨機縮短多少
    float grainLevelRnd = 0.0f;// 每顆隨機變小聲多少
    int grainFiltType = 0;     // 每顆粒子自己的濾波器：0 關、1 低通、2 帶通、3 高通
    float grainFiltHz = 2000.0f, grainFiltQ = 0.71f;
    float grainFiltRnd = 0.0f; // 每顆的頻率隨機偏多少（八度，正負）
    float grainFiltEnv = 0.0f; // 頻率跟著粒子自己的包絡開合多少（八度，可以是負的）
    int grainScale = 0;        // 隨機的音高吸到哪種音階：0 不吸、1 半音、2 大調、3 小調、4 五聲、5 五度、6 八度

    // 序列
    bool seqOn = false;
    float seqBeats = 0.25f;    // 一格幾拍
    int seqLen = kSteps;       // 用前面幾格
    int rowLen[5] = {};        // RP、LP、HP、BT、SR 各排自己繞幾格（0 = 跟 seqLen 一樣）
    float seqSwing = 0.0f;     // 0..1：每兩格的第二格往後推（1 = 推到 3/4 的位置）
    float seqDepth = 1.0f;     // 1 = 兩下之間完全沒聲音，0 = 沒作用
    StepEnv step[kSteps];
    float seqLP = 800.0f;      // LP 那一排開著的格子：低通到幾 Hz
    float seqHP = 1500.0f;     // HP：高通從幾 Hz
    float seqBits = 5.0f;      // BT：剩幾個位元
    float seqSR = 4000.0f;     // SR：取樣率降到幾 Hz

    LfoParams lfo[kLfos];
    // 外殼算好直接送進來的推力（Macro 旋鈕、場景漸變），單位跟 LFO 的「量 × 值」一樣。全域的去處用第 0 格。
    float ext[kNumTargets][kTracks] = {};

    // 錄音帶（Audio In 的緩衝）：像行車記錄器，一直留著最近這幾小節，新的蓋掉舊的
    bool recOn = true;         // true = 一直在錄；false = 鎖住，裡面的聲音不再變
    float recBars = 4.0f;      // 留幾小節（一小節算四拍）
    // 這個 block 裡的 MIDI 音符（外殼翻好的）：kind 0 = 用手打第 val 格、1 = 放開那一格、2 = 按住重複（val 1..4）、3 = 放開重複
    struct Ev { int offset, kind, val; };
    static constexpr int kMaxEv = 32;
    Ev ev[kMaxEv];
    int numEv = 0;

    bool recQuant = false;     // 按鎖住之後，等到下一個小節線才真的鎖（帶子的開頭就會對在小節上）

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
    std::atomic<float> lfo[kLfos][kTracks + 1];   // 每顆 LFO 現在的值（-1..1，已乘上它的量）；最後一格是推全域參數用的
    std::atomic<float> lfoPhase[kLfos];
    struct Grain { std::atomic<float> pos; std::atomic<int> track; std::atomic<uint32_t> stamp; };
    Grain grains[kViewGrains];
    std::atomic<uint32_t> grainCount;
    std::atomic<int> seqStep;     // 現在走到第幾格（-1 = 序列沒開）
    std::atomic<float> seqEnv;    // 包絡現在的高度
    // 現場輸入最近這段的波形（音訊執行緒寫、介面讀來畫，不求精確）
    std::atomic<long long> liveWritten;
    std::atomic<float> liveSpan;   // 錄音帶現在多長（取樣點）
    std::atomic<bool> liveRec;     // 在錄，還是鎖住了
    std::atomic<bool> liveWait;    // 按了鎖住，正在等小節線
    std::atomic<int> tapeGen;      // 每鎖一次加一（外殼用來知道帶子換過內容了）
    std::atomic<float> outPeak;    // 總輸出（軟限幅之前）的峰值，介面讀完自己歸零
    std::atomic<int> grainsNow;    // 現在同時在響的粒子有幾顆
    float liveMn[kLiveCols], liveMx[kLiveCols];
    ViewState();
};

float waveShape (int wave, double phase, uint32_t seed);

class Engine
{
public:
    Engine();
    void prepare (double sampleRate);
    void setSource (int track, const Source& s);   // 只能在音訊執行緒（或還沒開始處理時）叫
    // inL / inR：這個 block 的現場輸入（沒有就給 nullptr），不能跟 out 是同一塊記憶體
    void process (const Params& p, const Transport& tr, float* outL, float* outR, int numSamples,
                  const float* inL = nullptr, const float* inR = nullptr);
    void reset();

    // 鎖住的帶子：拿出來存檔、放回去。只能在音訊沒在跑、或鎖住的時候叫。
    struct TapeAnchor { double sec = 0.0; double rel[kTracks] = {}; };   // 鎖住那一刻在歌的哪裡、每軌讀取頭在哪
    int copyTape (std::vector<float>& l, std::vector<float>& r, TapeAnchor& a) const;
    void setTape (const float* l, const float* r, int n, const TapeAnchor& a);
    bool tapeEmpty() const { return liveWritten < 64; }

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
        double lockRel = 0.0;    // 帶子鎖住那一刻，讀取頭在窗裡的位置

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
        float atk = 0.5f, rel = 0.5f;   // 起頭、尾巴各佔這顆粒子的多少（都是 0.5 = 原本的對稱窗）
        int fType = 0;                  // 自己的濾波器（SVF）
        float fLog = 0.0f, fEnv = 0.0f, fK = 1.4f, fG = 0.0f;
        float fz[2][2] = {};
    };

    void applyMods (const Params& in, double beat, double sec);
    void lockTape (double sec);
    void control (const Params& p, double beat, double sec);
    void seek (int t, const Params& p, double sec);
    static bool isGrain (const Params& p, int t) { return p.grainOn && p.track[t].count > 0; }
    void renderContinuous (int t, float* out);
    void spawnGrain (const Params& p, long long k);
    void frame (const Params& p, double beat, double sec);
    void fft (std::complex<float>* a, bool inverse) const;
    static float read (const Source& s, int c, double pos);

    double sr = 48000.0;
    Source src[kTracks];      // 載入的音檔
    Source eff[kTracks];      // 這條軌道現在真正在讀的東西（音檔，或現場輸入）
    bool liveOn[kTracks] = {};
    std::vector<float> liveBuf[2];
    long long liveWritten = 0;
    double liveSpan = kLiveUse, liveSr = 0.0;
    bool recording = true, lockPending = false;
    int recFade = 0;
    float colLo = 1.0f, colHi = -1.0f;
    TrackState st[kTracks];
    std::array<Grain, kMaxGrains> grains;
    long long lastGrainK = -1;
    long long grainWaitK = 0; double grainWaitAt = 0.0; bool grainWaiting = false;   // 時間抖動：這一格還在等
    double grainGain = 1.0;
    int ctlCount = 0;

    // LFO
    Params mp;                               // LFO 推過之後的參數，引擎實際用的是這份
    double lfoAcc[kLfos] = {};               // Hz 模式自己往前數的相位
    float lfoZ[kLfos][kTracks + 1] = {};     // Smooth 用
    bool lfoResync = true;
    float extZ[kNumTargets][kTracks] = {};   // ext 磨過之後
    float seqEnvMod[5] = {};                 // A、D、S、R、Gate 現在被推了多少
    std::vector<std::complex<float>> spec[kTracks][2];   // 每條軌道這一格的頻譜（要聽聲音時才算在前面）
    std::vector<float> smearMag[kTracks][2];             // 每個頻率留下來的大小（Smear 的尾巴）
    float bandE[kTracks][kBands + 1] = {};               // 每條軌道每個頻段的能量（磨過）
    float bandNow[kTracks][kBands + 1] = {};             // 同上，這一格的（沒磨）
    bool smearLive[kTracks] = {};                        // 這條軌道的 Smear 記憶裡有東西
    float gainSlow[kTracks][kBands + 1] = {};            // 慢慢掉的份（Smear）
    double driftAcc[kBands] = {}, lastDealPh = 0.0;
    uint32_t smearRng = 12345u;
    TrackFx fx[kTracks];
    double dealHeld = 0.0;                   // Hold 的時候針停在哪
    bool midiRp = false;                     // MIDI 正按著重複
    int midiStep = -1;                       // MIDI 正按著哪一格
    void fireStep (const Params& p, int n, long long idx, double gateEndBeat, double bps);   // idx >= 0：序列走到的第幾格（各排照自己的長度繞）；< 0：用手打的
    double grainAcc = 0.0, dealAcc = 0.0;    // 粒子和換手在 Hz 模式也是自己往前數
    bool grainResync = true, dealResync = true, lastGrainSync = true, lastDealSync = true;
    double lockSec = 0.0;                    // 帶子是在歌的第幾秒鎖住的
    float outPk = 0.0f;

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

    // glitch（跟序列同一排格子，切在加總之後、閘門之前）
    void glitch (float* x, const Params& p);
    static constexpr int kRpLen = 1 << 17;
    std::vector<float> rpBuf[2];
    long long rpW = 0, rpStart = 0;
    int rpSlice = 1, rpCount = 0;
    bool rpActive = false;
    float rpFade = 1.0f;
    bool onLP = false, onHP = false, onBT = false, onSR = false;
    double mLP = 0.0, mHP = 0.0, mBT = 0.0, mSR = 0.0, fxK = 0.01;
    Biquad gLP[kMaxStages], gHP[kMaxStages];
    double zLP[2][2][2] = {}, zHP[2][2][2] = {};
    double srPhase = 1.0;
    float srHold[2] = {};
};
} // namespace nong
