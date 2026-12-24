#include "PluginProcessor.h"
#include "FindFile.h"

#include "PluginEditor.h"
#if __has_include("FactoryPresets.h")
 #include "FactoryPresets.h"
#else
namespace nong { struct FactoryPreset { const char* category; const char* name; const char* text; }; inline constexpr FactoryPreset kFactoryPresets[] = { { "Init", "Init", "" } }; }
#endif

using namespace nong;

namespace ids
{
juce::StringArray cycleNames() { return { "1/32", "1/16", "1/8", "1/4", "1/2", "1", "2", "4", "8", "16", "32", "64" }; }   // 小節
juce::StringArray recNames() { return { "1/4", "1/2", "1", "2", "4", "8", "16" }; }   // 錄音帶留幾小節
float recBars (int i) { const float b[] = { 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f, 16.0f }; return b[juce::jlimit (0, 6, i)]; }
juce::StringArray grainNames() { return { "1/1", "1/2", "1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32", "1/64", "1/128", "1/256" }; }
juce::StringArray waveNames() { return { "Sine", "Triangle", "Saw", "Square", "Smooth Rnd", "Step Rnd" }; }
// 順序要跟 Engine.h 的 FilterType 一樣
juce::StringArray filterNames() { return { "Off", "Low Cut 48", "Low Cut 12", "Low Shelf", "Bell", "Notch", "High Shelf", "High Cut 12", "High Cut 48" }; }

float cycleBeats (int i)
{
    static const float v[] = { 0.125f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f, 16.0f, 32.0f, 64.0f, 128.0f, 256.0f };
    return v[juce::jlimit (0, 11, i)];
}

juce::StringArray backNames() { return { "Off", "1", "2", "4", "8", "16", "32" }; }   // 球每幾小節回家一次
float backBeats (int i) { static const float v[] = { 0.0f, 4.0f, 8.0f, 16.0f, 32.0f, 64.0f, 128.0f }; return v[juce::jlimit (0, 6, i)]; }
juce::String line (int a, int b) { return "dealL" + juce::String (a + 1) + juce::String (b + 1); }

juce::StringArray seqNames() { return { "1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32" }; }

float seqBeats (int i)
{
    static const float v[] = { 1.0f, 0.5f, 1.0f / 3.0f, 0.25f, 1.0f / 6.0f, 0.125f };
    return v[juce::jlimit (0, 5, i)];
}

float grainBeats (int i)
{
    static const float v[] = { 4.0f, 2.0f, 1.0f, 0.5f, 1.0f / 3.0f, 0.25f, 1.0f / 6.0f, 0.125f, 0.0625f, 0.03125f, 0.015625f };
    return v[juce::jlimit (0, 10, i)];
}
}

namespace
{
// 每個數值怎麼寫成字（含單位）。介面的旋鈕和 Live 的參數欄都顯示這個。
using Fmt = juce::String (*) (float);
juce::String fPct (float v)   { return juce::String ((int) std::lround (v * 100.0f)) + " %"; }
juce::String num (float v, int d) { const auto s = juce::String (v, d); return s.startsWithChar ('-') && ! s.containsAnyOf ("123456789") ? s.substring (1) : s; }   // 不要寫「-0.0」
juce::String fDb (float v)    { return v <= -59.9f ? juce::String ("-inf dB") : num (v, 1) + " dB"; }
juce::String fSt (float v)    { return num (v, 1) + " st"; }
juce::String fX (float v)     { return num (v, 2) + " x"; }
juce::String fDeg (float v)   { return juce::String ((int) std::lround (v * 360.0f)) + juce::String::fromUTF8 ("\xc2\xb0"); }
juce::String fOct2 (float v)  { return num (v, 2) + " oct"; }
juce::String fQ2 (float v)    { return "Q " + juce::String (v, 2); }
juce::String fHz (float v)    { return juce::String (v, v < 10.0f ? 2 : v < 100.0f ? 1 : 0) + " Hz"; }
juce::String fMs (float v)    { return juce::String ((int) std::lround (v)) + " ms"; }
juce::String fQ (float v)     { return "Q " + juce::String (v, 2); }
juce::String fOct (float v)   { return juce::String (v * 4.0f, 1) + " oct"; }
juce::String fPan (float v)
{
    const int n = (int) std::lround (std::abs (v) * 100.0f);
    return n == 0 ? juce::String ("C") : juce::String (n) + (v < 0.0f ? " L" : " R");
}

std::unique_ptr<juce::AudioParameterFloat> fl (const juce::String& id, const juce::String& name, float lo, float hi, float def,
                                               float skewMid, Fmt fmt)
{
    juce::NormalisableRange<float> r (lo, hi);
    if (skewMid > 0.0f) r.setSkewForCentre (skewMid);
    return std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { id, 1 }, name, r, def,
        juce::AudioParameterFloatAttributes().withStringFromValueFunction ([fmt] (float v, int) { return fmt (v); }));
}

// 頻率：旋鈕每轉一格是同樣的音程（對數）
std::unique_ptr<juce::AudioParameterFloat> hz (const juce::String& id, const juce::String& name, float lo, float hi, float def)
{
    juce::NormalisableRange<float> r (lo, hi,
        [] (float a, float b, float v) { return a * std::pow (b / a, v); },
        [] (float a, float b, float x) { return juce::jlimit (0.0f, 1.0f, std::log (juce::jmax (a, x) / a) / std::log (b / a)); });
    return std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { id, 1 }, name, r, def,
        juce::AudioParameterFloatAttributes().withStringFromValueFunction ([] (float v, int) { return fHz (v); }));
}

std::unique_ptr<juce::AudioParameterInt> in (const juce::String& id, const juce::String& name, int lo, int hi, int def, const char* unit)
{
    const juce::String u (unit);
    return std::make_unique<juce::AudioParameterInt> (juce::ParameterID { id, 1 }, name, lo, hi, def,
        juce::AudioParameterIntAttributes().withStringFromValueFunction ([u] (int v, int) { return u.startsWith ("#") ? "#" + juce::String (v) : juce::String (v) + (v == 1 && u.endsWithChar ('s') ? u.dropLastCharacters (1) : u); }));
}

std::unique_ptr<juce::AudioParameterChoice> ch (const juce::String& id, const juce::String& name, const juce::StringArray& c, int def)
{
    return std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { id, 1 }, name, c, def);
}

std::unique_ptr<juce::AudioParameterBool> bo (const juce::String& id, const juce::String& name, bool def)
{
    return std::make_unique<juce::AudioParameterBool> (juce::ParameterID { id, 1 }, name, def);
}

// ---------- 序列的預設 ----------
// 每個字是一格：. = 不打，其他字 = 打，字決定那一格的包絡形狀。
struct Shape { char key; float a, d, s, r, gate; };
const Shape kShapes[] = {
    { 't', 0.001f, 0.030f, 0.00f, 0.020f, 0.20f },   // tick：很短的一點
    { 'x', 0.002f, 0.100f, 0.15f, 0.050f, 0.50f },   // 一般的一下
    { 'X', 0.002f, 0.250f, 0.30f, 0.200f, 0.80f },   // 重一點、尾巴長一點
    { 'h', 0.003f, 0.050f, 1.00f, 0.020f, 0.90f },   // 方的：開著一整格再關
    { 'H', 0.003f, 0.050f, 1.00f, 0.030f, 1.05f },   // 方的，跟下一格連起來
    { 's', 0.100f, 0.050f, 1.00f, 0.030f, 0.95f },   // 慢慢進來
    { 'S', 0.180f, 0.050f, 1.00f, 0.060f, 2.60f },   // 慢慢進來，撐三格（像被壓下去再浮起來）
    { 'l', 0.002f, 0.700f, 0.00f, 0.600f, 1.00f },   // 一下之後拖很長的尾巴
};
// 後面五串是 glitch 那幾排（可以不寫）：rp 每格 . 或 1-4，其他每格 . 或 x
struct SeqPreset { const char* name; int len; const char* pat; const char* rp = nullptr, *lp = nullptr, *hp = nullptr, *bt = nullptr, *sr = nullptr; };
const SeqPreset kSeqPresets[] = {
    { "Four on the Floor", 16, "x...x...x...x..." },
    { "Offbeat",           16, "..x...x...x...x." },
    { "Eighths",           16, "x.x.x.x.x.x.x.x." },
    { "Sixteenth Ticks",   16, "tttttttttttttttt" },
    { "Gate Chop 8",       16, "h.h.h.h.h.h.h.h." },
    { "Gate Chop 16",      16, "hhhhhhhhhhhhhhhh" },
    { "Trance Gate A",     16, "h.hh.hh.h.hh.hh." },
    { "Trance Gate B",     16, "HH.hH.h.HH.hh.hh" },
    { "Trance Gate C",     16, "h..hh.h.h..hh.hh" },
    { "Tresillo",          16, "X..X..X.X..X..X." },
    { "Son Clave",         16, "X..X..X...X.X..." },
    { "Rumba Clave",       16, "X..X...X..X.X..." },
    { "Bossa",             16, "X..X..X...X..X.." },
    { "Dembow",            16, "X..x..x.X..x..x." },
    { "Gallop",            16, "x.xxx.xxx.xxx.xx" },
    { "Reverse Gallop",    16, "xxx.xxx.xxx.xxx." },
    { "Shuffle",           16, "x..xx..xx..xx..x" },
    { "Two Step",          16, "X.....x...X..x.." },
    { "Breakbeat",         16, "X..x..X..xX...x." },
    { "Break Chop",        16, "x.x.X..xx.x.X.xt" },
    { "Kick and Ghosts",   16, "X.tt..t.X.t.t.tt" },
    { "Stutter In",        16, "x...x...x.x.xttt" },
    { "Stutter Out",       16, "ttttxx.x.x..x..." },
    { "Roll Up",           16, "X.......x...xxtt" },
    { "Swells",            16, "s...s...s...s..." },
    { "Swell and Tick",    16, "s..ts..ts..ts..t" },
    { "Pump",              16, ".S...S...S...S.." },
    { "Long Tails",        16, "l.......l......." },
    { "Half Time",         16, "X.......X..t...." },
    { "Hold and Cut",      16, "HHh.h.h.HHh.tttt" },
    { "Morse",             16, "t.t.h..t.h.t..h." },
    { "Scatter Ticks",     16, "t..t.tt...t.t..t" },
    { "Euclid 5",          16, "x..x..x..x..x..." },
    { "Euclid 7",          16, "x..x.x.x..x.x.x." },
    { "Euclid 9",          16, "x.xx.x.x.xx.x.x." },
    { "Triplet 12",        12, "X..x..x..x.." },
    { "Waltz 12",          12, "X...x...x..." },
    { "Five",               5, "X.x.t" },
    { "Seven",              7, "X.x.x.t" },
    { "Eleven",            11, "X..x..x.x.t" },
    // ---- 帶 glitch 的（GATE 全開的幾個：聲音一直在，只有 glitch 在動）
    { "Glitch: Repeats",     16, "HHHHHHHHHHHHHHHH", "...2...3...2...4" },
    { "Glitch: Stutter End", 16, "HHHHHHHHHHHHHHHH", "............2344" },
    { "Glitch: Filter Chop", 16, "HHHHHHHHHHHHHHHH", nullptr, "x.x...x.x.x...x.", ".x...x...x...x.." },
    { "Glitch: Low High",    16, "HHHHHHHHHHHHHHHH", nullptr, "xxxx....xxxx....", "....xxxx....xxxx" },
    { "Glitch: Crush Beat",  16, "HHHHHHHHHHHHHHHH", nullptr, nullptr, nullptr, "x...x...x...x...", "..x...x...x...x." },
    { "Glitch: Radio",       16, "HHHHHHHHHHHHHHHH", "......3.......4.", nullptr, "xx..xx..xx..xx..", "....x.......x...", "..x...x...x...x." },
    { "Glitch: Broken Tape", 16, "HHHHHHHHHHHHHHHH", "1...2...1...3.4.", "..x...x...x.....", nullptr, nullptr, "...x...x...x...x" },
    { "Glitch: Kick Roll",   16, "X..x..X.x..x..xx", "......2.......34", nullptr, nullptr, "X.......X......." },
    { "Glitch: Gated Crush", 16, "h.hh.hh.h.hh.hh.", nullptr, nullptr, nullptr, "..xx..x...xx..x.", "x....x..x....x.." },
    { "Glitch: Break Mangle",16, "X..x..X..xX...x.", "..3......4....2.", "X.....X...X.....", "...x.....x....x.", ".....x.......x.." },
    { "Glitch: Tick Storm",  16, "tttttttttttttttt", "4.4.4.4.4.4.4.4.", nullptr, "x.x.x.x.x.x.x.x.", nullptr, ".x.x.x.x.x.x.x.x" },
    { "Glitch: Everything",  16, "X.xxX.x.X.xxXxtt", "..2...3...4.1.34", "x...x...x...x...", "..x...x...x...x.", ".x...x...x...x..", "...x...x...x...x" },
};
}

int NongProcessor::numSeqPresets() { return (int) std::size (kSeqPresets); }
juce::String NongProcessor::seqPresetName (int i) { return i >= 0 && i < numSeqPresets() ? juce::String (kSeqPresets[i].name) : juce::String ("Custom"); }

void NongProcessor::applySeqPreset (int index, bool alsoLength)
{
    if (index < 0 || index >= numSeqPresets()) return;
    if (seqPreset < 0) stashCustom();   // 現在的格子不是現成的 → 先留一份，之後選 Custom 可以回來
    const auto& pr = kSeqPresets[index];
    for (int i = 0; i < kSteps; ++i)
    {
        const char c = i < pr.len ? pr.pat[i] : '.';
        auto& st = steps[i];
        st.on = c != '.';
        const Shape* sh = &kShapes[1];
        for (const auto& k : kShapes) if (k.key == c) sh = &k;
        st.a = sh->a; st.d = sh->d; st.s = sh->s; st.r = sh->r; st.gate = sh->gate;

        auto on = [&] (const char* row) { return row != nullptr && i < pr.len && i < (int) std::strlen (row) && row[i] != '.'; };
        st.rp = on (pr.rp) ? juce::jlimit (0, 4, pr.rp[i] - '0') : 0;
        st.prob = 1.0f;
        st.fx[0] = on (pr.lp); st.fx[1] = on (pr.hp); st.fx[2] = on (pr.bt); st.fx[3] = on (pr.sr);
    }
    if (alsoLength)
        if (auto* prm = apvts.getParameter ("seqLen"))
            prm->setValueNotifyingHost (prm->convertTo0to1 ((float) pr.len));
    seqPreset = index;
    seqMine = false;
}

void NongProcessor::pickPattern (int index)
{
    if (index < 0 || index >= numSeqPresets()) return;
    Action act (*this, "Pattern " + seqPresetName (index));
    applySeqPreset (index, true);
}

