// Nong Send：放在 Live 的音軌上，把那條軌道的聲音直接送進 Nong 的第 1–4 軌。通道在 Bus.h。
#include <juce_audio_utils/juce_audio_utils.h>
#include "Bus.h"

namespace
{
using APVTS = juce::AudioProcessorValueTreeState;
const juce::Colour kBg { 0xff141518 }, kWell { 0xff101114 }, kLine { 0xff363940 }, kText { 0xffd8d8d8 }, kDim { 0xff868a92 }, kWarn { 0xfff2b33d };
juce::Colour trackColour (int t)
{
    static const juce::Colour c[] = { juce::Colour (0xffe8a33d), juce::Colour (0xff4fb3a5), juce::Colour (0xffd9655b), juce::Colour (0xff8c7ae6) };
    return c[t & 3];
}

// 新放上去的這顆預設送到哪：第一個還沒有人送的軌道，所以連放四顆就是 1、2、3、4。都有人了就是 1
int firstFree (const nong::bus::Tx& tx)
{
    for (int t = 0; t < 4; ++t) if (tx.others (t) == 0) return t;
    return 0;
}
APVTS::ParameterLayout layout (int to)
{
    APVTS::ParameterLayout l;
    l.add (std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { "to", 1 }, "Send To", juce::StringArray { "Track 1", "Track 2", "Track 3", "Track 4" }, to));
    l.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "dry", 1 }, "Dry", false));
    return l;
}
} // namespace

class SendProcessor : public juce::AudioProcessor, private APVTS::Listener
{
public:
    SendProcessor()
        : AudioProcessor (BusesProperties().withInput ("Input", juce::AudioChannelSet::stereo(), true).withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
          apvts (*this, nullptr, "nongsend", layout (firstFree (tx)))
    {
        to = apvts.getRawParameterValue ("to"); dry = apvts.getRawParameterValue ("dry");
        apvts.addParameterListener ("to", this);
        tx.setChan ((int) std::lround (to->load()));
    }
    ~SendProcessor() override { apvts.removeParameterListener ("to", this); }

    const juce::String getName() const override { return "Nong Send"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return "Default"; }
    void changeProgramName (int, const juce::String&) override {}

    bool isBusesLayoutSupported (const BusesLayout& l) const override
    {
        const auto in = l.getMainInputChannelSet(), out = l.getMainOutputChannelSet();
        return in == out && (in == juce::AudioChannelSet::stereo() || in == juce::AudioChannelSet::mono());
    }
    void prepareToPlay (double sr, int) override { tx.prepare (sr); step = 1.0f / (float) (0.01 * sr); g = dry->load() > 0.5f ? 1.0f : 0.0f; }
    void releaseResources() override {}

    void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals nd;
        const int n = b.getNumSamples(), ch = b.getNumChannels();
        if (n == 0 || ch == 0) return;
        juce::int64 pos = -1;
        if (auto* ph = getPlayHead())
            if (const auto at = ph->getPosition())
                if (at->getIsPlaying()) pos = at->getTimeInSamples().orFallback (-1);
        tx.setChan ((int) std::lround (to->load()));
        tx.write (b.getReadPointer (0), b.getReadPointer (ch > 1 ? 1 : 0), n, pos, isNonRealtime());
        const float want = dry->load() > 0.5f ? 1.0f : 0.0f;   // 原音：預設關，不然會跟 Nong 疊在一起
        for (int i = 0; i < n; ++i)
        {
            g += juce::jlimit (-step, step, want - g);
            for (int k = 0; k < ch; ++k) b.getWritePointer (k)[i] *= g;
        }
    }
    void processBlockBypassed (juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}   // 關掉這顆：原音照過，不送進 Nong

    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override;
    void getStateInformation (juce::MemoryBlock& d) override
    {
        auto s = apvts.copyState();
        s.setProperty ("version", JucePlugin_VersionString, nullptr);
        if (auto x = s.createXml()) copyXmlToBinary (*x, d);
    }
    void setStateInformation (const void* d, int n) override
    {
        if (auto x = getXmlFromBinary (d, n)) if (x->hasTagName (apvts.state.getType())) apvts.replaceState (juce::ValueTree::fromXml (*x));
    }

    nong::bus::Tx tx;   // 要在 apvts 前面：預設送到哪一軌要先看別人佔了哪些
    APVTS apvts;

private:
    void parameterChanged (const juce::String&, float v) override { tx.setChan ((int) std::lround (v)); }
    std::atomic<float>* to = nullptr;
    std::atomic<float>* dry = nullptr;
    float g = 0.0f, step = 0.002f;
};

