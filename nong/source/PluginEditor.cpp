#include "PluginEditor.h"

using namespace nong;
using APVTS = juce::AudioProcessorValueTreeState;

namespace
{
juce::String u8 (const char* s) { return juce::String::fromUTF8 (s); }

const juce::Colour kBg { 0xff141518 }, kPanel { 0xff1d1f24 }, kWaveBg { 0xff101114 }, kLine { 0xff363940 },
    kText { 0xffd8d8d8 }, kDim { 0xff868a92 };

juce::Colour trackColour (int t)
{
    static const juce::Colour c[] = { juce::Colour (0xffe8a33d), juce::Colour (0xff4fb3a5), juce::Colour (0xffd9655b), juce::Colour (0xff8c7ae6) };
    return c[t & 3];
}

void setParam (juce::RangedAudioParameter* p, double realValue)
{
    p->setValueNotifyingHost (p->convertTo0to1 ((float) realValue));
}

double getParam (juce::RangedAudioParameter* p) { return (double) p->convertFrom0to1 (p->getValue()); }

// ---------- 外觀 ----------

struct Look : juce::LookAndFeel_V4
{
    Look()
    {
        setDefaultSansSerifTypefaceName ("PingFang TC");
        setColour (juce::ComboBox::backgroundColourId, kWaveBg);
        setColour (juce::ComboBox::outlineColourId, kLine);
        setColour (juce::ComboBox::textColourId, kText);
        setColour (juce::ComboBox::arrowColourId, kDim);
        setColour (juce::PopupMenu::backgroundColourId, kPanel);
        setColour (juce::PopupMenu::textColourId, kText);
        setColour (juce::PopupMenu::highlightedBackgroundColourId, kLine);
        setColour (juce::TextButton::buttonColourId, kWaveBg);
        setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xffd8d8d8));
        setColour (juce::TextButton::textColourOffId, kDim);
        setColour (juce::TextButton::textColourOnId, kBg);
        setColour (juce::Label::textColourId, kDim);
    }

    juce::Font getComboBoxFont (juce::ComboBox&) override { return juce::Font (juce::FontOptions (12.0f)); }
    juce::Font getPopupMenuFont() override { return juce::Font (juce::FontOptions (13.0f)); }
    juce::Font getTextButtonFont (juce::TextButton&, int) override { return juce::Font (juce::FontOptions (12.0f)); }
    juce::Font getLabelFont (juce::Label&) override { return juce::Font (juce::FontOptions (11.0f)); }

    void drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float a0, float a1, juce::Slider& s) override
    {
        const auto b = juce::Rectangle<int> (x, y, w, h).toFloat().reduced (3.0f);
        const float r = juce::jmin (b.getWidth(), b.getHeight()) * 0.5f;
        const auto c = b.getCentre();
        const float ang = a0 + pos * (a1 - a0);
        const auto col = s.findColour (juce::Slider::rotarySliderFillColourId);

        juce::Path back;
        back.addCentredArc (c.x, c.y, r, r, 0.0f, a0, a1, true);
        g.setColour (kLine);
        g.strokePath (back, juce::PathStrokeType (3.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

        const bool bipolar = s.getMinimum() < 0.0;
        const float from = bipolar ? a0 + (float) s.valueToProportionOfLength (0.0) * (a1 - a0) : a0;
        juce::Path val;
        val.addCentredArc (c.x, c.y, r, r, 0.0f, juce::jmin (from, ang), juce::jmax (from, ang), true);
        g.setColour (col);
        g.strokePath (val, juce::PathStrokeType (3.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

        const juce::Point<float> tip (c.x + (r - 1.0f) * std::sin (ang), c.y - (r - 1.0f) * std::cos (ang));
        const juce::Point<float> in (c.x + r * 0.35f * std::sin (ang), c.y - r * 0.35f * std::cos (ang));
        g.setColour (kText);
        g.drawLine ({ in, tip }, 2.0f);
    }
};

// ---------- 小元件 ----------

struct Knob : juce::Component
{
    Knob (APVTS& s, const juce::String& id, const juce::String& nameIn, juce::Colour colour) : name (nameIn)
    {
        slider.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
        slider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        slider.setColour (juce::Slider::rotarySliderFillColourId, colour);
        addAndMakeVisible (slider);
        label.setText (name, juce::dontSendNotification);
        label.setJustificationType (juce::Justification::centred);
        label.setInterceptsMouseClicks (false, false);
        addAndMakeVisible (label);
        att = std::make_unique<APVTS::SliderAttachment> (s, id, slider);
        // 轉的時候，名字的位置改顯示數值
        slider.onDragStart = [this] { showing = true; refresh(); };
        slider.onDragEnd = [this] { showing = false; refresh(); };
        slider.onValueChange = [this] { refresh(); };
    }

    void refresh()
    {
        label.setText (showing ? slider.getTextFromValue (slider.getValue()) : name, juce::dontSendNotification);
        label.setColour (juce::Label::textColourId, showing ? kText : kDim);
    }

    void resized() override
    {
        auto r = getLocalBounds();
        label.setBounds (r.removeFromBottom (14));
        slider.setBounds (r);
    }

    juce::String name;
    juce::Slider slider;
    juce::Label label;
    bool showing = false;
    std::unique_ptr<APVTS::SliderAttachment> att;
};

struct Choice : juce::Component
{
    Choice (APVTS& s, const juce::String& id, const juce::String& name)
    {
        if (auto* p = dynamic_cast<juce::AudioParameterChoice*> (s.getParameter (id)))
            box.addItemList (p->choices, 1);
        addAndMakeVisible (box);
        label.setText (name, juce::dontSendNotification);
        label.setJustificationType (juce::Justification::centred);
        addAndMakeVisible (label);
        att = std::make_unique<APVTS::ComboBoxAttachment> (s, id, box);
    }

    void resized() override
    {
        auto r = getLocalBounds();
        auto c = r.withSizeKeepingCentre (r.getWidth() - 4, 38);
        box.setBounds (c.removeFromTop (22));
        label.setBounds (c);
    }

    juce::ComboBox box;
    juce::Label label;
    std::unique_ptr<APVTS::ComboBoxAttachment> att;
};

struct Toggle : juce::TextButton
{
    Toggle (APVTS& s, const juce::String& id, const juce::String& text, juce::Colour on = juce::Colour (0xffd8d8d8))
    {
        setButtonText (text);
        setClickingTogglesState (true);
        setColour (juce::TextButton::buttonOnColourId, on);
        att = std::make_unique<APVTS::ButtonAttachment> (s, id, *this);
    }
    std::unique_ptr<APVTS::ButtonAttachment> att;
};

// 播放／暫停。亮綠 = 在跑；紅 = 停住了（沒聲音時一眼看得出是不是暫停）
struct PlayButton : juce::Button
{
    explicit PlayButton (APVTS& s) : juce::Button ("play")
    {
        setClickingTogglesState (true);
        att = std::make_unique<APVTS::ButtonAttachment> (s, "play", *this);
    }

    void paintButton (juce::Graphics& g, bool over, bool) override
    {
        const bool on = getToggleState();
        auto b = getLocalBounds().toFloat().reduced (1.0f);
        g.setColour ((on ? juce::Colour (0xff4fb3a5) : juce::Colour (0xffd9655b)).brighter (over ? 0.25f : 0.0f));
        g.fillRoundedRectangle (b, 5.0f);
        g.setColour (kBg);
        auto icon = b.removeFromLeft (b.getHeight() + 6.0f).reduced (11.0f, 7.0f);
        if (on)
        {
            juce::Path p;
            p.addTriangle (icon.getX(), icon.getY(), icon.getX(), icon.getBottom(), icon.getRight(), icon.getCentreY());
            g.fillPath (p);
        }
        else
        {
            const float w = icon.getWidth() * 0.34f;
            g.fillRect (icon.withWidth (w));
            g.fillRect (icon.withLeft (icon.getRight() - w));
        }
        g.setFont (juce::Font (juce::FontOptions (13.0f, juce::Font::bold)));
        g.drawText (on ? u8 ("播放中") : u8 ("已暫停"), b, juce::Justification::centredLeft);
    }

    std::unique_ptr<APVTS::ButtonAttachment> att;
};

// 獨立版的空白鍵。掛在整個視窗上，所以不管剛剛點的是哪個旋鈕都收得到。
struct SpaceKey : juce::KeyListener
{
    bool keyPressed (const juce::KeyPress& k, juce::Component*) override
    {
        if (k != juce::KeyPress::spaceKey || play == nullptr) return false;
        play->beginChangeGesture();
        play->setValueNotifyingHost (play->getValue() > 0.5f ? 0.0f : 1.0f);
        play->endChangeGesture();
        return true;
    }

    juce::RangedAudioParameter* play = nullptr;
};

// ---------- 每軌的濾波器 ----------
// 一個點：左右 = 頻率；上下 = 增益（鐘形、架式）或 Q（切、凹口）。滾輪或 Alt 拖 = Q。
// 曲線畫的是 LFO 推過之後實際的位置，所以 LFO 在掃的時候看得到它在動。

struct FilterPad : juce::Component
{
    FilterPad (NongProcessor& p, int trackIn) : proc (p), track (trackIn), col (trackColour (trackIn))
    {
        pType = p.apvts.getParameter (ids::tr (track, "filtType"));
        pFreq = p.apvts.getParameter (ids::tr (track, "filtFreq"));
        pQ = p.apvts.getParameter (ids::tr (track, "filtQ"));
        pGain = p.apvts.getParameter (ids::tr (track, "filtGain"));
    }

    static constexpr double kTopDb = 18.0, kBotDb = -30.0;
    juce::Rectangle<float> area() const { return getLocalBounds().toFloat().reduced (2.0f); }
    float xOf (double hz) const { const auto a = area(); return a.getX() + (float) (std::log (hz / 20.0) / std::log (1000.0)) * a.getWidth(); }
    double hzAt (float x) const { const auto a = area(); return 20.0 * std::pow (1000.0, juce::jlimit (0.0, 1.0, (double) (x - a.getX()) / a.getWidth())); }
    float yOf (double db) const { const auto a = area(); return a.getY() + (float) ((kTopDb - db) / (kTopDb - kBotDb)) * a.getHeight(); }
    double dbAt (float y) const { const auto a = area(); return kTopDb - (double) (y - a.getY()) / a.getHeight() * (kTopDb - kBotDb); }

    int type() const { return (int) std::lround (getParam (pType)); }
    static bool usesGain (int t) { return t == LowShelf || t == Bell || t == HighShelf; }

    void paint (juce::Graphics& g) override
    {
        const auto a = area();
        g.setColour (kWaveBg);
        g.fillRoundedRectangle (a, 4.0f);
        g.setFont (juce::Font (juce::FontOptions (11.0f)));

        const int ty = type();
        if (ty == FiltOff)
        {
            g.setColour (kDim);
            g.drawText (u8 ("濾波器 關"), a.translated (0.0f, -7.0f), juce::Justification::centred);
            g.setColour (kDim.withAlpha (0.6f));
            g.drawText (u8 ("點一下選種類"), a.translated (0.0f, 8.0f), juce::Justification::centred);
            return;
        }

        juce::Graphics::ScopedSaveState save (g);
        g.reduceClipRegion (a.toNearestInt());
        g.setColour (kLine.withAlpha (0.55f));
        for (double f : { 100.0, 1000.0, 10000.0 }) g.fillRect (xOf (f), a.getY(), 1.0f, a.getHeight());
        g.fillRect (a.getX(), yOf (0.0), a.getWidth(), 1.0f);

        const double q = getParam (pQ), gain = getParam (pGain), setHz = getParam (pFreq);
        const double sr = proc.getSampleRate() > 1000.0 ? proc.getSampleRate() : 48000.0;
        Biquad bq[kMaxStages];
        const int n = designFilter (ty, (double) proc.engine.view.filtFreq[track].load(), q, gain, sr, bq);
        juce::Path curve;
        bool first = true;
        for (float x = a.getX(); x <= a.getRight() + 1.0f; x += 1.5f)
        {
            const double db = 10.0 * std::log10 (juce::jmax (1.0e-9, filterPower (bq, n, hzAt (x), sr)));
            const float y = juce::jlimit (a.getY() - 3.0f, a.getBottom() + 3.0f, yOf (db));
            if (first) curve.startNewSubPath (x, y); else curve.lineTo (x, y);
            first = false;
        }
        juce::Path fill (curve);
        fill.lineTo (a.getRight() + 1.0f, a.getBottom() + 3.0f);
        fill.lineTo (a.getX(), a.getBottom() + 3.0f);
        fill.closeSubPath();
        g.setColour (col.withAlpha (0.2f));
        g.fillPath (fill);
        g.setColour (col);
        g.strokePath (curve, juce::PathStrokeType (1.6f));

        const float dx = xOf (setHz);
        const float dy = juce::jlimit (a.getY() + 5.0f, a.getBottom() - 5.0f, yOf (usesGain (ty) ? gain : 20.0 * std::log10 (q)));
        g.setColour (kText);
        g.fillEllipse (dx - 4.5f, dy - 4.5f, 9.0f, 9.0f);

        g.setColour (kText.withAlpha (0.85f));
        const auto hzText = setHz >= 1000.0 ? juce::String (setHz / 1000.0, 2) + " kHz" : juce::String ((int) std::lround (setHz)) + " Hz";
        g.drawText (hzText, a.reduced (5.0f, 2.0f), juce::Justification::topLeft);
        g.setColour (kDim);
        g.drawText (usesGain (ty) ? juce::String (gain, 1) + " dB" : "Q " + juce::String (q, 2), a.reduced (5.0f, 2.0f), juce::Justification::topRight);
    }

    void menu()
    {
        juce::PopupMenu m;
        const auto names = ids::filterNames();
        for (int i = 0; i < names.size(); ++i) m.addItem (i + 1, names[i], true, i == type());
        m.showMenuAsync ({}, [this] (int r)
        {
            if (r > 0) { pType->beginChangeGesture(); setParam (pType, r - 1); pType->endChangeGesture(); }
        });
    }

    void apply (const juce::MouseEvent& e)
    {
        if (e.mods.isAltDown())
        {
            setParam (pQ, juce::jlimit (0.1, 18.0, startQ * std::exp (-(double) e.getDistanceFromDragStartY() * 0.02)));
            return;
        }
        setParam (pFreq, hzAt (e.position.x));
        const double db = dbAt (e.position.y);
        if (usesGain (type())) setParam (pGain, juce::jlimit (-15.0, 15.0, db));
        else setParam (pQ, juce::jlimit (0.1, 18.0, std::pow (10.0, db / 20.0)));
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        dragging = false;
        if (e.mods.isPopupMenu() || type() == FiltOff) { menu(); return; }
        dragging = true;
        startQ = getParam (pQ);
        for (auto* p : { pFreq, pQ, pGain }) p->beginChangeGesture();
        apply (e);
    }

    void mouseDrag (const juce::MouseEvent& e) override { if (dragging) apply (e); }

    void mouseUp (const juce::MouseEvent&) override
    {
        if (dragging) for (auto* p : { pFreq, pQ, pGain }) p->endChangeGesture();
        dragging = false;
    }

    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& w) override
    {
        if (type() == FiltOff) return;
        setParam (pQ, juce::jlimit (0.1, 18.0, getParam (pQ) * std::exp ((double) w.deltaY * 1.5)));
    }

    NongProcessor& proc;
    int track;
    juce::Colour col;
    juce::RangedAudioParameter* pType = nullptr, *pFreq = nullptr, *pQ = nullptr, *pGain = nullptr;
    double startQ = 0.71;
    bool dragging = false;
};

// ---------- 一條軌道 ----------

struct Lane : juce::Component, juce::FileDragAndDropTarget
{
    Lane (NongProcessor& p, int trackIn) : proc (p), track (trackIn), col (trackColour (trackIn)),
        mute (p.apvts, ids::tr (trackIn, "mute"), "M", juce::Colour (0xffd9655b)), pad (p, trackIn)
    {
        addAndMakeVisible (pad);
        pStart = p.apvts.getParameter (ids::tr (track, "start"));
        pLen = p.apvts.getParameter (ids::tr (track, "length"));
        addAndMakeVisible (mute);

        auto knob = [&] (const char* id, const char* name) { knobs.add (new Knob (p.apvts, ids::tr (track, id), u8 (name), col)); addAndMakeVisible (knobs.getLast()); };
        knob ("gain", "音量"); knob ("pan", "左右"); knob ("pitch", "音高"); knob ("speed", "速度"); knob ("count", "格數"); knob ("phase", "相位");
        knob ("lfoPhase", "LFO相位"); knob ("lfoPos", "→位置"); knob ("lfoLen", "→長度"); knob ("lfoSpeed", "→速度"); knob ("lfoFilt", "→濾波");
        filtType = std::make_unique<Choice> (p.apvts, ids::tr (track, "filtType"), u8 ("濾波器"));
        addAndMakeVisible (*filtType);
        lfoRate = std::make_unique<Choice> (p.apvts, ids::tr (track, "lfoRate"), u8 ("LFO小節"));
        lfoWave = std::make_unique<Choice> (p.apvts, ids::tr (track, "lfoWave"), u8 ("LFO波形"));
        addAndMakeVisible (*lfoRate);
        addAndMakeVisible (*lfoWave);
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (4);
        auto left = r.removeFromLeft (28);
        mute.setBounds (left.removeFromBottom (22).reduced (2, 0));
        pad.setBounds (r.removeFromRight (132).reduced (0, 1));
        auto right = r.removeFromRight (434);
        wave = r.reduced (4, 0);

        // 上排：這條軌道自己；下排：它的 LFO。最右邊一欄是濾波器的（種類、LFO 推多少），緊貼著濾波器面板
        auto row1 = right.removeFromTop (right.getHeight() / 2);
        const int w = right.getWidth() / 7;
        for (int i = 0; i < 6; ++i) knobs[i]->setBounds (row1.removeFromLeft (w).reduced (3, 1));
        filtType->setBounds (row1.removeFromLeft (w).reduced (0, 6));
        lfoRate->setBounds (right.removeFromLeft (w).reduced (0, 6));
        lfoWave->setBounds (right.removeFromLeft (w).reduced (0, 6));
        for (int i = 6; i < 11; ++i) knobs[i]->setBounds (right.removeFromLeft (w).reduced (3, 1));
    }

    float xOf (double norm) const { return (float) (wave.getX() + (norm - viewA) / (viewB - viewA) * wave.getWidth()); }
    double normAt (float x) const { return viewA + (double) (x - wave.getX()) / wave.getWidth() * (viewB - viewA); }

    void renderWave (Sample& s)
    {
        const int w = wave.getWidth(), h = wave.getHeight();
        waveImg = juce::Image (juce::Image::ARGB, juce::jmax (1, w), juce::jmax (1, h), true);
        juce::Graphics g (waveImg);
        const int len = s.buf.getNumSamples();
        const float* l = s.buf.getReadPointer (0);
        const float* r = s.buf.getReadPointer (1);
        float peak = 0.001f;
        for (size_t i = 0; i < s.mn.size(); ++i) peak = juce::jmax (peak, std::abs (s.mn[i]), std::abs (s.mx[i]));
        const float scale = 0.92f * h * 0.5f / peak;   // 安靜的錄音也看得到形狀
        const float mid = h * 0.5f;
        g.setColour (col.withAlpha (0.75f));
        for (int x = 0; x < w; ++x)
        {
            const double a = (viewA + (viewB - viewA) * x / w) * len, b = (viewA + (viewB - viewA) * (x + 1) / w) * len;
            float lo = 1.0f, hi = -1.0f;
            if (b - a >= Sample::kBlock * 2)
            {
                const int b0 = juce::jlimit (0, (int) s.mn.size() - 1, (int) (a / Sample::kBlock));
                const int b1 = juce::jlimit (b0, (int) s.mn.size() - 1, (int) (b / Sample::kBlock));
                for (int k = b0; k <= b1; ++k) { lo = juce::jmin (lo, s.mn[(size_t) k]); hi = juce::jmax (hi, s.mx[(size_t) k]); }
            }
            else
            {
                const int i0 = juce::jlimit (0, len - 1, (int) a), i1 = juce::jlimit (i0 + 1, len, (int) b + 1);
                for (int i = i0; i < i1; ++i) { const float m = 0.5f * (l[i] + r[i]); lo = juce::jmin (lo, m); hi = juce::jmax (hi, m); }
            }
            if (hi < lo) continue;
            g.drawVerticalLine (x, mid - hi * scale, juce::jmax (mid - lo * scale, mid - hi * scale + 1.0f));
        }
        cachedSample = &s; cA = viewA; cB = viewB;
    }

    void paint (juce::Graphics& g) override
    {
        g.setColour (kPanel);
        g.fillRoundedRectangle (getLocalBounds().toFloat().reduced (1.0f), 5.0f);

        // 左邊：軌道編號，亮度跟著音量
        const float lvl = juce::jlimit (0.0f, 1.0f, proc.engine.view.level[track].load() * 3.0f);
        g.setColour (col.withAlpha (0.35f + 0.65f * lvl));
        g.setFont (juce::Font (juce::FontOptions (20.0f, juce::Font::bold)));
        g.drawText (juce::String (track + 1), 4, 6, 28, 26, juce::Justification::centred);

        g.setColour (dropping ? col.withAlpha (0.18f) : kWaveBg);
        g.fillRoundedRectangle (wave.toFloat(), 4.0f);

        auto sample = proc.getSample (track);
        g.setFont (juce::Font (juce::FontOptions (13.0f)));
        if (sample == nullptr)
        {
            const auto miss = proc.getMissingPath (track);
            if (proc.isLoading (track)) { g.setColour (kDim); g.drawText (u8 ("載入中…"), wave, juce::Justification::centred); }
            else if (miss.isNotEmpty()) { g.setColour (juce::Colour (0xffe05a4f)); g.drawText (u8 ("找不到：") + miss, wave.reduced (8), juce::Justification::centred); }
            else { g.setColour (kDim); g.drawText (u8 ("把音檔拖進來（或點兩下選檔）"), wave, juce::Justification::centred); }
            return;
        }

        if (cachedSample != sample.get() || cA != viewA || cB != viewB || waveImg.getWidth() != wave.getWidth() || waveImg.getHeight() != wave.getHeight())
            renderWave (*sample);
        g.drawImageAt (waveImg, wave.getX(), wave.getY());

        juce::Graphics::ScopedSaveState save (g);
        g.reduceClipRegion (wave);
        const auto& v = proc.engine.view;

        // 你設的窗
        const double st = getParam (pStart), ln = getParam (pLen);
        const float x0 = xOf (st), x1 = xOf (st + ln);
        g.setColour (col.withAlpha (0.16f));
        g.fillRect (x0, (float) wave.getY(), juce::jmax (1.0f, x1 - x0), (float) wave.getHeight());
        g.setColour (col);
        g.fillRect (x0 - 1.0f, (float) wave.getY(), 2.0f, (float) wave.getHeight());
        g.fillRect (x1 - 1.0f, (float) wave.getY(), 2.0f, (float) wave.getHeight());

        // LFO 推過之後實際的窗
        const float e0 = xOf (v.winStart[track].load()), e1 = xOf (v.winStart[track].load() + v.winLen[track].load());
        if (std::abs (e0 - x0) > 1.0f || std::abs (e1 - x1) > 1.0f)
        {
            g.setColour (col.brighter (0.6f).withAlpha (0.8f));
            g.drawRect (juce::Rectangle<float> (e0, wave.getY() + 1.0f, juce::jmax (2.0f, e1 - e0), wave.getHeight() - 2.0f), 1.0f);
        }

        // 粒子：每一格在它被抓的位置閃一下
        const uint32_t count = v.grainCount.load();
        for (const auto& gr : v.grains)
        {
            const uint32_t stamp = gr.stamp.load();
            if (gr.track.load() != track || stamp == 0) continue;
            const uint32_t age = count - stamp;
            if (age > 40) continue;
            const float y = wave.getY() + 6.0f + (float) ((stamp * 2654435761u) % 1000u) / 1000.0f * (wave.getHeight() - 12.0f);
            g.setColour (juce::Colours::white.withAlpha (1.0f - age / 40.0f));
            g.fillEllipse (xOf (gr.pos.load()) - 2.5f, y - 2.5f, 5.0f, 5.0f);
        }

        // 讀取頭
        g.setColour (juce::Colours::white.withAlpha (0.9f));
        g.fillRect (xOf (v.playhead[track].load()) - 0.5f, (float) wave.getY(), 1.5f, (float) wave.getHeight());

        // 檔名與長度
        const double secs = sample->buf.getNumSamples() / sample->sampleRate;
        g.setColour (kText.withAlpha (0.85f));
        g.setFont (juce::Font (juce::FontOptions (11.0f)));
        g.drawText (sample->file.getFileNameWithoutExtension(), wave.reduced (6, 3), juce::Justification::topLeft);
        g.setColour (kDim);
        g.drawText (juce::String::formatted ("%d:%02d", (int) secs / 60, (int) secs % 60) + u8 ("　窗 ") + juce::String (ln * secs, ln * secs < 10.0 ? 2 : 1) + " s",
                    wave.reduced (6, 3), juce::Justification::bottomLeft);
    }

    // ----- 滑鼠 -----
    enum Drag { None, Move, Left, Right, Draw };

    void setWindow (double start, double len)
    {
        len = juce::jlimit (0.0005, 1.0, len);
        start = juce::jlimit (0.0, 1.0 - len, start);
        setParam (pLen, len);
        setParam (pStart, start);
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        if (! wave.contains (e.getPosition()) || proc.getSample (track) == nullptr) { setMouseCursor (juce::MouseCursor::NormalCursor); return; }
        const double st = getParam (pStart), ln = getParam (pLen);
        const float x = (float) e.x;
        if (std::abs (x - xOf (st)) < 6.0f || std::abs (x - xOf (st + ln)) < 6.0f) setMouseCursor (juce::MouseCursor::LeftRightResizeCursor);
        else setMouseCursor (juce::MouseCursor::DraggingHandCursor);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        drag = None;
        if (! wave.contains (e.getPosition())) return;
        if (e.mods.isPopupMenu()) { menu(); return; }
        if (proc.getSample (track) == nullptr) return;

        const double st = getParam (pStart), ln = getParam (pLen), n = normAt ((float) e.x);
        const float x = (float) e.x;
        pStart->beginChangeGesture();
        pLen->beginChangeGesture();
        if (e.mods.isShiftDown() || e.mods.isAltDown()) { drag = Draw; anchor = n; }
        else if (std::abs (x - xOf (st)) < 6.0f) { drag = Left; anchor = st + ln; }
        else if (std::abs (x - xOf (st + ln)) < 6.0f) { drag = Right; anchor = st; }
        else
        {
            drag = Move;
            // 點在窗外：窗直接跳過去（以點的位置為中心），然後可以繼續拖
            anchor = (n >= st && n <= st + ln) ? n - st : ln * 0.5;
            setWindow (n - anchor, ln);
        }
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (drag == None) return;
        const double n = juce::jlimit (0.0, 1.0, normAt ((float) e.x)), ln = getParam (pLen);
        if (drag == Move) setWindow (n - anchor, ln);
        else if (drag == Left) { const double s = juce::jmin (n, anchor - 0.0005); setWindow (s, anchor - s); }
        else if (drag == Right) setWindow (anchor, n - anchor);
        else if (drag == Draw) setWindow (juce::jmin (n, anchor), std::abs (n - anchor));
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        if (drag != None) { pStart->endChangeGesture(); pLen->endChangeGesture(); }
        drag = None;
    }

    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        if (wave.contains (e.getPosition()) && proc.getSample (track) == nullptr) choose();
    }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        if (! wave.contains (e.getPosition())) return;
        const double span = viewB - viewA, c = normAt ((float) e.x);
        double ns = juce::jlimit (0.0005, 1.0, span * std::exp (-(double) w.deltaY * 2.0));
        double a = c - (c - viewA) * ns / span - (double) w.deltaX * ns * 0.5;
        a = juce::jlimit (0.0, 1.0 - ns, a);
        viewA = a; viewB = a + ns;
        repaint();
    }

    void menu()
    {
        juce::PopupMenu m;
        m.addItem (1, u8 ("選音檔…"));
        m.addItem (2, u8 ("顯示整個檔"));
        m.addItem (3, u8 ("放大到窗"), proc.getSample (track) != nullptr);
        m.addItem (4, u8 ("清除這條軌道"), proc.getSample (track) != nullptr);
        m.showMenuAsync ({}, [this] (int r)
        {
            if (r == 1) choose();
            else if (r == 2) { viewA = 0.0; viewB = 1.0; }
            else if (r == 3)
            {
                const double st = getParam (pStart), ln = getParam (pLen), pad = ln * 0.5;
                viewA = juce::jmax (0.0, st - pad); viewB = juce::jmin (1.0, st + ln + pad);
            }
            else if (r == 4) proc.clearTrack (track);
            repaint();
        });
    }

    void choose()
    {
        chooser = std::make_unique<juce::FileChooser> (u8 ("選音檔"), lastDir(), "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.m4a;*.ogg");
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles, [this] (const juce::FileChooser& fc)
        {
            const auto f = fc.getResult();
            if (f.existsAsFile()) { lastDir() = f.getParentDirectory(); viewA = 0.0; viewB = 1.0; proc.loadFile (track, f); }
        });
    }

    static juce::File& lastDir() { static juce::File d; return d; }

    bool isInterestedInFileDrag (const juce::StringArray&) override { return true; }
    void fileDragEnter (const juce::StringArray&, int, int) override { dropping = true; repaint(); }
    void fileDragExit (const juce::StringArray&) override { dropping = false; repaint(); }
    void filesDropped (const juce::StringArray& files, int, int) override
    {
        dropping = false;
        if (files.size() > 0) { viewA = 0.0; viewB = 1.0; proc.loadFile (track, juce::File (files[0])); }
        repaint();
    }

    NongProcessor& proc;
    int track;
    juce::Colour col;
    juce::RangedAudioParameter* pStart = nullptr, *pLen = nullptr;
    Toggle mute;
    FilterPad pad;
    juce::OwnedArray<Knob> knobs;
    std::unique_ptr<Choice> lfoRate, lfoWave, filtType;
    juce::Rectangle<int> wave;
    juce::Image waveImg;
    Sample* cachedSample = nullptr;
    double viewA = 0.0, viewB = 1.0, cA = -1.0, cB = -1.0, anchor = 0.0;
    Drag drag = None;
    bool dropping = false;
    std::unique_ptr<juce::FileChooser> chooser;
};