void NongProcessor::stashCustom()
{
    const auto now = seqToString() + "|" + juce::String ((int) std::lround (apvts.getRawParameterValue ("seqLen")->load()));
    customs.removeString (now);
    customs.insert (0, now);
    while (customs.size() > kCustoms) customs.remove (customs.size() - 1);
}

juce::String NongProcessor::customPreview (int k) const
{
    const auto& c = customs[k];
    const auto rows = juce::StringArray::fromTokens (c.upToLastOccurrenceOf ("|", false, false), ";", "");
    const int len = juce::jlimit (1, kSteps, c.fromLastOccurrenceOf ("|", false, false).getIntValue());
    juce::String s;
    for (int i = 0; i < juce::jmin (len, rows.size()); ++i) s += juce::String::fromUTF8 (rows[i].startsWithChar ('1') ? "\xe2\x97\x8f" : "\xe2\x97\x8b");
    return s;
}

juce::String NongProcessor::seqToString() const
{
    juce::StringArray rows;   // 每格「開關 A D S R 音長 重複 LP HP BT SR」
    for (const auto& s : steps)
        rows.add (juce::String ((int) s.on.load()) + " " + juce::String (s.a.load(), 5) + " " + juce::String (s.d.load(), 5) + " "
                  + juce::String (s.s.load(), 4) + " " + juce::String (s.r.load(), 5) + " " + juce::String (s.gate.load(), 4) + " "
                  + juce::String (s.rp.load()) + " " + juce::String ((int) s.fx[0].load()) + " " + juce::String ((int) s.fx[1].load()) + " "
                  + juce::String ((int) s.fx[2].load()) + " " + juce::String ((int) s.fx[3].load()) + " " + juce::String (s.prob.load(), 3));
    return rows.joinIntoString (";");
}

void NongProcessor::seqFromString (const juce::String& text)
{
    const auto rows = juce::StringArray::fromTokens (text, ";", "");
    for (int i = 0; i < juce::jmin (rows.size(), kSteps); ++i)
    {
        const auto v = juce::StringArray::fromTokens (rows[i], " ", "");
        if (v.size() < 6) continue;
        auto& s = steps[i];
        s.on = v[0].getIntValue() != 0;
        s.a = juce::jlimit (0.0005f, 0.5f, v[1].getFloatValue()); s.d = juce::jlimit (0.001f, 2.0f, v[2].getFloatValue());
        s.s = juce::jlimit (0.0f, 1.0f, v[3].getFloatValue());    s.r = juce::jlimit (0.001f, 4.0f, v[4].getFloatValue());
        s.gate = juce::jlimit (0.02f, 4.0f, v[5].getFloatValue());
        const bool more = v.size() >= 11;   // 0.3 之前存的沒有 glitch 那幾排
        s.rp = more ? juce::jlimit (0, 4, v[6].getIntValue()) : 0;
        for (int k = 0; k < 4; ++k) s.fx[k] = more && v[7 + k].getIntValue() != 0;
        s.prob = v.size() >= 12 ? juce::jlimit (0.0f, 1.0f, v[11].getFloatValue()) : 1.0f;   // 0.7 之前存的沒有機率
    }
}

void NongProcessor::restoreCustomSeq (int k)
{
    if (k < 0 || k >= customs.size()) return;
    const auto want = customs[k];
    if (seqPreset < 0 && seqMine) stashCustom();
    seqFromString (want.upToLastOccurrenceOf ("|", false, false));
    if (auto* prm = apvts.getParameter ("seqLen"))
        prm->setValueNotifyingHost (prm->convertTo0to1 ((float) juce::jlimit (1, kSteps, want.fromLastOccurrenceOf ("|", false, false).getIntValue())));
    drawn();
}

// ---------- 全部亂數 ----------
static int rndSection (const juce::String& id)
{
    if (id.startsWith ("rev") || id.contains ("_rev") || id.contains ("_dly") || id.contains ("_lvl")) return NongProcessor::RndSends;
    if (id.endsWith ("_spin")) return NongProcessor::RndHandoff;
    if (id.length() > 3 && id[0] == 't' && id[2] == '_') return id.substring (3).startsWith ("filt") ? NongProcessor::RndFilters : NongProcessor::RndTracks;
    if (id.startsWith ("lfo") || id.startsWith ("mac")) return NongProcessor::RndLfo;
    if (id.startsWith ("deal") || id == "hardness" || id == "spread" || id == "spreadMode") return NongProcessor::RndHandoff;
    if (id.startsWith ("grain") || id == "chaos" || id == "spray" || id == "scatter") return NongProcessor::RndGrain;
    if (id.startsWith ("seq")) return NongProcessor::RndSeq;
    return 0;
}

void NongProcessor::randomizeAll()
{
    Action act (*this, "RND");
    auto& rng = juce::Random::getSystemRandom();
    const float amt = rndAmtP->load();
    for (int i = 0; i < sceneParams.size(); ++i)
    {
        auto* prm = sceneParams[i];
        const float v = prm->getValue();
        const auto id = prm->getParameterID();
        if ((rndSection (id) & rndMask) == 0) continue;
        if ((id.endsWith ("_start") || id.endsWith ("_length")) && windowPinned (id[1] - '1')) continue;   // 正在收音：不要離開「現在」
        // 不碰：音量（會爆）、開關（Mute、Sync、Hold、Grain、Seq 這些是你決定的事）、序列的長度
        if (id.endsWith ("_gain") || id.startsWith ("seqLen") || id == "seqPat" || id == "seqWet" || id == "dealReturn" || id == "grainDens" || dynamic_cast<juce::AudioParameterBool*> (prm) != nullptr) continue;
        float nv = v;
        if (dynamic_cast<juce::AudioParameterFloat*> (prm) != nullptr) nv = juce::jlimit (0.0f, 1.0f, v + amt * 0.5f * (rng.nextFloat() * 2.0f - 1.0f));
        else if (rng.nextFloat() < amt * 0.4f) nv = rng.nextFloat();   // 選單：偶爾換一個
        if (nv != v) prm->setValueNotifyingHost (nv);
    }
}

// ---------- Undo ----------
std::unique_ptr<NongProcessor::Snap> NongProcessor::snap() const
{
    auto s = std::make_unique<Snap>();
    for (auto* prm : undoParams) s->v.push_back (prm->getValue());
    for (const auto& row : mods) for (const auto& m : row) { s->mod.push_back (m.target.load()); s->mod.push_back (m.track.load()); }
    s->seq = seqToString(); s->pat = seqPreset; s->mine = seqMine; s->preset = presetName; s->in = liveMask();
    for (int n = 0; n < kScenes; ++n) s->sc[n] = scenes[n];
    for (int t = 0; t < kTracks; ++t)
    {
        s->file[t] = wantFile[t];
        s->fs[t] = fileStart[t].load(); s->fl[t] = fileLen[t].load();
        s->cue[t] = freshFile[t] ? -1.0f : cuePos[t].load(); s->cueAt[t] = freshFile[t] ? 0.0 : cueAt[t].load();
        for (int k = 0; k < kWinMem; ++k) { const bool gone = freshFile[t] && k < 4; s->mem[t][k][0] = gone ? -1.0f : winMem[t][k][0]; s->mem[t][k][1] = gone ? 0.0f : winMem[t][k][1]; }
    }
    return s;
}

bool NongProcessor::sameSnap (const Snap& a, const Snap& b)
{
    if (a.v != b.v || a.mod != b.mod || a.seq != b.seq || a.pat != b.pat || a.preset != b.preset) return false;
    for (int n = 0; n < kScenes; ++n) if (a.sc[n].used != b.sc[n].used || a.sc[n].v != b.sc[n].v || a.sc[n].in != b.sc[n].in) return false;
    for (int t = 0; t < kTracks; ++t) if (a.file[t] != b.file[t] || a.cue[t] != b.cue[t] || a.fs[t] != b.fs[t] || a.fl[t] != b.fl[t]) return false;
    return std::memcmp (a.mem, b.mem, sizeof (a.mem)) == 0;
}

NongProcessor::Action::Action (NongProcessor& proc, const juce::String& name) : p (proc), what (name)
{
    if (p.actionDepth++ == 0) before = p.snap();   // 一步裡面又呼叫別的動作：只算最外面那一步
}

NongProcessor::Action::~Action()
{
    if (--p.actionDepth > 0 || before == nullptr) return;
    p.syncPattern();
    auto after = p.snap();
    if (sameSnap (*before, *after)) return;
    p.undoSteps.push_back ({ what, std::move (before), std::move (after) });
    if ((int) p.undoSteps.size() > kUndo) p.undoSteps.erase (p.undoSteps.begin());
}

juce::String NongProcessor::undoName() const { return undoSteps.empty() ? juce::String() : undoSteps.back().what; }

void NongProcessor::undo()
{
    if (undoSteps.empty()) return;
    const auto st = std::move (undoSteps.back());
    undoSteps.pop_back();
    const auto& a = *st.a; const auto& b = *st.b;
    ++actionDepth;   // 復原的過程本身不算一步

    for (int n = 0; n < kScenes; ++n)
        if (a.sc[n].used != b.sc[n].used || a.sc[n].v != b.sc[n].v || a.sc[n].in != b.sc[n].in) scenes[n] = a.sc[n];
    bool win[kTracks] = {};
    float ws[kTracks] = {}, wl[kTracks] = {};
    for (int i = 0; i < undoParams.size(); ++i)
    {
        auto* prm = undoParams[i];
        const auto id = prm->getParameterID();
        const bool isStart = id.endsWith ("_start"), isLen = id.endsWith ("_length"), changed = a.v[(size_t) i] != b.v[(size_t) i];
        if (isStart || isLen)
        {
            const int t = id[1] - '1';
            (isStart ? ws : wl)[t] = changed ? a.v[(size_t) i] : prm->getValue();
            win[t] = win[t] || changed;
        }
        else if (changed && prm->getValue() != a.v[(size_t) i]) prm->setValueNotifyingHost (a.v[(size_t) i]);
    }
    for (int t = 0; t < kTracks; ++t)
    {
        if (win[t]) recallWindow (t, ws[t], wl[t], (a.in >> t & 1) != 0);
        else if (isLive (t) && (a.fs[t] != b.fs[t] || a.fl[t] != b.fl[t])) { fileStart[t] = a.fs[t]; fileLen[t] = a.fl[t]; }
    }
    lastScene = (int) std::lround (sceneP->load());      // 場景那顆參數是我們放回去的，不是有人按
    lastSceneB = (int) std::lround (sceneBP->load());
    for (int i = 0; i < kSources * kSlots; ++i)
        if (a.mod[(size_t) i * 2] != b.mod[(size_t) i * 2] || a.mod[(size_t) i * 2 + 1] != b.mod[(size_t) i * 2 + 1])
            setMod (i / kSlots, i % kSlots, a.mod[(size_t) i * 2], a.mod[(size_t) i * 2 + 1]);
    if (a.seq != b.seq || a.pat != b.pat)
    {
        if (seqPreset < 0 && seqMine) stashCustom();     // 那一步之後你又畫過：先留著
        seqFromString (a.seq);
        seqPreset = a.pat;
        seqMine = a.mine;
        syncPattern();
    }
    if (a.preset != b.preset) presetName = a.preset;
    for (int t = 0; t < kTracks; ++t)
    {
        if (a.file[t] != b.file[t] && a.file[t] != wantFile[t]) { if (a.file[t].isEmpty()) clearTrack (t); else loadFile (t, juce::File (a.file[t])); }
        if (a.file[t] != b.file[t]) freshFile[t] = false;
        if (a.cue[t] != b.cue[t]) { cuePos[t] = a.cue[t]; cueAt[t] = a.cueAt[t]; cueSerial[t].fetch_add (1); }
        for (int k = 0; k < kWinMem; ++k)
            if (a.mem[t][k][0] != b.mem[t][k][0] || a.mem[t][k][1] != b.mem[t][k][1]) { winMem[t][k][0] = a.mem[t][k][0]; winMem[t][k][1] = a.mem[t][k][1]; }
    }
    updateMorph();
    --actionDepth;
    touched();
}

// 亂數：保留每格現在的形狀，只重抽哪幾格要打（第一格一定打）
void NongProcessor::randomizeSeq()
{
    Action act (*this, "Rnd steps");
    if (seqPreset < 0 && seqMine) stashCustom();
    auto& rng = juce::Random::getSystemRandom();
    const float density = 0.25f + 0.4f * rng.nextFloat();
    for (int i = 0; i < kSteps; ++i)
        steps[i].on = i == 0 || rng.nextFloat() < density * (i % 4 == 0 ? 1.5f : i % 2 == 0 ? 1.0f : 0.75f);
    seqPreset = -1;
    seqMine = false;
}

void NongProcessor::randomizeRow (int row)
{
    auto& rng = juce::Random::getSystemRandom();
    if (row == 5) { randomizeSeq(); return; }
    static const char* names[5] = { "RP", "LP", "HP", "BT", "SR" };
    Action act (*this, "R on " + juce::String (names[juce::jlimit (0, 4, row)]));
    if (seqPreset < 0 && seqMine) stashCustom();
    const float density = 0.12f + 0.3f * rng.nextFloat();
    for (auto& st : steps)
    {
        const bool hit = rng.nextFloat() < density;
        if (row == 0) st.rp = hit ? 1 + rng.nextInt (4) : 0;
        else if (row >= 1 && row <= 4) st.fx[row - 1] = hit;
    }
    seqPreset = -1;
    seqMine = false;
}

// ---------- Preset ----------
int NongProcessor::numFactoryPresets() { return (int) std::size (nong::kFactoryPresets); }
juce::String NongProcessor::factoryPresetName (int i) { return i >= 0 && i < numFactoryPresets() ? juce::String (nong::kFactoryPresets[i].name) : juce::String(); }
juce::String NongProcessor::factoryPresetCategory (int i) { return i >= 0 && i < numFactoryPresets() ? juce::String (nong::kFactoryPresets[i].category) : juce::String(); }
juce::File NongProcessor::presetDir() { return juce::File::getSpecialLocation (juce::File::userMusicDirectory).getChildFile ("Nong").getChildFile ("Presets"); }

juce::StringArray NongProcessor::userPresets()
{
    juce::StringArray a;
    for (const auto& f : presetDir().findChildFiles (juce::File::findFiles, false, "*.nongpreset")) a.add (f.getFileNameWithoutExtension());
    a.sortNatural();
    return a;
}

// 「參數名=真實單位的值」一串；指派寫成 m來源.格=去處名[@軌道]
juce::String NongProcessor::presetToText() const
{
    juce::StringArray a;
    for (auto* prm : presetParams) a.add (prm->getParameterID() + "=" + juce::String (prm->convertFrom0to1 (prm->getValue()), 5));
    for (int l = 0; l < kSources; ++l)
        for (int k = 0; k < kSlots; ++k)
            if (const int t = mods[l][k].target.load(); t > MNone && t < kNumTargets)
            {
                const int trk = mods[l][k].track.load();
                a.add ("m" + juce::String (l) + "." + juce::String (k) + "=" + modSpec (t).id + (perTrackTarget (t) && trk >= 0 ? "@" + juce::String (trk + 1) : juce::String()));
            }
    return a.joinIntoString (" ");
}

