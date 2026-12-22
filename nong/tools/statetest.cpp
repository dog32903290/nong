// 測試工具：不開 Live，直接跑插件外殼，檢查「鎖住的帶子存下來、新開一個讀回來」
//   nong_statetest
#include "../source/PluginProcessor.h"

static void run (NongProcessor& p, int blocks, double& phase, bool feed)
{
    juce::AudioBuffer<float> buf (2, 512);
    juce::MidiBuffer midi;
    for (int b = 0; b < blocks; ++b)
    {
        for (int i = 0; i < 512; ++i)
        {
            phase += 0.01 + 1.0e-6 * phase;   // 一直往上滑的音，帶子上每個位置都不一樣
            const float v = feed ? 0.4f * (float) std::sin (phase) : 0.0f;
            buf.setSample (0, i, v); buf.setSample (1, i, v);
        }
        p.processBlock (buf, midi);
    }
}

static float get (NongProcessor& p, const char* id) { auto* prm = p.apvts.getParameter (id); return prm != nullptr ? prm->convertFrom0to1 (prm->getValue()) : -999.0f; }
static void set (NongProcessor& p, const char* id, float v)
{
    auto* prm = p.apvts.getParameter (id);
    prm->setValueNotifyingHost (prm->convertTo0to1 (v));
}