// ---------- 相位環 ----------
// 針 = 換手 LFO 現在轉到哪。四個點 = 四條軌道；針掃到哪個點，那條軌道就在最前面。
// 拖點 = 改那條軌道的相位。點後面拖出來的弧 = 頻段展開（各頻段依序輪到的範圍）。

struct PhaseRing : juce::Component
{
    explicit PhaseRing (NongProcessor& p) : proc (p)
    {
        for (int t = 0; t < kTracks; ++t) pPhase[t] = p.apvts.getParameter (ids::tr (t, "phase"));
        pSpread = p.apvts.getParameter ("spread");
    }

    juce::Point<float> at (double frac, float r) const
    {
        const double a = frac * juce::MathConstants<double>::twoPi;
        const auto c = getLocalBounds().toFloat().getCentre();
        return { c.x + r * (float) std::sin (a), c.y - r * (float) std::cos (a) };
    }

    float radius() const { return juce::jmin (getWidth(), getHeight()) * 0.5f - 18.0f; }
    static double dotFrac (double phase) { double f = 0.5 - phase; return f - std::floor (f); }

    void paint (juce::Graphics& g) override
    {
        const float R = radius();
        const auto c = getLocalBounds().toFloat().getCentre();
        g.setColour (kLine);
        g.drawEllipse (c.x - R, c.y - R, R * 2.0f, R * 2.0f, 1.5f);

        const auto& v = proc.engine.view;
        const double spread = getParam (pSpread);
        for (int t = 0; t < kTracks; ++t)
        {
            const bool on = proc.getSample (t) != nullptr;
            const double f = dotFrac (getParam (pPhase[t]));
            const auto col = trackColour (t);
            if (on && spread > 0.002)
            {
                juce::Path arc;
                const float a1 = (float) (f * juce::MathConstants<double>::twoPi), a0 = (float) ((f - spread) * juce::MathConstants<double>::twoPi);
                const float rr = R - 5.0f - 4.0f * t;
                arc.addCentredArc (c.x, c.y, rr, rr, 0.0f, a0, a1, true);
                g.setColour (col.withAlpha (0.55f));
                g.strokePath (arc, juce::PathStrokeType (3.0f));
            }
            float share = 0.0f;
            for (int b = 0; b < kBands; ++b) share += v.share[t][b].load();
            share /= (float) kBands;
            const float r = on ? 8.0f + 9.0f * share : 7.0f;
            const auto p = at (f, R);
            g.setColour (on ? col : col.withAlpha (0.25f));
            if (on) g.fillEllipse (p.x - r, p.y - r, r * 2.0f, r * 2.0f);
            else g.drawEllipse (p.x - r, p.y - r, r * 2.0f, r * 2.0f, 1.5f);
            g.setColour (on ? kBg : kDim);
            g.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
            g.drawText (juce::String (t + 1), juce::Rectangle<float> (p.x - 8.0f, p.y - 8.0f, 16.0f, 16.0f), juce::Justification::centred);
        }

        const auto tip = at (v.dealPhase.load(), R - 2.0f);
        g.setColour (kText);
        g.drawLine ({ c, tip }, 2.0f);
        g.fillEllipse (c.x - 3.0f, c.y - 3.0f, 6.0f, 6.0f);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        grabbed = -1;
        float best = 22.0f;
        for (int t = 0; t < kTracks; ++t)
        {
            const float d = at (dotFrac (getParam (pPhase[t])), radius()).getDistanceFrom (e.position);
            if (d < best) { best = d; grabbed = t; }
        }
        if (grabbed >= 0) pPhase[grabbed]->beginChangeGesture();
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (grabbed < 0) return;
        const auto d = e.position - getLocalBounds().toFloat().getCentre();
        double f = std::atan2 ((double) d.x, (double) -d.y) / juce::MathConstants<double>::twoPi;
        f -= std::floor (f);
        double ph = 0.5 - f;
        ph -= std::floor (ph);
        setParam (pPhase[grabbed], ph);
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        if (grabbed >= 0) pPhase[grabbed]->endChangeGesture();
        grabbed = -1;
    }