void NongProcessor::applyPresetText (const juce::String& text)
{
    juce::StringPairArray kv;
    for (const auto& tok : juce::StringArray::fromTokens (text, " \n\t", ""))
        if (tok.contains ("=")) kv.set (tok.upToFirstOccurrenceOf ("=", false, false), tok.fromFirstOccurrenceOf ("=", false, false));
    // 沒寫到的 = 預設值，所以 preset 只要寫跟預設不一樣的
    for (auto* prm : presetParams)
    {
        const auto id = prm->getParameterID();
        const auto& r = prm->getNormalisableRange();
        const float n = kv.containsKey (id) ? prm->convertTo0to1 (juce::jlimit (r.start, r.end, kv[id].getFloatValue())) : prm->getDefaultValue();
        if (std::abs (prm->getValue() - n) > 1.0e-7f) prm->setValueNotifyingHost (n);
    }
    for (int l = 0; l < kSources; ++l) for (int k = 0; k < kSlots; ++k) setMod (l, k, MNone, -1);
    for (const auto& key : kv.getAllKeys())
    {
        if (key.length() < 4 || key[0] != 'm' || key[2] != '.' || ! juce::CharacterFunctions::isDigit (key[1]) || ! juce::CharacterFunctions::isDigit (key[3])) continue;
        const auto v = kv[key];
        const auto name = v.upToFirstOccurrenceOf ("@", false, false);
        const int trk = v.contains ("@") ? v.fromFirstOccurrenceOf ("@", false, false).getIntValue() - 1 : -1;
        for (int t = MNone + 1; t < kNumTargets; ++t)
            if (name == modSpec (t).id) { setMod (key[1] - '0', key[3] - '0', t, trk); break; }
    }
    if (kv.containsKey ("seqPat"))
        if (auto* prm = apvts.getParameter ("seqPat"))
            prm->setValueNotifyingHost (prm->convertTo0to1 ((float) juce::jlimit (0, numSeqPresets(), kv["seqPat"].getIntValue())));   // 計時器看到會把格子換掉
    updateMorph();
    touched();
}

void NongProcessor::loadFactoryPreset (int i)
{
    if (i < 0 || i >= numFactoryPresets()) return;
    Action act (*this, "Preset " + juce::String (nong::kFactoryPresets[i].name));
    applyPresetText (nong::kFactoryPresets[i].text);
    presetName = nong::kFactoryPresets[i].name;
}

bool NongProcessor::saveUserPreset (const juce::String& nameIn)
{
    const auto name = juce::File::createLegalFileName (nameIn.trim());
    if (name.isEmpty() || ! presetDir().createDirectory().wasOk()) return false;
    juce::XmlElement x ("NongPreset");
    x.setAttribute ("ver", 1);
    x.setAttribute ("name", name);
    x.setAttribute ("text", presetToText());
    x.setAttribute ("seq", seqToString());     // 格子是你畫的，整份存
    if (! x.writeTo (presetDir().getChildFile (name + ".nongpreset"))) return false;
    presetName = name;
    touched();
    return true;
}

bool NongProcessor::loadUserPreset (const juce::String& name)
{
    const auto x = juce::parseXML (presetDir().getChildFile (name + ".nongpreset"));
    if (x == nullptr || ! x->hasTagName ("NongPreset")) return false;
    Action act (*this, "Preset " + name);
    applyPresetText (x->getStringAttribute ("text"));
    if (const auto seq = x->getStringAttribute ("seq"); seq.isNotEmpty())
    {
        if (seqPreset < 0 && seqMine) stashCustom();
        seqFromString (seq);
        drawn();
        if (auto* prm = apvts.getParameter ("seqPat")) prm->setValueNotifyingHost (0.0f);
        lastPat = 0;   // 不要讓計時器以為是你把 Pattern 轉回 Custom
    }
    presetName = name;
    touched();
    return true;
}

// ---------- LFO 的去處 ----------
void NongProcessor::setMod (int l, int k, int target, int track)
{
    if (l < 0 || l >= kSources || k < 0 || k >= kSlots) return;
    target = target > MNone && target < kNumTargets ? target : (int) MNone;
    mods[l][k].target = target;
    mods[l][k].track = perTrackTarget (target) ? juce::jlimit (-1, kTracks - 1, track) : -1;
}

void NongProcessor::assignMod (int target, int track)
{
    const int l = mapLfo, k = mapSlot;
    mapLfo = mapSlot = -1;
    if (l < 0 || k < 0 || target <= MNone) return;
    setMod (l, k, target, track);
    // 量還是 0 的話先給一點，指過去馬上就看得到它在動
    if (auto* prm = apvts.getParameter (ids::amt (l, k)); prm != nullptr && std::abs (prm->convertFrom0to1 (prm->getValue())) < 0.005f)
        prm->setValueNotifyingHost (prm->convertTo0to1 (0.25f));
}

juce::String NongProcessor::modsToString() const
{
    juce::StringArray a;
    for (const auto& row : mods)
        for (const auto& m : row) a.add (juce::String (m.target.load()) + "," + juce::String (m.track.load()));
    return a.joinIntoString (";");
}

void NongProcessor::modsFromString (const juce::String& text)
{
    const auto a = juce::StringArray::fromTokens (text, ";", "");
    for (int i = 0; i < kSources * kSlots; ++i)
    {
        const auto f = juce::StringArray::fromTokens (i < a.size() ? a[i] : juce::String(), ",", "");
        setMod (i / kSlots, i % kSlots, f.size() > 0 ? f[0].getIntValue() : 0, f.size() > 1 ? f[1].getIntValue() : -1);
    }
}

juce::AudioProcessorValueTreeState::ParameterLayout NongProcessor::createLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout l;
    static const float defPhase[] = { 0.0f, 0.5f, 0.25f, 0.75f };

    for (int t = 0; t < kTracks; ++t)
    {
        const auto n = juce::String (t + 1) + " ";
        l.add (fl (ids::tr (t, "start"), n + "Window Start", 0.0f, 1.0f, 0.0f, 0.0f, fPct));
        l.add (fl (ids::tr (t, "length"), n + "Window Length", 0.0005f, 1.0f, 0.25f, 0.1f, [] (float v) { return juce::String (v * 100.0f, v < 0.1f ? 2 : 1) + " %"; }));
        l.add (fl (ids::tr (t, "speed"), n + "Speed", -4.0f, 4.0f, 1.0f, 0.0f, fX));
        l.add (fl (ids::tr (t, "pitch"), n + "Pitch", -24.0f, 24.0f, 0.0f, 0.0f, fSt));
        l.add (fl (ids::tr (t, "gain"), n + "Volume", -60.0f, 12.0f, 0.0f, -12.0f, fDb));
        l.add (fl (ids::tr (t, "pan"), n + "Pan", -1.0f, 1.0f, 0.0f, 0.0f, fPan));
        l.add (fl (ids::tr (t, "phase"), n + "Handoff Phase", 0.0f, 1.0f, defPhase[t], 0.0f, fDeg));
        l.add (std::make_unique<juce::AudioParameterInt> (juce::ParameterID { ids::tr (t, "count"), 1 }, n + "Grain Count", 0, 8, 1,
               juce::AudioParameterIntAttributes().withStringFromValueFunction ([] (int v, int) { return v < 1 ? juce::String ("cont") : juce::String (v) + (v == 1 ? " grain" : " grains"); })));
        l.add (bo (ids::tr (t, "mute"), n + "Mute", false));
        l.add (bo (ids::tr (t, "live"), n + "Audio In", false));
        l.add (ch (ids::tr (t, "filtType"), n + "Filter", ids::filterNames(), 0));
        l.add (hz (ids::tr (t, "filtFreq"), n + "Filter Freq", 20.0f, 20000.0f, 1000.0f));
        l.add (fl (ids::tr (t, "filtQ"), n + "Filter Q", 0.1f, 18.0f, 0.71f, 1.0f, fQ));
        l.add (fl (ids::tr (t, "filtGain"), n + "Filter Gain", -15.0f, 15.0f, 0.0f, 0.0f, fDb));
        l.add (ch (ids::tr (t, "retrig"), n + "Retrig", { "Loop", "1/16", "1/8", "1/4", "1/2", "1 bar", "2 bars", "4 bars", "8 bars", "Free" }, 0));
        l.add (fl (ids::tr (t, "retrigMs"), n + "Retrig Time", 10.0f, 10000.0f, 500.0f, 500.0f, fMs));
        l.add (ch (ids::tr (t, "fxType"), n + "Colour", { "Off", "Drive", "Fold", "Octave", "Sub", "Shift", "Ring" }, 0));
        l.add (fl (ids::tr (t, "fxAmt"), n + "Colour Amount", 0.0f, 1.0f, 0.5f, 0.0f, fPct));
        l.add (fl (ids::tr (t, "fxMix"), n + "Colour Mix", 0.0f, 1.0f, 0.5f, 0.0f, fPct));
    }

    // 四顆總 LFO。每顆四個去處：去哪裡存在插件狀態裡，推多少（Amt）是參數。
    for (int n = 0; n < kLfos; ++n)
    {
        const auto nm = "LFO " + juce::String (n + 1) + " ";
        l.add (bo (ids::lfo (n, "sync"), nm + "Sync", true));
        l.add (ch (ids::lfo (n, "rate"), nm + "Bars", ids::cycleNames(), 7));
        l.add (hz (ids::lfo (n, "hz"), nm + "Rate", 0.01f, 40.0f, 1.0f));
        l.add (ch (ids::lfo (n, "wave"), nm + "Wave", ids::waveNames(), 0));
        l.add (fl (ids::lfo (n, "phase"), nm + "Phase", 0.0f, 1.0f, 0.0f, 0.0f, fDeg));
        l.add (fl (ids::lfo (n, "depth"), nm + "Depth", 0.0f, 1.0f, 1.0f, 0.0f, fPct));
        l.add (fl (ids::lfo (n, "spread"), nm + "Track Spread", 0.0f, 1.0f, 0.0f, 0.0f, fPct));
        l.add (fl (ids::lfo (n, "smooth"), nm + "Smooth", 0.0f, 500.0f, 0.0f, 50.0f, fMs));
        l.add (fl (ids::lfo (n, "jitter"), nm + "Jitter", 0.0f, 1.0f, 0.0f, 0.0f, fPct));
        l.add (std::make_unique<juce::AudioParameterInt> (juce::ParameterID { ids::lfo (n, "steps"), 1 }, nm + "Steps", 1, 16, 1,
               juce::AudioParameterIntAttributes().withStringFromValueFunction ([] (int v, int) { return v < 2 ? juce::String ("Off") : juce::String (v); })));
        l.add (bo (ids::lfo (n, "hold"), nm + "Hold", false));
        for (int k = 0; k < kSlots; ++k)
            l.add (fl (ids::amt (n, k), nm + "Amount " + juce::String (k + 1), -1.0f, 1.0f, 0.0f, 0.0f, fPct));
    }

    // 四顆 Macro：一顆旋鈕同時推四個地方（指派方式跟 LFO 一樣）
    for (int n = 0; n < kMacros; ++n)
    {
        const auto nm = "Macro " + juce::String (n + 1);
        l.add (fl (ids::mac (n), nm, 0.0f, 1.0f, 0.0f, 0.0f, fPct));
        for (int k = 0; k < kSlots; ++k)
            l.add (fl (ids::amt (kLfos + n, k), nm + " Amount " + juce::String (k + 1), -1.0f, 1.0f, 0.0f, 0.0f, fPct));
    }
    // 音量跟隨：Audio In 越大聲，推得越多
    l.add (fl ("envGain", "Follower Sensitivity", 0.0f, 36.0f, 12.0f, 0.0f, fDb));
    l.add (fl ("envAtk", "Follower Attack", 1.0f, 500.0f, 10.0f, 40.0f, fMs));
    l.add (fl ("envRel", "Follower Release", 10.0f, 3000.0f, 200.0f, 300.0f, fMs));
    for (int k = 0; k < kSlots; ++k)
        l.add (fl (ids::amt (kEnvSrc, k), "Follower Amount " + juce::String (k + 1), -1.0f, 1.0f, 0.0f, 0.0f, fPct));
    l.add (in ("scene", "Scene", 0, kScenes, 0, ""));
    l.add (in ("sceneB", "Morph To Scene", 0, kScenes, 0, ""));
    l.add (fl ("morph", "Morph", 0.0f, 1.0f, 0.0f, 0.0f, fPct));

    l.add (in ("seqPat", "Seq Pattern", 0, NongProcessor::numSeqPresets(), 0, ""));   // 0 = 自己畫的
    l.add (bo ("seqRnd", "Seq Randomise (trigger)", false));
    l.add (bo ("seedNext", "Seed Next (trigger)", false));
    l.add (bo ("rndGo", "Randomise All (trigger)", false));
    l.add (fl ("rndAmt", "Randomise Amount", 0.0f, 1.0f, 0.25f, 0.0f, fPct));
    l.add (bo ("dealHold", "Handoff Hold", false));
    l.add (fl ("dealOffset", "Handoff Offset", 0.0f, 1.0f, 0.0f, 0.0f, fDeg));
    l.add (bo ("freeze", "Freeze", false));
    l.add (bo ("dealSync", "Handoff Sync", true));
    l.add (ch ("dealRate", "Handoff Bars", ids::cycleNames(), 7));
    l.add (fl ("dealHz", "Handoff Rate", 0.01f, 40.0f, 0.25f, 1.0f, fHz));
    l.add (ch ("dealWave", "Handoff Wave", ids::waveNames(), 0));
    l.add (fl ("hardness", "Hardness", 0.0f, 1.0f, 0.0f, 0.0f, fPct));
    l.add (fl ("spread", "Band Spread", 0.0f, 1.0f, 0.0f, 0.0f, fDeg));
    l.add (ch ("spreadMode", "Spread Mode", { "Slope", "Scatter" }, 0));
    l.add (fl ("dealDepth", "Handoff Depth", 0.0f, 1.0f, 1.0f, 0.0f, fPct));
    l.add (fl ("dealListen", "Handoff Listen", -1.0f, 1.0f, 0.0f, 0.0f, fPct));
    l.add (fl ("dealCross", "Handoff Cross", 0.0f, 1.0f, 0.0f, 0.0f, fPct));
    l.add (fl ("dealDrift", "Handoff Drift", 0.0f, 1.0f, 0.0f, 0.0f, fPct));
    l.add (fl ("dealSmear", "Handoff Smear", 0.0f, 1.0f, 0.0f, 0.0f, fPct));
    l.add (fl ("dealSpace", "Handoff Space", 0.0f, 1.0f, 0.0f, 0.0f, fPct));

    l.add (bo ("recOn", "Audio In Rec", true));
    l.add (ch ("recBars", "Audio In Bars", ids::recNames(), 4));
    l.add (bo ("recQuant", "Audio In Lock On Bar", false));

    l.add (bo ("grainOn", "Grain", false));
    l.add (bo ("grainSync", "Grain Sync", true));
    l.add (ch ("grainRate", "Grain Note", ids::grainNames(), 5));
    l.add (hz ("grainHz", "Grain Rate", 0.5f, 500.0f, 16.0f));
    l.add (fl ("grainSize", "Grain Size", 5.0f, 10000.0f, 120.0f, 120.0f, fMs));
    l.add (fl ("chaos", "Chaos", 0.0f, 1.0f, 0.0f, 0.0f, fPct));
    l.add (fl ("spray", "Spray", 0.0f, 2000.0f, 0.0f, 150.0f, fMs));
    l.add (fl ("scatter", "Stereo Scatter", 0.0f, 1.0f, 0.0f, 0.0f, fPct));

    l.add (fl ("grainRev", "Grain Reverse", 0.0f, 1.0f, 0.0f, 0.0f, fPct));
    l.add (fl ("grainShape", "Grain Shape", 0.0f, 1.0f, 0.5f, 0.0f, fPct));
    l.add (fl ("grainPitchRnd", "Grain Pitch Random", 0.0f, 24.0f, 0.0f, 0.0f, fSt));
    l.add (ch ("grainScale", "Grain Pitch Scale", { "Free", "Semitones", "Major", "Minor", "Pentatonic", "Fifths", "Octaves" }, 0));
    l.add (fl ("grainAtk", "Grain Attack", 0.0f, 1.0f, 0.5f, 0.0f, fPct));
    l.add (fl ("grainRel", "Grain Release", 0.0f, 1.0f, 0.5f, 0.0f, fPct));
    l.add (fl ("grainJitter", "Grain Time Jitter", 0.0f, 1.0f, 0.0f, 0.0f, fPct));
    l.add (fl ("grainDens", "Grain Density", 0.0f, 1.0f, 1.0f, 0.0f, fPct));
    l.add (fl ("grainSizeRnd", "Grain Size Random", 0.0f, 1.0f, 0.0f, 0.0f, fPct));
    l.add (fl ("grainLevelRnd", "Grain Level Random", 0.0f, 1.0f, 0.0f, 0.0f, fPct));
    l.add (ch ("grainFiltType", "Grain Filter Type", { "Off", "LP", "BP", "HP" }, 0));
    l.add (fl ("grainFiltHz", "Grain Filter Freq", 20.0f, 20000.0f, 2000.0f, 1000.0f, fHz));
    l.add (fl ("grainFiltQ", "Grain Filter Q", 0.3f, 12.0f, 0.71f, 1.5f, fQ2));
    l.add (fl ("grainFiltRnd", "Grain Filter Random", 0.0f, 4.0f, 0.0f, 0.0f, fOct2));
    l.add (fl ("grainFiltEnv", "Grain Filter Envelope", -5.0f, 5.0f, 0.0f, 0.0f, fOct2));
    l.add (in ("seed", "Seed", 1, 999, 1, "#"));
    l.add (fl ("master", "Master", -60.0f, 6.0f, 0.0f, -12.0f, fDb));
    l.add (bo ("play", "Play", true));
    l.add (bo ("seqOn", "Seq", false));
    l.add (ch ("seqRate", "Seq Step", ids::seqNames(), 3));
    l.add (in ("seqLen", "Seq Steps", 1, kSteps, kSteps, " steps"));
    l.add (fl ("seqSwing", "Seq Swing", 0.0f, 1.0f, 0.0f, 0.0f, fPct));
    for (const char* r : { "RP", "LP", "HP", "BT", "SR" })   // glitch 各排自己繞幾格；0 = 跟 Steps 一樣
        l.add (in ("seqLen" + juce::String (r), "Seq " + juce::String (r) + " Row Steps", 0, kSteps, 0, ""));
    l.add (fl ("seqDepth", "Seq Depth", 0.0f, 1.0f, 1.0f, 0.0f, fPct));
    l.add (hz ("seqLP", "Seq LP Freq", 80.0f, 18000.0f, 800.0f));
    l.add (hz ("seqHP", "Seq HP Freq", 40.0f, 12000.0f, 1500.0f));
    l.add (fl ("seqBits", "Seq Bits", 1.0f, 12.0f, 6.0f, 0.0f, [] (float v) { return juce::String (v, 1) + " bit"; }));
    l.add (hz ("seqSR", "Seq Sample Rate", 300.0f, 24000.0f, 4000.0f));
    // 每軌的壓平、延遲、空間（放最後：Live 裡舊的參數順序不動）
    for (int t = 0; t < kTracks; ++t)
    {
        const auto n = juce::String (t + 1) + " ";
        l.add (bo (ids::tr (t, "lvl"), n + "Level", false));
        l.add (fl (ids::tr (t, "lvlAmt"), n + "Level Amount", 0.0f, 1.0f, 0.8f, 0.0f, fPct));
        l.add (ch (ids::tr (t, "dlyTime"), n + "Delay Note", { "1/16", "1/8T", "1/8", "1/8D", "1/4T", "1/4", "1/4D", "1/2", "1 bar", "Free" }, 3));
        l.add (fl (ids::tr (t, "dlyMs"), n + "Delay Time", 10.0f, 2000.0f, 350.0f, 300.0f, fMs));
        l.add (fl (ids::tr (t, "dlyFb"), n + "Delay Feedback", 0.0f, 1.0f, 0.35f, 0.0f, fPct));
        l.add (fl (ids::tr (t, "dlyMix"), n + "Delay", 0.0f, 1.0f, 0.0f, 0.0f, fPct));
        l.add (fl (ids::tr (t, "revMix"), n + "Reverb", 0.0f, 1.0f, 0.0f, 0.0f, fPct));
    }
    l.add (fl ("revDecay", "Reverb Decay", 0.2f, 20.0f, 2.5f, 2.5f, [] (float v) { return juce::String (v, v < 10.0f ? 1 : 0) + " s"; }));
    l.add (fl ("revTone", "Reverb Tone", 0.0f, 1.0f, 0.5f, 0.0f, fPct));
    // 0.17：會動的球、Solo、序列的乾濕（一樣放最後）
    for (int t = 0; t < kTracks; ++t)
    {
        const auto n = juce::String (t + 1) + " ";
        l.add (bo (ids::tr (t, "solo"), n + "Solo", false));
        l.add (fl (ids::tr (t, "spin"), n + "Phase Spin", -2.0f, 0.75f, 0.0f, 0.0f,
                   [] (float v) { const int pc = juce::roundToInt (v * 100.0f); return pc == 0 ? juce::String ("Still") : (pc > 0 ? "+" : "") + juce::String (pc) + " %"; }));
    }
    l.add (fl ("dealRoam", "Phase Roam", 0.0f, 1.0f, 0.0f, 0.0f, fPct));
    l.add (ch ("dealLines", "Phase Lines", { "None", "Repel", "Attract", "Chase", "Pairs", "Hunt", "Own" }, 0));
    l.add (fl ("dealPull", "Phase Interplay", 0.0f, 1.0f, 0.5f, 0.0f, fPct));
    l.add (fl ("dealKick", "Phase Kick", 0.0f, 1.0f, 0.0f, 0.0f, fPct));
    l.add (ch ("dealReturn", "Phase Return", ids::backNames(), 4));
    l.add (bo ("dealHome", "Phase Home (trigger)", false));
    for (int a = 0; a < kTracks; ++a)
        for (int b = 0; b < kTracks; ++b)
            if (a != b) l.add (ch (ids::line (a, b), "Line " + juce::String (a + 1) + " to " + juce::String (b + 1), { "Push", "None", "Pull" }, 1));
    l.add (fl ("seqWet", "Seq Mix", 0.0f, 1.0f, 1.0f, 0.0f, fPct));
    return l;
}

