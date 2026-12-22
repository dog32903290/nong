// 弄 — 插件外殼：參數、載入音檔、跟 Live 的 transport 對時，然後把事情交給引擎
#pragma once

#include <juce_audio_utils/juce_audio_utils.h>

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
    juce::uint32 retiredAt = 0;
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
float seqBeats (int index);
float cycleBeats (int index);
float grainBeats (int index);
}

class NongProcessor : public juce::AudioProcessor, private juce::Timer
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
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    // 以下只在介面執行緒用
    void loadFile (int track, const juce::File& file);
    void clearTrack (int track);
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
    void randomizeSeq();
    void randomizeRow (int row);             // 0 = RP，1..4 = LP、HP、BT、SR，5 = GATE
    // 窗：四條連動、吸附拍子（介面的開關）、每條軌道四個記憶點（位置、長度；位置 < 0 = 空的）
    bool winLink = false, winSnap = false;
    float winMem[nong::kTracks][4][2] = { { {-1,0},{-1,0},{-1,0},{-1,0} }, { {-1,0},{-1,0},{-1,0},{-1,0} }, { {-1,0},{-1,0},{-1,0},{-1,0} }, { {-1,0},{-1,0},{-1,0},{-1,0} } };
    double sampleRateNow() const { return sr; }
    float uiScale = 1.0f;                    // 介面：視窗縮放了多少（跟著 set 存）
    int seqPreset = -1;                      // 現在是哪個預設；-1 = 自己改過了
    bool hasCustomSeq() const { return customSeq.isNotEmpty(); }
    void restoreCustomSeq();                 // 回到套預設之前你自己畫的那一份

    // 全部亂數：每一區可以勾要不要動。amount 0..1 = 離現在的位置最多跑多遠。
    enum RndSection { RndTracks = 1, RndFilters = 2, RndHandoff = 4, RndGrain = 8, RndLfo = 16, RndSeq = 32 };
    int rndMask = RndTracks | RndHandoff | RndGrain | RndLfo;
    void randomizeAll();
    void undoRandomize();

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
    bool canUndoRandomize() const { return ! rndUndo.empty(); }

    // LFO 的去處
    ModSlot mods[kSources][nong::kSlots];
    int mapLfo = -1, mapSlot = -1;           // 介面：哪一格正在等你點一顆旋鈕（-1 = 沒有）
    void assignMod (int target, int track);  // 把正在等的那一格指到這個參數
    void setMod (int lfo, int slot, int target, int track);
    juce::String modsToString() const;
    void modsFromString (const juce::String&);
    std::atomic<float> inLevel { 0.0f };     // 送進來的聲音有多大（介面顯示用）
    bool isLive (int track) const { return tp[track].live->load() > 0.5f; }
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
    bool tapeSaved() const { return tapePath.isNotEmpty() && savedGen == engine.view.tapeGen.load(); }
    juce::String tapeFileName() const { return juce::File (tapePath).getFileName(); }
    void touched() { updateHostDisplay (juce::AudioProcessor::ChangeDetails().withNonParameterStateChanged (true)); }
    bool seqAll = true;                      // 介面：包絡面板改的是全部的格子，還是只改選到的那一格
    std::atomic<float> bpmNow { 120.0f };    // 介面畫每格的包絡要知道一格多長

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();
    void install (int track, Sample::Ptr s);
    void timerCallback() override;
    void readParams (nong::Params& p) const;
    juce::uint32 customHash() const;
    juce::uint32 lastHash = 0;

    juce::String seqToString() const;
    void seqFromString (const juce::String&);
    juce::String customSeq;                  // 套預設之前手畫的格子（跟 seq 同一種寫法），後面接「|長度」
    int lastPat = 0;
    bool lastSeqRnd = false, lastSeedNext = false, lastRndGo = false;
    std::atomic<float>* seqPatP, *seqRndP, *seedNextP, *rndGoP, *rndAmtP;
    std::vector<float> rndUndo;

    struct Scene { bool used = false; std::vector<float> v; };   // v：每個參數 0..1 的位置，順序照 sceneParams
    Scene scenes[kScenes];
    juce::Array<juce::RangedAudioParameter*> sceneParams;        // 場景會記的參數（不含播放、錄音帶、Macro 的值、場景自己）
    std::atomic<float> morphDelta[nong::kNumTargets][nong::kTracks];   // Morph 轉到底時，每個去處要推多少
    void recallScene (int n);
    void updateMorph();
    int lastScene = 0, lastSceneB = 0;
    std::atomic<float>* macVal[kMacros], *macAmt[kMacros][nong::kSlots], *morphP, *sceneP, *sceneBP;

    // 鎖住的帶子：存 set 時寫成 wav，路徑記在狀態裡；開 set 時讀回來放進引擎
    bool saveTape();
    void applyTape();
    juce::String tapePath;
    int savedGen = -1;
    juce::AudioBuffer<float> tapeBuf;
    double tapeSr = 0.0;
    nong::Engine::TapeAnchor tapeAnchor;

    struct TrackPtrs
    {
        std::atomic<float>* start, *length, *speed, *pitch, *gain, *pan, *phase, *count, *mute;
        std::atomic<float>* filtType, *filtFreq, *filtQ, *filtGain, *live;
        std::atomic<float>* fxType, *fxAmt, *fxMix;
    };
    TrackPtrs tp[nong::kTracks];
    struct LfoPtrs { std::atomic<float>* sync, *rate, *hz, *wave, *phase, *depth, *spread, *smooth, *jitter, *steps, *hold, *amt[nong::kSlots]; };
    LfoPtrs lp[nong::kLfos];
    std::atomic<float>* dealSync, *dealRate, *dealHz, *dealWave, *hardness, *spread, *spreadMode, *dealDepth;
    std::atomic<float>* grainOn, *grainSync, *grainRate, *grainHz, *grainSize, *chaos, *spray, *scatter, *grainRevP, *grainShapeP, *grainPitchRndP, *grainScaleP;
    std::atomic<float>* grainX[11] = {};
    std::atomic<float>* recOn, *recBars, *recQuant, *dealHoldP, *dealOffsetP, *freezeP;
    std::atomic<float>* dealX[5] = {};
    std::atomic<float>* seqSwingP, *rowLenP[5];
    std::atomic<float>* envGainP, *envAtkP, *envRelP, *envAmt[nong::kSlots];
    float envZ = 0.0f;
    bool midiLock = false, midiFreeze = false;   // MIDI 音符按住的鎖帶子、Freeze
    int evOffset[nong::Params::kMaxEv], evKind[nong::Params::kMaxEv], evVal[nong::Params::kMaxEv], evCount = 0;
    std::atomic<float>* seed, *master, *play, *seqOn, *seqRate, *seqLen, *seqDepth, *seqLP, *seqHP, *seqBits, *seqSR;

    // 音檔的交接：介面執行緒放進 next，音訊執行緒在每個 block 開頭拿走
    Sample::Ptr owned[nong::kTracks];
    juce::ReferenceCountedArray<Sample> garbage;
    std::atomic<Sample*> next[nong::kTracks];
    std::atomic<Sample*> inUse[nong::kTracks];
    Sample* current[nong::kTracks] = {};
    std::atomic<int> loading[nong::kTracks];
    juce::String missing[nong::kTracks];
    juce::AudioFormatManager formats;
    juce::ThreadPool pool { 1 };

    // transport 停止時自己往前數
    double freeBeat = 0.0, freeSec = 0.0, expectedBeat = 0.0;
    bool wasPlaying = false;
    float runGain = 1.0f;   // 暫停／繼續時的淡出淡入
    double sr = 48000.0;
    juce::AudioBuffer<float> inCopy;

    JUCE_DECLARE_WEAK_REFERENCEABLE (NongProcessor)
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (NongProcessor)
};