    NongProcessor& proc;
    juce::RangedAudioParameter* pPhase[kTracks] = {};
    juce::RangedAudioParameter* pSpread = nullptr;
    int grabbed = -1;
};

// ---------- 頻段帶：誰拿著哪個頻段 ----------

struct BandStrip : juce::Component
{
    explicit BandStrip (NongProcessor& p) : proc (p) {}

    void paint (juce::Graphics& g) override
    {
        auto r = getLocalBounds().toFloat();
        auto foot = r.removeFromBottom (14.0f);
        g.setColour (kWaveBg);
        g.fillRoundedRectangle (r, 4.0f);
        const float w = r.getWidth() / kBands;
        const auto& v = proc.engine.view;
        for (int b = 0; b < kBands; ++b)
        {
            float y = r.getBottom();
            for (int t = 0; t < kTracks; ++t)
            {
                const float h = v.share[t][b].load() * r.getHeight();
                if (h <= 0.0f) continue;
                g.setColour (trackColour (t));
                g.fillRect (r.getX() + b * w + 1.0f, y - h, w - 2.0f, h);
                y -= h;
            }
        }
        g.setColour (kDim);
        g.setFont (juce::Font (juce::FontOptions (11.0f)));
        g.drawText (u8 ("低"), foot, juce::Justification::centredLeft);
        g.drawText (u8 ("誰拿著哪個頻段"), foot, juce::Justification::centred);
        g.drawText (u8 ("高"), foot, juce::Justification::centredRight);
    }

