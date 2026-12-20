#include "PluginProcessor.h"

#include "PluginEditor.h"

using namespace nong;

namespace ids
{
juce::StringArray cycleNames() { return { "1/32", "1/16", "1/8", "1/4", "1/2", "1", "2", "4", "8", "16", "32", "64" }; }   // 小節
juce::StringArray grainNames() { return { "1/1", "1/2", "1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32", "1/64" }; }
juce::StringArray waveNames() { return { juce::String::fromUTF8 ("正弦"), juce::String::fromUTF8 ("三角"), juce::String::fromUTF8 ("鋸齒"),
                                         juce::String::fromUTF8 ("方波"), juce::String::fromUTF8 ("平滑亂數"), juce::String::fromUTF8 ("階梯亂數") }; }
// 順序要跟 Engine.h 的 FilterType 一樣
juce::StringArray filterNames() { return { juce::String::fromUTF8 ("關"), juce::String::fromUTF8 ("低切48"), juce::String::fromUTF8 ("低切12"),
                                           juce::String::fromUTF8 ("低架"), juce::String::fromUTF8 ("鐘形"), juce::String::fromUTF8 ("凹口"),
                                           juce::String::fromUTF8 ("高架"), juce::String::fromUTF8 ("高切12"), juce::String::fromUTF8 ("高切48") }; }

float cycleBeats (int i)
{
    static const float v[] = { 0.125f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f, 16.0f, 32.0f, 64.0f, 128.0f, 256.0f };
    return v[juce::jlimit (0, 11, i)];
}

juce::StringArray seqNames() { return { "1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32" }; }

float seqBeats (int i)
{
    static const float v[] = { 1.0f, 0.5f, 1.0f / 3.0f, 0.25f, 1.0f / 6.0f, 0.125f };
    return v[juce::jlimit (0, 5, i)];
}

float grainBeats (int i)
{
    static const float v[] = { 4.0f, 2.0f, 1.0f, 0.5f, 1.0f / 3.0f, 0.25f, 1.0f / 6.0f, 0.125f, 0.0625f };
    return v[juce::jlimit (0, 8, i)];
}
}

namespace
{
juce::String u8 (const char* s) { return juce::String::fromUTF8 (s); }

std::unique_ptr<juce::AudioParameterFloat> fl (const juce::String& id, const juce::String& name, float lo, float hi, float def,
                                               float skewMid = 0.0f, const juce::String& label = {})
{
    juce::NormalisableRange<float> r (lo, hi);
    if (skewMid > 0.0f) r.setSkewForCentre (skewMid);
    return std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { id, 1 }, name, r, def,
                                                        juce::AudioParameterFloatAttributes().withLabel (label));
}

// 頻率：旋鈕每轉一格是同樣的音程（對數）
std::unique_ptr<juce::AudioParameterFloat> hz (const juce::String& id, const juce::String& name, float lo, float hi, float def)
{
    juce::NormalisableRange<float> r (lo, hi,
        [] (float a, float b, float v) { return a * std::pow (b / a, v); },
        [] (float a, float b, float x) { return juce::jlimit (0.0f, 1.0f, std::log (juce::jmax (a, x) / a) / std::log (b / a)); });
    return std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { id, 1 }, name, r, def,
        juce::AudioParameterFloatAttributes().withLabel (" Hz").withStringFromValueFunction ([] (float v, int) { return juce::String (v, v < 100.0f ? 1 : 0); }));
}

std::unique_ptr<juce::AudioParameterChoice> ch (const juce::String& id, const juce::String& name, const juce::StringArray& c, int def)
{
    return std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { id, 1 }, name, c, def);
}

std::unique_ptr<juce::AudioParameterBool> bo (const juce::String& id, const juce::String& name, bool def)
{
    return std::make_unique<juce::AudioParameterBool> (juce::ParameterID { id, 1 }, name, def);
}
}

