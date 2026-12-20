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
};

namespace ids
{
inline juce::String tr (int t, const char* name) { return "t" + juce::String (t + 1) + "_" + name; }
juce::StringArray cycleNames();
juce::StringArray grainNames();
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
    bool seqAll = true;                      // 介面：包絡面板改的是全部的格子，還是只改選到的那一格
    std::atomic<float> bpmNow { 120.0f };    // 介面畫每格的包絡要知道一格多長

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();
    void install (int track, Sample::Ptr s);
    void timerCallback() override;
    void readParams (nong::Params& p) const;

    struct TrackPtrs
    {
        std::atomic<float>* start, *length, *speed, *pitch, *gain, *pan, *phase, *count, *mute;
        std::atomic<float>* lfoRate, *lfoWave, *lfoPhase, *lfoPos, *lfoLen, *lfoSpeed;
        std::atomic<float>* filtType, *filtFreq, *filtQ, *filtGain, *lfoFilt;
    };
    TrackPtrs tp[nong::kTracks];
    std::atomic<float>* dealSync, *dealRate, *dealHz, *dealWave, *hardness, *spread, *spreadMode, *dealDepth;
    std::atomic<float>* grainOn, *grainSync, *grainRate, *grainHz, *grainSize, *chaos, *spray, *scatter;
    std::atomic<float>* seed, *master, *play, *seqOn, *seqRate, *seqLen, *seqDepth;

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

    JUCE_DECLARE_WEAK_REFERENCEABLE (NongProcessor)
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (NongProcessor)
};