    NongProcessor& proc;
};

// ---------- 序列 ----------
// 一排 16 格，切在最後的輸出上。亮的格子會打一下；格子裡畫的是那一格自己的包絡（照實際的時間比例）。
// 點 = 開／關，按住拖 = 一路畫過去。「全部」關掉時：先點一下是選那一格，包絡面板就只改它。

const juce::Colour kSeq { 0xffe6dcc8 };

juce::String msText (float secs)
{
    return secs < 0.9995f ? juce::String ((int) std::lround (secs * 1000.0f)) + "ms" : juce::String (secs, 1) + "s";
}

struct SeqCells : juce::Component
{
    SeqCells (NongProcessor& p, int& sel) : proc (p), selected (sel)
    {
        pOn = p.apvts.getParameter ("seqOn"); pRate = p.apvts.getParameter ("seqRate"); pLen = p.apvts.getParameter ("seqLen");
    }

    juce::Rectangle<float> cell (int i) const
    {
        const float gap = 7.0f, w = ((float) getWidth() - 3.0f * gap) / (float) kSteps;
        return { (float) i * w + (float) (i / 4) * gap + 1.0f, 0.0f, w - 2.0f, (float) getHeight() };
    }

    int cellAt (float x) const
    {
        for (int i = 0; i < kSteps; ++i)
            if (x >= cell (i).getX() - 1.0f && x <= cell (i).getRight() + 1.0f) return i;
        return -1;
    }