int main()
{
    juce::ScopedJuceInitialiser_GUI gui;
    int fails = 0;
    auto check = [&] (bool ok, const juce::String& what) { std::printf ("%s  %s\n", ok ? "ok  " : "FAIL", what.toRawUTF8()); if (! ok) ++fails; };

    std::vector<float> l1, r1, l2, r2;
    nong::Engine::TapeAnchor a1, a2;
    juce::MemoryBlock state;
    double ph = 0.0;
    {
        NongProcessor p;
        p.setPlayConfigDetails (2, 2, 48000.0, 512);
        p.prepareToPlay (48000.0, 512);
        set (p, "t1_live", 1.0f); set (p, "recBars", 2.0f); set (p, "recQuant", 0.0f);   // 1 小節 = 2 秒
        run (p, 300, ph, true);
        set (p, "recOn", 0.0f);
        run (p, 50, ph, true);
        check (! p.engine.view.liveRec.load(), "locked");
        p.getStateInformation (state);
        check (p.tapeSaved(), "tape written: " + p.tapeFileName());
        const int n = p.engine.copyTape (l1, r1, a1);
        check (n == 96000, "tape is 1 bar (96000 samples): " + juce::String (n));
        juce::MemoryBlock again;
        const auto name = p.tapeFileName();
        p.getStateInformation (again);
        check (p.tapeFileName() == name, "saving twice does not write a second file");
    }
    {
        NongProcessor p;
        p.setPlayConfigDetails (2, 2, 48000.0, 512);
        p.prepareToPlay (48000.0, 512);
        p.setStateInformation (state.getData(), (int) state.getSize());
        double z = 0.0;
        run (p, 20, z, false);
        check (! p.engine.view.liveRec.load(), "reopened: still locked");
        const int n = p.engine.copyTape (l2, r2, a2);
        float diff = 0.0f, peak = 0.0f;
        for (size_t i = 0; i < std::min (l1.size(), l2.size()); ++i) { diff = std::max (diff, std::abs (l1[i] - l2[i])); peak = std::max (peak, std::abs (l1[i])); }
        check (n == (int) l1.size() && diff < 1.0e-5f && peak > 0.3f, "reopened: tape identical (max diff " + juce::String (diff, 8) + ", peak " + juce::String (peak, 3) + ")");
        check (std::abs (a1.sec - a2.sec) < 1.0e-4 && std::abs (a1.rel[0] - a2.rel[0]) < 0.01, "reopened: lock position kept");
        juce::AudioBuffer<float> out (2, 512); juce::MidiBuffer midi; float op = 0.0f;
        for (int b = 0; b < 100; ++b) { out.clear(); p.processBlock (out, midi); op = std::max (op, out.getMagnitude (0, 512)); }
        check (op > 0.05f, "reopened: the track plays the tape (peak " + juce::String (op, 3) + ")");
    }
    {
        NongProcessor p;   // 換一個取樣率開
        p.setPlayConfigDetails (2, 2, 44100.0, 512);
        p.prepareToPlay (44100.0, 512);
        p.setStateInformation (state.getData(), (int) state.getSize());
        std::vector<float> l, r; nong::Engine::TapeAnchor a;
        const int n = p.engine.copyTape (l, r, a);
        check (std::abs (n - 88200) < 16, "reopened at 44.1k: tape resampled to " + juce::String (n) + " samples");
    }
    {
        NongProcessor p;   // 狀態先來、prepareToPlay 後到（而且取樣率不同）
        p.setStateInformation (state.getData(), (int) state.getSize());
        p.setPlayConfigDetails (2, 2, 44100.0, 512);
        p.prepareToPlay (44100.0, 512);
        check (! p.engine.tapeEmpty(), "state before prepare: tape still there");
    }
    {
        NongProcessor p;   // 舊版存的：鎖著但沒有帶子檔
        p.prepareToPlay (48000.0, 512);
        if (auto xml = juce::AudioProcessor::getXmlFromBinary (state.getData(), (int) state.getSize()))
        {
            xml->removeAttribute ("tape");
            juce::MemoryBlock old;
            juce::AudioProcessor::copyXmlToBinary (*xml, old);
            p.setStateInformation (old.getData(), (int) old.getSize());
        }
        check (p.apvts.getRawParameterValue ("recOn")->load() > 0.5f, "old state (locked, no tape file): back to REC");
    }
    {
        // Macro、場景、Morph：用 Audio In 那條軌道的音量量
        NongProcessor p;
        p.setPlayConfigDetails (2, 2, 48000.0, 512);
        p.prepareToPlay (48000.0, 512);
        set (p, "t1_live", 1.0f); set (p, "master", 0.0f);
        double q = 0.0;
        auto level = [&] { run (p, 150, q, true); juce::AudioBuffer<float> b (2, 512); juce::MidiBuffer m; float pk = 0.0f;
                           for (int k = 0; k < 40; ++k) { for (int i = 0; i < 512; ++i) { q += 0.03; const float v = 0.2f * (float) std::sin (q); b.setSample (0, i, v); b.setSample (1, i, v); }
                                                          p.processBlock (b, m); pk = std::max (pk, b.getMagnitude (0, 512)); } return pk; };
        auto dB = [] (float a, float b) { return 20.0f * std::log10 (a / b); };

        set (p, "t1_gain", 0.0f);
        run (p, 1000, q, true);   // 先把帶子錄滿，不然讀到的是還沒錄到的空白
        const float l0 = level();
        p.setMod (nong::kLfos + 0, 0, nong::MGain, -1);
        set (p, "mac1_amt1", -0.5f);            // 轉到底 = -18 dB
        const float lOff = level();
        set (p, "mac1", 1.0f);
        const float lOn = level();
        check (std::abs (dB (lOff, l0)) < 0.1f, "macro at 0 % changes nothing (" + juce::String (dB (lOff, l0), 2) + " dB)");
        check (std::abs (dB (lOn, l0) + 18.0f) < 0.5f, "macro at 100 % with amount -50 % on Volume = -18 dB (" + juce::String (dB (lOn, l0), 2) + " dB)");
        set (p, "mac1", 0.0f);

        p.storeScene (0); p.selectScene (0);                    // 場景 1：0 dB
        set (p, "t1_gain", -12.0f); set (p, "dealSync", 0.0f);
        p.storeScene (1);                                        // 場景 2：-12 dB
        const float lB = level();
        p.selectScene (0);
        check (std::abs (p.apvts.getRawParameterValue ("t1_gain")->load()) < 0.01f && p.apvts.getRawParameterValue ("dealSync")->load() > 0.5f, "scene 1 recalled (knob and switch back)");
        const float lA = level();
        check (std::abs (dB (lB, lA) + 12.0f) < 0.5f, "scene 2 is 12 dB quieter than scene 1 (" + juce::String (dB (lB, lA), 2) + " dB)");
        p.setMorphTarget (1);
        set (p, "morph", 0.5f);
        const float lH = level();
        set (p, "morph", 1.0f);
        const float lM = level();
        check (std::abs (dB (lH, lA) + 6.0f) < 0.5f, "morph 50 % = halfway (" + juce::String (dB (lH, lA), 2) + " dB)");
        check (std::abs (dB (lM, lB)) < 0.3f, "morph 100 % sounds like scene 2 (" + juce::String (dB (lM, lB), 2) + " dB apart)");
        check (std::abs (p.apvts.getRawParameterValue ("t1_gain")->load()) < 0.01f, "morph leaves the knob where it is");

        juce::MemoryBlock st; p.getStateInformation (st);
        NongProcessor p2; p2.prepareToPlay (48000.0, 512);
        p2.setStateInformation (st.getData(), (int) st.getSize());
        check (p2.sceneUsed (0) && p2.sceneUsed (1) && ! p2.sceneUsed (2) && p2.currentScene() == 0 && p2.morphTarget() == 1, "reopened: scenes and morph target kept");
        check (p2.mods[nong::kLfos][0].target.load() == nong::MGain, "reopened: macro assignment kept");
        check (std::abs (p2.morphPush (nong::MGain, 0) + 12.0f / 36.0f) < 0.01f, "reopened: morph still pushes the same amount");
    }
    {
        // MIDI：序列開著、格子全空 → 沒聲音；按住 C1 → 有聲音；放開 → 收掉。D4 = Freeze。
        NongProcessor p;
        p.setPlayConfigDetails (2, 2, 48000.0, 512);
        p.prepareToPlay (48000.0, 512);
        set (p, "t1_live", 1.0f); set (p, "master", 0.0f); set (p, "seqOn", 1.0f);
        for (auto& st : p.steps) { st.on = false; st.rp = 0; for (auto& f : st.fx) f = false; }   // 全部清空
        double q = 0.0;
        juce::MidiBuffer none;
        auto blocks = [&] (int count, juce::MidiBuffer* first) { float pk = 0.0f; juce::AudioBuffer<float> b (2, 512);
            for (int k = 0; k < count; ++k) { for (int i = 0; i < 512; ++i) { q += 0.03; const float v = 0.2f * (float) std::sin (q); b.setSample (0, i, v); b.setSample (1, i, v); }
                                              juce::MidiBuffer m; if (k == 0 && first != nullptr) m = *first; p.processBlock (b, m); if (k > count / 2) pk = std::max (pk, b.getMagnitude (0, 512)); } return pk; };
        blocks (1200, nullptr);
        const float quiet = blocks (60, nullptr);
        juce::MidiBuffer on;  on.addEvent (juce::MidiMessage::noteOn (1, 36, 0.8f), 100);
        const float held = blocks (60, &on);
        juce::MidiBuffer off; off.addEvent (juce::MidiMessage::noteOff (1, 36), 7);
        const float released = blocks (120, &off);
        check (quiet < 0.001f && held > 0.02f && released < 0.001f, "MIDI C1: silent " + juce::String (quiet, 4) + " -> held " + juce::String (held, 3) + " -> released " + juce::String (released, 4));

        set (p, "seqOn", 0.0f);
        blocks (60, nullptr);
        juce::MidiBuffer fz; fz.addEvent (juce::MidiMessage::noteOn (1, 74, 0.8f), 0);
        blocks (40, &fz);
        check (! p.engine.view.liveRec.load(), "MIDI D4 held: tape locked (freeze)");
        juce::MidiBuffer fo; fo.addEvent (juce::MidiMessage::noteOff (1, 74), 0);
        blocks (40, &fo);
        check (p.engine.view.liveRec.load(), "MIDI D4 released: recording again");

        // 換手的針：Hold 住就不動，Offset 撥多少就走多少
        set (p, "recQuant", 0.0f);
        set (p, "dealHold", 1.0f); blocks (20, nullptr);
        const float n1 = p.engine.view.dealPhase.load(); blocks (200, nullptr);
        const float n2 = p.engine.view.dealPhase.load();
        set (p, "dealOffset", 0.25f); blocks (20, nullptr);
        float n3 = p.engine.view.dealPhase.load() - n2; n3 -= std::floor (n3);
        set (p, "dealHold", 0.0f); blocks (200, nullptr);
        const float n4 = p.engine.view.dealPhase.load();
        check (std::abs (n1 - n2) < 1.0e-5f && std::abs (n3 - 0.25f) < 1.0e-4f && std::abs (n4 - n2) > 0.01f,
               "handoff needle: held " + juce::String (n1, 4) + " = " + juce::String (n2, 4) + ", offset moves it " + juce::String (n3, 3) + " turn, released it runs again");
    }
    {
        // pattern 參數、Custom 留一份、亂數與復原。這些靠外殼的計時器，所以要讓訊息迴圈轉一下。
        NongProcessor p;
        p.prepareToPlay (48000.0, 512);
        auto pump = [] { juce::MessageManager::getInstance()->runDispatchLoopUntil (200); };
        p.steps[3].on = true; p.steps[3].rp = 2; p.seqPreset = -1;
        set (p, "seqPat", 5.0f); pump();
        check (p.seqPreset == 4, "Seq Pattern parameter = 5 loads preset 5");
        const bool gone = ! (p.steps[3].rp.load() == 2);
        set (p, "seqPat", 0.0f); pump();
        check (p.seqPreset == -1 && p.steps[3].on.load() && p.steps[3].rp.load() == 2, "back to 0 = the grid you drew comes back" + juce::String (gone ? "" : " (preset happened to match)"));
        p.applySeqPreset (2, true); pump();
        check ((int) std::lround (p.apvts.getRawParameterValue ("seqPat")->load()) == 3, "picking a preset in the UI moves the parameter");

        const float seed0 = p.apvts.getRawParameterValue ("seed")->load();
        set (p, "seedNext", 1.0f); pump();
        check (p.apvts.getRawParameterValue ("seed")->load() == seed0 + 1.0f && p.apvts.getRawParameterValue ("seedNext")->load() < 0.5f, "Seed Next trigger: seed +1, trigger pops back");

        const float g0 = p.apvts.getRawParameterValue ("t1_gain")->load(), s0 = p.apvts.getRawParameterValue ("t1_speed")->load(), f0 = p.apvts.getRawParameterValue ("t1_filtFreq")->load();
        set (p, "rndAmt", 0.5f);
        set (p, "rndGo", 1.0f); pump();
        const float s1 = p.apvts.getRawParameterValue ("t1_speed")->load();
        check (s1 != s0 && p.apvts.getRawParameterValue ("t1_gain")->load() == g0 && p.apvts.getRawParameterValue ("t1_filtFreq")->load() == f0,
               "Randomise: speed moved (" + juce::String (s0, 2) + " -> " + juce::String (s1, 2) + "), volume untouched, filters (section off) untouched");
        p.undoRandomize();
        check (std::abs (p.apvts.getRawParameterValue ("t1_speed")->load() - s0) < 1.0e-4f, "Undo puts it back");
    }
    {
        // 音量跟隨：輸入大聲時把 Volume 往下推（沒有軌道以外的人按 IN 也要收得到輸入）
        NongProcessor p;
        p.setPlayConfigDetails (2, 2, 48000.0, 512);
        p.prepareToPlay (48000.0, 512);
        set (p, "t1_live", 1.0f); set (p, "master", 0.0f); set (p, "envGain", 20.0f);
        double q = 0.0;
        auto level = [&] { juce::AudioBuffer<float> b (2, 512); juce::MidiBuffer m; float pk = 0.0f;
                           for (int k = 0; k < 1400; ++k) { for (int i = 0; i < 512; ++i) { q += 0.03; const float v = 0.2f * (float) std::sin (q); b.setSample (0, i, v); b.setSample (1, i, v); }
                                                           p.processBlock (b, m); if (k > 1300) pk = std::max (pk, b.getMagnitude (0, 512)); } return pk; };
        const float l0 = level();
        p.setMod (kEnvSrc, 0, nong::MGain, -1);
        set (p, "env_amt1", -0.5f);
        const float l1 = level();
        check (std::abs (20.0f * std::log10 (l1 / l0) + 18.0f) < 0.6f && p.envValue.load() > 0.98f,
               "follower: loud input (value " + juce::String (p.envValue.load(), 2) + ") pushes Volume " + juce::String (20.0f * std::log10 (l1 / l0), 2) + " dB");
    }
    {
        // 序列的包絡可以被 Macro 推：Release 推長之後，放開的音尾巴要變長
        NongProcessor p;
        p.setPlayConfigDetails (2, 2, 48000.0, 512);
        p.prepareToPlay (48000.0, 512);
        set (p, "t1_live", 1.0f); set (p, "master", 0.0f); set (p, "seqOn", 1.0f);
        for (auto& st : p.steps) { st.on = false; st.rp = 0; for (auto& f : st.fx) f = false; st.r = 0.01f; st.s = 1.0f; }
        p.setMod (nong::kLfos, 0, nong::MSeqR, -1);
        set (p, "mac1_amt1", 1.0f);
        double q = 0.0;
        auto tail = [&] (float macro) {
            set (p, "mac1", macro);
            juce::AudioBuffer<float> b (2, 512); float pk = 0.0f;
            for (int k = 0; k < 1300; ++k) { for (int i = 0; i < 512; ++i) { q += 0.03; const float v = 0.2f * (float) std::sin (q); b.setSample (0, i, v); b.setSample (1, i, v); }
                juce::MidiBuffer m; if (k == 1200) m.addEvent (juce::MidiMessage::noteOn (1, 36, 0.8f), 0); if (k == 1240) m.addEvent (juce::MidiMessage::noteOff (1, 36), 0);
                p.processBlock (b, m); if (k >= 1246 && k < 1252) pk = std::max (pk, b.getMagnitude (0, 512)); }   // 放開後 64–128 ms
            return pk; };
        const float t0 = tail (0.0f), t1 = tail (1.0f);
        check (t0 < 0.001f && t1 > 0.02f, "Macro on Seq Release: tail 64 ms after note-off " + juce::String (t0, 4) + " -> " + juce::String (t1, 3));
    }
    {
        // Preset：存 → 亂轉 → 讀回來要一樣；不能動窗、Mute、Master；內建的每一個都載得進來
        NongProcessor p;
        p.setPlayConfigDetails (2, 2, 48000.0, 512);
        p.prepareToPlay (48000.0, 512);
        set (p, "t1_start", 0.37f); set (p, "master", -9.0f); set (p, "t2_mute", 1.0f);
        set (p, "grainSize", 333.0f); set (p, "dealListen", 0.6f); set (p, "mac2", 0.42f); set (p, "lfo1_amt2", -0.3f);
        p.setMod (0, 1, nong::MFiltFreq, 2); p.setMod (5, 0, nong::MGrainSize, -1);
        p.steps[3].on = true; p.steps[3].prob = 0.4f; p.steps[3].rp = 2;
        check (p.saveUserPreset ("statetest one"), "preset saved to " + NongProcessor::presetDir().getFullPathName());
        check (NongProcessor::userPresets().contains ("statetest one"), "preset shows up in the list");
        set (p, "grainSize", 50.0f); set (p, "dealListen", -1.0f); set (p, "mac2", 0.0f); set (p, "lfo1_amt2", 0.9f);
        set (p, "t1_start", 0.11f); set (p, "master", -3.0f); set (p, "t2_mute", 0.0f);
        p.setMod (0, 1, nong::MNone, -1); p.setMod (5, 0, nong::MPan, 1); p.steps[3].on = false; p.steps[3].prob = 1.0f;
        check (p.loadUserPreset ("statetest one"), "preset loads");
        check (std::abs (get (p, "grainSize") - 333.0f) < 0.5f && std::abs (get (p, "dealListen") - 0.6f) < 0.001f && std::abs (get (p, "mac2") - 0.42f) < 0.001f && std::abs (get (p, "lfo1_amt2") + 0.3f) < 0.001f, "preset brings the knobs back");
        check (p.mods[0][1].target.load() == nong::MFiltFreq && p.mods[0][1].track.load() == 2 && p.mods[5][0].target.load() == nong::MGrainSize, "preset brings the mappings back (with the track)");
        check (p.steps[3].on.load() && std::abs (p.steps[3].prob.load() - 0.4f) < 0.001f && p.steps[3].rp.load() == 2, "preset brings the steps back");
        check (std::abs (get (p, "t1_start") - 0.11f) < 0.001f && std::abs (get (p, "master") + 3.0f) < 0.01f && get (p, "t2_mute") < 0.5f, "preset leaves window, Master and Mute alone");
        check (p.presetName == "statetest one", "preset name shown");
        int bad = 0;
        for (int n = 0; n < NongProcessor::numFactoryPresets(); ++n)
        {
            p.loadFactoryPreset (n);
            juce::AudioBuffer<float> b (2, 512); juce::MidiBuffer m; float pk = 0.0f; double q = 0.0;
            set (p, "t1_live", 1.0f);
            for (int k = 0; k < 400; ++k) { for (int i = 0; i < 512; ++i) { q += 0.05; const float v = 0.3f * (float) std::sin (q); b.setSample (0, i, v); b.setSample (1, i, v); } p.processBlock (b, m); pk = std::max (pk, b.getMagnitude (0, 512)); }
            if (! std::isfinite (pk) || pk > 1.5f) { ++bad; std::printf ("      factory preset %d (%s): peak %.3f\n", n, NongProcessor::factoryPresetName (n).toRawUTF8(), (double) pk); }
            if (std::abs (get (p, "t1_start") - 0.11f) > 0.001f) ++bad;
        }
        check (bad == 0, juce::String (NongProcessor::numFactoryPresets()) + " factory presets load, stay finite and under 1.5 peak, and leave the window alone");
        p.loadFactoryPreset (0);
        check (std::abs (get (p, "grainSize") - 120.0f) < 0.5f && p.mods[0][1].target.load() == nong::MNone, "Init puts everything back to default");
    }
    std::printf (fails == 0 ? "ALL OK\n" : "%d FAILED\n", fails);
    return fails;
}
