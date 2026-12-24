// 弄 — 插件外殼：參數、載入音檔、跟 Live 的 transport 對時，然後把事情交給引擎
#pragma once

#include <juce_audio_utils/juce_audio_utils.h>

#include "Bus.h"
#include "Engine.h"

// 一個載入到記憶體的音檔
struct Sample : juce::ReferenceCountedObject
{
    using Ptr = juce::ReferenceCountedObjectPtr<Sample>;
    static constexpr int kBlock = 256;

    juce::AudioBuffer<float> buf;
    double sampleRate = 48000.0;
    juce::File file;
    std::vector<float> mn, mx;   // 每 256 點的最小／最大值，畫波形用
    double loopA = 0.0, loopB = 0.0;   // 檔案自己的淡入到哪、淡出從哪開始（loop 時跳過，見 findLoopEnds）
    juce::uint32 retiredAt = 0;
    const int id = ++counter();  // 每載入一次就是新的一號（記憶體位址會重用，不能拿來認「是不是同一個」）
    static std::atomic<int>& counter() { static std::atomic<int> n { 0 }; return n; }
};

// 序列每一格的資料。介面執行緒寫、音訊執行緒讀，所以每個值都是 atomic。
struct StepData
{
    std::atomic<bool> on { false };
    std::atomic<float> a { 0.002f }, d { 0.15f }, s { 0.3f }, r { 0.08f }, gate { 0.5f };
    std::atomic<float> prob { 1.0f };                           // 這一格出現的機率
    std::atomic<int> rp { 0 };                                  // 重複：0 關，1..4 = 切成 2、3、4、8 段
    std::atomic<bool> fx[4] { { false }, { false }, { false }, { false } };   // LP、HP、BT、SR
};

constexpr int kMacros = 4;                              // Macro 旋鈕有幾顆
constexpr int kEnvSrc = nong::kLfos + kMacros;          // 第 8 個來源：跟著 Audio In 音量走的那一個
constexpr int kSources = kEnvSrc + 1;                   // 可以推旋鈕的東西：四顆 LFO、四顆 Macro、一個音量跟隨
constexpr int kScenes = 8;

// 一顆 LFO 的一個去處：推哪個參數、推哪條軌道（-1 = 四條都推）。推多少是 Live 看得到的參數。
struct ModSlot { std::atomic<int> target { 0 }, track { -1 }; };

namespace ids
{
inline juce::String lfo (int l, const char* name) { return "lfo" + juce::String (l + 1) + "_" + name; }
inline juce::String mac (int m) { return "mac" + juce::String (m + 1); }
// 第 l 個來源（0-3 = LFO，4-7 = Macro）的第 s 個去處推多少
inline juce::String amt (int l, int s) { if (l >= nong::kLfos + 4) return "env_amt" + juce::String (s + 1); return (l < nong::kLfos ? "lfo" + juce::String (l + 1) : "mac" + juce::String (l - nong::kLfos + 1)) + "_amt" + juce::String (s + 1); }
inline juce::String tr (int t, const char* name) { return "t" + juce::String (t + 1) + "_" + name; }
juce::StringArray cycleNames();
juce::StringArray grainNames();
juce::StringArray recNames();
float recBars (int index);
juce::StringArray waveNames();
juce::StringArray filterNames();
juce::StringArray seqNames();
juce::StringArray backNames();
float backBeats (int index);
juce::String line (int from, int to);   // 相位環上從哪顆球到哪顆球的那條線
float seqBeats (int index);
float cycleBeats (int index);
float grainBeats (int index);
}