    void paint (juce::Graphics& g) override
    {
        const bool running = getParam (pOn) > 0.5;
        const int len = (int) std::lround (getParam (pLen));
        const int now = proc.engine.view.seqStep.load();
        const double stepSec = (double) ids::seqBeats ((int) std::lround (getParam (pRate))) * 60.0 / juce::jmax (20.0, (double) proc.bpmNow.load());

        for (int i = 0; i < kSteps; ++i)
        {
            const auto c = cell (i);
            const auto& s = proc.steps[i];
            const bool on = s.on.load(), playing = running && i == now;
            const float dim = (i < len ? 1.0f : 0.25f) * (running ? 1.0f : 0.55f);

            g.setColour (playing ? kLine.brighter (0.25f) : kWaveBg);
            g.fillRoundedRectangle (c, 3.0f);

            if (on)
            {
                // 這一格的包絡：格子的寬度 = 一格的時間，拖得比一格長的尾巴畫到邊就切掉
                const float top = c.getY() + 5.0f, bot = c.getBottom() - 4.0f, h = bot - top;
                auto X = [&] (double t) { return c.getX() + (float) juce::jlimit (0.0, 1.0, t / stepSec) * c.getWidth(); };
                const double a = s.a.load(), d = s.d.load(), sus = s.s.load(), hold = juce::jmax (a, (double) s.gate.load() * stepSec);
                juce::Path p;
                p.startNewSubPath (c.getX(), bot);
                p.lineTo (juce::jmax (c.getX() + 1.5f, X (a)), top);
                for (int k = 1; k <= 8; ++k)   // 衰減是彎的
                {
                    const double t = a + (hold - a) * k / 8.0;
                    p.lineTo (X (t), bot - h * (float) (sus + (1.0 - sus) * std::exp (-4.6 * (t - a) / juce::jmax (0.001, d))));
                }
                const double lvl = sus + (1.0 - sus) * std::exp (-4.6 * (hold - a) / juce::jmax (0.001, d)), r = s.r.load();
                for (int k = 1; k <= 8; ++k)
                {
                    const double t = hold + r * k / 8.0;
                    p.lineTo (X (t), bot - h * (float) (lvl * std::exp (-4.6 * (t - hold) / juce::jmax (0.001, r))));
                }
                p.lineTo (X (hold + r), bot);
                p.closeSubPath();
                juce::Graphics::ScopedSaveState save (g);
                g.reduceClipRegion (c.toNearestInt());
                g.setColour ((playing ? juce::Colours::white : kSeq).withAlpha (dim));
                g.fillPath (p);
                g.fillRect (c.getX(), c.getBottom() - 3.0f, c.getWidth(), 3.0f);
            }
            if (! proc.seqAll && i == selected)
            {
                g.setColour (juce::Colours::white.withAlpha (0.9f));
                g.drawRoundedRectangle (c.reduced (0.75f), 3.0f, 1.5f);
            }
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        painting = false;
        const int i = cellAt (e.position.x);
        if (i < 0) return;
        const bool on = proc.steps[i].on.load();
        if (! proc.seqAll && selected != i && on) { selected = i; return; }   // 單格模式：先選到它
        selected = i;
        paintVal = ! on;
        proc.steps[i].on = paintVal;
        painting = true;
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        const int i = cellAt (e.position.x);
        if (painting && i >= 0) proc.steps[i].on = paintVal;
    }

    NongProcessor& proc;
    int& selected;
    juce::RangedAudioParameter* pOn = nullptr, *pRate = nullptr, *pLen = nullptr;
    bool painting = false, paintVal = true;
};

// 包絡面板：四個點，依序是 起音（A）、衰減到持續音量（D、S）、放開的時間點（音長）、釋放（R）。
// 每個點左右拖 = 它那一段的時間；中間兩個點上下拖 = 持續音量。
struct EnvPad : juce::Component
{
    EnvPad (NongProcessor& p, int& sel) : proc (p), selected (sel) {}