juce::AudioProcessorValueTreeState::ParameterLayout NongProcessor::createLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout l;
    static const float defPhase[] = { 0.0f, 0.5f, 0.25f, 0.75f };

    for (int t = 0; t < kTracks; ++t)
    {
        const auto n = juce::String (t + 1) + " ";
        l.add (fl (ids::tr (t, "start"), n + u8 ("窗位置"), 0.0f, 1.0f, 0.0f));
        l.add (fl (ids::tr (t, "length"), n + u8 ("窗長度"), 0.0005f, 1.0f, 1.0f, 0.1f));
        l.add (fl (ids::tr (t, "speed"), n + u8 ("速度"), -4.0f, 4.0f, 1.0f));
        l.add (fl (ids::tr (t, "pitch"), n + u8 ("音高"), -24.0f, 24.0f, 0.0f, 0.0f, " st"));
        l.add (fl (ids::tr (t, "gain"), n + u8 ("音量"), -60.0f, 12.0f, 0.0f, -12.0f, " dB"));
        l.add (fl (ids::tr (t, "pan"), n + u8 ("左右"), -1.0f, 1.0f, 0.0f));
        l.add (fl (ids::tr (t, "phase"), n + u8 ("換手相位"), 0.0f, 1.0f, defPhase[t]));
        l.add (std::make_unique<juce::AudioParameterInt> (juce::ParameterID { ids::tr (t, "count"), 1 }, n + u8 ("格數"), 0, 8, 1));
        l.add (bo (ids::tr (t, "mute"), n + u8 ("靜音"), false));
        l.add (ch (ids::tr (t, "lfoRate"), n + u8 ("LFO 週期"), ids::cycleNames(), 7));
        l.add (ch (ids::tr (t, "lfoWave"), n + u8 ("LFO 波形"), ids::waveNames(), 0));
        l.add (fl (ids::tr (t, "lfoPhase"), n + u8 ("LFO 相位"), 0.0f, 1.0f, 0.0f));
        l.add (fl (ids::tr (t, "lfoPos"), n + u8 ("LFO→位置"), -1.0f, 1.0f, 0.0f));
        l.add (fl (ids::tr (t, "lfoLen"), n + u8 ("LFO→長度"), -1.0f, 1.0f, 0.0f));
        l.add (fl (ids::tr (t, "lfoSpeed"), n + u8 ("LFO→速度"), -1.0f, 1.0f, 0.0f));
        l.add (ch (ids::tr (t, "filtType"), n + u8 ("濾波器"), ids::filterNames(), 0));
        l.add (hz (ids::tr (t, "filtFreq"), n + u8 ("濾波頻率"), 20.0f, 20000.0f, 1000.0f));
        l.add (fl (ids::tr (t, "filtQ"), n + u8 ("濾波 Q"), 0.1f, 18.0f, 0.71f, 1.0f));
        l.add (fl (ids::tr (t, "filtGain"), n + u8 ("濾波增益"), -15.0f, 15.0f, 0.0f, 0.0f, " dB"));
        l.add (fl (ids::tr (t, "lfoFilt"), n + u8 ("LFO→濾波"), -1.0f, 1.0f, 0.0f));
    }

    l.add (bo ("dealSync", u8 ("換手 Sync"), true));
    l.add (ch ("dealRate", u8 ("換手週期"), ids::cycleNames(), 7));
    l.add (fl ("dealHz", u8 ("換手 Hz"), 0.01f, 40.0f, 0.25f, 1.0f, " Hz"));
    l.add (ch ("dealWave", u8 ("換手波形"), ids::waveNames(), 0));
    l.add (fl ("hardness", u8 ("硬度"), 0.0f, 1.0f, 0.0f));
    l.add (fl ("spread", u8 ("頻段展開"), 0.0f, 1.0f, 0.0f));
    l.add (ch ("spreadMode", u8 ("展開方式"), { u8 ("斜"), u8 ("散") }, 0));
    l.add (fl ("dealDepth", u8 ("換手深度"), 0.0f, 1.0f, 1.0f));

    l.add (bo ("grainOn", u8 ("粒子"), false));
    l.add (bo ("grainSync", u8 ("粒子 Sync"), true));
    l.add (ch ("grainRate", u8 ("粒子速度"), ids::grainNames(), 5));
    l.add (fl ("grainHz", u8 ("粒子 Hz"), 0.5f, 200.0f, 16.0f, 16.0f, " Hz"));
    l.add (fl ("grainSize", u8 ("粒子大小"), 5.0f, 2000.0f, 120.0f, 120.0f, " ms"));
    l.add (fl ("chaos", u8 ("亂度"), 0.0f, 1.0f, 0.0f));
    l.add (fl ("spray", u8 ("位置抖動"), 0.0f, 2000.0f, 0.0f, 150.0f, " ms"));
    l.add (fl ("scatter", u8 ("左右散開"), 0.0f, 1.0f, 0.0f));

    l.add (std::make_unique<juce::AudioParameterInt> (juce::ParameterID { "seed", 1 }, u8 ("編號"), 1, 999, 1));
    l.add (fl ("master", u8 ("總音量"), -60.0f, 6.0f, 0.0f, -12.0f, " dB"));
    l.add (bo ("play", u8 ("播放"), true));
    l.add (bo ("seqOn", u8 ("序列"), false));
    l.add (ch ("seqRate", u8 ("序列一格"), ids::seqNames(), 3));
    l.add (std::make_unique<juce::AudioParameterInt> (juce::ParameterID { "seqLen", 1 }, u8 ("序列步數"), 1, kSteps, kSteps));
    l.add (fl ("seqDepth", u8 ("序列深度"), 0.0f, 1.0f, 1.0f));
    return l;
}

