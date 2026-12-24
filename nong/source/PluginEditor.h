// 弄 — 介面
#pragma once

#include "PluginProcessor.h"

class NongEditor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit NongEditor (NongProcessor&);
    ~NongEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;

private:
    void timerCallback() override;
    void showPage (int);   // LFO／MAC／ENV

    struct Impl;
    NongProcessor& proc;
    std::unique_ptr<Impl> impl;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (NongEditor)
};