NongProcessor::NongProcessor()
    : AudioProcessor (BusesProperties().withInput ("Audio In", juce::AudioChannelSet::stereo(), true)
                                        .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "nong", createLayout())
{
    formats.registerBasicFormats();
    for (auto& v : sendLevel) v = -1.0f;
    for (auto& v : savedGen) v = -1;

    auto raw = [this] (const juce::String& id) { return apvts.getRawParameterValue (id); };
    for (int t = 0; t < kTracks; ++t)
    {
        tp[t] = { raw (ids::tr (t, "start")), raw (ids::tr (t, "length")), raw (ids::tr (t, "speed")), raw (ids::tr (t, "pitch")),
                  raw (ids::tr (t, "gain")), raw (ids::tr (t, "pan")), raw (ids::tr (t, "phase")), raw (ids::tr (t, "count")),
                  raw (ids::tr (t, "mute")),
                  raw (ids::tr (t, "filtType")), raw (ids::tr (t, "filtFreq")), raw (ids::tr (t, "filtQ")), raw (ids::tr (t, "filtGain")),
                  raw (ids::tr (t, "live")),
                  raw (ids::tr (t, "fxType")), raw (ids::tr (t, "fxAmt")), raw (ids::tr (t, "fxMix")), raw (ids::tr (t, "retrig")), raw (ids::tr (t, "retrigMs")),
                  raw (ids::tr (t, "lvl")), raw (ids::tr (t, "lvlAmt")), raw (ids::tr (t, "dlyTime")), raw (ids::tr (t, "dlyMs")),
                  raw (ids::tr (t, "dlyFb")), raw (ids::tr (t, "dlyMix")), raw (ids::tr (t, "revMix")), raw (ids::tr (t, "solo")), raw (ids::tr (t, "spin")) };
        for (int b = 0; b < kTracks; ++b) lineP[t][b] = t != b ? raw (ids::line (t, b)) : nullptr;
        next[t] = nullptr;
        inUse[t] = nullptr;
        fading[t] = nullptr;
        loading[t] = 0;
    }
    for (int n = 0; n < kLfos; ++n)
    {
        lp[n] = { raw (ids::lfo (n, "sync")), raw (ids::lfo (n, "rate")), raw (ids::lfo (n, "hz")), raw (ids::lfo (n, "wave")),
                  raw (ids::lfo (n, "phase")), raw (ids::lfo (n, "depth")), raw (ids::lfo (n, "spread")), raw (ids::lfo (n, "smooth")),
                  raw (ids::lfo (n, "jitter")), raw (ids::lfo (n, "steps")), raw (ids::lfo (n, "hold")), {} };
        for (int k = 0; k < kSlots; ++k) lp[n].amt[k] = raw (ids::amt (n, k));
    }
    dealSync = raw ("dealSync"); dealRate = raw ("dealRate"); dealHz = raw ("dealHz"); dealWave = raw ("dealWave");
    hardness = raw ("hardness"); spread = raw ("spread"); spreadMode = raw ("spreadMode"); dealDepth = raw ("dealDepth");
    grainOn = raw ("grainOn"); grainSync = raw ("grainSync"); grainRate = raw ("grainRate"); grainHz = raw ("grainHz");
    grainRevP = raw ("grainRev"); grainShapeP = raw ("grainShape"); grainPitchRndP = raw ("grainPitchRnd"); grainScaleP = raw ("grainScale");
    { static const char* ids2[11] = { "grainAtk", "grainRel", "grainJitter", "grainDens", "grainSizeRnd", "grainLevelRnd", "grainFiltType", "grainFiltHz", "grainFiltQ", "grainFiltRnd", "grainFiltEnv" };
      for (int k = 0; k < 11; ++k) grainX[k] = raw (ids2[k]); }
    grainSize = raw ("grainSize"); chaos = raw ("chaos"); spray = raw ("spray"); scatter = raw ("scatter");
    seed = raw ("seed"); master = raw ("master"); play = raw ("play");
    recOn = raw ("recOn"); recBars = raw ("recBars"); recQuant = raw ("recQuant");
    seqPatP = raw ("seqPat"); seqRndP = raw ("seqRnd"); seedNextP = raw ("seedNext"); rndGoP = raw ("rndGo"); rndAmtP = raw ("rndAmt");
    dealHoldP = raw ("dealHold"); dealOffsetP = raw ("dealOffset"); freezeP = raw ("freeze");
    { int k = 0; for (const char* r : { "dealListen", "dealCross", "dealDrift", "dealSmear", "dealSpace" }) dealX[k++] = raw (r); }
    for (int n = 0; n < kMacros; ++n)
    {
        macVal[n] = raw (ids::mac (n));
        for (int k = 0; k < kSlots; ++k) macAmt[n][k] = raw (ids::amt (kLfos + n, k));
    }
    for (int t = 0; t < kTracks; ++t) { fileStart[t] = fileLen[t] = -1.0f; morphWin[t] = -1; for (auto& m : winMem[t]) { m[0] = -1.0f; m[1] = 0.0f; } }
    for (int t = 0; t < kTracks; ++t) { cuePos[t] = -1.0f; cueAt[t] = 0.0; cueReq[t] = 0; cueSerial[t] = 0; skipFades[t] = true; }
    morphP = raw ("morph"); sceneP = raw ("scene"); sceneBP = raw ("sceneB");
    envGainP = raw ("envGain"); envAtkP = raw ("envAtk"); envRelP = raw ("envRel");
    for (int k = 0; k < kSlots; ++k) envAmt[k] = raw (ids::amt (kEnvSrc, k));
    for (auto& row : morphDelta) for (auto& d : row) d = 0.0f;
    // 場景記哪些參數：全部，除了播放、錄音帶、哪條軌道吃 Audio In、Macro 現在的值、總音量（台上收小了，換場景不能彈回去）、場景和 Morph 自己
    for (auto* prm : getParameters())
        if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (prm))
        {
            const auto id = r->getParameterID();
            const bool skip = id == "play" || id == "dealHome" || id.endsWith ("_solo") || id == "freeze" || id == "master" || id == "seqPat" || id == "seqRnd" || id == "seedNext" || id == "rndGo" || id == "rndAmt" || id.startsWith ("rec") || id.endsWith ("_live") || id == "scene" || id == "sceneB" || id == "morph"
                              || (id.startsWith ("mac") && id.length() == 4);   // 音量跟隨的三顆旋鈕和四個量會記
            if (! skip) sceneParams.add (r);
        }
    // Preset 記哪些：場景記的那些，扣掉跟素材綁在一起的（窗、Mute）和 Master，加上 Macro 現在的值
    for (auto* r : sceneParams)
    {
        const auto id = r->getParameterID();
        if (id.endsWith ("_start") || id.endsWith ("_length") || id.endsWith ("_mute") || id.contains ("_lvl") || id == "master") continue;   // 壓平是對著素材調的，換 preset 不動它
        presetParams.add (r);
    }
    undoParams = sceneParams;
    for (int n = 0; n < 4; ++n) if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (apvts.getParameter (ids::mac (n)))) { presetParams.add (r); undoParams.add (r); }
    for (const char* id : { "scene", "sceneB", "morph" }) if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (apvts.getParameter (id))) undoParams.add (r);
    revDecayP = raw ("revDecay"); revToneP = raw ("revTone");
    { int k = 0; for (const char* r : { "dealRoam", "dealLines", "dealPull", "dealKick", "dealReturn", "dealHome", "seqWet" }) ballP[k++] = raw (r); }
    seqSwingP = raw ("seqSwing");
    { int k = 0; for (const char* r : { "RP", "LP", "HP", "BT", "SR" }) rowLenP[k++] = raw ("seqLen" + juce::String (r)); }
    seqOn = raw ("seqOn"); seqRate = raw ("seqRate"); seqLen = raw ("seqLen"); seqDepth = raw ("seqDepth");
    seqLP = raw ("seqLP"); seqHP = raw ("seqHP"); seqBits = raw ("seqBits"); seqSR = raw ("seqSR");
    applySeqPreset (0, false);   // 預設：每拍一下
    customs.clear();

    // 獨立版可以從指令列帶音檔進來（測試用）：Nong --f1=城市.wav --f2=鳥.wav --master=-60
    apvts.addParameterListener ("play", this);
    if (wrapperType == wrapperType_Standalone)
        for (const auto& a : juce::JUCEApplicationBase::getCommandLineParameterArray())
        {
            if (a.startsWith ("--f") && a.length() > 5 && a[4] == '=' && a[3] >= '1' && a[3] <= '4')
                loadFile (a[3] - '1', juce::File (a.substring (5)));
            else if (a.startsWith ("--pat="))   // 序列的格子，例如 --pat=1010001011010010
                { for (int i = 0; i < kSteps; ++i) steps[i].on = i + 6 < a.length() && a[i + 6] == '1'; seqPreset = -1; }
            else if (a.startsWith ("--mods="))   // LFO 的去處，跟存檔同一種寫法：target,track;…（一顆 LFO 四格，共 16 格）
                modsFromString (a.substring (7));
            else if (a.startsWith ("--preset="))
                applySeqPreset (a.substring (9).getIntValue(), true);
            else if (a.startsWith ("--") && a.contains ("="))
                if (auto* prm = apvts.getParameter (a.substring (2).upToFirstOccurrenceOf ("=", false, false)))
                    prm->setValueNotifyingHost (prm->convertTo0to1 (a.fromFirstOccurrenceOf ("=", false, false).getFloatValue()));
        }

    lastHash = customHash();
    startTimer (50);
}