NongProcessor::NongProcessor()
    : AudioProcessor (BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "nong", createLayout())
{
    formats.registerBasicFormats();

    auto raw = [this] (const juce::String& id) { return apvts.getRawParameterValue (id); };
    for (int t = 0; t < kTracks; ++t)
    {
        tp[t] = { raw (ids::tr (t, "start")), raw (ids::tr (t, "length")), raw (ids::tr (t, "speed")), raw (ids::tr (t, "pitch")),
                  raw (ids::tr (t, "gain")), raw (ids::tr (t, "pan")), raw (ids::tr (t, "phase")), raw (ids::tr (t, "count")),
                  raw (ids::tr (t, "mute")), raw (ids::tr (t, "lfoRate")), raw (ids::tr (t, "lfoWave")), raw (ids::tr (t, "lfoPhase")),
                  raw (ids::tr (t, "lfoPos")), raw (ids::tr (t, "lfoLen")), raw (ids::tr (t, "lfoSpeed")),
                  raw (ids::tr (t, "filtType")), raw (ids::tr (t, "filtFreq")), raw (ids::tr (t, "filtQ")), raw (ids::tr (t, "filtGain")),
                  raw (ids::tr (t, "lfoFilt")) };
        next[t] = nullptr;
        inUse[t] = nullptr;
        loading[t] = 0;
    }
    dealSync = raw ("dealSync"); dealRate = raw ("dealRate"); dealHz = raw ("dealHz"); dealWave = raw ("dealWave");
    hardness = raw ("hardness"); spread = raw ("spread"); spreadMode = raw ("spreadMode"); dealDepth = raw ("dealDepth");
    grainOn = raw ("grainOn"); grainSync = raw ("grainSync"); grainRate = raw ("grainRate"); grainHz = raw ("grainHz");
    grainSize = raw ("grainSize"); chaos = raw ("chaos"); spray = raw ("spray"); scatter = raw ("scatter");
    seed = raw ("seed"); master = raw ("master"); play = raw ("play");
    seqOn = raw ("seqOn"); seqRate = raw ("seqRate"); seqLen = raw ("seqLen"); seqDepth = raw ("seqDepth");
    for (int i = 0; i < kSteps; i += 4) steps[i].on = true;   // 預設：每拍一下

    // 獨立版可以從指令列帶音檔進來（測試用）：Nong --f1=城市.wav --f2=鳥.wav --master=-60
    if (wrapperType == wrapperType_Standalone)
        for (const auto& a : juce::JUCEApplicationBase::getCommandLineParameterArray())
        {
            if (a.startsWith ("--f") && a.length() > 5 && a[4] == '=' && a[3] >= '1' && a[3] <= '4')
                loadFile (a[3] - '1', juce::File (a.substring (5)));
            else if (a.startsWith ("--pat="))   // 序列的格子，例如 --pat=1010001011010010
                for (int i = 0; i < kSteps; ++i) steps[i].on = i + 6 < a.length() && a[i + 6] == '1';
            else if (a.startsWith ("--") && a.contains ("="))
                if (auto* prm = apvts.getParameter (a.substring (2).upToFirstOccurrenceOf ("=", false, false)))
                    prm->setValueNotifyingHost (prm->convertTo0to1 (a.fromFirstOccurrenceOf ("=", false, false).getFloatValue()));
        }

    startTimer (1000);
}