    static constexpr float kMaxA = 0.5f, kMaxD = 2.0f, kMaxR = 4.0f, kMaxGate = 4.0f;
    static float toT (float v, float mx) { return std::cbrt (juce::jlimit (0.0f, 1.0f, v / mx)); }
    static float fromT (float t, float mx) { t = juce::jlimit (0.0f, 1.0f, t); return mx * t * t * t; }

    struct Geo { float x[5], top, bot, seg; float ys; };
    Geo geo() const
    {
        const auto a = getLocalBounds().toFloat().reduced (2.0f);
        const auto& s = proc.steps[juce::jlimit (0, kSteps - 1, selected)];
        Geo g;
        g.seg = (a.getWidth() - 14.0f) / 4.0f;
        g.top = a.getY() + 19.0f; g.bot = a.getBottom() - 6.0f;
        g.x[0] = a.getX() + 7.0f;
        g.x[1] = g.x[0] + toT (s.a.load(), kMaxA) * g.seg;
        g.x[2] = g.x[1] + toT (s.d.load(), kMaxD) * g.seg;
        g.x[3] = g.x[2] + toT (s.gate.load(), kMaxGate) * g.seg;
        g.x[4] = g.x[3] + toT (s.r.load(), kMaxR) * g.seg;
        g.ys = g.bot - s.s.load() * (g.bot - g.top);
        return g;
    }

    juce::Point<float> point (const Geo& g, int i) const
    {
        return { g.x[i + 1], i == 0 ? g.top : i == 3 ? g.bot : g.ys };
    }

