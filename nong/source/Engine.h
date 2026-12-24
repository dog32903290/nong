// 弄 — 聲音引擎（不依賴 JUCE，可以離線測）
//
// 訊號流：
//   四顆總 LFO（每顆四個去處，可以推幾乎每一顆旋鈕）先把參數推好
//   四條軌道（各一個音檔）→ 連續播放 或 粒子 → 壓平 → Colour → 每軌濾波器 → 每軌音量/pan
//   → 發牌（一顆換手 LFO，每軌一個相位，每個頻段再錯開）→ 加總
//   → 序列（16 格，每格自己的包絡，切在加總之後的輸出上）→ 每軌的延遲 → 四軌共用的空間 → 軟限幅
//   （延遲和空間在換手、序列的後面：聲音被切掉了，尾巴還會響完）
#pragma once

#include <array>
#include <atomic>
#include <memory>
#include <cstdlib>
#include <complex>
#include <cstdint>
#include <limits>
#include <vector>
#include "Orbit.h"
#include "Sends.h"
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
constexpr int kTapes = 1 + kTracks;          // 幾卷帶子：第 0 卷 = 送進 Nong 自己的聲音；1–4 = 各軌的 Nong Send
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
    const long long* from = nullptr;        // 這卷從哪裡開始才有東西（之前的是很久以前留下來的，不能讀）
    // 檔案自己錄進去的淡入到哪為止、淡出從哪開始（取樣點）。loop 時跳過這兩段。loopB = 0：沒有
    double loopA = 0.0, loopB = 0.0;
};
// 找出上面那兩個點。只認「比整個檔其他地方都安靜」的頭尾，所以鼓點的空隙、句子的停頓不會被誤認
void findLoopEnds (Source& s);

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
    MLevelAmt, MDlyMs, MDlyFb, MDlyMix, MRevMix,   // 每軌的
    MRevDecay, MRevTone,
    MSpin,   // 每軌的
    MRoam, MInterplay, MKick, MSeqWet,
    kNumTargets
};
inline bool perTrackTarget (int t) { return (t > MNone && t < kFirstGlobal) || (t >= MFxAmt && t <= MFiltGain) || (t >= MLevelAmt && t <= MRevMix) || t == MSpin; }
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
    float spin = 0.0f;       // 這顆球自己轉多快：針的幾倍，正的 = 跟針同方向。0 = 固定
    int count = 1;           // 幾配幾：這軌連續幾格。0 = 開粒子時這條不切，照常連續播（當底）
    bool mute = false;
    bool solo = false;       // 有任何一條 Solo：只有 Solo 的在響（Mute 先不管）
    bool live = false;       // 聲音來源：false = 音檔，true = 現場輸入（Live 送進來的聲音）
    float retrigBeats = 0.0f;   // 每隔幾拍從窗的開頭重播（0 = 不管，播到窗尾才回頭；< 0 = 用 retrigMs）
    float retrigMs = 500.0f;    // 不跟拍子時：每隔幾毫秒
    float cuePos = -1.0f;       // cue 點：在整個檔（或帶子）的哪裡，0..1；< 0 = 沒設（= 窗的開頭）
    double cueAt = 0.0;         // 歌的第幾秒按下 cue 的（從那一刻起由 cue 點往下播）
    int cueSerial = 0;          // 每按一次 cue 加一，引擎看到變了就跳
    bool skipFades = true;      // loop 跳過檔案自己的淡入淡出（Source::loopA、loopB）

    // 濾波器
    int filtType = FiltOff;
    float filtFreq = 1000.0f;   // Hz
    float filtQ = 0.71f;
    float filtGain = 0.0f;      // dB，只有鐘形和架式用得到
    // 長出新頻率的效果器（在濾波器前面）：0 關、1 Drive、2 Fold、3 Octave、4 Sub、5 Shift、6 Ring
    int fxType = 0;
    float fxAmt = 0.5f, fxMix = 0.5f;

    // 壓平：把忽大忽小的素材推到差不多一樣大聲
    bool level = false;
    float levelAmt = 0.8f;
    // 延遲、空間：Mix 0 = 沒有，1 = 只剩效果。轉小只是不再送新的進去，已經在裡面的會響完
    float dlyBeats = 0.75f;     // 跟拍子：幾拍（<= 0 = 用 dlyMs）
    float dlyMs = 350.0f, dlyFb = 0.35f, dlyMix = 0.0f;
    float revMix = 0.0f;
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

    // 相位環上的球自己動（算法在 Orbit.h）
    float dealRoam = 0.0f;     // 亂走
    float dealPull = 0.5f;     // 拉線的強度
    float dealKick = 0.0f;     // 針掃到就把球撞飛
    float dealLine[kTracks][kTracks] = {};   // [a][b]：a 對 b。1 = 拉過來，-1 = 推開
    float dealBack = 32.0f;    // 每幾拍回家一次（0 = 不回家，一直長下去）
    int homeSerial = 0;        // 每按一次 HOME 加一
    uint32_t ballHeld = 0;     // 手正按著哪幾顆球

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
    float seqWet = 1.0f;       // 整個序列（閘門和 glitch）的乾濕：0 = 完全沒經過序列的聲音
    StepEnv step[kSteps];
    float seqLP = 800.0f;      // LP 那一排開著的格子：低通到幾 Hz
    float seqHP = 1500.0f;     // HP：高通從幾 Hz
    float seqBits = 5.0f;      // BT：剩幾個位元
    float seqSR = 4000.0f;     // SR：取樣率降到幾 Hz

    float revDecay = 2.5f;     // 空間：幾秒才散掉（四軌共用同一個空間）
    float revTone = 0.5f;      // 0 暗 … 1 亮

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
    std::atomic<int> tapeOf[kTracks];       // 這條軌道現在聽哪一卷帶子（-1 = 音檔）
    std::atomic<long long> tapeFrom[kTapes];
    std::atomic<float> playhead[kTracks];   // 0..1
    std::atomic<float> winStart[kTracks];   // LFO 推過之後實際的窗
    std::atomic<float> winLen[kTracks];
    std::atomic<float> level[kTracks];
    std::atomic<float> levelDb[kTracks];    // 壓平現在推了幾 dB
    std::atomic<bool> skipping[kTracks];    // loop 正在跳過檔案自己的淡入淡出
    std::atomic<float> filtFreq[kTracks];   // LFO 推過之後實際的濾波頻率
    std::atomic<float> share[kTracks][kBands];
    std::atomic<float> dealPhase;
    std::atomic<float> ballSpin[kTracks], ballPull[kTracks], ballLfo[kTracks];   // 球現在離家多遠（圈，順時針）：自己轉的、互相推拉的、LFO 推的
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
    float liveMn[kTapes][kLiveCols], liveMx[kTapes][kLiveCols];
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
    // sends：Nong Send 直接送進某一軌的聲音。沒有 Send 的軌道是 nullptr，那條的 IN 就吃 inL / inR
    struct SendIn { const float* l[kTracks] = {}; const float* r[kTracks] = {}; };
    void process (const Params& p, const Transport& tr, float* outL, float* outR, int numSamples,
                  const float* inL = nullptr, const float* inR = nullptr, const SendIn* sends = nullptr);
    void reset();
    void hush();      // Live 停了：清掉所有尾巴

    // 鎖住的帶子：拿出來存檔、放回去。只能在音訊沒在跑、或鎖住的時候叫。
    struct TapeAnchor { double sec = 0.0; double rel[kTracks] = {}; int tail = 0; };   // 鎖住那一刻在歌的哪裡、每軌讀取頭在哪、最後幾個取樣點是接縫用的尾巴（不算在帶子的長度裡）
    int copyTape (std::vector<float>& l, std::vector<float>& r, TapeAnchor& a, int tape = 0) const;
    void setTapes (const float* const* l, const float* const* r, int n, const TapeAnchor& a);   // 各 kTapes 個，沒有的那卷給 nullptr
    void setTape (const float* l, const float* r, int n, const TapeAnchor& a) { const float* ls[kTapes] = { l }; const float* rs[kTapes] = { r }; setTapes (ls, rs, n, a); }
    bool hasTape (int tape) const { return tape == 0 || tapeOn[tape]; }
    bool tapeEmpty() const { return tapeEnd < 64; }
    bool oldSourceBusy (int t) const { return st[t].srcHold > 0; }   // 換音檔之後，舊的那份還在淡出，記憶體先別丟

    ViewState view;