void NongProcessor::setRunning (bool on)
{
    running = on;
    if (auto* prm = apvts.getParameter ("play"); (prm->getValue() > 0.5f) != on)
    {
        prm->beginChangeGesture();
        prm->setValueNotifyingHost (on ? 1.0f : 0.0f);
        prm->endChangeGesture();
    }
}

NongProcessor::~NongProcessor()
{
    apvts.removeParameterListener ("play", this);
    stopTimer();
    pool.removeAllJobs (true, 10000);
}

void NongProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    sr = sampleRate;
    inCopy.setSize (2, juce::jmax (4096, samplesPerBlock));
    sendBuf.setSize (2 * kTracks, juce::jmax (4096, samplesPerBlock));
    rx.prepare (sampleRate);
    engine.prepare (sampleRate);
    for (int t = 0; t < kTracks; ++t) current[t] = nullptr;   // 讓下一個 block 重新把音檔交給引擎
    for (int t = 0; t < kTracks; ++t) engine.setSource (t, {});
    if (recOn->load() < 0.5f && engine.tapeEmpty()) applyTape();   // 取樣率變了帶子會被清掉：把存著的那份放回去
}

bool NongProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto in = layouts.getMainInputChannelSet();
    return layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo()
        && (in.isDisabled() || in == juce::AudioChannelSet::mono() || in == juce::AudioChannelSet::stereo());
}

void NongProcessor::readLines (float (&w)[kTracks][kTracks]) const
{
    const int kind = (int) std::lround (ballP[1]->load());
    linePattern (kind, w);
    if (kind == LinesOwn)
        for (int a = 0; a < kTracks; ++a)
            for (int b = 0; b < kTracks; ++b) if (a != b) w[a][b] = lineP[a][b]->load() - 1.0f;
}

void NongProcessor::cycleLine (int a, int b)
{
    if (a == b) return;
    float w[kTracks][kTracks];
    readLines (w);
    Action act (*this, "Line " + juce::String (a + 1) + " > " + juce::String (b + 1));
    w[a][b] = w[a][b] == 0.0f ? 1.0f : w[a][b] > 0.0f ? -1.0f : 0.0f;
    auto set = [this] (const juce::String& id, float v) { if (auto* prm = apvts.getParameter (id)) if (const float n = prm->convertTo0to1 (v); std::abs (prm->getValue() - n) > 1.0e-6f) prm->setValueNotifyingHost (n); };
    // 從內建的圖案改起：先整張抄成自己的，再換成 Own
    for (int x = 0; x < kTracks; ++x)
        for (int y = 0; y < kTracks; ++y) if (x != y) set (ids::line (x, y), w[x][y] + 1.0f);
    set ("dealLines", (float) LinesOwn);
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
        d.count = (int) std::lround (s.count->load()); d.mute = s.mute->load() > 0.5f; d.live = s.live->load() > 0.5f;
        d.filtType = (int) std::lround (s.filtType->load()); d.filtFreq = s.filtFreq->load(); d.filtQ = s.filtQ->load();
        d.filtGain = s.filtGain->load();
        d.fxType = (int) std::lround (s.fxType->load()); d.fxAmt = s.fxAmt->load(); d.fxMix = s.fxMix->load();
        { static const float rb[] = { 0.0f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f, 16.0f, 32.0f, -1.0f }; d.retrigBeats = rb[juce::jlimit (0, 9, (int) std::lround (s.retrig->load()))]; d.retrigMs = s.retrigMs->load(); }
        d.level = s.lvl->load() > 0.5f; d.levelAmt = s.lvlAmt->load();
        { static const float db2[] = { 0.25f, 1.0f / 3.0f, 0.5f, 0.75f, 2.0f / 3.0f, 1.0f, 1.5f, 2.0f, 4.0f, 0.0f }; d.dlyBeats = db2[juce::jlimit (0, 9, (int) std::lround (s.dlyTime->load()))]; }
        d.dlyMs = s.dlyMs->load(); d.dlyFb = s.dlyFb->load(); d.dlyMix = s.dlyMix->load(); d.revMix = s.revMix->load();
        d.solo = s.solo->load() > 0.5f; d.spin = s.spin->load();
    }
    for (int n = 0; n < kLfos; ++n)
    {
        auto& d = p.lfo[n];
        const auto& s = lp[n];
        d.sync = s.sync->load() > 0.5f; d.beats = ids::cycleBeats ((int) std::lround (s.rate->load())); d.hz = s.hz->load();
        d.wave = (int) std::lround (s.wave->load()); d.phase = s.phase->load(); d.depth = s.depth->load();
        d.spread = s.spread->load(); d.smoothMs = s.smooth->load();
        d.jitter = s.jitter->load(); d.steps = (int) std::lround (s.steps->load()); d.hold = s.hold->load() > 0.5f;
        for (int k = 0; k < kSlots; ++k)
            d.slot[k] = { mods[n][k].target.load(), mods[n][k].track.load(), s.amt[k]->load() };
    }
    p.revDecay = revDecayP->load(); p.revTone = revToneP->load();
    p.dealSync = dealSync->load() > 0.5f; p.dealBeats = ids::cycleBeats ((int) std::lround (dealRate->load()));
    p.dealHz = dealHz->load(); p.dealWave = (int) std::lround (dealWave->load()); p.hardness = hardness->load();
    p.spread = spread->load(); p.spreadMode = (int) std::lround (spreadMode->load()); p.dealDepth = dealDepth->load();
    p.grainOn = grainOn->load() > 0.5f; p.grainSync = grainSync->load() > 0.5f;
    p.grainBeats = ids::grainBeats ((int) std::lround (grainRate->load())); p.grainHz = grainHz->load();
    p.grainSizeMs = grainSize->load(); p.chaos = chaos->load(); p.sprayMs = spray->load(); p.scatter = scatter->load();
    p.grainRev = grainRevP->load(); p.grainShape = grainShapeP->load(); p.grainPitchRnd = grainPitchRndP->load(); p.grainScale = (int) std::lround (grainScaleP->load());
    p.grainAtk = grainX[0]->load(); p.grainRel = grainX[1]->load(); p.grainJitter = grainX[2]->load(); p.grainDens = grainX[3]->load();
    p.grainSizeRnd = grainX[4]->load(); p.grainLevelRnd = grainX[5]->load(); p.grainFiltType = (int) std::lround (grainX[6]->load());
    p.grainFiltHz = grainX[7]->load(); p.grainFiltQ = grainX[8]->load(); p.grainFiltRnd = grainX[9]->load(); p.grainFiltEnv = grainX[10]->load();
    p.seed = (uint32_t) std::lround (seed->load()); p.master = db (master->load(), -60.0f);
    // Macro 和場景漸變：算成「每個去處推多少」交給引擎
    for (auto& row : p.ext) for (auto& v : row) v = 0.0f;
    for (int n = 0; n < kMacros; ++n)
    {
        const float mv = macVal[n]->load();
        if (mv == 0.0f) continue;
        for (int k = 0; k < kSlots; ++k)
        {
            const int tg = mods[kLfos + n][k].target.load(), trk = mods[kLfos + n][k].track.load();
            const float a = macAmt[n][k]->load() * mv;
            if (tg <= MNone || tg >= kNumTargets || a == 0.0f) continue;
            if (! perTrackTarget (tg)) p.ext[tg][0] += a;
            else for (int t = 0; t < kTracks; ++t) if (trk < 0 || trk == t) p.ext[tg][t] += a;
        }
    }
    if (const float ev = envValue.load(); ev > 0.0f)
        for (int k = 0; k < kSlots; ++k)
        {
            const int tg = mods[kEnvSrc][k].target.load(), trk = mods[kEnvSrc][k].track.load();
            const float a = envAmt[k]->load() * ev;
            if (tg <= MNone || tg >= kNumTargets || a == 0.0f) continue;
            if (! perTrackTarget (tg)) p.ext[tg][0] += a;
            else for (int t = 0; t < kTracks; ++t) if (trk < 0 || trk == t) p.ext[tg][t] += a;
        }
    if (const float mo = morphP->load(); mo > 0.0f)
        for (int g = MNone + 1; g < kNumTargets; ++g)
            for (int t = 0; t < kTracks; ++t)
                if ((g != MStart && g != MLength) || (! windowPinned (t) && morphWin[t].load() == (isLive (t) ? 1 : 0)))
                    p.ext[g][t] += mo * morphDelta[g][t].load();
    p.recQuant = recQuant->load() > 0.5f;
    p.recOn = recWant.read (recOn->load()) > 0.5f;
    p.dealHold = dealHoldP->load() > 0.5f;
    p.dealOffset = dealOffsetP->load();
    p.dealRoam = ballP[0]->load(); p.dealPull = ballP[2]->load(); p.dealKick = ballP[3]->load();
    p.dealBack = ids::backBeats ((int) std::lround (ballP[4]->load()));
    readLines (p.dealLine);
    p.homeSerial = homeSerial.load(); p.ballHeld = ballHeld.load();
    p.seqWet = ballP[6]->load();
    p.dealListen = dealX[0]->load(); p.dealCross = dealX[1]->load(); p.dealDrift = dealX[2]->load(); p.dealSmear = dealX[3]->load(); p.dealSpace = dealX[4]->load();
    // Freeze（按鈕或 MIDI）：帶子鎖住、四顆 LFO 停住、換手的針停住。放開全部回來。
    if (midiLock) p.recOn = false;
    if (freezeP->load() > 0.5f || midiFreeze)
    {
        p.recOn = false;
        p.dealHold = true;
        for (auto& l : p.lfo) l.hold = true;
    }
    p.numEv = evCount;
    for (int k = 0; k < evCount; ++k) p.ev[k] = { evOffset[k], evKind[k], evVal[k] }; p.recBars = ids::recBars ((int) std::lround (recBars->load()));

    p.seqOn = seqOn->load() > 0.5f; p.seqBeats = ids::seqBeats ((int) std::lround (seqRate->load()));
    p.seqLen = (int) std::lround (seqLen->load()); p.seqDepth = seqDepth->load();
    p.seqSwing = seqSwingP->load();
    for (int k = 0; k < 5; ++k) p.rowLen[k] = (int) std::lround (rowLenP[k]->load());
    for (int i = 0; i < kSteps; ++i)
    {
        const auto& s = steps[i];
        p.step[i] = { s.on.load(), s.a.load(), s.d.load(), s.s.load(), s.r.load(), s.gate.load(),
                      s.rp.load(), s.fx[0].load(), s.fx[1].load(), s.fx[2].load(), s.fx[3].load(), s.prob.load() };
    }
    p.seqLP = seqLP->load(); p.seqHP = seqHP->load(); p.seqBits = seqBits->load(); p.seqSR = seqSR->load();
}

// Audio In 的兩種狀態。沒鎖 = 一直在改「現在」；鎖住 = 只剩帶子上那一段。
// 按 IN：窗跳到帶子最右邊（現在），原本在音檔上的窗先記著。放開鎖：窗的右緣回到鎖之前的地方（通常就是現在），鎖住時怎麼搬都沒關係。
void NongProcessor::followLock (Params& p)
{
    const bool act = ! restoring.load();
    for (int t = 0; t < kTracks; ++t)
    {
        auto& d = p.track[t];
        const float knob = d.start, lenKnob = d.length, len = lenWant[t].read (lenKnob);
        if (act && d.live && ! liveWas[t]) { fileStart[t] = knob; fileLen[t] = -1.0f; lockEdge[t] = 1.0f; startWant[t].set (1.0f - len, knob); }
        else if (act && ! d.live && liveWas[t] && fileStart[t].load() >= 0.0f)
        {
            startWant[t].set (fileStart[t].exchange (-1.0f), knob);
            if (const float fl = fileLen[t].exchange (-1.0f); fl > 0.0f) lenWant[t].set (fl, lenKnob);
        }
        else if (act && d.live && recWas && ! p.recOn) lockEdge[t] = juce::jmin (1.0f, startWant[t].read (knob) + len);
        else if (act && d.live && ! recWas && p.recOn) startWant[t].set (juce::jlimit (0.0f, 1.0f - len, lockEdge[t] - len), knob);
        liveWas[t] = d.live;
        d.start = startWant[t].read (knob);
        d.length = lenWant[t].read (lenKnob);
    }
    recWas = p.recOn;
}

void NongProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    // MIDI 音符：C1–D#2（36–51）= 用手打序列的第 1–16 格（按住開門，放開收）
    //           C3–D#3（60–63）= 按住重複（把一格切成 2、3、4、8 段）
    //           C4（72）= 按住鎖帶子　C#4（73）= 按一下鎖、再按一下放開　D4（74）= 按住 Freeze
    //           C5–G5（84–91，半音）= 場景 1–8。同一個場景可以一直按，每按一次就回到那一格
    evCount = 0;
    for (const auto meta : midi)
    {
        const auto m = meta.getMessage();
        const bool on = m.isNoteOn(), off = m.isNoteOff();
        if (! on && ! off) { if (m.isAllNotesOff() || m.isAllSoundOff()) { midiLock = false; midiFreeze = false; } continue; }
        const int note = m.getNoteNumber();
        auto add = [&] (int kind, int val) { if (evCount < Params::kMaxEv) { evOffset[evCount] = meta.samplePosition; evKind[evCount] = kind; evVal[evCount] = val; ++evCount; } };
        if (note >= 36 && note < 36 + kSteps) add (on ? 0 : 1, note - 36);
        else if (note >= 60 && note <= 63) add (on ? 2 : 3, note - 59);
        else if (note == 72) midiLock = on;
        else if (note == 73) { if (on) { const float k = recOn->load(); recWant.set (recWant.read (k) > 0.5f ? 0.0f : 1.0f, k); } }
        else if (note == 74) midiFreeze = on;
        else if (note == 76 && on) cueAll();   // E4：四條一起從 cue 點開始
        else if (note >= 84 && note < 84 + kScenes && on) sceneReq = note - 83;
    }
    midi.clear();
    const int n = buffer.getNumSamples();

    // 輸入和輸出用的是同一塊記憶體，所以先把送進來的聲音抄走，再清空來寫輸出。
    // 只有在某條軌道切到 Audio In 時才收，其他時候不碰輸入。
    const float* inL = nullptr;
    const float* inR = nullptr;
    bool anyLive = false;
    for (int t = 0; t < kTracks; ++t) anyLive = anyLive || tp[t].live->load() > 0.5f;
    bool envUsed = false;   // 音量跟隨有指到東西 → 沒有軌道按 IN 也要收輸入
    for (int k = 0; k < kSlots; ++k) envUsed = envUsed || mods[kEnvSrc][k].target.load() != MNone;
    if (anyLive || envUsed) inHold = (int) (0.05 * sr); else inHold = juce::jmax (0, inHold - n);
    float envIn = -1.0f;    // 這個 block 送進來最大的一下（-1 = 沒有在收）
    if ((anyLive || envUsed || inHold > 0) && n > 0 && getBusCount (true) > 0)
    {
        auto in = getBusBuffer (buffer, true, 0);
        if (in.getNumChannels() > 0)
        {
            if (n > inCopy.getNumSamples()) inCopy.setSize (2, n, false, false, true);
            inCopy.copyFrom (0, 0, in, 0, 0, n);
            inCopy.copyFrom (1, 0, in, in.getNumChannels() > 1 ? 1 : 0, 0, n);
            inL = inCopy.getReadPointer (0);
            inR = inCopy.getReadPointer (1);
            envIn = inCopy.getMagnitude (0, n);
            inLevel = juce::jmax (inLevel.load() * 0.9f, envIn);
        }
    }

    // Nong Send：每一軌自己的聲音，不經過 Live 的線路
    Engine::SendIn sends;
    if (n > 0)
    {
        juce::int64 songPos = -1;
        if (auto* ph = getPlayHead()) if (const auto pos = ph->getPosition()) if (pos->getIsPlaying()) songPos = pos->getTimeInSamples().orFallback (-1);
        rx.begin (n, songPos, isNonRealtime());
        if (n > sendBuf.getNumSamples()) sendBuf.setSize (2 * kTracks, n, false, false, true);
        for (int t = 0; t < kTracks; ++t)
        {
            if (! rx.busy (t)) { sendLevel[t] = -1.0f; continue; }
            float* l = sendBuf.getWritePointer (2 * t);
            float* r = sendBuf.getWritePointer (2 * t + 1);
            rx.read (t, l, r, n);
            sends.l[t] = l; sends.r[t] = r;
            const float pk = juce::jmax (sendBuf.getMagnitude (2 * t, 0, n), sendBuf.getMagnitude (2 * t + 1, 0, n));
            sendLevel[t] = juce::jmax (pk, sendLevel[t].load() * 0.9f, 0.0f);
            if (envUsed || anyLive) envIn = juce::jmax (envIn, pk);
        }
    }
    if (envIn >= 0.0f)
    {   // 音量跟隨：這個 block 的峰值 × 靈敏度，往上走用 Attack、往下走用 Release。全部送進來的聲音一起聽
        const float pk = juce::jmin (1.0f, envIn * std::pow (10.0f, envGainP->load() / 20.0f));
        const float tc = (pk > envZ ? envAtkP->load() : envRelP->load()) * 0.001f;
        envZ += (pk - envZ) * (1.0f - std::exp (-(float) n / ((float) sr * juce::jmax (0.0005f, tc))));
        envValue = envZ;
    }
    buffer.clear();
    if (buffer.getNumChannels() < 2 || n == 0) return;

    // 有新音檔就換上去
    for (int t = 0; t < kTracks; ++t)
    {
        auto* s = next[t].load();
        if (! engine.oldSourceBusy (t)) fading[t].store (nullptr);
        if (s != current[t] && ! engine.oldSourceBusy (t))   // 上一次還沒淡完就等下一個 block
        {
            fading[t].store (current[t]);
            current[t] = s;
            Source src;
            if (s != nullptr)
            {
                src.ch[0] = s->buf.getReadPointer (0);
                src.ch[1] = s->buf.getReadPointer (1);
                src.length = s->buf.getNumSamples();
                src.sampleRate = s->sampleRate;
                src.loopA = s->loopA; src.loopB = s->loopB;
            }
            engine.setSource (t, src);
            inUse[t].store (s);
        }
    }

    // Live 開始播 → 開始；Live 停 → 停。只看變化的那一刻，中間你可以自己按
    if (wrapperType != wrapperType_Standalone)
        if (auto* ph = getPlayHead())
            if (const auto pos = ph->getPosition())
            {
                followsHost = true;
                const bool on = pos->getIsPlaying();
                if (relink.exchange (false) || on != hostOn.load()) { hostOn = on; running = on; if (! on) { hushWhenSilent = true; if (! everRan) runGain = 0.0f; } }   // 一打開 Live 就是停的：連第一下都不要漏出來
            }

    // 暫停：先淡出，淡完之後整個停住（引擎不算、時間不往前數），繼續時從同一個地方接下去
    const bool run = running.load();
    if (! run && runGain <= 0.0f)
    {
        if (hushWhenSilent) { hushWhenSilent = false; cleanStart = true; engine.hush(); }
        wasPlaying = false;   // Live 在播的話，繼續時重新對到 Live 的位置
        for (int t = 0; t < kTracks; ++t) engine.view.level[t] = 0.0f;
        return;
    }

    if (run) { if (cleanStart) runGain = 1.0f; cleanStart = hushWhenSilent = false; }   // 從全空的開始：引擎自己會從零長出來，不用再淡入一次（第一下才不會軟掉）

    Params p;
    readParams (p);
    followLock (p);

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
    for (int t = 0; t < kTracks; ++t)
    {
        if (cueReq[t].exchange (0) != 0) { cueAt[t] = tr.seconds + (double) kFFT / sr; cueSerial[t].fetch_add (1); }   // 引擎提前一個視窗算：第一個新聲音就是 cue 點那一刻
        p.track[t].skipFades = skipFades[t].load();
        p.track[t].cuePos = cuePos[t].load(); p.track[t].cueAt = cueAt[t].load(); p.track[t].cueSerial = cueSerial[t].load();
    }
    engine.process (p, tr, outL, outR, n, inL, inR, &sends);
    everRan = true;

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

namespace
{
// 外接碟沒接上：檔不是被搬走，等它接回來就好
bool volumeThere (const juce::File& f)
{
    const auto path = f.getFullPathName();
    if (! path.startsWith ("/Volumes/")) return true;
    return juce::File ("/Volumes/" + path.fromFirstOccurrenceOf ("/Volumes/", false, false).upToFirstOccurrenceOf ("/", false, false)).isDirectory();
}

// Live 專案裡的檔：專案資料夾（Samples 的上一層）。不在專案裡 = 空的
juce::File projectOf (const juce::File& f)
{
    const auto path = f.getFullPathName();
    const int i = path.lastIndexOf ("/Samples/");
    return i > 0 ? juce::File (path.substring (0, i)) : juce::File();
}

// 在背景執行緒叫。near：其他軌道現在用的檔（還在的），同一個專案的優先
juce::File findMoved (juce::AudioFormatManager& formats, const juce::File& lost, juce::int64 length, const juce::Array<juce::File>& near)
{
    auto fits = [&] (const juce::File& f)
    {
        if (f == lost || ! f.existsAsFile() || f.getFullPathName().contains ("/.Trash")) return false;
        if (length <= 0) return true;
        std::unique_ptr<juce::AudioFormatReader> r (formats.createReaderFor (f));
        return r != nullptr && r->lengthInSamples == length;       // 同名但不是同一個檔
    };
    const auto name = lost.getFileName();
    const auto inside = lost.getFullPathName().fromLastOccurrenceOf ("/Samples/", false, false);
    for (const auto& n : near)
    {
        if (const auto root = projectOf (n); root != juce::File() && projectOf (lost) != juce::File())
            if (const auto f = root.getChildFile ("Samples").getChildFile (inside); fits (f)) return f;
        if (const auto f = n.getSiblingFile (name); fits (f)) return f;
    }
    juce::Array<juce::File> all;
    for (const auto& p : nong::findByName (name.toStdString()))
        if (const juce::File f (juce::String::fromUTF8 (p.c_str())); fits (f)) all.add (f);
    if (all.isEmpty()) return {};
    for (const auto& f : all) for (const auto& n : near) if (projectOf (f) != juce::File() && projectOf (f) == projectOf (n)) return f;
    // 好幾個同名、又不知道原本多長：大小都一樣、或檔名帶著 Live 的時間（[2026-12-23 213145]，不會撞名）才敢認
    bool same = true;
    auto best = all[0];
    for (const auto& f : all) { same = same && f.getSize() == best.getSize(); }
    for (const auto& f : all) if (f.getLastModificationTime() > best.getLastModificationTime()) best = f;
    return same || length > 0 || name.contains ("[20") ? best : juce::File();
}
}

void NongProcessor::lookFor (int track, bool reload)
{
    if (looking[track] == loadTicket[track]) return;
    looking[track] = loadTicket[track];
    if (reload) ++loading[track];
    juce::Array<juce::File> near;
    for (const auto& w : wantFile) if (w.isNotEmpty()) if (const juce::File f (w); f.existsAsFile()) near.addIfNotAlreadyThere (f);
    const int ticket = loadTicket[track];
    const juce::File lost (wantFile[track]);
    const auto length = wantLen[track];
    juce::WeakReference<NongProcessor> weak (this);
    pool.addJob ([this, weak, track, reload, near, ticket, lost, length]
    {
        const auto found = findMoved (formats, lost, length, near);
        juce::MessageManager::callAsync ([weak, track, reload, ticket, found]
        {
            auto* self = weak.get();
            if (self == nullptr) return;
            if (self->looking[track] == ticket) self->looking[track] = -1;
            if (reload) --self->loading[track];
            if (ticket != self->loadTicket[track]) return;      // 這段時間你換了別的檔
            if (found != juce::File())
            {
                self->looks[track] = 0;
                if (reload)
                {
                    self->loadFile (track, found, self->wantLen[track]);
                    const auto root = projectOf (found);
                    self->say (track, "The file had moved. Found it in " + (root != juce::File() ? root : found.getParentDirectory()).getFileName());
                }
                else
                {
                    self->wantFile[track] = found.getFullPathName();
                    if (self->owned[track] != nullptr) self->owned[track]->file = found;
                }
            }
            else if (! reload)
            {
                if (++self->looks[track] < 4) self->nextLook[track] = juce::Time::getMillisecondCounter() + (juce::uint32) (lookEvery << self->looks[track]);   // Spotlight 會慢幾秒才知道新檔
                else self->rescue (track);
            }
        });
    });
}

void NongProcessor::rescue (int track)
{
    const auto s = owned[track];
    if (s == nullptr || looking[track] == loadTicket[track]) return;
    looking[track] = loadTicket[track];
    const int ticket = loadTicket[track];
    const auto name = juce::File (wantFile[track]).getFileNameWithoutExtension();
    const auto dir = juce::File::getSpecialLocation (juce::File::userMusicDirectory).getChildFile ("Nong").getChildFile ("Samples");
    juce::WeakReference<NongProcessor> weak (this);
    pool.addJob ([weak, s, track, ticket, name, dir]
    {
        juce::File file;
        if (dir.createDirectory())
        {
            file = dir.getNonexistentChildFile (name, ".wav");
            juce::WavAudioFormat wav;
            bool ok = false;
            if (std::unique_ptr<juce::FileOutputStream> os { file.createOutputStream() })
                if (std::unique_ptr<juce::AudioFormatWriter> w { wav.createWriterFor (os.get(), s->sampleRate, 2, 32, {}, 0) })
                {
                    os.release();
                    ok = w->writeFromAudioSampleBuffer (s->buf, 0, s->buf.getNumSamples());
                }
            if (! ok) { file.deleteFile(); file = juce::File(); }
        }
        juce::MessageManager::callAsync ([weak, s, track, ticket, file]
        {
            auto* self = weak.get();
            if (self == nullptr) return;
            if (self->looking[track] == ticket) self->looking[track] = -1;
            self->nextLook[track] = juce::Time::getMillisecondCounter() + 60000;    // 寫不進去：一分鐘後再試
            if (ticket != self->loadTicket[track] || file == juce::File()) return;
            self->looks[track] = 0;
            self->wantFile[track] = file.getFullPathName();
            s->file = file;
            self->say (track, "The file was deleted. Kept a copy in Music/Nong/Samples");
            self->touched();
        });
    });
}

void NongProcessor::watchFiles (juce::uint32 now)
{
    if (now < nextWatch) return;
    nextWatch = now + (juce::uint32) juce::jmin (2000, lookEvery);
    for (int t = 0; t < kTracks; ++t)
    {
        if (wantFile[t].isEmpty() || loading[t].load() > 0 || looking[t] == loadTicket[t]) continue;
        const juce::File f (wantFile[t]);
        if (f.existsAsFile()) { looks[t] = 0; nextLook[t] = 0; if (gone[t]) loadFile (t, f, wantLen[t]); continue; }   // 外接碟接回來了
        if (owned[t] != nullptr && now >= nextLook[t] && volumeThere (f)) lookFor (t, false);
    }
}