    void paint (juce::Graphics& g) override
    {
        const auto a = getLocalBounds().toFloat().reduced (2.0f);
        g.setColour (kWaveBg);
        g.fillRoundedRectangle (a, 4.0f);
        const auto G = geo();
        juce::Path p;
        p.startNewSubPath (G.x[0], G.bot);
        for (int i = 0; i < 4; ++i) p.lineTo (point (G, i));
        g.setColour (kSeq.withAlpha (0.2f));
        g.fillPath (p);
        g.setColour (kSeq);
        g.strokePath (p, juce::PathStrokeType (1.6f));
        for (int i = 0; i < 4; ++i)
        {
            const auto pt = point (G, i);
            g.setColour (i == grabbed ? juce::Colours::white : kText);
            g.fillEllipse (pt.x - 4.5f, pt.y - 4.5f, 9.0f, 9.0f);
        }
        const auto& s = proc.steps[juce::jlimit (0, kSteps - 1, selected)];
        g.setFont (juce::Font (juce::FontOptions (11.0f)));
        g.setColour (kText.withAlpha (0.85f));
        g.drawText ("A " + msText (s.a.load()) + "   D " + msText (s.d.load()) + "   S " + juce::String ((int) std::lround (s.s.load() * 100.0f)) + "%   "
                    + u8 ("音長 ") + juce::String ((int) std::lround (s.gate.load() * 100.0f)) + "%   R " + msText (s.r.load()),
                    a.reduced (6.0f, 2.0f), juce::Justification::topLeft);
        g.setColour (kDim);
        g.drawText (proc.seqAll ? u8 ("全部的格子") : u8 ("第 ") + juce::String (selected + 1) + u8 (" 格"), a.reduced (6.0f, 2.0f), juce::Justification::topRight);
    }

    void set (std::atomic<float> StepData::* m, float v)
    {
        if (proc.seqAll) { for (auto& s : proc.steps) (s.*m) = v; }
        else (proc.steps[juce::jlimit (0, kSteps - 1, selected)].*m) = v;
    }

    void apply (const juce::MouseEvent& e)
    {
        const auto G = geo();
        const float x = e.position.x, lvl = juce::jlimit (0.0f, 1.0f, (G.bot - e.position.y) / (G.bot - G.top));
        if (grabbed == 0) set (&StepData::a, juce::jmax (0.0005f, fromT ((x - G.x[0]) / G.seg, kMaxA)));
        else if (grabbed == 1) { set (&StepData::d, juce::jmax (0.001f, fromT ((x - G.x[1]) / G.seg, kMaxD))); set (&StepData::s, lvl); }
        else if (grabbed == 2) { set (&StepData::gate, juce::jmax (0.02f, fromT ((x - G.x[2]) / G.seg, kMaxGate))); set (&StepData::s, lvl); }
        else if (grabbed == 3) set (&StepData::r, juce::jmax (0.001f, fromT ((x - G.x[3]) / G.seg, kMaxR)));
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        const auto G = geo();
        float best = 1.0e9f;
        for (int i = 0; i < 4; ++i)
        {
            const float d = point (G, i).getDistanceFrom (e.position);
            if (d < best) { best = d; grabbed = i; }
        }
    }

    void mouseDrag (const juce::MouseEvent& e) override { if (grabbed >= 0) apply (e); }
    void mouseUp (const juce::MouseEvent&) override { grabbed = -1; }

    NongProcessor& proc;
    int& selected;
    int grabbed = -1;
};
} // namespace

// ---------- 整個視窗 ----------

struct NongEditor::Impl
{
    explicit Impl (NongProcessor& p)
        : ring (p), strip (p), play (p.apvts),
          dealSync (p.apvts, "dealSync", "Sync"), dealRate (p.apvts, "dealRate", u8 ("小節/圈")), dealHz (p.apvts, "dealHz", u8 ("速度"), kText),
          dealWave (p.apvts, "dealWave", u8 ("波形")), hardness (p.apvts, "hardness", u8 ("硬度"), kText), spread (p.apvts, "spread", u8 ("頻段展開"), kText),
          spreadMode (p.apvts, "spreadMode", u8 ("展開方式")), depth (p.apvts, "dealDepth", u8 ("深度"), kText),
          grainOn (p.apvts, "grainOn", u8 ("粒子"), juce::Colour (0xffe8a33d)), grainSync (p.apvts, "grainSync", "Sync"),
          grainRate (p.apvts, "grainRate", u8 ("幾分音符")), grainHz (p.apvts, "grainHz", u8 ("速度"), kText), grainSize (p.apvts, "grainSize", u8 ("大小"), kText),
          chaos (p.apvts, "chaos", u8 ("亂度"), kText), spray (p.apvts, "spray", u8 ("位置抖動"), kText), scatter (p.apvts, "scatter", u8 ("左右散開"), kText),
          seed (p.apvts, "seed", u8 ("編號"), kText), master (p.apvts, "master", u8 ("總音量"), kText),
          seqOn (p.apvts, "seqOn", u8 ("序列"), kSeq), seqRate (p.apvts, "seqRate", u8 ("一格")),
          seqLen (p.apvts, "seqLen", u8 ("步數"), kSeq), seqDepth (p.apvts, "seqDepth", u8 ("深度"), kSeq),
          cells (p, selStep), pad (p, selStep)
    {
        for (int t = 0; t < kTracks; ++t) lanes.add (new Lane (p, t));
    }

    Look look;
    juce::OwnedArray<Lane> lanes;
    PhaseRing ring;
    BandStrip strip;
    PlayButton play;
    SpaceKey space;
    juce::Component::SafePointer<juce::Component> keyTarget;
    Toggle dealSync; Choice dealRate; Knob dealHz; Choice dealWave; Knob hardness, spread; Choice spreadMode; Knob depth;
    Toggle grainOn, grainSync; Choice grainRate; Knob grainHz, grainSize, chaos, spray, scatter, seed, master;
    int selStep = 0;
    Toggle seqOn; Choice seqRate; Knob seqLen, seqDepth;
    SeqCells cells;
    juce::TextButton allBtn;
    EnvPad pad;
    juce::Rectangle<int> dealBox, grainBox, ringBox, seqBox;
};

NongEditor::NongEditor (NongProcessor& p) : AudioProcessorEditor (p), proc (p), impl (std::make_unique<Impl> (p))
{
    setLookAndFeel (&impl->look);
    juce::LookAndFeel::setDefaultLookAndFeel (&impl->look);
    auto& i = *impl;
    for (auto* l : i.lanes) addAndMakeVisible (l);
    for (juce::Component* c : std::initializer_list<juce::Component*> { &i.ring, &i.strip, &i.dealSync, &i.dealRate, &i.dealHz, &i.dealWave, &i.hardness,
             &i.spread, &i.spreadMode, &i.depth, &i.grainOn, &i.grainSync, &i.grainRate, &i.grainHz, &i.grainSize, &i.chaos, &i.spray, &i.scatter,
             &i.seed, &i.master, &i.play, &i.seqOn, &i.seqRate, &i.seqLen, &i.seqDepth, &i.cells, &i.allBtn, &i.pad })
        addAndMakeVisible (c);
    i.allBtn.setButtonText (u8 ("全部"));
    i.allBtn.setClickingTogglesState (true);
    i.allBtn.setToggleState (proc.seqAll, juce::dontSendNotification);
    i.allBtn.onClick = [this] { proc.seqAll = impl->allBtn.getToggleState(); };
    i.space.play = proc.apvts.getParameter ("play");
    setSize (1360, 892);
    startTimerHz (30);
    timerCallback();
}