private:
    // 一個接口怎麼接：交疊多長、新的比舊的快幾倍進來、兩邊有多像、新的要偏多少才對得上
    struct Seam { double len = 16.0, slip = 0.0; float inK = 1.0f, rho = 0.0f; bool pow = true, tight = false; };

    struct TrackState
    {
        double head = 0.0;       // 讀取位置（音檔取樣點，絕對位置）
        double oldHead = 0.0;    // 繞回時淡出的舊位置
        double oldRate = 0.0;
        float fade = 0.0f, fadeLen = 1.0f;
        bool fPow = false;       // 這次交疊：false = 直線（兩邊本來就對得上的），true = 等音量（兩邊不相干的）
        float fInK = 1.0f, fRho = 0.0f;   // 新的進來比舊的出去快幾倍；兩邊有多像（-1..1）
        double slip = 0.0;       // 接口上為了對齊波形，實際讀的位置比 head 偏多少（最多 ±6 ms）。head 自己不動，所以 loop 的長度不變
        double winStart = 0.0, winLen = 1.0;   // 取樣點
        double rate = 1.0;       // 掃描速度（已含取樣率換算）
        double pitchRatio = 1.0;
        float gainL = 0.0f, gainR = 0.0f;      // 平滑後
        float peak = 0.0f;
        bool needsSeek = true;
        int cueSerial = 0;
        double fa = 0.0, fb = 0.0;             // 現在用的檔案淡入淡出的邊界（fb = 0：沒有）
        bool cut = false;                      // 窗有沒有因此變短
        long long retrigK = 0;   // 現在是第幾次重播（換了就跳回窗的開頭）
        double lockRel = 0.0;    // 帶子鎖住那一刻，讀取頭在窗裡的位置
        bool soft = false;       // 下一次 seek 從正在響的位置淡過去（歌跳了位置），不要硬切
        bool toNow = false;      // 剛放開鎖：回到現在，舊的那段淡出

        Biquad bq[kMaxStages];
        int stages = 0, filtType = FiltOff;
        double z[2][kMaxStages][2] = {};
        double fLog = 10.0, fQ = 0.71, fGain = 0.0;   // 平滑後的頻率（log2）、Q、增益
        bool filtSnap = true;
        // 換濾波器種類：舊的那一組再跑 10 ms，跟新的對著淡
        Biquad bqOld[kMaxStages];
        double zOld[2][kMaxStages][2] = {};
        int stagesOld = 0;
        float filtX = 0.0f;      // 1 = 還是舊的，0 = 換完了

        bool cont = false;       // 現在是連續播（不是粒子、有東西可播、沒停在 Speed 0）
        float in = 1.0f;         // 連續播剛開始時的淡入（1 = 完全進來了）
        int srcHold = 0;         // 舊的音檔還要讀幾個取樣點（這段時間記憶體不能丟）

        long long gen = 0;       // 讀取頭跳過幾次。粒子記得自己是哪一次生的
        float coh = 0.0f;        // 同一條的粒子疊起來有多整齊（1 = 都在讀同一個時刻，接口上新舊兩批要補音量）
        float genRho = 0.0f;     // 接口兩邊的粒子有多像
        Seam ls;                 // 這個窗的接口長怎樣（窗、速度沒變就不用重算）
        const float* lsSrc = nullptr;
        double lsKey[6] = {};
        bool lsOk = false;
    };

    // 換來源、開關粒子時，原本連續播著的那條聲音還要再響一小段淡出（位置是緩衝裡的絕對位置）
    struct Tail
    {
        Source s;
        double head = 0.0, rate = 0.0, old = 0.0, oldRate = 0.0;
        float fade = 0.0f, fadeLen = 1.0f, g = 1.0f;
        bool fPow = false;
        float fInK = 1.0f, fRho = 0.0f;
        int left = 0;
    };

    struct Grain
    {
        bool active = false;
        int track = 0;
        Source src;              // 這顆在讀哪裡（來源中途換掉也讀完原本的）
        double pos = 0.0, rate = 1.0;
        int age = 0, len = 1;
        int cut = 0;             // > 0：歌跳了位置，這顆還剩幾個取樣點就淡完
        float gl = 1.0f, gr = 1.0f, mono = 0.0f, amp = 1.0f;
        float atk = 0.5f, rel = 0.5f;   // 起頭、尾巴各佔這顆粒子的多少（都是 0.5 = 原本的對稱窗）
        int fType = 0;                  // 自己的濾波器（SVF）
        float fLog = 0.0f, fEnv = 0.0f, fK = 1.4f, fG = 0.0f;
        float fz[2][2] = {};
        int calm = 0;                   // 還有幾個取樣點不用管盡頭（先算好，不必每個點都查）
        bool loop = false;              // 讀到檔（或帶子）的頭尾就接到窗的另一頭，不會讀到空白
        double alt = 0.0;               // 正在接的時候，舊的那一邊讀到哪
        int xf = 0, xfLen = 1;
        float xInK = 1.0f, xRho = 0.0f;
        bool xPow = true;
        long long gen = 0;
    };

    void applyMods (const Params& in, double beat, double sec);
    void lockTape (double sec);
    void control (const Params& p, double beat, double sec);
    void seek (int t, const Params& p, double sec, double beat);
    double nowSpot (int t, bool grain) const;                      // 沒鎖的時候讀取頭該在哪
    double matchSpot (const Source& s, double from, double to, int back) const;     // 在 to 往前 back 個取樣點裡，找跟 from 的波形最接得上的位置
    double bpmNow = 120.0;
    static bool isGrain (const Params& p, int t) { return p.grainOn && p.track[t].count > 0; }
    void renderContinuous (int t, float* out);
    void letGo (int t, bool tail, bool cutGrains, bool inLoop);   // 這條軌道現在的聲音要換掉了：舊的淡出，新的淡入
    void renderTail (int t, float* out);
    int swapLen() const { return std::max (16, (int) (0.010 * sr)); }
    void spawnGrain (const Params& p, long long k);
    void turnGrain (Grain& g, const Params& p);
    int calmRun (const Grain& g) const;
    void frame (const Params& p, double beat, double sec);
    void fft (std::complex<float>* a, bool inverse) const;
    static float read (const Source& s, int c, double pos);
    float readOn (const Source& s, int c, double pos) const;       // 同上，但走到檔（或鎖住的帶子）的盡頭就折回來，不會變成空白
    Seam makeSeam (const Source& s, double base, double from, double to, double rate, double want, bool isLoop) const;
    void align (const Source& s, double base, double from, double to, double rate, double at, Seam& q) const;
    const Seam& loopSeam (int t, const Params& p);
    void beginFade (int t, double old, double oldRate, const Seam& q);
    void beginFade (int t, double old, double oldRate, double len); // 直線的
    bool sameSpot (int t, double old, double rate);
    void turnGen (int t, const Params& p, double old, bool mayAlign);   // 粒子：讀取頭跳了，前後兩批分開算
    double wrapIn (int t, double rel) const;                        // 把位置繞回窗裡

    double sr = 48000.0;
    Source src[kTracks];      // 載入的音檔
    Source eff[kTracks];      // 這條軌道現在真正在讀的東西（音檔，或現場輸入）
    int tapeOf[kTracks] = { -1, -1, -1, -1 };   // 這條軌道聽哪一卷（-1 = 音檔）
    // 帶子。每一卷都一樣長、一起寫、一起鎖，所以「寫到哪」只有一個。記憶體用到哪才佔到哪（calloc），沒放 Send 的那幾卷不佔
    struct Free { void operator() (float* p) const { std::free (p); } };
    struct Tape { std::unique_ptr<float[], Free> ch[2]; float colLo = 1.0f, colHi = -1.0f; };
    Tape tape[kTapes];
    bool tapeOn[kTapes] = {};                // 這卷有 Send 在送。鎖住的時候停在鎖的那一刻的樣子
    long long tapeFrom[kTapes] = {};
    long long liveWritten = 0;               // 緩衝實際寫到哪
    long long tapeEnd = 0;                   // 帶子的「最新」在哪。在錄 = liveWritten；鎖住 = 鎖的那一刻
    int tailLeft = 0;                        // 鎖住之後還要多寫幾個取樣點，讓正在響的粒子和接縫有東西可讀
    double liveSpan = kLiveUse, liveSr = 0.0;
    bool recording = true, lockPending = false;
    int recFade = 0;
    TrackState st[kTracks];
    std::array<Grain, kMaxGrains> grains;
    long long lastGrainK = -1;
    int lastGrain = -1;                      // 最近生的那顆在 grains 的第幾個（-1 = 上一格沒出）
    bool grainJumped = false;                // 歌剛跳過位置，還沒生新的粒子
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
    bool smearStale = true;                              // 剛重置：Smear 裡留著的是以前的，先清掉
    bool smearLive[kTracks] = {};                        // 這條軌道的 Smear 記憶裡有東西
    float gainSlow[kTracks][kBands + 1] = {};            // 慢慢掉的份（Smear）
    double driftAcc[kBands] = {}, lastDealPh = 0.0;
    Orbit orbit;
    float homePhase[kTracks] = {};                       // Phase 旋鈕本來的位置（LFO 推之前）
    int homeSeen = 0;
    bool holdWas = false, holdJump = false, holdWasJump = false;
    uint32_t smearRng = 12345u;
    TrackFxSwap fx[kTracks];
    Tail tail[kTracks];
    bool started = false;                    // 出過聲了沒（剛開機的第一下不用淡入）
    bool wasGrain = false;
    int grainTail = 0;                       // 粒子關掉之後還要算幾個取樣點，讓正在響的淡完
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
    double envLvl = 0.0, envGateEnd = 0.0, envInc = 0.0, envDec = 0.0, envRel = 0.0, envSus = 0.0, seqMix = 0.0, wetZ = 1.0;
    long long seqLast = kNoStep;

    // glitch（跟序列同一排格子，切在加總之後、閘門之前）
    // 四條有開延遲／空間的軌道各走各的（0..3），其他的加在一起（kTracks）。格子的切法大家一樣，各自記自己的聲音
    struct GlitchBus
    {
        std::vector<float> rp[2];
        long long from = 0;            // 從 rpW 的哪裡開始才有自己的聲音
        double zLP[2][2][2] = {}, zHP[2][2][2] = {};
        float srHold[2] = {};
    };
    GlitchBus gb[kTracks + 1];
    void glitch (float (*xs)[2], const bool* use, const Params& p);
    static constexpr int kRpLen = 1 << 17;
    long long rpW = 0, rpStart = 0;
    int rpSlice = 1, rpCount = 0;
    bool rpActive = false;
    float rpFade = 1.0f;
    bool onLP = false, onHP = false, onBT = false, onSR = false;
    double mLP = 0.0, mHP = 0.0, mBT = 0.0, mSR = 0.0, fxK = 0.01;
    Biquad gLP[kMaxStages], gHP[kMaxStages];
    double srPhase = 1.0;

    // 壓平、延遲、空間
    Leveler lvl[kTracks];
    Echo echo[kTracks];
    Room room;
    std::vector<std::complex<float>> trk[kTracks][2];   // 要進延遲／空間的軌道，換手之後的頻譜單獨留著
    std::vector<float> trkOla[kTracks][2];
    bool sendOn[kTracks] = {};
    int sendDrain[kTracks] = {};                        // trkOla 裡還有幾個取樣點沒播完
    float dMix[kTracks] = {}, rMix[kTracks] = {};       // 平滑後的 Mix
    bool sends (const Params& p, float (*bus)[2], const bool* use, float gate, double bps, float* out);
};
} // namespace nong