class NongProcessor : public juce::AudioProcessor, private juce::Timer, private juce::AudioProcessorValueTreeState::Listener
{
public:
    NongProcessor();
    ~NongProcessor() override;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "Nong"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 30.0; }   // 延遲和空間會拖尾巴

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    // 以下只在介面執行緒用
    void loadFile (int track, const juce::File& file, juce::int64 length = 0);   // length：存檔時它有幾個取樣點（0 = 不知道），檔不見了要找回來時認人用
    static inline int lookEvery = 3000;      // 檔不見了，隔多久再找一次（毫秒，每次加倍）
    void clearTrack (int track);
    // 你自己丟進來的檔：先看讀不讀得了；換成不同的檔，舊檔的 cue 和 A–D 就清掉（位置對不上了）。可以 Undo
    bool openFile (int track, const juce::File& file);
    void emptyTrack (int track);                          // 你自己按的清掉（連 cue 和 A–D；可以 Undo）
    juce::String noteFor (int track) const { return juce::Time::getMillisecondCounter() < noteUntil[track] ? note[track] : juce::String(); }   // 波形上要說的一句話，幾秒就消失
    Sample::Ptr getSample (int track) const { return owned[track]; }
    bool isLoading (int track) const { return loading[track].load() > 0; }
    juce::String getMissingPath (int track) const { return missing[track]; }

    juce::AudioProcessorValueTreeState apvts;
    nong::Engine engine;

    StepData steps[nong::kSteps];
    // 序列的預設（現成的 pattern，每格連包絡一起換）
    static int numSeqPresets();
    static juce::String seqPresetName (int index);
    void applySeqPreset (int index, bool alsoLength);
    void pickPattern (int index);            // 你在介面上換的：可以 Undo
    void drawn() { seqPreset = -1; seqMine = true; }      // 你動手改了格子
    void randomizeSeq();
    void randomizeRow (int row);             // 0 = RP，1..4 = LP、HP、BT、SR，5 = GATE
    // 窗：四條連動、吸附拍子（介面的開關）、每條軌道的記憶點（位置、長度；位置 < 0 = 空的）。0–3 是音檔的 A–D，4–7 是 Audio In 的 A–D（檔裡的位置跟帶子上的位置是兩回事）
    bool winLink = false, winSnap = false;
    std::atomic<bool> skipFades[nong::kTracks];   // loop 跳過檔案自己的淡入淡出（預設開）
    bool hasOwnFades (int t);                     // 這條的檔（或跟它一樣長的）有沒有
    void setSkipFades (int t, bool on);           // 一樣長的檔一起切
    // cue 點：每條軌道一個（在檔裡的位置，-1 = 沒設）。cueTrack / cueAll = 現在就從 cue 點開始播。
    std::atomic<float> cuePos[nong::kTracks];
    std::atomic<double> cueAt[nong::kTracks];
    std::atomic<int> cueReq[nong::kTracks], cueSerial[nong::kTracks];
    void cueTrack (int t) { if (t >= 0 && t < nong::kTracks) cueReq[t] = 1; }
    void cueAll() { for (auto& r : cueReq) r = 1; }
    static constexpr int kWinMem = 8;
    float winMem[nong::kTracks][kWinMem][2];
    double sampleRateNow() const { return sr; }
    float uiScale = 1.0f;                    // 介面：視窗縮放了多少（跟著 set 存）
    int seqPreset = -1;                      // 現在是哪個預設；-1 = 自己改過了
    // 你自己畫過的格子，最近六份，新的在前面。被 pattern、Rnd、R 蓋掉之前自動留一份
    static constexpr int kCustoms = 6;
    bool hasCustomSeq() const { return ! customs.isEmpty(); }
    int numCustoms() const { return customs.size(); }
    juce::String customPreview (int k) const;
    void restoreCustomSeq (int k = 0);

    // 全部亂數：每一區可以勾要不要動。amount 0..1 = 離現在的位置最多跑多遠。
    enum RndSection { RndTracks = 1, RndFilters = 2, RndHandoff = 4, RndGrain = 8, RndLfo = 16, RndSeq = 32, RndSends = 64 };
    int rndMask = RndTracks | RndHandoff | RndGrain | RndLfo;
    void randomizeAll();

    // ---------- Undo ----------
    // 一個 Action 活著的期間做的事算一步。Undo 只把那一步改到的東西放回去，之後手動轉過的別的旋鈕不動。
    struct Snap;
    struct Action
    {
        Action (NongProcessor&, const juce::String& what);
        ~Action();
        NongProcessor& p;
        juce::String what;
        std::unique_ptr<Snap> before;
        JUCE_DECLARE_NON_COPYABLE (Action)
    };
    static constexpr int kUndo = 20;
    int undoCount() const { return (int) undoSteps.size(); }
    juce::String undoName() const;
    void undo();

    // ---------- Preset：整台的「玩法」。不動載入的聲音、窗、Mute、Audio In、Master ----------
    static int numFactoryPresets();
    static juce::String factoryPresetName (int i);
    static juce::String factoryPresetCategory (int i);
    void loadFactoryPreset (int i);
    static juce::File presetDir();                       // ~/Music/Nong/Presets
    static juce::StringArray userPresets();
    bool loadUserPreset (const juce::String& name);
    bool saveUserPreset (const juce::String& name);
    juce::String presetToText() const;
    void applyPresetText (const juce::String& text);
    juce::String presetName { "Init" };                  // 現在這個 preset 的名字（顯示用；改過旋鈕不會自己變）
    juce::Array<juce::RangedAudioParameter*> presetParams;

    // LFO 的去處
    ModSlot mods[kSources][nong::kSlots];
    int mapLfo = -1, mapSlot = -1;           // 介面：哪一格正在等你點一顆旋鈕（-1 = 沒有）
    void assignMod (int target, int track);  // 把正在等的那一格指到這個參數
    void cancelMap() { mapLfo = mapSlot = -1; }
    void setMod (int lfo, int slot, int target, int track);
    juce::String modsToString() const;
    void modsFromString (const juce::String&);
    std::atomic<float> inLevel { 0.0f };     // 送進來的聲音有多大（介面顯示用）
    bool isLive (int track) const { return tp[track].live->load() > 0.5f; }
    // 正在收音的軌道：窗貼著「現在」，只有你自己拖得動它。場景、Morph、RND、LINK、Undo 都不准碰（一碰就變成在聽幾秒前）
    bool frozen() const { return freezeP->load() > 0.5f || midiFreeze.load(); }
    bool windowPinned (int track) const { return isLive (track) && engine.view.liveRec.load(); }
    // Solo：有任何一條 S 亮著，就只有亮的那幾條在響（M 先不管）
    bool silenced (int track) const { bool any = false; for (const auto& s : tp) any = any || s.solo->load() > 0.5f; return any ? tp[track].solo->load() <= 0.5f : tp[track].mute->load() > 0.5f; }
    // 相位環：現在真正有作用的線（[a][b]：a 對 b，1 = 拉、-1 = 推）；點一條 = 沒有 → 拉 → 推 → 沒有
    void readLines (float (&w)[nong::kTracks][nong::kTracks]) const;
    void cycleLine (int from, int to);
    std::atomic<uint32_t> ballHeld { 0 };    // 滑鼠正拖著哪幾顆球
    // 改了不是參數的東西（格子、包絡、LFO 指到哪、換音檔）要跟 Live 說一聲，不然它不知道 set 有變、關掉時不問存檔
    // 場景：存下全部旋鈕的位置。點一格 = 回到那一格；Morph = 從現在這格往另一格滑過去。
    bool sceneUsed (int n) const { return n >= 0 && n < kScenes && scenes[n].used; }
    void storeScene (int n);
    void selectScene (int n);          // 回到第 n 格（旋鈕全部跳過去，Morph 歸零）
    void clearScene (int n);
    void setMorphTarget (int n);
    // Morph 現在把這個去處推了多少（介面畫旋鈕上的點用）
    float morphPush (int target, int track) const { return morphP->load() * morphDelta[target][juce::jmax (0, track)].load(); }
    int currentScene() const { return (int) std::lround (sceneP->load()) - 1; }
    int morphTarget() const { return (int) std::lround (sceneBP->load()) - 1; }

    std::atomic<float> envValue { 0.0f };   // 音量跟隨現在的值（0..1），介面畫表用

    // 鎖住的帶子有沒有存成檔了（Live 存 set 的時候才會寫）
    bool tapeSaved (int tape = 0) const { return tapePath[tape].isNotEmpty() && savedGen[tape] == engine.view.tapeGen.load(); }
    juce::String tapeFileName (int tape = 0) const { return juce::File (tapePath[tape]).getFileName(); }
    // 指到這一軌的 Nong Send 送進來多大聲（-1 = 沒有 Send）
    std::atomic<float> sendLevel[nong::kTracks];
    int tapeOf (int track) const { return juce::jmax (0, engine.view.tapeOf[track].load()); }
    // 播放／暫停。跟著 Live 的播放鍵走；你按 Nong 自己的鍵 = 只管這一顆，到 Live 下一次播或停為止
    bool isRunning() const { return running.load(); }
    void setRunning (bool on);
    bool hostStopped() const { return followsHost && ! hostOn.load(); }    // 停住是因為 Live 停著
    void touched() { updateHostDisplay (juce::AudioProcessor::ChangeDetails().withNonParameterStateChanged (true)); }
    bool seqAll = true;                      // 介面：包絡面板改的是全部的格子，還是只改選到的那一格
    std::atomic<float> bpmNow { 120.0f };    // 介面畫每格的包絡要知道一格多長

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();
    void install (int track, Sample::Ptr s);
    void say (int track, const juce::String& text) { note[track] = text; noteUntil[track] = juce::Time::getMillisecondCounter() + 5000; }
    juce::String note[nong::kTracks];
    juce::uint32 noteUntil[nong::kTracks] = {};
    juce::String wantFile[nong::kTracks];     // 最後一次要求載入的檔（還在讀的也算）；空的 = 沒有
    // 檔不見了。最常見的原因：Live 第一次存 set 時，把暫存專案裡的音檔搬進專案資料夾（插件記的路徑它不會幫忙改）
    void watchFiles (juce::uint32 now);                    // 每 2 秒看一次檔還在不在
    void lookFor (int track, bool reload);                 // 照檔名找。reload = 記憶體裡沒有，找到要重讀
    void rescue (int track);                               // 到處都找不到，但記憶體裡還有：寫一份到 ~/Music/Nong/Samples
    juce::int64 wantLen[nong::kTracks] = {};
    bool gone[nong::kTracks] = {};
    int looking[nong::kTracks] = { -1, -1, -1, -1 };        // 正在替第幾次載入（loadTicket）找；-1 = 沒有
    int looks[nong::kTracks] = {};
    juce::uint32 nextLook[nong::kTracks] = {}, nextWatch = 0;
    int loadTicket[nong::kTracks] = {};       // 讀到一半又換了別的：舊的讀完也不要裝上去
    bool freshFile[nong::kTracks] = {};       // 讀完裝上去時，把舊檔的 cue 和 A–D 清掉
    void dropMarks (int track);
    void timerCallback() override;
    void readParams (nong::Params& p) const;
    juce::uint32 customHash() const;
    juce::uint32 lastHash = 0;

    juce::String seqToString() const;
    void seqFromString (const juce::String&);
    juce::StringArray customs;               // 每一份 = 跟 seq 同一種寫法，後面接「|長度」
    bool seqMine = false;                    // 現在的格子是你畫的：被蓋掉之前要留一份
    void stashCustom();
    void syncPattern();                      // Seq Pattern 那顆參數和格子對齊
    int lastPat = 0;
    bool lastSeqRnd = false, lastSeedNext = false, lastRndGo = false;
    std::atomic<float>* seqPatP, *seqRndP, *seedNextP, *rndGoP, *rndAmtP;

    // v：每個參數 0..1 的位置，順序照 sceneParams。in：存的時候哪幾條軌道在用 Audio In（第 t 個位元）——窗只有在來源一樣時才有意義
    struct Scene { bool used = false; std::vector<float> v; int in = 0; };
    int liveMask() const { int m = 0; for (int t = 0; t < nong::kTracks; ++t) if (isLive (t)) m |= 1 << t; return m; }
    void recallWindow (int track, float start, float length, bool fromLive);   // 0..1 的窗；來源不一樣就不搬，音檔的窗先記著等關掉 IN
    Scene scenes[kScenes];
    juce::Array<juce::RangedAudioParameter*> sceneParams;        // 場景會記的參數（不含播放、錄音帶、Macro 的值、場景自己）
    std::atomic<float> morphDelta[nong::kNumTargets][nong::kTracks];   // Morph 轉到底時，每個去處要推多少
    std::atomic<int> morphWin[nong::kTracks];                          // Morph 兩頭的窗都屬於哪一種來源：0 音檔、1 Audio In、-1 兩頭不一樣（不推）
    void recallScene (int n);
    void updateMorph();
    int lastScene = 0, lastSceneB = 0;
    std::atomic<int> sceneReq { 0 };           // MIDI 音符要叫哪一格（1..8，0 = 沒有）