NongProcessor::~NongProcessor()
{
    stopTimer();
    pool.removeAllJobs (true, 10000);
}

void NongProcessor::prepareToPlay (double sampleRate, int)
{
    sr = sampleRate;
    engine.prepare (sampleRate);
    for (int t = 0; t < kTracks; ++t) current[t] = nullptr;   // 讓下一個 block 重新把音檔交給引擎
    for (int t = 0; t < kTracks; ++t) engine.setSource (t, {});
}

bool NongProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    return layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void NongProcessor::readParams (Params& p) const
{
    auto db = [] (float v, float floor) { return v <= floor + 0.01f ? 0.0f : juce::Decibels::decibelsToGain (v); };
    for (int t = 0; t < kTracks; ++t)
    {
        auto& d = p.track[t];
        const auto& s = tp[t];
        d.start = s.start->load(); d.length = s.length->load(); d.speed = s.speed->load(); d.pitch = s.pitch->load();
        d.gain = db (s.gain->load(), -60.0f); d.pan = s.pan->load(); d.phase = s.phase->load();
        d.count = (int) std::lround (s.count->load()); d.mute = s.mute->load() > 0.5f;
        d.lfoBeats = ids::cycleBeats ((int) std::lround (s.lfoRate->load())); d.lfoWave = (int) std::lround (s.lfoWave->load());
        d.lfoPhase = s.lfoPhase->load(); d.lfoToPos = s.lfoPos->load(); d.lfoToLen = s.lfoLen->load(); d.lfoToSpeed = s.lfoSpeed->load();
        d.filtType = (int) std::lround (s.filtType->load()); d.filtFreq = s.filtFreq->load(); d.filtQ = s.filtQ->load();
        d.filtGain = s.filtGain->load(); d.lfoToFilt = s.lfoFilt->load();
    }
    p.dealSync = dealSync->load() > 0.5f; p.dealBeats = ids::cycleBeats ((int) std::lround (dealRate->load()));
    p.dealHz = dealHz->load(); p.dealWave = (int) std::lround (dealWave->load()); p.hardness = hardness->load();
    p.spread = spread->load(); p.spreadMode = (int) std::lround (spreadMode->load()); p.dealDepth = dealDepth->load();
    p.grainOn = grainOn->load() > 0.5f; p.grainSync = grainSync->load() > 0.5f;
    p.grainBeats = ids::grainBeats ((int) std::lround (grainRate->load())); p.grainHz = grainHz->load();
    p.grainSizeMs = grainSize->load(); p.chaos = chaos->load(); p.sprayMs = spray->load(); p.scatter = scatter->load();
    p.seed = (uint32_t) std::lround (seed->load()); p.master = db (master->load(), -60.0f);

    p.seqOn = seqOn->load() > 0.5f; p.seqBeats = ids::seqBeats ((int) std::lround (seqRate->load()));
    p.seqLen = (int) std::lround (seqLen->load()); p.seqDepth = seqDepth->load();
    for (int i = 0; i < kSteps; ++i)
    {
        const auto& s = steps[i];
        p.step[i] = { s.on.load(), s.a.load(), s.d.load(), s.s.load(), s.r.load(), s.gate.load() };
    }
}

void NongProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    midi.clear();
    const int n = buffer.getNumSamples();
    buffer.clear();
    if (buffer.getNumChannels() < 2 || n == 0) return;

    // 有新音檔就換上去
    for (int t = 0; t < kTracks; ++t)
    {
        auto* s = next[t].load();
        if (s != current[t])
        {
            current[t] = s;
            Source src;
            if (s != nullptr)
            {
                src.ch[0] = s->buf.getReadPointer (0);
                src.ch[1] = s->buf.getReadPointer (1);
                src.length = s->buf.getNumSamples();
                src.sampleRate = s->sampleRate;
            }
            engine.setSource (t, src);
            inUse[t].store (s);
        }
    }

    // 暫停：先淡出，淡完之後整個停住（引擎不算、時間不往前數），繼續時從同一個地方接下去
    const bool run = play->load() > 0.5f;
    if (! run && runGain <= 0.0f)
    {
        wasPlaying = false;   // Live 在播的話，繼續時重新對到 Live 的位置
        for (int t = 0; t < kTracks; ++t) engine.view.level[t] = 0.0f;
        return;
    }

    Params p;
    readParams (p);

    // 現在在歌的哪裡：Live 在播就聽 Live 的，停著就自己往前數（停著也能玩）
    Transport tr;
    tr.bpm = 120.0;
    bool playing = false;
    if (auto* ph = getPlayHead())
        if (auto pos = ph->getPosition())
        {
            if (auto b = pos->getBpm()) tr.bpm = *b;
            if (pos->getIsPlaying())
                if (auto ppq = pos->getPpqPosition())
                {
                    playing = true;
                    tr.beat = *ppq;
                    tr.seconds = pos->getTimeInSeconds().orFallback (tr.beat * 60.0 / tr.bpm);
                }
        }

    bpmNow = (float) tr.bpm;
    const double beatsPerBlock = n * tr.bpm / 60.0 / sr;
    if (playing)
    {
        tr.jumped = ! wasPlaying || std::abs (tr.beat - expectedBeat) > 0.02;
        expectedBeat = tr.beat + beatsPerBlock;
        freeBeat = expectedBeat;
        freeSec = tr.seconds + n / sr;
    }
    else
    {
        tr.beat = freeBeat;
        tr.seconds = freeSec;
        freeBeat += beatsPerBlock;
        freeSec += n / sr;
    }
    wasPlaying = playing;

    float* outL = buffer.getWritePointer (0);
    float* outR = buffer.getWritePointer (1);
    engine.process (p, tr, outL, outR, n);

    if (! run || runGain < 1.0f)
    {
        const float step = (run ? 1.0f : -1.0f) / (float) (0.015 * sr);
        for (int i = 0; i < n; ++i)
        {
            runGain = juce::jlimit (0.0f, 1.0f, runGain + step);
            outL[i] *= runGain;
            outR[i] *= runGain;
        }
    }
}

// ---------- 音檔 ----------

void NongProcessor::loadFile (int track, const juce::File& file)
{
    missing[track] = {};
    if (! file.existsAsFile())
    {
        missing[track] = file.getFullPathName();
        return;
    }

    ++loading[track];
    juce::WeakReference<NongProcessor> weak (this);
    pool.addJob ([this, weak, track, file]
    {
        Sample::Ptr s;
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        if (reader != nullptr && reader->lengthInSamples > 8 && reader->lengthInSamples < 0x7fffffff)
        {
            s = new Sample();
            const int len = (int) reader->lengthInSamples;
            s->file = file;
            s->sampleRate = reader->sampleRate;
            s->buf.setSize (2, len);
            reader->read (&s->buf, 0, len, 0, true, true);
            if (reader->numChannels == 1) s->buf.copyFrom (1, 0, s->buf, 0, 0, len);

            const int blocks = (len + Sample::kBlock - 1) / Sample::kBlock;
            s->mn.resize ((size_t) blocks);
            s->mx.resize ((size_t) blocks);
            const float* l = s->buf.getReadPointer (0);
            const float* r = s->buf.getReadPointer (1);
            for (int b = 0; b < blocks; ++b)
            {
                float lo = 1.0f, hi = -1.0f;
                const int end = std::min (len, (b + 1) * Sample::kBlock);
                for (int i = b * Sample::kBlock; i < end; ++i)
                {
                    const float m = 0.5f * (l[i] + r[i]);
                    lo = std::min (lo, m);
                    hi = std::max (hi, m);
                }
                s->mn[(size_t) b] = lo;
                s->mx[(size_t) b] = hi;
            }
        }

        juce::MessageManager::callAsync ([weak, track, s, file]
        {
            if (auto* self = weak.get())
            {
                --self->loading[track];
                if (s != nullptr) self->install (track, s);
                else self->missing[track] = file.getFullPathName();
            }
        });
    });
}