class SendEditor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit SendEditor (SendProcessor& p) : AudioProcessorEditor (p), proc (p)
    {
        for (int t = 0; t < 4; ++t)
        {
            auto& b = num[t];
            b.setButtonText (juce::String (t + 1));
            b.setTooltip ("Send this Live track into Nong's track " + juce::String (t + 1));
            b.setColour (juce::TextButton::buttonColourId, kWell);
            b.setColour (juce::TextButton::buttonOnColourId, trackColour (t));
            b.setColour (juce::TextButton::textColourOffId, kDim);
            b.setColour (juce::TextButton::textColourOnId, kBg);
            b.onClick = [this, t] { if (auto* r = proc.apvts.getParameter ("to")) { r->beginChangeGesture(); r->setValueNotifyingHost (r->convertTo0to1 ((float) t)); r->endChangeGesture(); } timerCallback(); };
            addAndMakeVisible (b);
        }
        dry.setButtonText ("DRY");
        dry.setClickingTogglesState (true);
        dry.setTooltip ("Off: this track is heard only through Nong. On: the original sound also comes out of this track");
        dry.setColour (juce::TextButton::buttonColourId, kWell);
        dry.setColour (juce::TextButton::buttonOnColourId, kText);
        dry.setColour (juce::TextButton::textColourOffId, kDim);
        dry.setColour (juce::TextButton::textColourOnId, kBg);
        dryAtt = std::make_unique<APVTS::ButtonAttachment> (proc.apvts, "dry", dry);
        addAndMakeVisible (dry);
        setSize (300, 132);
        timerCallback();
        startTimerHz (20);
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (kBg);
        g.setColour (kText);
        g.setFont (juce::Font (juce::FontOptions (13.0f, juce::Font::bold)));
        g.drawText ("NONG SEND", 12, 8, 120, 18, juce::Justification::centredLeft);
        g.setColour (kDim);
        g.setFont (juce::Font (juce::FontOptions (11.0f)));
        g.drawText ("to Nong track", 12, 8, getWidth() - 24, 18, juce::Justification::centredRight);
        const auto m = juce::Rectangle<float> (12.0f, 82.0f, (float) getWidth() - 24.0f, 5.0f);
        g.setColour (kWell); g.fillRoundedRectangle (m, 2.0f);
        const float db = juce::Decibels::gainToDecibels (level, -60.0f), x = juce::jlimit (0.0f, 1.0f, (db + 60.0f) / 60.0f);
        g.setColour (trackColour (to)); g.fillRoundedRectangle (m.withWidth (m.getWidth() * x), 2.0f);
        g.setColour (warn ? kWarn : kDim);
        g.drawText (text, 12, 98, getWidth() - 24, 22, juce::Justification::centredLeft);
    }

    void resized() override
    {
        auto r = juce::Rectangle<int> (12, 34, getWidth() - 24, 36);
        dry.setBounds (r.removeFromRight (56));
        r.removeFromRight (12);
        const int w = (r.getWidth() - 18) / 4;
        for (auto& b : num) { b.setBounds (r.removeFromLeft (w)); r.removeFromLeft (6); }
    }

private:
    void timerCallback() override
    {
        to = (int) std::lround (proc.apvts.getRawParameterValue ("to")->load());
        for (int t = 0; t < 4; ++t) num[t].setToggleState (t == to, juce::dontSendNotification);
        level = proc.tx.peak();
        const int same = proc.tx.others (to);
        warn = true;
        if (! proc.tx.ok()) text = "Too many Nong Sends (16 at most)";
        else if (proc.tx.listeners() == 0) text = "No Nong in this set";
        else if (same > 0) text = "Another Send also goes to track " + juce::String (to + 1) + " (they add up)";
        else { warn = false; text = "Nong's track " + juce::String (to + 1) + " plays this while its IN is on"; }
        repaint();
    }

    SendProcessor& proc;
    juce::TextButton num[4], dry;
    std::unique_ptr<APVTS::ButtonAttachment> dryAtt;
    juce::TooltipWindow tips { this };
    juce::String text;
    float level = 0.0f;
    int to = 0;
    bool warn = false;
};

juce::AudioProcessorEditor* SendProcessor::createEditor() { return new SendEditor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new SendProcessor(); }