void NongProcessor::loadFile (int track, const juce::File& file, juce::int64 length)
{
    missing[track] = {};
    gone[track] = false;
    looks[track] = 0; nextLook[track] = 0;
    wantLen[track] = length;
    wantFile[track] = file.getFullPathName();
    freshFile[track] = false;
    const int ticket = ++loadTicket[track];
    if (! file.existsAsFile())
    {
        missing[track] = file.getFullPathName();
        gone[track] = true;
        if (owned[track] != nullptr) install (track, nullptr);   // 不然會寫著找不到、卻還在放上一個檔
        if (volumeThere (file)) lookFor (track, true);
        return;
    }

    ++loading[track];
    juce::WeakReference<NongProcessor> weak (this);
    pool.addJob ([this, weak, track, file, ticket]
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

            {
                Source e;
                e.ch[0] = s->buf.getReadPointer (0); e.ch[1] = s->buf.getReadPointer (1); e.length = len; e.sampleRate = s->sampleRate;
                findLoopEnds (e);
                s->loopA = e.loopA; s->loopB = e.loopB;
            }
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

        juce::MessageManager::callAsync ([weak, track, s, file, ticket]
        {
            if (auto* self = weak.get())
            {
                --self->loading[track];
                if (ticket != self->loadTicket[track]) return;   // 讀的時候又換了別的
                if (s != nullptr)
                {
                    if (self->freshFile[track]) self->dropMarks (track);
                    self->install (track, s);
                    self->wantLen[track] = s->buf.getNumSamples();
                }
                else
                {
                    self->say (track, "Can't read " + file.getFileName());
                    if (self->owned[track] != nullptr) self->wantFile[track] = self->owned[track]->file.getFullPathName();
                    else self->missing[track] = file.getFullPathName();
                }
                self->freshFile[track] = false;
            }
        });
    });
}

bool NongProcessor::hasOwnFades (int t)
{
    const auto s = getSample (t);
    if (s == nullptr || isLive (t)) return false;
    for (int u = 0; u < kTracks; ++u)
        if (const auto o = getSample (u); o != nullptr && ! isLive (u) && o->loopB > 0.0 && o->sampleRate == s->sampleRate && o->buf.getNumSamples() == s->buf.getNumSamples()) return true;
    return false;
}

void NongProcessor::setSkipFades (int t, bool on)
{
    const auto s = getSample (t);
    for (int u = 0; u < kTracks; ++u)
        if (const auto o = getSample (u); u == t || (s != nullptr && o != nullptr && o->sampleRate == s->sampleRate && o->buf.getNumSamples() == s->buf.getNumSamples())) skipFades[u] = on;
    touched();
}

void NongProcessor::dropMarks (int t)
{
    cuePos[t] = -1.0f; cueAt[t] = 0.0; cueSerial[t].fetch_add (1);
    for (int k = 0; k < 4; ++k) { winMem[t][k][0] = -1.0f; winMem[t][k][1] = 0.0f; }
}

bool NongProcessor::openFile (int t, const juce::File& file)
{
    if (t < 0 || t >= kTracks) return false;
    std::unique_ptr<juce::AudioFormatReader> reader (file.existsAsFile() ? formats.createReaderFor (file) : nullptr);
    if (reader == nullptr || reader->lengthInSamples <= 8)
    {
        say (t, file.isDirectory() ? file.getFileName() + " is a folder. Drop the audio files themselves" : "Not an audio file I can read: " + file.getFileName());
        return false;
    }
    // 同一個檔、或是把找不到的檔重新指一次（同名）：cue 和 A–D 留著
    const juce::File old (wantFile[t].isNotEmpty() ? juce::File (wantFile[t]) : juce::File());
    const bool same = file == old || (missing[t].isNotEmpty() && file.getFileName() == old.getFileName());
    Action act (*this, "Load " + file.getFileName());
    loadFile (t, file);
    freshFile[t] = ! same;
    if (isLive (t)) say (t, file.getFileNameWithoutExtension() + " is loaded. Turn IN off to hear it");
    touched();
    return true;
}

void NongProcessor::emptyTrack (int t)
{
    Action act (*this, "Clear track " + juce::String (t + 1));
    clearTrack (t);
    dropMarks (t);
    touched();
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
    gone[track] = false;
    wantLen[track] = 0;
    wantFile[track] = {};
    freshFile[track] = false;
    ++loadTicket[track];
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
            used = used || inUse[t].load() == g || next[t].load() == g || fading[t].load() == g;
        if (! used) garbage.remove (i);
    }

    watchFiles (now);
    if (const int r = sceneReq.exchange (0); r > 0) selectScene (r - 1);   // MIDI 音符叫場景

    // 場景那顆參數被 Live 或控制器動了 → 回到那一格
    if (const int sc = (int) std::lround (sceneP->load()); sc != lastScene)
    {
        lastScene = sc;
        if (sceneUsed (sc - 1)) recallScene (sc - 1);
        updateMorph();
    }
    if (const int sb = (int) std::lround (sceneBP->load()); sb != lastSceneB) { lastSceneB = sb; updateMorph(); }

    syncPattern();
    // 三顆「按一下做一次」的參數：從 0 變 1 的那一刻做事，然後自己彈回 0
    auto trigger = [this] (std::atomic<float>* raw, bool& last, const char* id)
    {
        const bool now = raw->load() > 0.5f, fire = now && ! last;
        last = now;
        if (now) { if (auto* prm = apvts.getParameter (id)) prm->setValueNotifyingHost (0.0f); last = false; }
        return fire;
    };
    if (trigger (seqRndP, lastSeqRnd, "seqRnd")) randomizeSeq();
    if (trigger (seedNextP, lastSeedNext, "seedNext"))
        if (auto* prm = apvts.getParameter ("seed")) { const int sd = (int) std::lround (seed->load()); prm->setValueNotifyingHost (prm->convertTo0to1 ((float) (sd >= 999 ? 1 : sd + 1))); }
    if (trigger (rndGoP, lastRndGo, "rndGo")) randomizeAll();
    if (trigger (ballP[5], lastHome, "dealHome")) ++homeSerial;

    // 音訊那邊已經照新的值在響了，旋鈕跟上
    auto settle = [this] (Pending& w, const juce::String& id)
    {
        float v = w.want.load();
        if (v < 0.0f) return;
        if (auto* prm = apvts.getParameter (id)) prm->setValueNotifyingHost (prm->convertTo0to1 (v));
        w.want.compare_exchange_strong (v, -1.0f);
    };
    for (int t = 0; t < kTracks; ++t) { settle (startWant[t], ids::tr (t, "start")); settle (lenWant[t], ids::tr (t, "length")); }
    settle (recWant, "recOn");

    // 放開鎖之後，手上那份帶子的備份就不用留了
    if (engine.view.liveRec.load())
        for (int k = 0; k < kTapes; ++k) if (tapeBuf[k].getNumSamples() > 0) { tapeBuf[k].setSize (0, 0); tapePath[k] = {}; savedGen[k] = -1; }

    // 格子、包絡、LFO 的去處有沒有被改過（每秒看一次）
    if (const auto h = customHash(); h != lastHash) { lastHash = h; touched(); }
}

// 序列的 pattern 是一顆參數（控制器、automation 都碰得到）：0 = 自己畫的，1.. = 現成的
void NongProcessor::syncPattern()
{
    if (const int want = (int) std::lround (seqPatP->load()); want != lastPat)
    {
        lastPat = want;
        if (want > 0) applySeqPreset (want - 1, true);
        else if (seqPreset >= 0) { if (hasCustomSeq()) restoreCustomSeq(); else seqPreset = -1; }
    }
    else if (seqPreset + 1 != want)   // 在介面上換了、或動手改了格子 → 參數跟上
    {
        lastPat = seqPreset + 1;
        if (auto* prm = apvts.getParameter ("seqPat")) prm->setValueNotifyingHost (prm->convertTo0to1 ((float) lastPat));
    }
}

juce::uint32 NongProcessor::customHash() const
{
    juce::uint32 h = 2166136261u;
    auto add = [&h] (float v) { juce::uint32 b; std::memcpy (&b, &v, 4); h = (h ^ b) * 16777619u; };
    for (const auto& s : steps)
    {
        add (s.on.load() ? 1.0f : 0.0f); add (s.a.load()); add (s.d.load()); add (s.s.load()); add (s.r.load()); add (s.gate.load());
        add ((float) s.rp.load()); for (const auto& f : s.fx) add (f.load() ? 1.0f : 0.0f); add (s.prob.load());
    }
    for (const auto& row : mods) for (const auto& m : row) { add ((float) m.target.load()); add ((float) m.track.load()); }
    for (const auto& sc : scenes) { add (sc.used ? 1.0f : 0.0f); for (auto v : sc.v) add (v); }
    return h;
}

// ---------- 場景 ----------

void NongProcessor::storeScene (int n)
{
    if (n < 0 || n >= kScenes) return;
    Action act (*this, "Save scene " + juce::String (n + 1));
    auto& sc = scenes[n];
    sc.v.resize ((size_t) sceneParams.size());
    for (int i = 0; i < sceneParams.size(); ++i) sc.v[(size_t) i] = sceneParams[i]->getValue();
    sc.used = true;
    sc.in = liveMask();
    updateMorph();
}

void NongProcessor::recallWindow (int t, float start, float length, bool fromLive)
{
    auto* ps = apvts.getParameter (ids::tr (t, "start"));
    auto* pl = apvts.getParameter (ids::tr (t, "length"));
    if (fromLive == isLive (t) && ! windowPinned (t))
    {
        if (std::abs (pl->getValue() - length) > 1.0e-6f) pl->setValueNotifyingHost (length);
        if (std::abs (ps->getValue() - start) > 1.0e-6f) ps->setValueNotifyingHost (start);
    }
    else if (! fromLive && isLive (t)) { fileLen[t] = pl->convertFrom0to1 (length); fileStart[t] = ps->convertFrom0to1 (start); }   // 音檔的窗：現在在用 IN，先記著，關掉 IN 就到那裡
}

void NongProcessor::clearScene (int n)
{
    if (n < 0 || n >= kScenes) return;
    Action act (*this, "Clear scene " + juce::String (n + 1));
    scenes[n].used = false;
    scenes[n].v.clear();
    updateMorph();
}

void NongProcessor::recallScene (int n)
{
    if (! sceneUsed (n)) return;
    const auto& sc = scenes[n];
    float win[kTracks][2] = {};
    for (int i = 0; i < sceneParams.size() && i < (int) sc.v.size(); ++i)
    {
        const auto id = sceneParams[i]->getParameterID();
        if (id.endsWith ("_start")) win[id[1] - '1'][0] = sc.v[(size_t) i];
        else if (id.endsWith ("_length")) win[id[1] - '1'][1] = sc.v[(size_t) i];
        else if (std::abs (sceneParams[i]->getValue() - sc.v[(size_t) i]) > 1.0e-6f) sceneParams[i]->setValueNotifyingHost (sc.v[(size_t) i]);
    }
    for (int t = 0; t < kTracks; ++t) recallWindow (t, win[t][0], win[t][1], (sc.in >> t & 1) != 0);
    // 旋鈕已經在這一格上了，Morph 要歸零，不然會推過頭
    if (auto* m = apvts.getParameter ("morph"); m->getValue() != 0.0f) m->setValueNotifyingHost (0.0f);
}

void NongProcessor::selectScene (int n)
{
    if (! sceneUsed (n)) return;
    Action act (*this, "Scene " + juce::String (n + 1));
    lastScene = n + 1;
    if (auto* p = apvts.getParameter ("scene")) p->setValueNotifyingHost (p->convertTo0to1 ((float) (n + 1)));
    recallScene (n);
    updateMorph();
}

void NongProcessor::setMorphTarget (int n)
{
    lastSceneB = sceneUsed (n) ? n + 1 : 0;
    if (auto* p = apvts.getParameter ("sceneB")) p->setValueNotifyingHost (p->convertTo0to1 ((float) lastSceneB));
    updateMorph();
}

// Morph 轉到底時每個去處要推多少：從「現在這格」到「目標那格」的差，換成跟 LFO 一樣的單位。
// 只管 LFO 推得動的那些旋鈕（連續的）；選單和開關不會滑，要點那一格才會換。
void NongProcessor::updateMorph()
{
    const int a = currentScene(), b = morphTarget();
    const bool ok = sceneUsed (a) && sceneUsed (b) && a != b;
    for (int t = 0; t < kTracks; ++t) morphWin[t] = ! ok || (scenes[a].in >> t & 1) != (scenes[b].in >> t & 1) ? -1 : scenes[a].in >> t & 1;
    for (int g = MNone + 1; g < kNumTargets; ++g)
        for (int t = 0; t < kTracks; ++t)
        {
            float d = 0.0f;
            if (ok && (perTrackTarget (g) || t == 0))
            {
                const auto& spec = modSpec (g);
                const auto id = perTrackTarget (g) ? ids::tr (t, spec.id) : juce::String (spec.id);
                if (auto* prm = apvts.getParameter (id))
                    if (const int i = sceneParams.indexOf (prm); i >= 0 && i < (int) scenes[a].v.size() && i < (int) scenes[b].v.size())
                    {
                        const float va = prm->convertFrom0to1 (scenes[a].v[(size_t) i]), vb = prm->convertFrom0to1 (scenes[b].v[(size_t) i]);
                        if (g == MPhase || g == MDealOffset) { float w = vb - va; w -= std::round (w); d = w / spec.span; }   // 相位走近的那一邊
                        else if (spec.log) d = std::log2 (juce::jmax (1.0e-6f, vb) / juce::jmax (1.0e-6f, va)) / spec.span;
                        else d = (vb - va) / spec.span;
                    }
            }
            morphDelta[g][t] = d;
        }
}

// ---------- 存檔 ----------

// 存檔裡的名字：tape = Nong 自己的輸入（0.15 以前只有這一卷）、tape1–tape4 = 各軌的 Nong Send
static juce::Identifier tapeId (int k) { return k == 0 ? juce::Identifier ("tape") : juce::Identifier ("tape" + juce::String (k)); }

// 把鎖住的帶子寫成 wav（~/Music/Nong/Tapes/）。只寫有軌道在聽的那幾卷。
bool NongProcessor::saveTape()
{
    if (engine.view.liveRec.load() || engine.tapeEmpty()) return false;
    bool any = false, used[kTapes] = {};
    for (int t = 0; t < kTracks; ++t) if (isLive (t)) used[engine.hasTape (t + 1) ? t + 1 : 0] = true;
    for (int k = 0; k < kTapes; ++k)
        if (used[k]) any = saveTape (k) || any;
        else if (savedGen[k] != engine.view.tapeGen.load()) tapePath[k] = {};   // 以前鎖的，跟現在這一次無關
    return any;
}