void NongProcessor::install (int track, Sample::Ptr s)
{
    if (owned[track] != nullptr)
    {
        owned[track]->retiredAt = juce::Time::getMillisecondCounter();
        garbage.add (owned[track]);
    }
    owned[track] = s;
    next[track].store (s.get());
}

void NongProcessor::clearTrack (int track)
{
    missing[track] = {};
    install (track, nullptr);
}

// 舊音檔等音訊執行緒確定不用了才真的丟掉
void NongProcessor::timerCallback()
{
    const auto now = juce::Time::getMillisecondCounter();
    for (int i = garbage.size(); --i >= 0;)
    {
        Sample* g = garbage.getObjectPointerUnchecked (i);
        bool used = now - g->retiredAt < 2000;
        for (int t = 0; t < kTracks; ++t)
            used = used || inUse[t].load() == g || next[t].load() == g;
        if (! used) garbage.remove (i);
    }
}

// ---------- 存檔 ----------

void NongProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    for (int t = 0; t < kTracks; ++t)
    {
        juce::String path = missing[t];
        if (owned[t] != nullptr) path = owned[t]->file.getFullPathName();
        state.setProperty ("file" + juce::String (t + 1), path, nullptr);
    }
    state.setProperty ("ver", 2, nullptr);

    juce::StringArray rows;   // 序列：每格「開關 A D S R 音長」
    for (const auto& s : steps)
        rows.add (juce::String ((int) s.on.load()) + " " + juce::String (s.a.load(), 5) + " " + juce::String (s.d.load(), 5) + " "
                  + juce::String (s.s.load(), 4) + " " + juce::String (s.r.load(), 5) + " " + juce::String (s.gate.load(), 4));
    state.setProperty ("seq", rows.joinIntoString (";"), nullptr);
    state.setProperty ("seqAll", seqAll, nullptr);
    if (auto xml = state.createXml())
        copyXmlToBinary (*xml, destData);
}

void NongProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary (data, sizeInBytes))
    {
        auto state = juce::ValueTree::fromXml (*xml);
        if (! state.isValid()) return;

        // 第一版存的設定：週期選單前面多了 1/32，舊的選項要往後挪一格才是原來的速度
        if ((int) state.getProperty ("ver", 1) < 2)
            for (int i = 0; i < state.getNumChildren(); ++i)
            {
                auto c = state.getChild (i);
                const auto id = c.getProperty ("id").toString();
                if (id == "dealRate" || id.endsWith ("_lfoRate"))
                    c.setProperty ("value", (float) c.getProperty ("value") + 1.0f, nullptr);
            }

        const auto rows = juce::StringArray::fromTokens (state.getProperty ("seq").toString(), ";", "");
        for (int i = 0; i < juce::jmin (rows.size(), kSteps); ++i)
        {
            const auto v = juce::StringArray::fromTokens (rows[i], " ", "");
            if (v.size() < 6) continue;
            auto& s = steps[i];
            s.on = v[0].getIntValue() != 0;
            s.a = juce::jlimit (0.0005f, 0.5f, v[1].getFloatValue()); s.d = juce::jlimit (0.001f, 2.0f, v[2].getFloatValue());
            s.s = juce::jlimit (0.0f, 1.0f, v[3].getFloatValue());    s.r = juce::jlimit (0.001f, 4.0f, v[4].getFloatValue());
            s.gate = juce::jlimit (0.02f, 4.0f, v[5].getFloatValue());
        }
        seqAll = state.getProperty ("seqAll", true);

        apvts.replaceState (state);
        for (int t = 0; t < kTracks; ++t)
        {
            const auto path = state.getProperty ("file" + juce::String (t + 1)).toString();
            if (path.isNotEmpty()) loadFile (t, juce::File (path));
            else clearTrack (t);
        }
    }
}

juce::AudioProcessorEditor* NongProcessor::createEditor() { return new NongEditor (*this); }

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new NongProcessor(); }