NongEditor::~NongEditor()
{
    stopTimer();
    if (impl->keyTarget != nullptr) impl->keyTarget->removeKeyListener (&impl->space);
    juce::LookAndFeel::setDefaultLookAndFeel (nullptr);
    setLookAndFeel (nullptr);
}

void NongEditor::paint (juce::Graphics& g)
{
    g.fillAll (kBg);
    g.setColour (kText);
    g.setFont (juce::Font (juce::FontOptions (22.0f, juce::Font::bold)));
    g.drawText (u8 ("弄"), 14, 6, 40, 30, juce::Justification::centredLeft);
    g.setColour (kDim);
    g.setFont (juce::Font (juce::FontOptions (12.0f)));
    g.drawText (u8 ("拖音檔進軌道　·　點波形：窗跳過去　·　拖窗／邊緣　·　Shift 拖：畫新的窗　·　滾輪縮放　·　濾波器：拖點，滾輪改 Q　·　序列：點／拖格子，拖包絡的點　·　旋鈕點兩下歸零")
                    + (proc.wrapperType == juce::AudioProcessor::wrapperType_Standalone ? u8 ("　·　空白鍵暫停") : juce::String()),
                56, 6, getWidth() - 70 - 124, 30, juce::Justification::centredLeft);

    for (auto box : { impl->ringBox, impl->dealBox, impl->grainBox, impl->seqBox })
    {
        g.setColour (kPanel);
        g.fillRoundedRectangle (box.toFloat(), 5.0f);
    }
    g.setColour (kDim);
    g.setFont (juce::Font (juce::FontOptions (12.0f, juce::Font::bold)));
    g.drawText (u8 ("換手"), impl->dealBox.reduced (10, 6), juce::Justification::topLeft);
    g.drawText (u8 ("粒子"), impl->grainBox.reduced (10, 6), juce::Justification::topLeft);
    g.drawText (u8 ("相位"), impl->ringBox.reduced (10, 6), juce::Justification::topLeft);
}

void NongEditor::resized()
{
    auto& i = *impl;
    auto r = getLocalBounds().reduced (8);
    i.play.setBounds (r.removeFromTop (32).removeFromRight (112).withTrimmedBottom (5));
    auto bottom = r.removeFromBottom (226);
    i.seqBox = r.removeFromBottom (92).withTrimmedTop (4);
    {
        auto b = i.seqBox.reduced (8, 6);
        i.seqOn.setBounds (b.removeFromLeft (66).withSizeKeepingCentre (58, 30));
        i.seqRate.setBounds (b.removeFromLeft (76).reduced (2, 6));
        i.seqLen.setBounds (b.removeFromLeft (62).reduced (3, 1));
        i.seqDepth.setBounds (b.removeFromLeft (62).reduced (3, 1));
        b.removeFromLeft (8);
        i.pad.setBounds (b.removeFromRight (300));
        i.allBtn.setBounds (b.removeFromRight (58).withSizeKeepingCentre (46, 24));
        b.removeFromRight (2);
        i.cells.setBounds (b.reduced (0, 5));
    }
    const int lh = r.getHeight() / kTracks;
    for (auto* l : i.lanes) l->setBounds (r.removeFromTop (lh).reduced (0, 2));

    bottom.removeFromTop (4);
    i.ringBox = bottom.removeFromLeft (222);
    i.ring.setBounds (i.ringBox.reduced (4).withTrimmedTop (10));
    bottom.removeFromLeft (6);

    i.dealBox = bottom.removeFromLeft (720);
    {
        auto b = i.dealBox.reduced (8).withTrimmedTop (18);
        auto stripArea = b.removeFromRight (380);
        i.strip.setBounds (stripArea.reduced (4, 2));
        auto row1 = b.removeFromTop (b.getHeight() / 2), row2 = b;
        const int w = row1.getWidth() / 4;
        i.dealSync.setBounds (row1.removeFromLeft (w).withSizeKeepingCentre (56, 24));
        auto rate = row1.removeFromLeft (w).reduced (2, 6);
        i.dealRate.setBounds (rate);
        i.dealHz.setBounds (rate);
        i.dealWave.setBounds (row1.removeFromLeft (w).reduced (2, 6));
        i.spreadMode.setBounds (row1.removeFromLeft (w).reduced (2, 6));
        const int w2 = row2.getWidth() / 3;
        i.hardness.setBounds (row2.removeFromLeft (w2).reduced (4, 2));
        i.spread.setBounds (row2.removeFromLeft (w2).reduced (4, 2));
        i.depth.setBounds (row2.removeFromLeft (w2).reduced (4, 2));
    }
    bottom.removeFromLeft (6);

    i.grainBox = bottom;
    {
        auto b = i.grainBox.reduced (8).withTrimmedTop (18);
        auto row1 = b.removeFromTop (b.getHeight() / 2), row2 = b;
        const int w = row1.getWidth() / 5;
        i.grainOn.setBounds (row1.removeFromLeft (w).withSizeKeepingCentre (60, 30));
        i.grainSync.setBounds (row1.removeFromLeft (w).withSizeKeepingCentre (56, 24));
        auto rate = row1.removeFromLeft (w).reduced (2, 6);
        i.grainRate.setBounds (rate);
        i.grainHz.setBounds (rate);
        i.grainSize.setBounds (row1.removeFromLeft (w).reduced (4, 2));
        i.master.setBounds (row1.removeFromLeft (w).reduced (4, 2));
        const int w2 = row2.getWidth() / 5;
        i.chaos.setBounds (row2.removeFromLeft (w2).reduced (4, 2));
        i.spray.setBounds (row2.removeFromLeft (w2).reduced (4, 2));
        i.scatter.setBounds (row2.removeFromLeft (w2).reduced (4, 2));
        i.seed.setBounds (row2.removeFromLeft (w2).reduced (4, 2));
    }
}

void NongEditor::timerCallback()
{
    auto& i = *impl;
    const bool ds = i.dealSync.getToggleState(), gs = i.grainSync.getToggleState();
    i.dealRate.setVisible (ds);
    i.dealHz.setVisible (! ds);
    i.grainRate.setVisible (gs);
    i.grainHz.setVisible (! gs);
    for (auto* l : i.lanes) { l->repaint (l->wave.expanded (4).withLeft (0)); l->pad.repaint(); }

    // 獨立版：空白鍵 = 暫停／繼續。在 Live 裡不接鍵盤，空白鍵還是 Live 的。
    if (i.keyTarget == nullptr && isShowing() && proc.wrapperType == juce::AudioProcessor::wrapperType_Standalone)
        if (auto* top = getTopLevelComponent(); top != nullptr && top != this)
        {
            top->addKeyListener (&i.space);
            i.keyTarget = top;
        }
    i.ring.repaint();
    i.strip.repaint();
    i.cells.repaint();
    i.pad.repaint();
    if (i.allBtn.getToggleState() != proc.seqAll) i.allBtn.setToggleState (proc.seqAll, juce::dontSendNotification);
}
