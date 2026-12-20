// 離線測試工具：不開 Live，直接用引擎算出一個 wav。
//
//   nong_render 輸出.wav 秒數 [f1=檔案] [f2=檔案] ... [參數=值 ...]
//
// 參數：grain size gbeats chaos spray scatter depth hard spread mode dbeats wave seed bpm
//       每軌：p1(相位) c1(格數) s1(起點) l1(長度) v1(速度) n1(半音) g1(音量)
//             y1(濾波種類 0-8) h1(濾波 Hz) q1(Q) d1(增益 dB) m1(LFO→濾波) b1(LFO 一圈幾拍)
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
    juce::AudioBuffer<float> bufs[nong::kTracks];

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
        else if (perTrack && key[0] == 'p') p.track[t].phase = v;
        else if (perTrack && key[0] == 'c') p.track[t].count = (int) v;
        else if (perTrack && key[0] == 's') p.track[t].start = v;
        else if (perTrack && key[0] == 'l') p.track[t].length = v;
        else if (perTrack && key[0] == 'v') p.track[t].speed = v;
        else if (perTrack && key[0] == 'n') p.track[t].pitch = v;
        else if (perTrack && key[0] == 'g') p.track[t].gain = v;
        else if (perTrack && key[0] == 'y') p.track[t].filtType = (int) v;
        else if (perTrack && key[0] == 'h') p.track[t].filtFreq = v;
        else if (perTrack && key[0] == 'q') p.track[t].filtQ = v;
        else if (perTrack && key[0] == 'd') p.track[t].filtGain = v;
        else if (perTrack && key[0] == 'm') p.track[t].lfoToFilt = v;
        else if (perTrack && key[0] == 'b') p.track[t].lfoBeats = v;
        else if (key == "seq")     p.seqOn = v > 0.5f;
        else if (key == "sbeats")  p.seqBeats = v;
        else if (key == "slen")    p.seqLen = (int) v;
        else if (key == "sdepth")  p.seqDepth = v;
        else if (key == "pat")     { for (int k = 0; k < nong::kSteps; ++k) p.step[k].on = k < val.length() && val[k] == '1'; }
        else if (key == "ea")      { for (auto& e : p.step) e.a = v; }
        else if (key == "ed")      { for (auto& e : p.step) e.d = v; }
        else if (key == "es")      { for (auto& e : p.step) e.s = v; }
        else if (key == "er")      { for (auto& e : p.step) e.r = v; }
        else if (key == "eg")      { for (auto& e : p.step) e.gate = v; }
        else if (key == "grain")   p.grainOn = v > 0.5f;
        else if (key == "size")    p.grainSizeMs = v;
        else if (key == "gbeats")  p.grainBeats = v;
        else if (key == "chaos")   p.chaos = v;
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
    const int block = 512;
    nong::Transport tr;
    tr.bpm = bpm;
    tr.jumped = true;
    for (int n = 0; n < total; n += block)
    {
        const int len = std::min (block, total - n);
        tr.seconds = n / sr;
        tr.beat = tr.seconds * bpm / 60.0;
        engine.process (p, tr, out.getWritePointer (0, n), out.getWritePointer (1, n), len);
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