public:
    struct Snap
    {
        std::vector<float> v;                 // 順序照 undoParams
        std::vector<int> mod;
        juce::String seq, preset, file[nong::kTracks];
        int pat = -1, in = 0;
        bool mine = false;
        Scene sc[kScenes];
        float cue[nong::kTracks] = {}, mem[nong::kTracks][kWinMem][2] = {}, fs[nong::kTracks] = {}, fl[nong::kTracks] = {};
        double cueAt[nong::kTracks] = {};
    };

private:
    struct UndoStep { juce::String what; std::unique_ptr<Snap> a, b; };
    std::vector<UndoStep> undoSteps;
    int actionDepth = 0;
    juce::Array<juce::RangedAudioParameter*> undoParams;
    std::unique_ptr<Snap> snap() const;
    static bool sameSnap (const Snap&, const Snap&);

    std::atomic<float>* macVal[kMacros], *macAmt[kMacros][nong::kSlots], *morphP, *sceneP, *sceneBP;

    // 鎖住的帶子：存 set 時寫成 wav，路徑記在狀態裡；開 set 時讀回來放進引擎
    bool saveTape();
    void applyTape();
    bool saveTape (int tape);
    juce::String tapePath[nong::kTapes];
    int savedGen[nong::kTapes];
    juce::AudioBuffer<float> tapeBuf[nong::kTapes];
    double tapeSr = 0.0;
    nong::Engine::TapeAnchor tapeAnchor;

    struct TrackPtrs
    {
        std::atomic<float>* start, *length, *speed, *pitch, *gain, *pan, *phase, *count, *mute;
        std::atomic<float>* filtType, *filtFreq, *filtQ, *filtGain, *live;
        std::atomic<float>* fxType, *fxAmt, *fxMix, *retrig, *retrigMs;
        std::atomic<float>* lvl, *lvlAmt, *dlyTime, *dlyMs, *dlyFb, *dlyMix, *revMix;
        std::atomic<float>* solo, *spin;
    };
    TrackPtrs tp[nong::kTracks];
    struct LfoPtrs { std::atomic<float>* sync, *rate, *hz, *wave, *phase, *depth, *spread, *smooth, *jitter, *steps, *hold, *amt[nong::kSlots]; };
    LfoPtrs lp[nong::kLfos];
    std::atomic<float>* dealSync, *dealRate, *dealHz, *dealWave, *hardness, *spread, *spreadMode, *dealDepth;
    std::atomic<float>* grainOn, *grainSync, *grainRate, *grainHz, *grainSize, *chaos, *spray, *scatter, *grainRevP, *grainShapeP, *grainPitchRndP, *grainScaleP;
    std::atomic<float>* grainX[11] = {};
    std::atomic<float>* recOn, *recBars, *recQuant, *dealHoldP, *dealOffsetP, *freezeP;
    std::atomic<float>* dealX[5] = {};
    std::atomic<float>* ballP[7] = {}, *lineP[nong::kTracks][nong::kTracks] = {};   // Roam、Lines、Interplay、Kick、Return、Home、Seq Mix
    std::atomic<int> homeSerial { 0 };
    bool lastHome = false;
    std::atomic<float>* revDecayP, *revToneP;
    std::atomic<float>* seqSwingP, *rowLenP[5];
    std::atomic<float>* envGainP, *envAtkP, *envRelP, *envAmt[nong::kSlots];
    float envZ = 0.0f;
    std::atomic<bool> midiLock { false }, midiFreeze { false };   // MIDI 音符按住的鎖帶子、Freeze

    // 音訊執行緒想改一顆旋鈕：聲音當下就照新的值走，旋鈕由計時器跟上（音訊執行緒不能直接動 Live 的參數）
    struct Pending
    {
        mutable std::atomic<float> want { -1.0f };   // < 0 = 沒有
        float seen = 0.0f;
        void set (float v, float knob) { seen = knob; want = v; }
        float read (float knob) const { const float w = want.load(); if (w < 0.0f) return knob; if (knob != seen) { want = -1.0f; return knob; } return w; }
    };
    Pending startWant[nong::kTracks], lenWant[nong::kTracks], recWant;
    std::atomic<bool> restoring { false };       // 正在載入存檔：開關變了不算「按下去」
    bool liveWas[nong::kTracks] = {}, recWas = true;
    std::atomic<float> fileStart[nong::kTracks], fileLen[nong::kTracks];   // 關掉 IN 時窗要回到音檔的哪裡、多長（-1 = 沒有要改）
    float lockEdge[nong::kTracks] = { 1.0f, 1.0f, 1.0f, 1.0f };        // 鎖住那一刻窗的右緣（1 = 現在）
    void followLock (nong::Params& p);
    int evOffset[nong::Params::kMaxEv], evKind[nong::Params::kMaxEv], evVal[nong::Params::kMaxEv], evCount = 0;
    std::atomic<float>* seed, *master, *play, *seqOn, *seqRate, *seqLen, *seqDepth, *seqLP, *seqHP, *seqBits, *seqSR;

    // 音檔的交接：介面執行緒放進 next，音訊執行緒在每個 block 開頭拿走
    Sample::Ptr owned[nong::kTracks];
    juce::ReferenceCountedArray<Sample> garbage;
    std::atomic<Sample*> next[nong::kTracks];
    std::atomic<Sample*> inUse[nong::kTracks], fading[nong::kTracks];   // 引擎正在讀的、和換掉之後還在淡出的
    Sample* current[nong::kTracks] = {};
    std::atomic<int> loading[nong::kTracks];
    juce::String missing[nong::kTracks];
    juce::AudioFormatManager formats;
    juce::ThreadPool pool { 1 };

    // transport 停止時自己往前數
    double freeBeat = 0.0, freeSec = 0.0, expectedBeat = 0.0;
    bool wasPlaying = false;
    void parameterChanged (const juce::String&, float v) override { running = v > 0.5f; }   // 只聽 play 這一顆（automation、控制器）
    std::atomic<bool> running { true }, hostOn { false }, relink { true }, followsHost { false };   // relink：剛打開，先看 Live 現在是播還是停
    bool hushWhenSilent = false, cleanStart = false, everRan = false;
    float runGain = 1.0f;   // 暫停／繼續時的淡出淡入
    double sr = 48000.0;
    juce::AudioBuffer<float> inCopy;
    nong::bus::Rx rx;                    // 從 Nong Send 直接送進來的聲音
    juce::AudioBuffer<float> sendBuf;    // 每軌左右各一條
    int inHold = 0;         // 關掉 IN 之後，輸入再收一小段，讓正在淡出的有聲音可讀

    JUCE_DECLARE_WEAK_REFERENCEABLE (NongProcessor)
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (NongProcessor)
};
