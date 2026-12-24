// 離線測試工具：不開 Live，直接用引擎算出一個 wav。
//
//   nong_render 輸出.wav 秒數 [f1=檔案] [f2=檔案] ... [參數=值 ...]
//
// 參數：grain size gbeats chaos spray scatter depth hard spread mode dbeats wave seed bpm
//       每軌：p1(相位) c1(格數) s1(起點) l1(長度) v1(速度) n1(半音) g1(音量)
//             y1(濾波種類 0-8) h1(濾波 Hz) q1(Q) d1(增益 dB)
//       LFO：L1=sync,rate,wave,phase,depth,spread,smooth　M1=target,track,amt,...（最多四組）　ghz=粒子一秒幾格
//             i1(1 = 這軌改吃現場輸入)　in=檔案：當作現場輸入送進去的聲音
//       glitch：rp=0204000000000000（每格 0-4）　lp= hp= bt= sr=（每格 0/1）　flp fhp bits fsr（數值）
//       序列：seq(開關) sbeats(一格幾拍) slen(幾格) sdepth pat(例 1000100010001000)
//             ea ed er(秒) es(0-1) eg(音長，幾格)：套到每一格
#include <juce_audio_formats/juce_audio_formats.h>

#include "../source/Engine.h"

int main (int argc, char** argv)
{
    if (argc < 3)
    {
        std::puts ("usage: nong_render out.wav seconds [f1=file ...] [key=value ...]");
        return 2;
    }

    const double sr = 48000.0;
    const double seconds = juce::String (argv[2]).getDoubleValue();
    double bpm = 120.0;

    juce::AudioFormatManager fm;
    fm.registerBasicFormats();

    nong::Engine engine;
    engine.prepare (sr);
    nong::Params p;
    p.track[0].phase = 0.0f; p.track[1].phase = 0.5f; p.track[2].phase = 0.25f; p.track[3].phase = 0.75f;
    juce::AudioBuffer<float> bufs[nong::kTracks], liveIn, sendIn[nong::kTracks];
    double sendOn[nong::kTracks] = {}, sendOff[nong::kTracks] = { 1e9, 1e9, 1e9, 1e9 };
    double jumpAt = -1.0, jumpBy = 0.0, songOff = 0.0;
    double lockAt = -1.0, holdAt[nong::kLfos] = { -1.0, -1.0, -1.0, -1.0 };

    for (int i = 3; i < argc; ++i)
    {
        const juce::String a (argv[i]);
        const auto key = a.upToFirstOccurrenceOf ("=", false, false);
        const auto val = a.fromFirstOccurrenceOf ("=", false, false);
        const float v = val.getFloatValue();
        const int t = key.getLastCharacter() - '1';
        const bool perTrack = key.length() == 2 && t >= 0 && t < nong::kTracks;

        if (perTrack && key[0] == 'f')
        {
            std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (juce::File::getCurrentWorkingDirectory().getChildFile (val)));
            if (r == nullptr) { std::printf ("cannot read %s\n", val.toRawUTF8()); return 1; }
            bufs[t].setSize (2, (int) r->lengthInSamples);
            r->read (&bufs[t], 0, (int) r->lengthInSamples, 0, true, true);
            if (r->numChannels == 1) bufs[t].copyFrom (1, 0, bufs[t], 0, 0, bufs[t].getNumSamples());
            nong::Source s;
            s.ch[0] = bufs[t].getReadPointer (0);
            s.ch[1] = bufs[t].getReadPointer (1);
            s.length = bufs[t].getNumSamples();
            s.sampleRate = r->sampleRate;
            engine.setSource (t, s);
        }
        else if (key == "in")
        {
            std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (juce::File::getCurrentWorkingDirectory().getChildFile (val)));
            if (r == nullptr) { std::printf ("cannot read %s\n", val.toRawUTF8()); return 1; }
            liveIn.setSize (2, (int) r->lengthInSamples);
            r->read (&liveIn, 0, (int) r->lengthInSamples, 0, true, true);
            if (r->numChannels == 1) liveIn.copyFrom (1, 0, liveIn, 0, 0, liveIn.getNumSamples());
        }
        else if (key.startsWith ("send") && key.length() == 5)   // send1=檔：Nong Send 送進第 1 軌的聲音
        {
            std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (juce::File::getCurrentWorkingDirectory().getChildFile (val)));
            if (r == nullptr) { std::printf ("cannot read %s\n", val.toRawUTF8()); return 1; }
            sendIn[t].setSize (2, (int) r->lengthInSamples);
            r->read (&sendIn[t], 0, (int) r->lengthInSamples, 0, true, true);
            if (r->numChannels == 1) sendIn[t].copyFrom (1, 0, sendIn[t], 0, 0, sendIn[t].getNumSamples());
        }
        else if (key.startsWith ("sendon"))  sendOn[t] = val.getDoubleValue();    // 第幾秒插上、拔掉
        else if (key.startsWith ("sendoff")) sendOff[t] = val.getDoubleValue();
        else if (perTrack && key[0] == 'i') p.track[t].live = v > 0.5f;
        else if (perTrack && key[0] == 'p') p.track[t].phase = v;
        else if (perTrack && key[0] == 'c') p.track[t].count = (int) v;
        else if (perTrack && key[0] == 's') p.track[t].start = v;
        else if (perTrack && key[0] == 'l') p.track[t].length = v;
        else if (perTrack && key[0] == 'v') p.track[t].speed = v;
        else if (perTrack && key[0] == 'n') p.track[t].pitch = v;
        else if (perTrack && key[0] == 'g') p.track[t].gain = v;
        else if (perTrack && key[0] == 'x') p.track[t].fxType = (int) v;       // x1=效果器種類 e1=Amount w1=Mix
        else if (perTrack && key[0] == 'e') p.track[t].fxAmt = v;
        else if (perTrack && key[0] == 'r') p.track[t].retrigBeats = v;          // r1=每幾拍重播（負的 = 用 k1 毫秒）
        else if (perTrack && key[0] == 'k') p.track[t].retrigMs = v;
        else if (perTrack && key[0] == 'u') p.track[t].cuePos = v;               // u1=cue 在檔的哪裡（0..1） z1=歌的第幾秒按的
        else if (perTrack && key[0] == 'z') p.track[t].cueAt = v;
        else if (perTrack && key[0] == 'w') p.track[t].fxMix = v;
        else if (perTrack && key[0] == 'a') { p.track[t].level = v > 0.0f; p.track[t].levelAmt = v; }   // a1=壓平推多少（0..1）
        else if (perTrack && key[0] == 'b') { p.track[t].dlyBeats = v > 0.0f ? v : 0.0f; if (v < 0.0f) p.track[t].dlyMs = -v; }   // b1=延遲幾拍（負的 = 毫秒） t1=回授 o1=延遲 Mix j1=空間 Mix
        else if (perTrack && key[0] == 't') p.track[t].dlyFb = v;
        else if (perTrack && key[0] == 'o') p.track[t].dlyMix = v;
        else if (perTrack && key[0] == 'j') p.track[t].revMix = v;
        else if (perTrack && key[0] == 'y') p.track[t].filtType = (int) v;
        else if (perTrack && key[0] == 'h') p.track[t].filtFreq = v;
        else if (perTrack && key[0] == 'q') p.track[t].filtQ = v;
        else if (perTrack && key[0] == 'd') p.track[t].filtGain = v;
        // LFO：L1=sync,rate,wave,phase,depth,spread,smooth（rate：sync 時是幾拍，不然是 Hz）
        //      M1=target,track,amt[,target,track,amt...]（target 是 Engine.h 的 ModTarget 編號，track -1 = 全部）
        else if (perTrack && (key[0] == 'L' || key[0] == 'M'))
        {
            const auto f = juce::StringArray::fromTokens (val, ",", "");
            auto& L = p.lfo[t];
            if (key[0] == 'L')
            {
                L.sync = f[0].getIntValue() != 0;
                (L.sync ? L.beats : L.hz) = f[1].getFloatValue();
                L.wave = f[2].getIntValue(); L.phase = f[3].getFloatValue(); L.depth = f.size() > 4 ? f[4].getFloatValue() : 1.0f;
                L.spread = f[5].getFloatValue(); L.smoothMs = f[6].getFloatValue();
                L.jitter = f[7].getFloatValue(); L.steps = f[8].getIntValue();   // 沒寫就是 0
            }
            else
                for (int k = 0; k < nong::kSlots && k * 3 + 2 < f.size(); ++k)
                    L.slot[k] = { f[k * 3].getIntValue(), f[k * 3 + 1].getIntValue(), f[k * 3 + 2].getFloatValue() };
        }
        else if (perTrack && key[0] == 'H') holdAt[t] = v;   // H1=秒：LFO 1 從這一秒開始 Hold
        else if (key == "bars")    p.recBars = v;              // 錄音帶留幾小節
        else if (key == "swing")   p.seqSwing = v;                // 序列 swing 0..1
        else if (key == "prob")    for (auto& st : p.step) st.prob = v;   // 每格的機率
        else if (key == "rplen")   p.rowLen[0] = (int) v;        // RP 那排自己繞幾格
        else if (key == "quant")   p.recQuant = v > 0.5f;         // 鎖的時候等小節線
        else if (key == "lock")    lockAt = v;                 // 從這一秒開始鎖住錄音帶
        else if (key == "jump")    { jumpAt = v; jumpBy = val.fromFirstOccurrenceOf (",", false, false).getDoubleValue(); }   // jump=秒,跳多少秒：模擬 Live 跳位置
        else if (key == "rdecay")  p.revDecay = v;
        else if (key == "rtone")   p.revTone = v;
        else if (key == "seq")     p.seqOn = v > 0.5f;
        else if (key == "sbeats")  p.seqBeats = v;
        else if (key == "slen")    p.seqLen = (int) v;
        else if (key == "sdepth")  p.seqDepth = v;
        else if (key == "pat")     { for (int k = 0; k < nong::kSteps; ++k) p.step[k].on = k < val.length() && val[k] == '1'; }
        else if (key == "rp")      { for (int k = 0; k < nong::kSteps; ++k) p.step[k].rp = k < val.length() ? val[k] - '0' : 0; }
        else if (key == "lp")      { for (int k = 0; k < nong::kSteps; ++k) p.step[k].lp = k < val.length() && val[k] == '1'; }
        else if (key == "hp")      { for (int k = 0; k < nong::kSteps; ++k) p.step[k].hp = k < val.length() && val[k] == '1'; }
        else if (key == "bt")      { for (int k = 0; k < nong::kSteps; ++k) p.step[k].bt = k < val.length() && val[k] == '1'; }
        else if (key == "sr")      { for (int k = 0; k < nong::kSteps; ++k) p.step[k].sr = k < val.length() && val[k] == '1'; }
        else if (key == "flp")     p.seqLP = v;
        else if (key == "fhp")     p.seqHP = v;
        else if (key == "bits")    p.seqBits = v;
        else if (key == "fsr")     p.seqSR = v;
        else if (key == "ea")      { for (auto& e : p.step) e.a = v; }
        else if (key == "ed")      { for (auto& e : p.step) e.d = v; }
        else if (key == "es")      { for (auto& e : p.step) e.s = v; }
        else if (key == "er")      { for (auto& e : p.step) e.r = v; }
        else if (key == "eg")      { for (auto& e : p.step) e.gate = v; }
        else if (key == "grain")   p.grainOn = v > 0.5f;
        else if (key == "size")    p.grainSizeMs = v;
        else if (key == "gbeats")  p.grainBeats = v;
        else if (key == "ghz")     { p.grainSync = false; p.grainHz = v; }
        else if (key == "chaos")   p.chaos = v;
        else if (key == "grev")    p.grainRev = v;               // 粒子倒放的機率
        else if (key == "gshape")  p.grainShape = v;             // 粒子包絡的最高點
        else if (key == "gprnd")   p.grainPitchRnd = v;          // 每顆粒子音高隨機（半音）
        else if (key == "gscale")  p.grainScale = (int) v;       // 吸到哪種音階
        // 會動的球：spin1=0.5（針的幾倍） roam= pull=（Interplay） kick= lines=0..5 back=幾拍回家（0 = 不回家） solo1=1 swet=序列乾濕
        else if (key.startsWith ("spin") && key.length() == 5) p.track[t].spin = v;
        else if (key.startsWith ("solo") && key.length() == 5) p.track[t].solo = v > 0.5f;
        else if (key.startsWith ("mute") && key.length() == 5) p.track[t].mute = v > 0.5f;
        else if (key == "roam")    p.dealRoam = v;
        else if (key == "pull")    p.dealPull = v;
        else if (key == "kick")    p.dealKick = v;
        else if (key == "lines")   nong::linePattern ((int) v, p.dealLine);
        else if (key == "back")    p.dealBack = v;
        else if (key == "swet")    p.seqWet = v;
        else if (key == "listen")  p.dealListen = v;
        else if (key == "cross")   p.dealCross = v;
        else if (key == "drift")   p.dealDrift = v;
        else if (key == "smear")   p.dealSmear = v;
        else if (key == "space")   p.dealSpace = v;
        else if (key == "gatk")    p.grainAtk = v;
        else if (key == "grel")    p.grainRel = v;
        else if (key == "gjit")    p.grainJitter = v;
        else if (key == "gdens")   p.grainDens = v;
        else if (key == "gsrnd")   p.grainSizeRnd = v;
        else if (key == "glrnd")   p.grainLevelRnd = v;
        else if (key == "gft")     p.grainFiltType = (int) v;
        else if (key == "gfhz")    p.grainFiltHz = v;
        else if (key == "gfq")     p.grainFiltQ = v;
        else if (key == "gfrnd")   p.grainFiltRnd = v;
        else if (key == "gfenv")   p.grainFiltEnv = v;
        else if (key == "spray")   p.sprayMs = v;
        else if (key == "scatter") p.scatter = v;
        else if (key == "depth")   p.dealDepth = v;
        else if (key == "hard")    p.hardness = v;
        else if (key == "spread")  p.spread = v;
        else if (key == "mode")    p.spreadMode = (int) v;
        else if (key == "dbeats")  p.dealBeats = v;
        else if (key == "wave")    p.dealWave = (int) v;
        else if (key == "seed")    p.seed = (uint32_t) v;
        else if (key == "bpm")     bpm = v;
        else { std::printf ("unknown arg %s\n", a.toRawUTF8()); return 2; }
    }

    const int total = (int) (seconds * sr);
    juce::AudioBuffer<float> out (2, total);
    if (liveIn.getNumSamples() < total) liveIn.setSize (2, total, true, true, false);
    const int block = 512;
    nong::Transport tr;
    tr.bpm = bpm;
    tr.jumped = true;
    for (int n = 0; n < total; n += block)
    {
        const int len = std::min (block, total - n);
        if (jumpAt >= 0.0 && n / sr >= jumpAt) { songOff = jumpBy; jumpAt = -1.0; tr.jumped = true; }
        tr.seconds = n / sr + songOff;
        tr.beat = tr.seconds * bpm / 60.0;
        p.recOn = lockAt < 0.0 || n / sr < lockAt;
        for (int l = 0; l < nong::kLfos; ++l) p.lfo[l].hold = holdAt[l] >= 0.0 && n / sr >= holdAt[l];
        nong::Engine::SendIn si;
        for (int t = 0; t < nong::kTracks; ++t)
            if (n + len <= sendIn[t].getNumSamples() && n / sr >= sendOn[t] && n / sr < sendOff[t]) { si.l[t] = sendIn[t].getReadPointer (0, n); si.r[t] = sendIn[t].getReadPointer (1, n); }
        engine.process (p, tr, out.getWritePointer (0, n), out.getWritePointer (1, n), len,
                        liveIn.getReadPointer (0, n), liveIn.getReadPointer (1, n), &si);
        tr.jumped = false;
    }

    juce::File outFile = juce::File::getCurrentWorkingDirectory().getChildFile (argv[1]);
    outFile.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::FileOutputStream> os (outFile.createOutputStream());
    if (os == nullptr) { std::puts ("cannot write output"); return 1; }
    std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (os.get(), sr, 2, 24, {}, 0));
    if (w == nullptr) { std::puts ("cannot create writer"); return 1; }
    os.release();
    w->writeFromAudioSampleBuffer (out, 0, total);
    return 0;
}