// 同一卷已經寫過就不重寫
bool NongProcessor::saveTape (int k)
{
    const int gen = engine.view.tapeGen.load();
    if (gen == savedGen[k] && juce::File (tapePath[k]).existsAsFile()) return true;

    std::vector<float> l, r;
    Engine::TapeAnchor a;
    const int n = engine.copyTape (l, r, a, k);
    if (n < 64 || engine.view.liveRec.load() || gen != engine.view.tapeGen.load()) return false;   // 抄的途中被放開了

    const auto dir = juce::File::getSpecialLocation (juce::File::userMusicDirectory).getChildFile ("Nong").getChildFile ("Tapes");
    if (! dir.createDirectory()) return false;
    const auto file = dir.getNonexistentChildFile ("tape " + juce::Time::getCurrentTime().formatted ("%Y-%m-%d %H%M%S") + (k > 0 ? " track " + juce::String (k) : juce::String()), ".wav", false);
    std::unique_ptr<juce::FileOutputStream> os (file.createOutputStream());
    if (os == nullptr) return false;
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (os.get(), sr, 2, 24, {}, 0));
    if (w == nullptr) return false;
    os.release();
    const float* chans[2] = { l.data(), r.data() };
    if (! w->writeFromFloatArrays (chans, 2, n)) return false;
    w.reset();
    tapePath[k] = file.getFullPathName();
    savedGen[k] = gen;
    tapeAnchor = a;
    return true;
}

// 把讀回來的帶子放進引擎（取樣率不一樣就先換算）
void NongProcessor::applyTape()
{
    int n = 0;
    for (auto& b : tapeBuf) n = juce::jmax (n, b.getNumSamples());
    if (n < 64 || tapeSr < 1000.0) return;
    for (auto& b : tapeBuf) if (b.getNumSamples() > 0 && b.getNumSamples() < n) b.setSize (2, n, true, true);   // 正常都一樣長
    auto a = tapeAnchor;
    juce::AudioBuffer<float> tmp[kTapes];
    const float* ls[kTapes] = {};
    const float* rs[kTapes] = {};
    for (int k = 0; k < kTapes; ++k) if (tapeBuf[k].getNumSamples() > 0) { ls[k] = tapeBuf[k].getReadPointer (0); rs[k] = tapeBuf[k].getReadPointer (1); }
    if (std::abs (tapeSr - sr) > 1.0)
    {
        const double ratio = tapeSr / sr;
        const int m = juce::jmin (kLiveUse, (int) ((double) (n - 8) / ratio));
        if (m < 64) return;
        for (int k = 0; k < kTapes; ++k)
        {
            if (ls[k] == nullptr) continue;
            tmp[k].setSize (2, m);
            for (int c = 0; c < 2; ++c) { juce::LagrangeInterpolator li; li.process (ratio, tapeBuf[k].getReadPointer (c), tmp[k].getWritePointer (c), m); }
            ls[k] = tmp[k].getReadPointer (0); rs[k] = tmp[k].getReadPointer (1);
        }
        for (auto& v : a.rel) v /= ratio;
        a.tail = (int) ((double) a.tail / ratio);
        n = m;
    }
    const juce::ScopedLock sl (getCallbackLock());
    engine.setTapes (ls, rs, n, a);
    for (int k = 0; k < kTapes; ++k) savedGen[k] = ls[k] != nullptr ? engine.view.tapeGen.load() : -1;
}

void NongProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    for (int t = 0; t < kTracks; ++t)
    {
        state.setProperty ("file" + juce::String (t + 1), wantFile[t], nullptr);
        state.setProperty ("fileLen" + juce::String (t + 1), wantLen[t], nullptr);
    }
    state.setProperty ("ver", 3, nullptr);
    state.setProperty ("mods", modsToString(), nullptr);
    for (int n = 0; n < kScenes; ++n)   // 場景：「參數名=位置」一串
        if (scenes[n].used)
        {
            juce::StringArray a;
            for (int i = 0; i < sceneParams.size() && i < (int) scenes[n].v.size(); ++i)
                a.add (sceneParams[i]->getParameterID() + "=" + juce::String (scenes[n].v[(size_t) i], 6));
            state.setProperty ("sc" + juce::String (n + 1), a.joinIntoString (" "), nullptr);
            state.setProperty ("scIn" + juce::String (n + 1), scenes[n].in, nullptr);
        }
    // 帶子鎖著：寫成 wav，把路徑和「鎖住那一刻在歌的哪裡」記下來
    if (saveTape())
    {
        for (int k = 0; k < kTapes; ++k) if (tapePath[k].isNotEmpty()) state.setProperty (tapeId (k), tapePath[k], nullptr);
        juce::StringArray an { juce::String (tapeAnchor.sec, 6) };
        for (auto v : tapeAnchor.rel) an.add (juce::String (v, 3));
        an.add (juce::String (tapeAnchor.tail));
        state.setProperty ("tapeAt", an.joinIntoString (" "), nullptr);
    }

    state.setProperty ("seq", seqToString(), nullptr);
    state.setProperty ("seqCustom", customs[0], nullptr);   // 0.13 以前只認得這一份
    state.setProperty ("seqCustoms", customs.joinIntoString ("/"), nullptr);
    state.setProperty ("seqMine", seqMine, nullptr);
    state.setProperty ("uiScale", uiScale, nullptr);
    state.setProperty ("winLink", winLink, nullptr);
    { juce::StringArray a; for (int t = 0; t < kTracks; ++t) a.add (juce::String (cuePos[t].load(), 6) + "," + juce::String (cueAt[t].load(), 6)); state.setProperty ("cue", a.joinIntoString (";"), nullptr); }
    state.setProperty ("winSnap", winSnap, nullptr);
    { juce::String a; for (auto& f : skipFades) a << (f.load() ? "1" : "0"); state.setProperty ("skipFades", a, nullptr); }
    {
        juce::StringArray a, in;
        for (auto& t : winMem) for (int k = 0; k < kWinMem; ++k) (k < 4 ? a : in).add (juce::String (t[k][0], 6) + "," + juce::String (t[k][1], 6));
        state.setProperty ("winMem", a.joinIntoString (";"), nullptr);
        state.setProperty ("winMemIn", in.joinIntoString (";"), nullptr);
    }
    state.setProperty ("rndMask", rndMask, nullptr);
    state.setProperty ("seqAll", seqAll, nullptr);
    state.setProperty ("seqPreset", seqPreset, nullptr);
    state.setProperty ("preset", presetName, nullptr);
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

        // 0.4 之前：每條軌道自己一顆 LFO，固定推位置、長度、速度、濾波。
        // 換成四顆總 LFO 之後，第 N 軌的那顆原封不動搬到 LFO N（只推第 N 軌），聲音跟原來一樣。
        if ((int) state.getProperty ("ver", 1) < 3)
        {
            auto get = [&] (const juce::String& id, float def)
            {
                const auto c = state.getChildWithProperty ("id", id);
                return c.isValid() ? (float) c.getProperty ("value", def) : def;
            };
            auto put = [&] (const juce::String& id, float v)
            {
                auto c = state.getChildWithProperty ("id", id);
                if (! c.isValid()) { c = juce::ValueTree ("PARAM"); c.setProperty ("id", id, nullptr); state.appendChild (c, nullptr); }
                c.setProperty ("value", v, nullptr);
            };
            static const struct { const char* old; int target; float scale; } conv[kSlots] = {
                { "lfoPos", MStart, 1.0f }, { "lfoLen", MLength, 0.5f }, { "lfoSpeed", MSpeed, 0.5f }, { "lfoFilt", MFiltFreq, 0.8f } };
            for (int t = 0; t < kTracks; ++t)
            {
                put (ids::lfo (t, "sync"), 1.0f);
                put (ids::lfo (t, "rate"), get (ids::tr (t, "lfoRate"), 7.0f));
                put (ids::lfo (t, "wave"), get (ids::tr (t, "lfoWave"), 0.0f));
                put (ids::lfo (t, "phase"), get (ids::tr (t, "lfoPhase"), 0.0f));
                put (ids::lfo (t, "depth"), 1.0f); put (ids::lfo (t, "spread"), 0.0f); put (ids::lfo (t, "smooth"), 0.0f);
                for (int k = 0; k < kSlots; ++k)
                {
                    const float a = get (ids::tr (t, conv[k].old), 0.0f) * conv[k].scale;
                    put (ids::amt (t, k), a);
                    setMod (t, k, a != 0.0f ? conv[k].target : (int) MNone, t);
                }
            }
        }
        else modsFromString (state.getProperty ("mods").toString());

        seqFromString (state.getProperty ("seq").toString());
        customs = juce::StringArray::fromTokens (state.getProperty ("seqCustoms", state.getProperty ("seqCustom")).toString(), "/", "");
        customs.removeEmptyStrings();
        seqMine = state.getProperty ("seqMine", (int) state.getProperty ("seqPreset", -1) < 0);
        undoSteps.clear();   // 換了一份 set，之前的步驟對不上了
        uiScale = juce::jlimit (0.6f, 1.5f, (float) state.getProperty ("uiScale", 1.0f));
        winLink = state.getProperty ("winLink", false);
        {
            const auto a = juce::StringArray::fromTokens (state.getProperty ("cue").toString(), ";", "");
            for (int t = 0; t < kTracks; ++t)
            {
                const auto v = juce::StringArray::fromTokens (t < a.size() ? a[t] : juce::String(), ",", "");
                cuePos[t] = v.size() == 2 ? juce::jlimit (-1.0f, 1.0f, v[0].getFloatValue()) : -1.0f;
                cueAt[t] = v.size() == 2 ? v[1].getDoubleValue() : 0.0;
                cueSerial[t].fetch_add (1);
            }
        }
        winSnap = state.getProperty ("winSnap", false);
        { const auto a = state.getProperty ("skipFades", "1111").toString(); for (int t = 0; t < kTracks; ++t) skipFades[t] = a[t] != '0'; }
        {
            for (int bank = 0; bank < 2; ++bank)
            {
                const auto a = juce::StringArray::fromTokens (state.getProperty (bank == 0 ? "winMem" : "winMemIn").toString(), ";", "");
                for (int k = 0; k < kTracks * 4; ++k)
                {
                    const bool has = k < a.size() && a[k].contains (",");
                    auto& m = winMem[k / 4][bank * 4 + k % 4];
                    m[0] = has ? a[k].upToFirstOccurrenceOf (",", false, false).getFloatValue() : -1.0f;
                    m[1] = has ? a[k].fromFirstOccurrenceOf (",", false, false).getFloatValue() : 0.0f;
                }
            }
        }
        rndMask = state.getProperty ("rndMask", rndMask);
        seqAll = state.getProperty ("seqAll", true);
        seqPreset = state.getProperty ("seqPreset", -1);
        presetName = state.getProperty ("preset", "Init").toString();

        restoring = true;
        apvts.replaceState (state);
        running = play->load() > 0.5f; relink = true;
        for (int t = 0; t < kTracks; ++t) { startWant[t].want = lenWant[t].want = -1.0f; fileStart[t] = fileLen[t] = -1.0f; lockEdge[t] = 1.0f; liveWas[t] = tp[t].live->load() > 0.5f; }
        recWant.want = -1.0f;
        for (int t = 0; t < kTracks; ++t) wantFile[t] = state.getProperty ("file" + juce::String (t + 1)).toString();   // 先全部填好：有一條不見了，要看別條在哪個專案
        for (int t = 0; t < kTracks; ++t)
        {
            const auto path = state.getProperty ("file" + juce::String (t + 1)).toString();
            if (path.isNotEmpty()) loadFile (t, juce::File (path), (juce::int64) state.getProperty ("fileLen" + juce::String (t + 1), 0));
            else clearTrack (t);
        }
        for (int n = 0; n < kScenes; ++n)
        {
            auto& sc = scenes[n];
            const auto text = state.getProperty ("sc" + juce::String (n + 1)).toString();
            sc.used = text.isNotEmpty();
            sc.in = state.getProperty ("scIn" + juce::String (n + 1), 0);
            sc.v.clear();
            if (! sc.used) continue;
            juce::StringPairArray kv;
            for (const auto& tok : juce::StringArray::fromTokens (text, " ", ""))
                kv.set (tok.upToFirstOccurrenceOf ("=", false, false), tok.fromFirstOccurrenceOf ("=", false, false));
            // 這個場景存的時候還沒有的參數 → 用現在的值
            for (auto* prm : sceneParams)
                sc.v.push_back (kv.containsKey (prm->getParameterID()) ? kv[prm->getParameterID()].getFloatValue() : prm->getValue());
        }
        lastPat = (int) std::lround (seqPatP->load());
        lastScene = (int) std::lround (sceneP->load());
        lastSceneB = (int) std::lround (sceneBP->load());
        updateMorph();
        lastHash = customHash();   // 剛載入的狀態不算「改過」

        // 帶子：狀態說鎖著 → 把那卷讀回來。讀不到、或是舊版存的（沒有帶子檔）→ 改回 REC，不要停在「鎖住但是空的」。
        if (recOn->load() < 0.5f)
        {
            bool ok = false;
            for (int k = 0; k < kTapes; ++k)
            {
                tapeBuf[k].setSize (0, 0); tapePath[k] = {}; savedGen[k] = -1;
                const auto tp = state.getProperty (tapeId (k)).toString();
                if (tp.isEmpty()) continue;
                std::unique_ptr<juce::AudioFormatReader> rd { formats.createReaderFor (juce::File (tp)) };
                if (rd == nullptr) continue;
                const int n = (int) juce::jmin ((juce::int64) kLiveUse * 4, rd->lengthInSamples);
                tapeBuf[k].setSize (2, n);
                rd->read (&tapeBuf[k], 0, n, 0, true, true);
                if (rd->numChannels == 1) tapeBuf[k].copyFrom (1, 0, tapeBuf[k], 0, 0, n);
                tapeSr = rd->sampleRate;
                tapePath[k] = tp;
                ok = true;
            }
            if (ok)
            {
                const auto an = juce::StringArray::fromTokens (state.getProperty ("tapeAt").toString(), " ", "");
                tapeAnchor = {};
                tapeAnchor.sec = an[0].getDoubleValue();
                for (int t = 0; t < kTracks; ++t) tapeAnchor.rel[t] = an[t + 1].getDoubleValue();
                tapeAnchor.tail = an[kTracks + 1].getIntValue();   // 0.12 以前存的沒有尾巴 = 0
                applyTape();
                ok = ! engine.tapeEmpty();
            }
            if (! ok && engine.tapeEmpty())
                if (auto* prm = apvts.getParameter ("recOn")) prm->setValueNotifyingHost (1.0f);
        }
        recWas = recOn->load() > 0.5f;
        restoring = false;
    }
}

juce::AudioProcessorEditor* NongProcessor::createEditor() { return new NongEditor (*this); }

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new NongProcessor(); }
