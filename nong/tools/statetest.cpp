// 測試工具：不開 Live，直接跑插件外殼，檢查「鎖住的帶子存下來、新開一個讀回來」
//   CFFIXED_USER_HOME=某個暫存資料夾 nong_statetest
//   （一定要給：它會存 preset 和帶子，沒給就會寫進你真的「音樂/Nong」）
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
    if (std::getenv ("CFFIXED_USER_HOME") == nullptr) { std::printf ("set CFFIXED_USER_HOME to a scratch folder first (this writes presets and tapes)\n"); return 2; }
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
        juce::MessageManager::getInstance()->runDispatchLoopUntil (150);   // 旋鈕跟上（窗移到現在）
        set (p, "recOn", 0.0f);
        run (p, 50, ph, true);
        check (! p.engine.view.liveRec.load(), "locked");
        p.getStateInformation (state);
        check (p.tapeSaved(), "tape written: " + p.tapeFileName());
        const int n = p.engine.copyTape (l1, r1, a1);
        check (n - a1.tail == 96000 && a1.tail > 9000, "tape is 1 bar (96000 samples) + " + juce::String (a1.tail) + " of tail for the seam: " + juce::String (n));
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
        check (a2.tail == a1.tail, "reopened: tail kept (" + juce::String (a2.tail) + ")");
        const double edge = p.engine.view.winStart[0].load() + p.engine.view.winLen[0].load();
        check (std::abs (edge - 1.0) < 0.001, "reopened locked: window not moved by loading (right edge " + juce::String (edge, 3) + ")");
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
        check (std::abs (n - a.tail - 88200) < 16 && a.tail > 8000, "reopened at 44.1k: tape resampled to " + juce::String (n - a.tail) + " samples + tail " + juce::String (a.tail));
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
        p.undo();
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
    {
        // Audio In 的兩種狀態：沒鎖 = 窗貼著現在；鎖住 = 隨便搬；放開 = 馬上回到現在
        NongProcessor p;
        p.prepareToPlay (48000.0, 512);
        auto pump = [] { juce::MessageManager::getInstance()->runDispatchLoopUntil (150); };
        double z = 0.0;
        auto edge = [&] { return p.engine.view.winStart[0].load() + p.engine.view.winLen[0].load(); };
        auto note = [&] (int n, bool on) { juce::AudioBuffer<float> b (2, 512); b.clear(); juce::MidiBuffer m; m.addEvent (on ? juce::MidiMessage::noteOn (1, n, 0.8f) : juce::MidiMessage::noteOff (1, n), 0); p.processBlock (b, m); };
        check (get (p, "recQuant") < 0.5f, "new instance: lock is instant (BAR off)");
        set (p, "recBars", 1.0f);
        set (p, "t1_start", 0.2f); run (p, 4, z, true);
        set (p, "t1_live", 1.0f); run (p, 1, z, true);
        check (std::abs (edge() - 1.0f) < 0.001f, "IN pressed: the window sits on now in the very same block (right edge " + juce::String (edge(), 3) + ")");
        pump(); check (std::abs (get (p, "t1_start") - 0.75f) < 0.001f, "IN pressed: the knob follows (" + juce::String (get (p, "t1_start"), 3) + ")");
        run (p, 200, z, true);
        note (73, true); check (! p.engine.view.liveRec.load(), "MIDI C#4 tapped: locked in the same block");
        note (73, false); pump(); run (p, 5, z, true);
        check (! p.engine.view.liveRec.load() && get (p, "recOn") < 0.5f, "C#4 let go: stays locked, the button shows it");
        set (p, "t1_start", 0.1f); set (p, "t1_length", 0.1f); run (p, 20, z, true);
        check (std::abs (edge() - 0.2f) < 0.001f, "locked: the window goes wherever you drag it (right edge " + juce::String (edge(), 3) + ")");
        note (73, true); check (p.engine.view.liveRec.load() && std::abs (edge() - 1.0f) < 0.001f, "C#4 again: live, back on now in the same block (right edge " + juce::String (edge(), 3) + ")");
        pump(); run (p, 5, z, true);
        check (std::abs (get (p, "t1_start") - 0.9f) < 0.001f && get (p, "recOn") > 0.5f, "the knobs follow (start " + juce::String (get (p, "t1_start"), 3) + ")");
        set (p, "t1_start", 0.4f); run (p, 5, z, true); pump();
        set (p, "recOn", 0.0f); run (p, 5, z, true); set (p, "t1_start", 0.0f); run (p, 5, z, true); set (p, "recOn", 1.0f); run (p, 1, z, true);
        check (std::abs (edge() - 0.5f) < 0.001f, "locked while playing a delay: released, the same delay comes back (right edge " + juce::String (edge(), 3) + ")");
        pump(); set (p, "t1_live", 0.0f); run (p, 1, z, true); pump();
        check (std::abs (get (p, "t1_start") - 0.2f) < 0.001f, "IN off: the file's window comes back (" + juce::String (get (p, "t1_start"), 3) + ")");
        set (p, "t1_start", 0.3f); set (p, "t1_live", 1.0f); run (p, 2, z, true); pump(); set (p, "t1_start", 0.05f);
        juce::MemoryBlock st; p.getStateInformation (st);
        NongProcessor q; q.prepareToPlay (48000.0, 512); q.setStateInformation (st.getData(), (int) st.getSize());
        double y = 0.0; run (q, 5, y, true); pump(); run (q, 5, y, true);
        check (std::abs (get (q, "t1_start") - 0.05f) < 0.001f, "a set with IN already on: its window is left alone (" + juce::String (get (q, "t1_start"), 3) + ")");
    }
    {
        // 0.14：會把「現在」拉走、會丟東西、按下去會爆一聲的那些
        auto pump = [] (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); };
        auto sine = [] (const char* name, double hz) {
            auto f = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile (name); f.deleteFile();
            juce::WavAudioFormat w; std::unique_ptr<juce::AudioFormatWriter> wr (w.createWriterFor (new juce::FileOutputStream (f), 48000, 2, 24, {}, 0));
            juce::AudioBuffer<float> b (2, 48000 * 20);
            for (int i = 0; i < b.getNumSamples(); ++i) { const float v = 0.3f * (float) std::sin (juce::MathConstants<double>::twoPi * hz * i / 48000.0); b.setSample (0, i, v); b.setSample (1, i, v); }
            wr->writeFromAudioSampleBuffer (b, 0, b.getNumSamples()); return f; };
        const auto f1 = sine ("nong_statetest_330.wav", 330.0), f2 = sine ("nong_statetest_251.wav", 251.0);
        auto wait = [&] (NongProcessor& p, int t) { for (int k = 0; k < 200 && p.isLoading (t); ++k) pump (10); pump (30); };
        auto start = [&] (NongProcessor& p, int block) { p.setPlayConfigDetails (2, 2, 48000.0, block); p.prepareToPlay (48000.0, block); p.loadFile (0, f1); wait (p, 0); };
        double z = 0.0;
        {
            NongProcessor p; start (p, 512);
            auto lateMs = [&] { return (1.0 - p.engine.view.winStart[0].load() - p.engine.view.winLen[0].load()) * p.engine.view.liveSpan.load() / 48.0; };
            auto settle = [&] { run (p, 40, z, true); pump (120); run (p, 20, z, true); };
            set (p, "t1_start", 0.5f); set (p, "t1_length", 0.1f); set (p, "master", -3.0f); p.storeScene (0);
            set (p, "t1_start", 0.1f); set (p, "t1_live", 1.0f); run (p, 600, z, true); settle();
            set (p, "master", -20.0f); p.selectScene (0); settle();
            check (lateMs() < 1.0, "scene while LIVE: the window stays on now (" + juce::String (lateMs(), 1) + " ms late)");
            check (std::abs (get (p, "master") + 20.0f) < 0.1f, "scene leaves Master where your hand put it");
            for (int k = 0; k < 3; ++k) p.randomizeAll();
            settle(); const double afterRnd = lateMs(); p.undo(); settle();
            check (afterRnd < 1.0 && lateMs() < 1.0, "RND and Undo while LIVE: still on now");
            set (p, "t1_live", 0.0f); settle();
            check (std::abs (get (p, "t1_start") - 0.5f) < 0.01f, "IN off: the file window is the scene's");
        }
        {
            NongProcessor p; start (p, 512);
            set (p, "rndAmt", 0.5f); const float s0 = get (p, "t1_speed"), g0 = get (p, "grainSize");
            for (int k = 0; k < 3; ++k) p.randomizeAll();
            p.loadFactoryPreset (5);
            check (p.undoCount() == 4, "three RND and one preset = 4 undo steps");
            for (int k = 0; k < 4; ++k) p.undo();
            check (std::abs (get (p, "t1_speed") - s0) < 1.0e-4f && std::abs (get (p, "grainSize") - g0) < 0.05f && p.undoCount() == 0, "undo x4 = back where you started");
            for (auto& st : p.steps) st.on = false;
            p.steps[2].on = true; p.steps[9].on = true; p.seqPreset = -1;
            p.pickPattern (3); p.steps[5].on = ! p.steps[5].on.load(); p.seqPreset = -1; p.pickPattern (7);
            check (p.numCustoms() >= 2, "draw, pattern, change a step, pattern: both drawn grids are kept");
            p.restoreCustomSeq (1); int on = 0; for (auto& st : p.steps) on += st.on.load();
            check (on == 2 && p.steps[2].on.load() && p.steps[9].on.load(), "the older one comes back as it was drawn");
        }
        {
            NongProcessor p; start (p, 512);
            p.cuePos[0] = 0.4f; p.winMem[0][0][0] = 0.2f; p.winMem[0][0][1] = 0.1f;
            p.openFile (0, f1); wait (p, 0); const bool kept = p.cuePos[0].load() == 0.4f;
            p.openFile (0, f2); wait (p, 0);
            check (kept && p.cuePos[0].load() < 0.0f && p.winMem[0][0][0] < 0.0f, "same file: cue stays; another file: cue and A-D go");
            p.undo(); wait (p, 0);
            check (std::abs (p.cuePos[0].load() - 0.4f) < 1.0e-6f && p.getSample (0) != nullptr && p.getSample (0)->file == f1, "undo: the file and its cue come back");
            check (! p.openFile (0, juce::File ("/etc/hosts")) && p.noteFor (0).isNotEmpty() && p.getSample (0) != nullptr, "not an audio file: says so, keeps the sound");
        }
        {
            NongProcessor p; start (p, 512);
            auto note = [&] (int n) { juce::AudioBuffer<float> b (2, 512); b.clear(); juce::MidiBuffer m; m.addEvent (juce::MidiMessage::noteOn (1, n, 0.8f), 0); p.processBlock (b, m); m.clear(); m.addEvent (juce::MidiMessage::noteOff (1, n), 0); p.processBlock (b, m); pump (120); };
            set (p, "t1_pitch", 2.0f); p.storeScene (0); set (p, "t1_pitch", 9.0f); p.storeScene (7);
            note (84); const float a = get (p, "t1_pitch"); note (91); const float b = get (p, "t1_pitch"); set (p, "t1_pitch", -5.0f); note (91); const float c = get (p, "t1_pitch");
            check (std::abs (a - 2.0f) < 0.01f && std::abs (b - 9.0f) < 0.01f && std::abs (c - 9.0f) < 0.01f, "MIDI C5 = scene 1, G5 = scene 8, the same key again calls it again");
        }
        {
            // 按下去那一刻，波形有沒有折斷：看相鄰取樣的二次差，跟按之前比
            struct Act { const char* name; const char* id; float from, to; };
            for (const Act a : { Act { "IN on", "t1_live", 0, 1 }, Act { "IN off", "t1_live", 1, 0 }, Act { "Grain on", "grainOn", 0, 1 }, Act { "Grain off", "grainOn", 1, 0 },
                                 Act { "Filter off > High Cut 48", "t1_filtType", 0, 7 }, Act { "Colour off > Fold", "t1_fxType", 0, 2 }, Act { "Colour off > Octave", "t1_fxType", 0, 3 } })
            {
                NongProcessor p; start (p, 128); set (p, a.id, a.from);
                std::vector<float> out; double ph1 = 0.0;
                auto go = [&] (int blocks) { juce::AudioBuffer<float> b (2, 128); juce::MidiBuffer m;
                    for (int k = 0; k < blocks; ++k) { for (int i = 0; i < 128; ++i) { ph1 += juce::MathConstants<double>::twoPi * 220.0 / 48000.0; const float v = 0.3f * (float) std::sin (ph1); b.setSample (0, i, v); b.setSample (1, i, v); }
                                                       p.processBlock (b, m); for (int i = 0; i < 128; ++i) out.push_back (b.getSample (0, i)); } };
                auto bend = [&] (size_t from, size_t to) { float m = 0.0f; for (size_t i = juce::jmax ((size_t) 2, from); i < juce::jmin (to, out.size()); ++i) m = std::max (m, std::abs (out[i] - 2.0f * out[i - 1] + out[i - 2])); return m; };
                go (400); pump (60); go (40); const size_t at = out.size(); set (p, a.id, a.to); go (60); pump (55); go (60);
                const float before = bend (at - 5000, at), after = bend (at, at + 6000);
                check (after < 0.03f || after < before * 6.0f, juce::String ("no click: ") + a.name + " (" + juce::String (before, 4) + " -> " + juce::String (after, 4) + ")");
            }
        }
        f1.deleteFile(); f2.deleteFile();
    }
    {
        // 0.14.1：loop 的接口。同一個接口疊很多次平均，前後 10 ms 一格，最深不能掉超過 3 dB
        using namespace nong;
        juce::Random rnd (7);
        auto noise = [&] (double secs) { std::vector<float> v ((size_t) (secs * 48000.0)); float z = 0.0f; for (auto& x : v) { z += 0.3f * ((rnd.nextFloat() - 0.5f) * 0.6f - z); x = z; } return v; };
        auto source = [] (const std::vector<float>& v) { Source s; s.ch[0] = s.ch[1] = v.data(); s.length = (int) v.size(); s.sampleRate = 48000.0; return s; };
        auto dip = [&] (const Source& s, bool grain, float size, float speed, bool songLoops, double period)
        {
            auto e = std::make_unique<Engine>(); auto p = std::make_unique<Params>();
            e->prepare (48000.0); e->setSource (0, s); p->dealDepth = 0.0f; p->track[0].speed = speed;
            p->grainOn = grain; p->grainSync = false; p->grainHz = 16.0f; p->grainSizeMs = size;
            const int per = (int) (period * 48000.0), loops = 26;
            std::vector<float> l ((size_t) (per * loops)), r (l.size());
            double off = 0.0; bool jump = true;
            for (int n = 0; n + 480 <= (int) l.size(); n += 480)
            {
                if (songLoops && n > 0 && n % per == 0) { off -= period; jump = true; }
                Transport t; t.bpm = 120.0; t.seconds = n / 48000.0 + off; t.beat = t.seconds * 2.0; t.jumped = jump; jump = false;
                e->process (*p, t, &l[(size_t) n], &r[(size_t) n], 480);
            }
            auto power = [&] (int at) { double x = 0.0; for (int k = 3; k < loops - 1; ++k) for (int i = 0; i < 480; ++i) { const float v = l[(size_t) (k * per + at + i)]; x += v * v; } return x; };
            double ref = 0.0, lo = 1.0e9;
            for (int b = 0; b < 20; ++b) ref += power (-per / 2 + b * 480) / 20.0;
            for (int b = -20; b < 50; ++b) lo = std::min (lo, power (b * 480));
            return 10.0 * std::log10 (lo / ref + 1.0e-9);
        };
        const auto whole = noise (2.0), longer = noise (60.0);
        struct Case { const char* name; bool grain; float size, speed; bool song; };
        for (const Case c : { Case { "normal", false, 0, 1, false }, Case { "normal, backwards", false, 0, -1, false }, Case { "grain 120 ms", true, 120, 1, false }, Case { "grain 400 ms", true, 400, 1, false },
                              Case { "grain 400 ms, backwards", true, 400, -1, false }, Case { "normal, Live loops", false, 0, 1, true }, Case { "grain 400 ms, Live loops", true, 400, 1, true } })
        {
            const double d = dip (source (c.song ? longer : whole), c.grain, c.size, c.speed, c.song, 2.0);
            check (d > -3.0, juce::String ("loop seam does not dip: ") + c.name + " (" + juce::String (d, 1) + " dB)");
        }
        // 檔案自己帶的淡入淡出要跳過；鼓點 loop 的空隙、剛好切齊的檔不能動
        auto faded = noise (10.0);
        for (size_t i = 0; i < 48000; ++i) { faded[i] *= (float) i / 48000.0f; faded[faded.size() - 1 - i] *= (float) i / 48000.0f; }
        auto s = source (faded); findLoopEnds (s);
        check (s.loopA > 20000 && s.loopA < 52800 && s.loopB > 480000 - 52800 && s.loopB < 480000 - 20000, "a file's own fades are found: " + juce::String (s.loopA / 48000.0, 2) + " s, " + juce::String ((480000 - s.loopB) / 48000.0, 2) + " s");
        check (dip (s, false, 0, 1, false, (s.loopB - s.loopA) / 48000.0) > -3.0 && dip (s, true, 400, 1, false, (s.loopB - s.loopA) / 48000.0) > -3.0, "a file with its own fades loops without a dip");
        auto even = source (longer); findLoopEnds (even);
        std::vector<float> drum (4 * 48000); for (size_t i = 0; i < drum.size(); ++i) { const double u = (double) (i % 24000) / 48000.0; drum[i] = 0.5f * (float) (std::exp (-u * 14.0) * std::sin (u * 700.0)); }
        auto hits = source (drum); findLoopEnds (hits);
        check (even.loopB == 0.0 && hits.loopB == 0.0, "a steady file and a drum loop are left alone");
        auto swell = noise (30.0); for (size_t i = 0; i < 9 * 48000; ++i) swell[i] *= (float) i / (9.0f * 48000.0f);
        auto slow = source (swell); findLoopEnds (slow);
        check (slow.loopB == 0.0, "a 9 s swell is music, not a fade: left alone");

        // 同一次錄的兩軌（一樣長）：一條有淡出、一條沒有，也要剪在同一個地方。右鍵可以關，存檔會記得
        auto put = [] (const char* name, const std::vector<float>& v) {
            auto w = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile (name); w.deleteFile();
            juce::WavAudioFormat fmt; std::unique_ptr<juce::AudioFormatWriter> wr (fmt.createWriterFor (new juce::FileOutputStream (w), 48000, 1, 24, {}, 0));
            const float* d[1] = { v.data() }; wr->writeFromFloatArrays (d, 1, (int) v.size()); return w; };
        const auto fa = put ("nong_statetest_faded.wav", faded), fb = put ("nong_statetest_even.wav", noise (10.0)), fc = put ("nong_statetest_other.wav", noise (11.0));
        auto pump = [] (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); };
        auto load = [&] (NongProcessor& p, int t, const juce::File& w) { p.loadFile (t, w); for (int k = 0; k < 200 && p.isLoading (t); ++k) pump (10); pump (30); };
        double z = 0.0;
        NongProcessor p; p.setPlayConfigDetails (2, 2, 48000.0, 512); p.prepareToPlay (48000.0, 512);
        for (const char* id : { "t1_length", "t2_length", "t3_length" }) set (p, id, 1.0f);
        load (p, 1, fb); run (p, 20, z, false);
        const float alone = p.engine.view.winLen[1].load();
        load (p, 0, fa); load (p, 2, fc); run (p, 20, z, false);
        auto& v = p.engine.view;
        check (alone > 0.999f && v.winLen[0].load() < 0.95f && std::abs (v.winLen[0].load() - v.winLen[1].load()) < 1.0e-6f && std::abs (v.playhead[0].load() - v.playhead[1].load()) < 1.0e-4f && v.winLen[2].load() > 0.999f,
               "two takes of the same length lose the same ends and stay together; another file is not touched");
        p.setSkipFades (1, false); run (p, 20, z, false);
        check (v.winLen[0].load() > 0.999f && v.winLen[1].load() > 0.999f && std::abs (v.playhead[0].load() - v.playhead[1].load()) < 1.0e-4f, "right-click off: both loop the whole file, still together");
        juce::MemoryBlock mem; p.getStateInformation (mem);
        NongProcessor q; q.setStateInformation (mem.getData(), (int) mem.getSize());
        check (! q.skipFades[0].load() && ! q.skipFades[1].load() && q.skipFades[2].load(), "the switch is saved with the set");
        for (auto w : { fa, fb, fc }) w.deleteFile();
    }
    {
        using namespace nong;
        // 每軌的壓平、延遲、空間：尾巴、存檔、preset、場景、Undo、RND、LFO
        const int sr = 48000;
        std::vector<float> v ((size_t) sr * 4); unsigned r = 7;
        for (auto& x : v) { r = r * 1664525u + 1013904223u; x = 0.2f * ((float) (r >> 8) / 8388608.0f - 1.0f); }
        auto play = [&] (std::function<void (double, Params&)> each, double sec) {
            auto e = std::make_unique<Engine>(); e->prepare (sr); Source s; s.ch[0] = s.ch[1] = v.data(); s.length = (int) v.size(); s.sampleRate = sr; e->setSource (0, s);
            auto p = std::make_unique<Params>(); p->track[0].length = 1.0f; std::vector<float> l ((size_t) (sec * sr)), rr (l.size());
            for (int n = 0; n + 480 <= (int) l.size(); n += 480) { Transport t; t.bpm = 120; t.seconds = n / (double) sr; t.beat = t.seconds * 2; t.jumped = n == 0; each (t.seconds, *p); e->process (*p, t, &l[(size_t) n], &rr[(size_t) n], 480); }
            return l; };
        auto db = [&] (const std::vector<float>& x, double a, double b) { double e = 0; int n = 0; for (int i = (int) (a * sr); i < (int) (b * sr); ++i, ++n) e += x[(size_t) i] * x[(size_t) i]; return 10.0 * std::log10 (e / n + 1.0e-14); };
        const auto dry = play ([] (double t, Params& p) { p.track[0].mute = t > 1; }, 2), rev = play ([] (double t, Params& p) { p.track[0].mute = t > 1; p.track[0].revMix = 0.4f; }, 2), dly = play ([] (double t, Params& p) { p.track[0].mute = t > 1; p.track[0].dlyMix = 0.4f; }, 2);
        check (db (dry, 1.2, 1.5) < -100 && db (rev, 1.2, 1.5) > -50 && db (dly, 1.2, 1.5) > -50, "a muted track goes silent; with Reverb or Delay its tail rings out");
        const auto hot = play ([] (double, Params& p) { auto& t = p.track[0]; t.level = true; t.levelAmt = 1; t.dlyMix = 0.9f; t.dlyFb = 1; t.dlyBeats = 0.25f; t.revMix = 0.7f; p.revDecay = 20; p.revTone = 1; }, 20);
        bool fine = true; for (float x : hot) fine = fine && std::isfinite (x) && std::abs (x) <= 1.0f;
        check (fine, "Feedback 100 % + Decay 20 s for 20 s: stays in range");
        for (size_t i = v.size() / 2; i < v.size(); ++i) v[i] *= 0.1f;
        const auto raw = play ([] (double, Params&) {}, 4), even = play ([] (double, Params& p) { p.track[0].level = true; }, 4);
        const double before = db (raw, 1, 1.9) - db (raw, 3.2, 3.9), after = db (even, 1, 1.9) - db (even, 3.2, 3.9);
        check (before > 19 && std::abs (after) < 6, "Level: 20 dB between loud and quiet becomes " + juce::String (after, 1) + " dB");

        NongProcessor p; double z = 0.0; p.setPlayConfigDetails (2, 2, 48000.0, 512); p.prepareToPlay (48000.0, 512);
        auto get = [] (NongProcessor& q, const char* id) { auto* a = q.apvts.getParameter (id); return a->convertFrom0to1 (a->getValue()); };
        auto near = [] (float a, float b) { return std::abs (a - b) < 0.01f * std::max (1.0f, std::abs (b)); };
        set (p, "t2_lvl", 1.0f); set (p, "t2_lvlAmt", 0.6f); set (p, "t2_dlyTime", 9.0f); set (p, "t2_dlyMs", 222.0f); set (p, "t2_dlyFb", 0.7f); set (p, "t2_dlyMix", 0.3f); set (p, "t2_revMix", 0.5f); set (p, "revDecay", 6.0f); set (p, "revTone", 0.8f);
        juce::MemoryBlock mem; p.getStateInformation (mem);
        NongProcessor c; c.setStateInformation (mem.getData(), (int) mem.getSize());
        check (get (c, "t2_lvl") > 0.5f && near (get (c, "t2_dlyMs"), 222) && near (get (c, "t2_revMix"), 0.5f) && near (get (c, "revDecay"), 6), "saved with the set");
        p.storeScene (0); set (p, "t2_revMix", 0.1f); set (p, "t2_lvl", 0.0f); p.selectScene (0);
        check (near (get (p, "t2_revMix"), 0.5f) && get (p, "t2_lvl") > 0.5f, "a scene brings them back");
        const float r0 = get (p, "t2_revMix"), d0 = get (p, "t2_dlyFb"), k0 = get (p, "revDecay"); p.randomizeAll();
        check (get (p, "t2_revMix") == r0 && get (p, "t2_dlyFb") == d0 && get (p, "revDecay") == k0, "RND leaves them alone until its section is ticked");
        p.rndMask = NongProcessor::RndSends; p.randomizeAll();
        check (get (p, "t2_dlyFb") != d0, "RND moves them when it is ticked");
        const float r1 = get (p, "t2_revMix"); p.loadFactoryPreset (1);
        check (get (p, "t2_lvl") > 0.5f && get (p, "t2_revMix") == 0.0f, "a preset resets Delay / Reverb but not Level (Level belongs to the sound you loaded)");
        p.undo(); check (near (get (p, "t2_revMix"), r1), "Undo brings the Reverb back");
        bool all = true;
        for (int t = MLevelAmt; t <= MRevTone; ++t) all = all && p.apvts.getParameter (perTrackTarget (t) ? ids::tr (0, modSpec (t).id) : juce::String (modSpec (t).id)) != nullptr;
        check (all && perTrackTarget (MRevMix) && ! perTrackTarget (MRevDecay), "every new knob is an LFO destination");
        (void) z;
    }
    {
        // Nong Send：四條軌道各吃各的
        const double hz[5] = { 200.0, 310.0, 700.0, 1500.0, 3300.0 };   // 0 = 送進 Nong 自己的，1–4 = 各軌的 Send
        std::unique_ptr<nong::bus::Tx> tx[4];
        auto plug = [&] (int t) { tx[t] = std::make_unique<nong::bus::Tx>(); tx[t]->prepare (48000.0); tx[t]->setChan (t); };
        long long at = 0;
        auto play = [&] (NongProcessor& p, int blocks, std::vector<float>* out)
        {
            juce::AudioBuffer<float> b (2, 512); juce::MidiBuffer midi; std::vector<float> v (512);
            for (int k = 0; k < blocks; ++k, at += 512)
            {
                auto tone = [&] (int which) { for (int i = 0; i < 512; ++i) v[(size_t) i] = 0.3f * (float) std::sin (6.283185307179586 * hz[which] * (double) (at + i) / 48000.0); };
                for (int t = 0; t < 4; ++t) if (tx[t] != nullptr) { tone (t + 1); tx[t]->write (v.data(), v.data(), 512, -1, false); }
                tone (0); for (int c = 0; c < 2; ++c) b.copyFrom (c, 0, v.data(), 512);
                p.processBlock (b, midi);
                if (out != nullptr) out->insert (out->end(), b.getReadPointer (0), b.getReadPointer (0) + 512);
            }
        };
        // 五個音裡面哪一個最大聲，比第二大的大多少 dB
        auto loudest = [&] (const std::vector<float>& v, double& margin)
        {
            double e[5]; int best = 0;
            for (int k = 0; k < 5; ++k)
            {
                double re = 0, im = 0;
                for (size_t i = 0; i < v.size(); ++i) { const double a = 6.283185307179586 * hz[k] * (double) i / 48000.0, w = 0.5 - 0.5 * std::cos (6.283185307179586 * (double) i / (double) v.size()); re += w * v[i] * std::cos (a); im += w * v[i] * std::sin (a); }
                e[k] = 10.0 * std::log10 (1.0e-20 + (re * re + im * im) / ((double) v.size() * (double) v.size()));
                if (e[k] > e[best]) best = k;
            }
            margin = 1.0e9; for (int k = 0; k < 5; ++k) if (k != best) margin = std::min (margin, e[best] - e[k]);
            return e[best] < -80.0 ? -1 : best;
        };
        auto solo = [&] (NongProcessor& p, int t) { for (int k = 0; k < 4; ++k) set (p, ids::tr (k, "mute").toRawUTF8(), k == t ? 0.0f : 1.0f); };
        auto hear = [&] (NongProcessor& p, const char* what, std::array<int, 4> want)
        {
            for (int t = 0; t < 4; ++t)
            {
                solo (p, t); play (p, 60, nullptr);
                std::vector<float> v; double m = 0.0; play (p, 94, &v);
                const int got = loudest (v, m);
                check (got == want[(size_t) t] && (got < 0 || m > 25.0), juce::String (what) + ": track " + juce::String (t + 1) + " plays " + (got < 0 ? juce::String ("nothing") : juce::String (hz[got], 0) + " Hz, " + juce::String (juce::jmin (m, 200.0), 0) + " dB above the others"));
            }
        };
        juce::MemoryBlock mem, plain;
        {
            NongProcessor p; p.setPlayConfigDetails (2, 2, 48000.0, 512); p.prepareToPlay (48000.0, 512);
            for (int t = 0; t < 4; ++t) set (p, ids::tr (t, "live").toRawUTF8(), 1.0f);
            set (p, "recBars", 2.0f); set (p, "recQuant", 0.0f); set (p, "dealDepth", 0.0f);
            play (p, 60, nullptr);
            check (p.tapeOf (0) == 0 && p.tapeOf (3) == 0 && p.sendLevel[0].load() < 0.0f, "no Send: every IN listens to Nong's own input");
            plug (0); plug (1); plug (2);
            play (p, 300, nullptr); juce::MessageManager::getInstance()->runDispatchLoopUntil (150);
            check (p.tapeOf (0) == 1 && p.tapeOf (1) == 2 && p.tapeOf (2) == 3 && p.tapeOf (3) == 0, "Sends on 1 2 3: those tracks switch to their Send, track 4 keeps Nong's own input");
            check (p.sendLevel[0].load() > 0.25f && p.sendLevel[3].load() < 0.0f, "the dot on IN follows the Send");
            hear (p, "live", { 1, 2, 3, 0 });
            tx[1].reset(); play (p, 40, nullptr);
            check (p.tapeOf (1) == 0, "pull a Send out while live: that track falls back to Nong's own input");
            plug (1); play (p, 300, nullptr);
            check (p.tapeOf (1) == 2, "plug it back in: it listens to the Send again");
            set (p, "recOn", 0.0f); play (p, 60, nullptr);
            check (! p.engine.view.liveRec.load(), "one lock holds all of them");
            p.getStateInformation (mem);
            check (p.tapeSaved (0) && p.tapeSaved (1) && p.tapeSaved (2) && p.tapeSaved (3) && ! p.tapeSaved (4), "saving writes one wav per tape in use (" + p.tapeFileName (2) + ")");
            for (auto& x : tx) x.reset();
            play (p, 40, nullptr);
            check (p.tapeOf (0) == 1 && p.tapeOf (2) == 3, "pull the Sends out while locked: the tapes stay");
            hear (p, "locked, Sends gone", { 1, 2, 3, 0 });
        }
        for (double rate : { 48000.0, 44100.0 })
        {
            NongProcessor p; p.setPlayConfigDetails (2, 2, rate, 512); p.prepareToPlay (rate, 512);
            p.setStateInformation (mem.getData(), (int) mem.getSize());
            play (p, 20, nullptr);
            check (! p.engine.view.liveRec.load() && p.tapeOf (0) == 1 && p.tapeOf (1) == 2 && p.tapeOf (2) == 3 && p.tapeOf (3) == 0, "reopened at " + juce::String (rate, 0) + " with no Sends: locked, every track on its own tape");
            if (rate > 45000.0) hear (p, "reopened", { 1, 2, 3, 0 });
            set (p, "recOn", 1.0f); play (p, 60, nullptr);
            check (p.tapeOf (0) == 0 && p.tapeOf (2) == 0, "unlock with no Sends: back to Nong's own input");
        }
        {
            NongProcessor p; p.setPlayConfigDetails (2, 2, 48000.0, 512); p.prepareToPlay (48000.0, 512);   // 0.15 存的：只有一卷
            if (auto xml = juce::AudioProcessor::getXmlFromBinary (mem.getData(), (int) mem.getSize()))
            { for (int k = 1; k < 5; ++k) xml->removeAttribute ("tape" + juce::String (k)); juce::AudioProcessor::copyXmlToBinary (*xml, plain); }
            p.setStateInformation (plain.getData(), (int) plain.getSize()); play (p, 20, nullptr);
            check (! p.engine.view.liveRec.load() && p.tapeOf (0) == 0 && p.tapeOf (1) == 0, "a set from 0.15 (one tape): all four play that one");
            hear (p, "set from 0.15", { 0, 0, 0, 0 });
        }
    }
    {   // 0.17：會動的球、Solo、Seq Mix
        auto near = [] (float a, float b) { return std::abs (a - b) < 0.011f; };
        double z = 0.0;
        NongProcessor p; p.setPlayConfigDetails (2, 2, 48000.0, 512); p.prepareToPlay (48000.0, 512);
        for (int t = 0; t < 4; ++t) set (p, ids::tr (t, "live").toRawUTF8(), 1.0f);
        auto away = [&] { float m = 0.0f; for (int t = 0; t < 4; ++t) m = juce::jmax (m, std::abs (p.engine.view.ballPull[t].load())); return m; };
        auto wait = [&] (int blocks) { for (int k = 0; k < blocks; k += 10) { run (p, 10, z, true); juce::MessageManager::getInstance()->runDispatchLoopUntil (3); } };
        wait (200);
        check (away() == 0.0f && p.engine.view.ballSpin[0].load() == 0.0f, "nothing turned on: the balls do not move");
        set (p, "t2_spin", 0.5f); wait (100);
        check (p.engine.view.ballSpin[1].load() > 0.01f && p.engine.view.ballSpin[0].load() == 0.0f, "Spin 2: only ball 2 goes round");
        set (p, "dealLines", (float) nong::LinesHunt); set (p, "dealPull", 1.0f); wait (300);
        check (away() > 0.05f, "Hunt: the balls leave home (" + juce::String (away(), 3) + " of a turn)");
        float w[4][4], v[4][4];
        p.readLines (w); p.cycleLine (2, 3); p.readLines (v);
        int other = 0; for (int a = 0; a < 4; ++a) for (int b = 0; b < 4; ++b) other += ! (a == 2 && b == 3) && w[a][b] != v[a][b] ? 1 : 0;
        check (near (get (p, "dealLines"), (float) nong::LinesOwn) && v[2][3] == 1.0f && other == 0, "draw a line on top of Hunt: becomes Own, the other lines stay");
        p.cycleLine (2, 3); p.readLines (v); const float second = v[2][3]; p.cycleLine (2, 3); p.readLines (v);
        check (second == -1.0f && v[2][3] == 0.0f, "same two balls again: pull, push, nothing");
        for (int k = 0; k < 3; ++k) p.undo();
        p.readLines (v);
        check (near (get (p, "dealLines"), (float) nong::LinesHunt) && v[0][1] == w[0][1], "Undo x3: back to Hunt");
        set (p, "dealKick", 0.6f); set (p, "dealRoam", 0.3f); wait (200);
        const float far = away(); set (p, "dealHome", 1.0f); juce::MessageManager::getInstance()->runDispatchLoopUntil (120); run (p, 60, z, true);
        const float home = away();
        check (far > 0.05f && home < 0.03f && get (p, "dealHome") < 0.5f, "HOME: " + juce::String (far, 3) + " -> " + juce::String (home, 3) + ", and the button lets go by itself");

        set (p, "t3_mute", 1.0f); set (p, "t3_solo", 1.0f); wait (20);
        check (! p.silenced (2) && p.silenced (0) && p.silenced (1), "Solo 3 (even though 3 is muted): only 3 is heard");
        p.storeScene (0); set (p, "t3_solo", 0.0f); set (p, "t2_solo", 1.0f); set (p, "seqWet", 0.25f); p.selectScene (0); juce::MessageManager::getInstance()->runDispatchLoopUntil (120);
        check (get (p, "t3_solo") < 0.5f && get (p, "t2_solo") > 0.5f && near (get (p, "seqWet"), 1.0f), "scenes: leave Solo alone, bring Seq Mix back");
        check (! p.presetToText().contains ("_solo") && p.presetToText().contains ("t2_spin") && p.presetToText().contains ("dealL12"), "presets: keep Spin and the lines, not Solo");
        p.rndMask = 127; p.randomizeAll();
        check (get (p, "t2_solo") > 0.5f && near (get (p, "seqWet"), 1.0f) && near (get (p, "dealReturn"), 4.0f), "RND: does not touch Solo, Seq Mix, Return");
        set (p, "t1_spin", -1.25f); set (p, "seqWet", 0.4f); set (p, "dealLines", (float) nong::LinesOwn); set (p, "dealL41", 0.0f);
        juce::MemoryBlock mb; p.getStateInformation (mb);
        NongProcessor q; q.setPlayConfigDetails (2, 2, 48000.0, 512); q.prepareToPlay (48000.0, 512); q.setStateInformation (mb.getData(), (int) mb.getSize());
        q.readLines (v);
        check (near (get (q, "t1_spin"), -1.25f) && near (get (q, "seqWet"), 0.4f) && v[3][0] == -1.0f && get (q, "t2_solo") > 0.5f, "save and reopen: Spin, lines, Seq Mix, Solo are all there");
        if (auto xml = juce::AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize()))
        {   // 0.16 存的 set：這些參數都還不存在
            const juce::StringArray fresh { "dealRoam", "dealLines", "dealPull", "dealKick", "dealReturn", "dealHome", "seqWet" };
            std::function<void (juce::XmlElement&)> strip = [&] (juce::XmlElement& e)
            {
                for (auto* c = e.getFirstChildElement(); c != nullptr;)
                {
                    auto* n = c->getNextElement(); const auto id = c->getStringAttribute ("id");
                    if (fresh.contains (id) || id.endsWith ("_spin") || id.endsWith ("_solo") || id.startsWith ("dealL")) e.removeChildElement (c, true); else strip (*c);
                    c = n;
                }
            };
            strip (*xml); juce::MemoryBlock old; juce::AudioProcessor::copyXmlToBinary (*xml, old);
            q.setStateInformation (old.getData(), (int) old.getSize()); q.readLines (v);
            check (near (get (q, "t1_spin"), 0.0f) && near (get (q, "seqWet"), 1.0f) && v[3][0] == 0.0f && get (q, "t2_solo") < 0.5f && near (get (q, "dealReturn"), 4.0f), "a set from 0.16: everything new is off");
        }
    }
    {   // 0.17.1：檔被 Live 搬走（第一次存 set 時，暫存專案 → 專案資料夾）
        const auto root = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("nong_moved", "", false);
        const auto temp = root.getChildFile ("2026-01-01 000000 Temp Project/Samples/Processed/Bounce"), home = root.getChildFile ("My Project/Samples/Processed/Bounce"), rec = root.getChildFile ("My Project/Samples/Recorded");
        for (auto& d : { temp, home, rec }) d.createDirectory();
        auto wavOf = [] (const juce::File& f, int n, float hz)
        {
            juce::WavAudioFormat w; juce::AudioBuffer<float> b (2, n);
            for (int i = 0; i < n; ++i) for (int c = 0; c < 2; ++c) b.setSample (c, i, 0.3f * std::sin ((float) i * hz));
            std::unique_ptr<juce::AudioFormatWriter> wr (w.createWriterFor (new juce::FileOutputStream (f), 48000, 2, 24, {}, 0)); wr->writeFromAudioSampleBuffer (b, 0, n);
        };
        const auto a = temp.getChildFile ("nongtest a [2026-01-01 000001].wav"), b = temp.getChildFile ("nongtest b [2026-01-01 000002].wav"), c = rec.getChildFile ("nongtest c.wav");
        wavOf (a, 48000, 0.02f); wavOf (b, 60000, 0.03f); wavOf (c, 50000, 0.04f);
        NongProcessor::lookEvery = 60;
        auto spin = [] (NongProcessor& p, std::function<bool()> done, int ms = 8000) { juce::ignoreUnused (p); for (int k = 0; k < ms / 20 && ! done(); ++k) juce::MessageManager::getInstance()->runDispatchLoopUntil (20); return done(); };
        auto fileOf = [] (NongProcessor& p, int t) { const auto s = p.getSample (t); return s != nullptr ? s->file : juce::File(); };
        juce::MemoryBlock before, after;
        {
            NongProcessor p; p.setPlayConfigDetails (2, 2, 48000.0, 512); p.prepareToPlay (48000.0, 512);
            p.openFile (0, a); p.openFile (1, b); p.openFile (2, c);
            spin (p, [&] { return p.getSample (0) != nullptr && p.getSample (1) != nullptr && p.getSample (2) != nullptr; });
            p.cuePos[0] = 0.25f;
            p.getStateInformation (before);
            for (auto& f : { a, b }) { f.copyFileTo (home.getChildFile (f.getFileName())); f.deleteFile(); }       // Live 就是這樣搬的
            const auto s0 = p.getSample (0);
            check (spin (p, [&] { return fileOf (p, 0) == home.getChildFile (a.getFileName()) && fileOf (p, 1) == home.getChildFile (b.getFileName()); }) && p.getSample (0) == s0, "Live moves two files while Nong is open: both paths follow, the sound is not reloaded");
            p.getStateInformation (after);
        }
        for (const auto* st : { &after, &before })
        {
            NongProcessor q; q.setPlayConfigDetails (2, 2, 48000.0, 512); q.prepareToPlay (48000.0, 512); q.setStateInformation (st->getData(), (int) st->getSize()); q.setStateInformation (st->getData(), (int) st->getSize());   // 有的宿主會連著給兩次
            const bool ok = spin (q, [&] { return q.getSample (0) != nullptr && q.getSample (1) != nullptr && q.getSample (2) != nullptr; });
            check (ok && fileOf (q, 0).getParentDirectory() == home && q.getSample (1)->buf.getNumSamples() == 60000 && std::abs (q.cuePos[0].load() - 0.25f) < 0.001f && q.getMissingPath (0).isEmpty(),
                   st == &after ? "reopen the set saved after the move: all there" : "reopen the set saved before the move (old paths): found, cue kept");
        }
        {
            home.getChildFile (a.getFileName()).deleteFile(); wavOf (home.getChildFile (a.getFileName()), 30000, 0.05f);
            NongProcessor q; q.setPlayConfigDetails (2, 2, 48000.0, 512); q.prepareToPlay (48000.0, 512); q.setStateInformation (before.getData(), (int) before.getSize());
            spin (q, [&] { return q.getSample (1) != nullptr && ! q.isLoading (0); }); 
            check (q.getSample (0) == nullptr && q.getMissingPath (0).isNotEmpty() && q.getSample (1) != nullptr, "a different file with the same name: not taken, still says Missing");
            wavOf (a, 48000, 0.02f);
            check (spin (q, [&] { return q.getSample (0) != nullptr; }), "the file comes back to its old place: loaded by itself");
            a.deleteFile(); home.getChildFile (a.getFileName()).deleteFile();
            const auto kept = juce::File::getSpecialLocation (juce::File::userMusicDirectory).getChildFile ("Nong/Samples");
            const bool ok = spin (q, [&] { return fileOf (q, 0).getParentDirectory() == kept; });
            juce::MemoryBlock mb; q.getStateInformation (mb);
            NongProcessor z; z.setPlayConfigDetails (2, 2, 48000.0, 512); z.prepareToPlay (48000.0, 512); z.setStateInformation (mb.getData(), (int) mb.getSize());
            spin (z, [&] { return z.getSample (0) != nullptr; });
            float worst = 1.0f;
            if (const auto s = z.getSample (0); s != nullptr && s->buf.getNumSamples() == 48000) { worst = 0.0f; for (int i = 0; i < 48000; ++i) worst = juce::jmax (worst, std::abs (s->buf.getSample (0, i) - q.getSample (0)->buf.getSample (0, i))); }
            check (ok && worst == 0.0f, "the file is deleted everywhere: Nong writes what it has in memory, identical after reopening");
        }
        NongProcessor::lookEvery = 3000;
        root.deleteRecursively();
    }
    {   // 0.17.2：播放／暫停跟著 Live
        struct Head : juce::AudioPlayHead
        {
            bool on = false; double beat = 0.0;
            juce::Optional<PositionInfo> getPosition() const override { PositionInfo i; i.setIsPlaying (on); i.setBpm (120.0); i.setPpqPosition (beat); i.setTimeInSeconds (beat * 0.5); i.setTimeInSamples ((juce::int64) std::llround (beat * 24000.0)); return i; }
        };
        const auto wavFile = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("nong_follow", ".wav", false);
        {
            juce::WavAudioFormat w; juce::AudioBuffer<float> b (2, 48000 * 6);
            for (int i = 0; i < b.getNumSamples(); ++i) for (int c = 0; c < 2; ++c) b.setSample (c, i, 0.3f * std::sin ((float) i * 0.04f) * (0.6f + 0.4f * std::sin ((float) i * 0.0007f)));
            std::unique_ptr<juce::AudioFormatWriter> wr (w.createWriterFor (new juce::FileOutputStream (wavFile), 48000, 2, 24, {}, 0)); wr->writeFromAudioSampleBuffer (b, 0, b.getNumSamples());
        }
        double hushMs = 0.0;
        auto play = [&] (NongProcessor& p, Head& h, int samples, int block = 512)
        {
            std::vector<float> out; juce::MidiBuffer m; juce::AudioBuffer<float> b (2, block);
            while ((int) out.size() < samples)
            {
                b.clear(); const double t0 = juce::Time::getMillisecondCounterHiRes(); p.processBlock (b, m); if (! p.isRunning()) hushMs = juce::jmax (hushMs, juce::Time::getMillisecondCounterHiRes() - t0);
                for (int i = 0; i < block; ++i) out.push_back (b.getSample (0, i));
                if (h.on) h.beat += block / 24000.0;
            }
            return out;
        };
        auto peak = [] (const std::vector<float>& v, size_t a = 0) { float m = 0.0f; for (size_t i = a; i < v.size(); ++i) m = juce::jmax (m, std::abs (v[i])); return m; };
        auto bend = [] (const std::vector<float>& v) { float m = 0.0f; for (size_t i = 2; i < v.size(); ++i) m = juce::jmax (m, std::abs (v[i] - 2.0f * v[i - 1] + v[i - 2])); return m; };
        auto fresh = [&] (NongProcessor& p, Head& h)
        {
            p.setPlayHead (&h); p.setPlayConfigDetails (2, 2, 48000.0, 512); p.prepareToPlay (48000.0, 512);
            for (int t = 0; t < 2; ++t) p.loadFile (t, wavFile);
            for (int k = 0; k < 200 && (p.getSample (0) == nullptr || p.getSample (1) == nullptr); ++k) juce::MessageManager::getInstance()->runDispatchLoopUntil (10);
            set (p, "t1_dlyMix", 0.7f); set (p, "t1_dlyFb", 0.8f); set (p, "t2_revMix", 0.7f); set (p, "grainOn", 1.0f);
        };
        for (int block : { 128, 1024 })
        {
            const juce::String tag = " (buffer " + juce::String (block) + ")";
            Head h; NongProcessor p; fresh (p, h);
            auto v = play (p, h, 24000, block);
            check (peak (v) == 0.0f && ! p.isRunning() && p.hostStopped(), "opened while Live is stopped: silent from the first sample" + tag);
            h.on = true; h.beat = 0.0; const auto first = play (p, h, 96000, block);
            check (peak (first) > 0.1f && p.isRunning(), "Live plays: Nong plays" + tag);
            h.beat = 40.0; const auto loud = play (p, h, 96000, block);
            h.on = false; const auto stop = play (p, h, 48000, block);
            check (peak (stop, 0) > 0.0f && peak (stop, 1024) == 0.0f, "Live stops: silent within 21 ms, no Delay or Reverb tail" + tag);
            { std::vector<float> seam (loud.end() - 4096, loud.end()); const float usual = bend (loud); seam.insert (seam.end(), stop.begin(), stop.end()); check (bend (seam) < juce::jmax (0.004f, usual * 1.5f), "  and no click (" + juce::String (bend (seam), 4) + ", usual " + juce::String (usual, 4) + ")" + tag); }
            h.on = true; h.beat = 0.0; const auto again = play (p, h, 96000, block);
            float diff = 0.0f; for (size_t i = 0; i < 96000; ++i) diff = juce::jmax (diff, std::abs (first[i] - again[i]));
            check (diff == 0.0f, "Live plays from the top again: the same as the first time, nothing left over (" + juce::String (diff, 6) + ")" + tag);
            check (bend (again) < bend (loud) * 1.5f + 0.002f, "  and starts without a click (" + juce::String (bend (again), 4) + ")" + tag);
        }
        {
            Head h; NongProcessor p; fresh (p, h); play (p, h, 4096);
            p.setRunning (true); check (peak (play (p, h, 48000)) > 0.1f, "Live stopped, press Nong's own button: plays on its own");
            h.on = true; h.beat = 0.0; check (peak (play (p, h, 24000)) > 0.1f, "  then Live plays: goes on, on Live's position");
            h.on = false; check (peak (play (p, h, 24000), 1024) == 0.0f, "  then Live stops: silent again");
            h.on = true; play (p, h, 24000); p.setRunning (false); check (peak (play (p, h, 24000), 1024) == 0.0f && ! p.hostStopped() && get (p, "play") < 0.5f, "Live playing, press Nong's button: only Nong pauses");
            h.on = false; play (p, h, 4096); h.on = true; check (peak (play (p, h, 24000)) > 0.1f, "  Live stops and plays: Nong follows again");
            set (p, "play", 1.0f); set (p, "play", 0.0f); check (peak (play (p, h, 24000), 1024) == 0.0f, "Play from a controller: works");
            juce::MemoryBlock mb; set (p, "play", 1.0f); p.getStateInformation (mb);
            Head h2; NongProcessor q; q.setPlayHead (&h2); q.setPlayConfigDetails (2, 2, 48000.0, 512); q.prepareToPlay (48000.0, 512); q.setStateInformation (mb.getData(), (int) mb.getSize());
            for (int k = 0; k < 100; ++k) juce::MessageManager::getInstance()->runDispatchLoopUntil (5);
            check (peak (play (q, h2, 24000)) == 0.0f, "a set saved while playing, opened with Live stopped: silent");
        }
        {   // 鎖住的帶子：停再播，還在
            Head h; NongProcessor p; p.setPlayHead (&h); p.setPlayConfigDetails (2, 2, 48000.0, 512); p.prepareToPlay (48000.0, 512);
            set (p, "t1_live", 1.0f); set (p, "recBars", 2.0f); set (p, "recQuant", 0.0f); h.on = true;
            double z = 0.0; auto feed = [&] (int blocks) { for (int k = 0; k < blocks; ++k) { run (p, 1, z, true); h.beat += 512 / 24000.0; } };
            feed (300); set (p, "recOn", 0.0f); feed (60); const auto gen = p.engine.view.tapeGen.load();
            h.on = false; play (p, h, 48000); h.on = true;
            check (peak (play (p, h, 48000)) > 0.05f && ! p.engine.view.liveRec.load() && p.engine.view.tapeGen.load() == gen, "a locked tape is still there after Live stops and plays");
        }
        std::printf ("      clearing everything takes at most %.2f ms (one block, silent)\n", hushMs);
        wavFile.deleteFile();
    }
    std::printf (fails == 0 ? "ALL OK\n" : "%d FAILED\n", fails);
    return fails;
}
