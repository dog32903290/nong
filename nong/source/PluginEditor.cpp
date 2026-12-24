#include "PluginEditor.h"

using namespace nong;
using APVTS = juce::AudioProcessorValueTreeState;

namespace
{
juce::String u8 (const char* s) { return juce::String::fromUTF8 (s); }

const juce::Colour kLocked { 0xfff2b33d };   // 帶子鎖住
const juce::Colour kFrozen { 0xff58b7e8 };   // FREEZE
const juce::Colour kRec { 0xffe0483e };      // 正在收音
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

    juce::Font getComboBoxFont (juce::ComboBox& b) override { return juce::Font (juce::FontOptions (b.getWidth() < 72 ? 11.0f : 12.0f)); }

    // 選單框：箭頭畫小一點、靠邊，把位置留給字（原本箭頭佔 30 px，窄的框只看得到「Lo…」）
    void positionComboBoxText (juce::ComboBox& b, juce::Label& l) override
    {
        l.setBounds (1, 1, b.getWidth() - 12, b.getHeight() - 2);
        l.setBorderSize ({ 0, 4, 0, 1 });
        l.setFont (getComboBoxFont (b));
        l.setMinimumHorizontalScale (0.75f);
    }

    void drawComboBox (juce::Graphics& g, int w, int h, bool, int, int, int, int, juce::ComboBox& b) override
    {
        const auto r = juce::Rectangle<int> (w, h).toFloat();
        g.setColour (b.findColour (juce::ComboBox::backgroundColourId));
        g.fillRoundedRectangle (r, 3.0f);
        g.setColour (b.findColour (juce::ComboBox::outlineColourId));
        g.drawRoundedRectangle (r.reduced (0.5f), 3.0f, 1.0f);
        const float x = (float) w - 7.5f, y = (float) h * 0.5f;
        juce::Path p; p.addTriangle (x - 3.0f, y - 1.5f, x + 3.0f, y - 1.5f, x, y + 2.5f);
        g.setColour (b.findColour (juce::ComboBox::arrowColourId).withAlpha (b.isEnabled() ? 0.9f : 0.2f));
        g.fillPath (p);
    }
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

// 會吸附的旋鈕：Pitch 吸在整數半音；Speed 靠近整數和 0.5 時吸過去。按住 Alt 拖 = 不吸。
struct SnapSlider : juce::Slider
{
    int snap = 0;   // 0 不吸、1 整數、2 靠近整數或 .5 才吸
    std::function<void()> onRightClick;
    // 有一格 LFO／Macro 在等人點旋鈕：點一下沒拖 = 指到這顆；拖 = 照常轉。回傳 true = 這一下被接走了
    std::function<bool (bool alt)> onPick;
    std::function<bool()> waiting;
    SnapSlider() { setScrollWheelEnabled (false); }   // 兩指滑過去不會改到值
    double snapValue (double v, DragMode mode) override
    {
        if (snap == 0 || mode == notDragging || juce::ModifierKeys::currentModifiers.isAltDown()) return v;
        if (snap == 1) return std::round (v);
        const double n = std::round (v * 2.0) / 2.0;
        return std::abs (v - n) < 0.07 ? n : v;
    }
    void mouseDown (const juce::MouseEvent& e) override
    {
        picking = false; eaten = false;
        if (e.mods.isPopupMenu() && onRightClick) { onRightClick(); return; }
        if (waiting && waiting())
        {
            if (e.mods.isAltDown()) { eaten = true; onPick (true); return; }   // Alt-點平常是歸零，這時是「只推這一條」
            picking = true; before = getValue();
        }
        juce::Slider::mouseDown (e);
    }
    void mouseUp (const juce::MouseEvent& e) override
    {
        if (e.mods.isPopupMenu() || eaten) { eaten = false; return; }
        juce::Slider::mouseUp (e);
        if (picking && e.getDistanceFromDragStart() < 4 && onPick)
        {
            if (getValue() != before) setValue (before, juce::sendNotificationSync);   // 手抖的那一兩格放回去
            onPick (false);
        }
        picking = false;
    }
    void mouseDrag (const juce::MouseEvent& e) override { if (! e.mods.isPopupMenu() && ! eaten) juce::Slider::mouseDrag (e); }
    void mouseDoubleClick (const juce::MouseEvent& e) override { if (! (waiting && waiting()) && ! picking) juce::Slider::mouseDoubleClick (e); }
    bool picking = false, eaten = false;
    double before = 0.0;
};

// 橫條：從現在的位置開始拖，不會一點就跳到滑鼠那裡；兩指滑過去也不會動
void calmBar (juce::Slider& s, int pixels = 160)
{
    s.setSliderSnapsToMousePosition (false);
    s.setMouseDragSensitivity (pixels);
    s.setScrollWheelEnabled (false);
}

struct Knob : juce::Component
{
    Knob (APVTS& s, const juce::String& id, const juce::String& nameIn, juce::Colour colour) : name (nameIn), paramId (id)
    {
        slider.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
        slider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        slider.setColour (juce::Slider::rotarySliderFillColourId, colour);
        addAndMakeVisible (slider);
        for (auto* l : { &label, &value })
        {
            l->setJustificationType (juce::Justification::centred);
            l->setInterceptsMouseClicks (false, false);
            l->setMinimumHorizontalScale (0.7f);
            addAndMakeVisible (*l);
        }
        value.setColour (juce::Label::textColourId, kText);
        att = std::make_unique<APVTS::SliderAttachment> (s, id, slider);
        slider.onValueChange = [this] { refresh(); };
        slider.snap = id.endsWith ("_pitch") ? 1 : id.endsWith ("_speed") ? 2 : 0;
        slider.onRightClick = [this] { typeValue(); };
        slider.waiting = [this] { return armed; };
        slider.onPick = [this] (bool alt) { if (onPick) onPick (*this, alt); return true; };
        refresh();
    }

    // 把字讀成一個數字：前面的 # 和 Q 不管；1.2k → 1200；50 L → -50；1.5 s → 1500（旋鈕寫的是 ms 時）；-inf → 很小；沒有數字（Off、cont、C）→ 0
    static double shown (const juce::String& text)
    {
        const auto t = text.trim().toLowerCase();
        if (t.contains ("inf")) return -1.0e9;
        const int from = t.indexOfAnyOf ("0123456789.-+");
        if (from < 0) return 0.0;
        const auto body = t.substring (from);
        const auto unit = body.trimCharactersAtStart ("0123456789.-+").trim();
        double v = body.getDoubleValue();
        if (unit.startsWithChar ('k')) v *= 1000.0;
        else if (unit == "s" || unit == "sec") v *= 1000.0;
        else if (unit == "l") v = -std::abs (v);
        return v;
    }

    // 右鍵：直接打數字。打的是旋鈕上顯示的那個單位（%、st、Hz、dB…），單位不用打。
    void typeValue()
    {
        entry = std::make_unique<juce::TextEditor>();
        entry->setJustification (juce::Justification::centred);
        entry->setFont (juce::Font (juce::FontOptions (12.0f)));
        prefill = slider.getTextFromValue (slider.getValue());
        entry->setText (prefill, false);
        addAndMakeVisible (*entry);
        entry->setBounds (getLocalBounds().removeFromBottom (twoLines() ? 28 : 16).withSizeKeepingCentre (juce::jmax (56, getWidth() - 8), 18));
        entry->selectAll();
        entry->grabKeyboardFocus();
        juce::Component::SafePointer<Knob> safe (this);
        auto close = [safe] { juce::MessageManager::callAsync ([safe] { if (safe != nullptr) safe->entry.reset(); }); };
        entry->onEscapeKey = close;
        entry->onFocusLost = close;
        entry->onReturnKey = [this, close] { if (entry->getText() != prefill) setFromText (entry->getText()); close(); };   // 沒改就按 Enter = 不動
    }

    void setFromText (const juce::String& text)
    {
        const auto typed = text.trim().toLowerCase();
        if (typed.isEmpty()) return;
        auto go = [this] (double v) { slider.setValue (v, juce::sendNotificationSync); };
        if (! typed.containsAnyOf ("0123456789"))   // 打字：off、cont、c、-inf —— 旋鈕兩頭或中間寫著那個字就到那裡
        {
            for (double v : { slider.getMinimum(), slider.getMaximum(), 0.0 })
                if (const auto w = slider.getTextFromValue (v).toLowerCase(); w.startsWith (typed) && ! juce::CharacterFunctions::isDigit (w[0])) { go (v); return; }
            return;
        }
        double want = shown (typed);
        const auto now = slider.getTextFromValue (slider.getValue()).trim();
        if (now.endsWith (" L") && ! typed.containsAnyOf ("lr+-")) want = -want;   // 現在在左邊、只打數字 = 還是左邊

        // 旋鈕寫的就是參數本身的單位（dB、st、x、Hz、ms、整數）：直接設，一點都不差
        if (want >= slider.getMinimum() && want <= slider.getMaximum() && std::abs (shown (slider.getTextFromValue (want)) - want) <= 0.051 + 0.01 * std::abs (want)) { go (want); return; }

        // 其他（%、度、L／R）：找出「顯示成這個數字」的那一段，放在正中間
        auto at = [&] (double prop) { return shown (slider.getTextFromValue (slider.proportionOfLengthToValue (prop))); };
        auto edge = [&] (bool orEqual)   // 從哪裡開始顯示的數字 ≥ want（或 > want）
        {
            double lo = 0.0, hi = 1.0;
            if (orEqual ? at (0.0) >= want : at (0.0) > want) return 0.0;
            for (int k = 0; k < 40; ++k) { const double mid = 0.5 * (lo + hi), got = at (mid); if (orEqual ? got >= want : got > want) hi = mid; else lo = mid; }
            return hi;
        };
        const double a = edge (true), b = edge (false);
        go (slider.proportionOfLengthToValue (a <= 0.0 ? 0.0 : b >= 1.0 && at (1.0) <= want ? 1.0 : 0.5 * (a + b)));
    }

    // 夠高的旋鈕：名字和數值各一行，數值一直在。矮的旋鈕只有一行：平常是名字，滑鼠移上去或轉的時候變成數值。
    bool twoLines() const { return getHeight() >= 70; }

    void refresh()
    {
        const auto text = slider.getTextFromValue (slider.getValue());
        if (twoLines())
        {
            label.setText (name, juce::dontSendNotification);
            label.setColour (juce::Label::textColourId, kDim);
            value.setText (text, juce::dontSendNotification);
        }
        else
        {
            label.setText (showing ? text : name, juce::dontSendNotification);
            label.setColour (juce::Label::textColourId, showing ? kText : kDim);
        }
    }

    void tick()
    {
        const bool h = slider.isMouseOverOrDragging();
        if (h != showing) { showing = h; refresh(); }
    }

    void resized() override
    {
        auto r = getLocalBounds();
        label.setBounds (r.removeFromBottom (14));
        value.setVisible (twoLines());
        if (twoLines()) value.setBounds (r.removeFromBottom (13));
        slider.setBounds (r);
        refresh();
    }

    // ---- LFO ----
    // 有一格 LFO 正在等人點旋鈕：畫一圈白的。旋鈕照樣能轉，點一下沒拖才算指派（在 SnapSlider 裡分）
    void setArmed (bool a)
    {
        if (a == armed) return;
        armed = a;
        repaint();
    }

    // amount = 所有推它的 LFO 加起來最多推多遠；now = 現在被推了多少
    void setMod (bool on, float amount, float now, juce::Colour c)
    {
        if (! on && ! modOn) return;
        modOn = on;
        modCol = c;
        const float base = (float) slider.getValue();
        auto prop = [&] (float v) { return (float) slider.valueToProportionOfLength (juce::jlimit (slider.getMinimum(), slider.getMaximum(), (double) v)); };
        modCur = prop (modValue (target, base, now));
        modLo = target == MPhase ? modCur : prop (modValue (target, base, -amount));
        modHi = target == MPhase ? modCur : prop (modValue (target, base, amount));
        repaint();
    }

    void paintOverChildren (juce::Graphics& g) override
    {
        const bool pick = armed && target != MNone;
        if (! modOn && ! pick) return;
        const auto b = slider.getBounds().toFloat().reduced (3.0f);
        const float r = juce::jmin (b.getWidth(), b.getHeight()) * 0.5f;
        const auto c = b.getCentre();
        const auto rp = slider.getRotaryParameters();
        const float a0 = rp.startAngleRadians, a1 = rp.endAngleRadians;
        if (pick)
        {
            g.setColour (juce::Colours::white.withAlpha (0.85f));
            g.drawEllipse (c.x - r - 2.0f, c.y - r - 2.0f, 2.0f * r + 4.0f, 2.0f * r + 4.0f, 1.2f);
        }
        if (modOn)
        {
            const float rr = r - 5.5f;
            juce::Path arc;
            arc.addCentredArc (c.x, c.y, rr, rr, 0.0f, a0 + juce::jmin (modLo, modHi) * (a1 - a0), a0 + juce::jmax (modLo, modHi) * (a1 - a0), true);
            g.setColour (modCol.withAlpha (0.8f));
            g.strokePath (arc, juce::PathStrokeType (2.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            const float a = a0 + modCur * (a1 - a0);
            g.setColour (modCol.brighter (0.4f));
            g.fillEllipse (c.x + rr * std::sin (a) - 3.0f, c.y - rr * std::cos (a) - 3.0f, 6.0f, 6.0f);
        }
    }

    juce::String name, paramId;
    SnapSlider slider;
    juce::Label label, value;
    std::unique_ptr<juce::TextEditor> entry;
    juce::String prefill;
    bool showing = false;
    int target = MNone, track = -1;          // 這顆旋鈕是 LFO 的哪個去處（介面建好之後才填）
    bool armed = false, modOn = false;
    float modLo = 0.0f, modHi = 0.0f, modCur = 0.0f;
    juce::Colour modCol;
    std::function<void (Knob&, bool)> onPick;
    std::unique_ptr<APVTS::SliderAttachment> att;
};

// Hz ｜ Sync 兩顆並排的鈕（一個參數：開 = 跟拍子，關 = 自己跑，單位 Hz）
struct ModeSwitch : juce::Component
{
    ModeSwitch (APVTS& s, const juce::String& id) : att (*s.getParameter (id), [this] (float v) { set (v > 0.5f); })
    {
        hz.setButtonText ("Hz");
        sync.setButtonText ("Sync");
        hz.setConnectedEdges (juce::Button::ConnectedOnRight);
        sync.setConnectedEdges (juce::Button::ConnectedOnLeft);
        hz.onClick = [this] { att.setValueAsCompleteGesture (0.0f); };
        sync.onClick = [this] { att.setValueAsCompleteGesture (1.0f); };
        addAndMakeVisible (hz);
        addAndMakeVisible (sync);
        att.sendInitialUpdate();
    }

    void set (bool on)
    {
        isSync = on;
        hz.setToggleState (! on, juce::dontSendNotification);
        sync.setToggleState (on, juce::dontSendNotification);
    }

    void resized() override
    {
        auto r = getLocalBounds();
        hz.setBounds (r.removeFromLeft (r.getWidth() * 2 / 5));
        sync.setBounds (r);
    }

    bool isSync = true;
    juce::TextButton hz, sync;
    juce::ParameterAttachment att;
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

// S。點 = 只聽這一條（別條的 S 自動熄掉），再點 = 放開；Cmd-點 = 加上這一條一起聽。跟 Live 一樣
struct SoloButton : Toggle
{
    SoloButton (NongProcessor& p, int t) : Toggle (p.apvts, ids::tr (t, "solo"), "S", juce::Colour (0xff5aa0d8)), proc (p), track (t) {}
    void clicked (const juce::ModifierKeys& m) override
    {
        Toggle::clicked (m);
        if (! getToggleState() || m.isCommandDown()) return;
        for (int t = 0; t < kTracks; ++t)
            if (auto* prm = proc.apvts.getParameter (ids::tr (t, "solo")); t != track && prm->getValue() > 0.5f) prm->setValueNotifyingHost (0.0f);
    }
    NongProcessor& proc;
    int track;
};

// IN。右上角的點 = 有 Nong Send 指著這一軌，越亮聲音越大
struct InButton : Toggle
{
    using Toggle::Toggle;
    void show (float level)
    {
        const int s = level < 0.0f ? -1 : juce::jlimit (0, 10, (int) std::lround ((juce::Decibels::gainToDecibels (level, -60.0f) + 60.0f) / 5.0f));
        if (s != shown) { shown = s; repaint(); }
    }
    void paintOverChildren (juce::Graphics& g) override
    {
        if (shown < 0) return;
        const auto c = juce::Rectangle<float> ((float) getWidth() - 10.0f, 2.0f, 7.0f, 7.0f);
        g.setColour (kBg); g.fillEllipse (c.expanded (1.0f));
        const auto lit = getToggleState() ? juce::Colours::white : findColour (juce::TextButton::buttonOnColourId);
        g.setColour (lit.withAlpha (0.3f + 0.07f * (float) shown)); g.fillEllipse (c);
    }
    int shown = -1;
};

// 帶子的鈕。FREEZE 著的時候點它 = 放開 FREEZE（不然點了看起來沒反應，之後還會莫名其妙鎖著）
struct TapeButton : Toggle
{
    using Toggle::Toggle;
    std::function<bool()> onFrozen;
    void mouseDown (const juce::MouseEvent& e) override { eaten = onFrozen && onFrozen(); if (! eaten) Toggle::mouseDown (e); }
    void mouseUp (const juce::MouseEvent& e) override { if (! eaten) Toggle::mouseUp (e); eaten = false; }
    bool eaten = false;
};

// 播放／暫停。亮綠 = 在跑；紅 = 停住了（沒聲音時一眼看得出是不是暫停）
struct PlayButton : juce::Button
{
    explicit PlayButton (NongProcessor& p) : juce::Button ("play"), proc (p)
    {
        setTooltip ("Follows Live: Live stops = Nong goes silent, Live plays = Nong plays. Click = just this Nong: play it on its own while Live is stopped, or pause it while Live is playing. The next time Live starts or stops, it follows again");
        onClick = [this] { proc.setRunning (! proc.isRunning()); tick(); };
        tick();
    }

    void tick()
    {
        const auto text = proc.isRunning() ? "Playing" : proc.hostStopped() ? "Live stopped" : "Paused";
        if (say != text || getToggleState() != proc.isRunning()) { say = text; setToggleState (proc.isRunning(), juce::dontSendNotification); repaint(); }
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
        g.drawFittedText (say, b.toNearestInt().withTrimmedRight (3), juce::Justification::centredLeft, 1, 0.8f);
    }

    NongProcessor& proc;
    juce::String say;
};

// 獨立版的空白鍵。掛在整個視窗上，所以不管剛剛點的是哪個旋鈕都收得到。
struct SpaceKey : juce::KeyListener
{
    bool keyPressed (const juce::KeyPress& k, juce::Component*) override
    {
        if (k != juce::KeyPress::spaceKey || proc == nullptr) return false;
        proc->setRunning (! proc->isRunning());
        return true;
    }

    NongProcessor* proc = nullptr;
};

// ---------- 每軌的濾波器 ----------
// 一個點：左右 = 頻率；上下 = 增益（鐘形、架式）或 Q（切、凹口）。Alt 上下拖 = Q。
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
            g.drawText ("Filter off", a.translated (0.0f, -7.0f), juce::Justification::centred);
            g.setColour (kDim.withAlpha (0.6f));
            g.drawText ("click to choose", a.translated (0.0f, 8.0f), juce::Justification::centred);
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
        juce::Component::SafePointer<FilterPad> safe (this);
        m.showMenuAsync ({}, [safe] (int r)
        {
            if (safe == nullptr || r <= 0) return;
            auto* p = safe->pType; p->beginChangeGesture(); setParam (p, r - 1); p->endChangeGesture();
        });
    }

    // 從點現在的位置開始拖：點在面板哪裡都一樣，不會一碰就跳過去
    void apply (const juce::MouseEvent& e)
    {
        const auto d = e.position - e.mouseDownPosition;
        if (e.mods.isAltDown())
        {
            setParam (pQ, juce::jlimit (0.1, 18.0, startQ * std::exp (-(double) d.y * 0.02)));
            return;
        }
        if (d.x != 0.0f || moved) setParam (pFreq, hzAt (xOf (startHz) + d.x));
        const bool byGain = usesGain (type());
        if (d.y != 0.0f || moved)
        {
            const double db = dbAt (yOf (byGain ? startGain : 20.0 * std::log10 (startQ)) + d.y);
            if (byGain) setParam (pGain, juce::jlimit (-15.0, 15.0, db));
            else setParam (pQ, juce::jlimit (0.1, 18.0, std::pow (10.0, db / 20.0)));
        }
        moved = true;
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        dragging = moved = false;
        picking = proc.mapLfo >= 0;   // 有一格在等：點一下沒拖 = 推濾波頻率；拖 = 照常
        if (e.mods.isPopupMenu() || (type() == FiltOff && ! picking)) { picking = false; menu(); return; }
        if (type() == FiltOff) return;
        dragging = true;
        startQ = getParam (pQ); startHz = getParam (pFreq); startGain = getParam (pGain);
        for (auto* p : { pFreq, pQ, pGain }) p->beginChangeGesture();
    }

    void mouseDrag (const juce::MouseEvent& e) override { if (dragging && (moved || e.getDistanceFromDragStart() >= 3)) apply (e); }

    void mouseUp (const juce::MouseEvent& e) override
    {
        if (picking && ! moved && e.getDistanceFromDragStart() < 4) proc.assignMod (MFiltFreq, e.mods.isAltDown() ? track : -1);
        picking = false;
        if (dragging) for (auto* p : { pFreq, pQ, pGain }) p->endChangeGesture();
        dragging = false;
    }

    NongProcessor& proc;
    int track;
    juce::Colour col;
    juce::RangedAudioParameter* pType = nullptr, *pFreq = nullptr, *pQ = nullptr, *pGain = nullptr;
    double startQ = 0.71, startHz = 1000.0, startGain = 0.0;
    bool dragging = false, moved = false, picking = false;
};

// 壓平現在推了幾 dB（關著 = 不寫）
void showPush (juce::Label& l, NongProcessor& p, int track, bool on)
{
    const int db = juce::roundToInt (p.engine.view.levelDb[track].load());
    const auto text = ! on ? juce::String() : (db > 0 ? "+" : "") + juce::String (db) + " dB";
    if (l.getText() != text) l.setText (text, juce::dontSendNotification);
}

// ---------- 一條軌道 ----------

struct Lane : juce::Component, juce::FileDragAndDropTarget
{
    Lane (NongProcessor& p, int trackIn) : proc (p), track (trackIn), col (trackColour (trackIn)),
        mute (p.apvts, ids::tr (trackIn, "mute"), "M", juce::Colour (0xffd9655b)), solo (p, trackIn),
        liveBtn (p.apvts, ids::tr (trackIn, "live"), "IN", trackColour (trackIn)), pad (p, trackIn),
        rec (p.apvts, "recOn", "LIVE", kRec), quant (p.apvts, "recQuant", "BAR", juce::Colour (0xffd8d8d8)), level (p.apvts, ids::tr (trackIn, "lvl"), "LEVEL", trackColour (trackIn))
    {
        quant.setTooltip ("On: a lock waits for the next bar line, so the loop starts on a bar. Off: locks the instant you click");
        addChildComponent (quant);
        // 錄音帶的兩個控制（四條軌道共用同一卷，所以每條 Audio In 的軌道上都是同一顆）
        if (auto* c = dynamic_cast<juce::AudioParameterChoice*> (p.apvts.getParameter ("recBars")))
            for (int k = 0; k < c->choices.size(); ++k) bars.addItem (c->choices[k] + (k < 3 ? " bar" : " bars"), k + 1);
        barsAtt = std::make_unique<APVTS::ComboBoxAttachment> (p.apvts, "recBars", bars);
        rec.setTooltip ("LIVE = you are changing the sound coming in right now. Click to LOCK: nothing new gets in, you play with the last bars it heard. Click again: straight back to now (MIDI C#4 = tap, C4 = hold)");
        rec.onFrozen = [this]
        {
            if (! proc.frozen()) return false;
            if (auto* f = proc.apvts.getParameter ("freeze")) f->setValueNotifyingHost (0.0f);
            return true;
        };
        bars.setTooltip ("How many bars the tape holds (takes effect while recording)");
        addChildComponent (rec);
        addChildComponent (bars);
        for (auto* b : { &linkBtn, &snapBtn }) { b->setClickingTogglesState (true); addAndMakeVisible (b); }
        linkBtn.setButtonText ("LINK"); snapBtn.setButtonText ("SNAP");
        linkBtn.setTooltip ("Link: moving or resizing the window on one track moves all four by the same amount");
        snapBtn.setTooltip ("Snap: the window's edges land on beats of Live's tempo (counted from the start of the file or tape)");
        linkBtn.onClick = [this] { proc.winLink = linkBtn.getToggleState(); proc.touched(); };
        snapBtn.onClick = [this] { proc.winSnap = snapBtn.getToggleState(); proc.touched(); };
        // 每隔多久從窗的開頭重播
        if (auto* c = dynamic_cast<juce::AudioParameterChoice*> (p.apvts.getParameter (ids::tr (track, "retrig")))) retrig.addItemList (c->choices, 1);
        retrigAtt = std::make_unique<APVTS::ComboBoxAttachment> (p.apvts, ids::tr (track, "retrig"), retrig);
        retrig.setTooltip ("Retrig: Loop = plays to the end of the window, then wraps (the wrap ignores the beat). 1/16 ... 8 bars = jumps back to the start of the window on that grid of Live's tempo. Free = every so many ms (the box on the left)");
        retrigMs.setSliderStyle (juce::Slider::LinearBar);
        calmBar (retrigMs, 250);
        retrigMs.setColour (juce::Slider::trackColourId, juce::Colours::transparentBlack);
        retrigMs.setTooltip ("Free retrig: how many ms before it jumps back to the start of the window. Drag, or double-click to type");
        retrigMsAtt = std::make_unique<APVTS::SliderAttachment> (p.apvts, ids::tr (track, "retrigMs"), retrigMs);
        retrigMs.setNumDecimalPlacesToDisplay (0);
        addChildComponent (retrig); addChildComponent (retrigMs);
        addAndMakeVisible (pad);
        addAndMakeVisible (liveBtn);
        liveBtn.setTooltip ("Audio In: this track plays sound from Live instead of a file. If a Nong Send points at this track (dot on this button), it plays that Live track; otherwise the audio routed into Nong itself");
        mute.setTooltip ("Mute: this track leaves the handoff, the others share its part");
        solo.setTooltip ("Solo: only this track, at full level all the time (nobody to hand over to). Click again to let go; Cmd-click adds this track to the ones already soloed. Works on a muted track too");
        addAndMakeVisible (solo);
        pStart = p.apvts.getParameter (ids::tr (track, "start"));
        pLen = p.apvts.getParameter (ids::tr (track, "length"));
        addAndMakeVisible (mute);

        auto knob = [&] (const char* id, const char* name) { knobs.add (new Knob (p.apvts, ids::tr (track, id), u8 (name), col)); addAndMakeVisible (knobs.getLast()); };
        knob ("gain", "Volume"); knob ("pan", "Pan"); knob ("pitch", "Pitch"); knob ("speed", "Speed"); knob ("count", "Count"); knob ("phase", "Phase");
        filtType = std::make_unique<Choice> (p.apvts, ids::tr (track, "filtType"), "Filter");
        addAndMakeVisible (*filtType);
        // 長出新頻率的效果器：把窄的素材撐開再丟進混合
        fxType = std::make_unique<Choice> (p.apvts, ids::tr (track, "fxType"), "Colour");
        addAndMakeVisible (*fxType);
        fxType->box.setTooltip ("Adds new frequencies to this track before the filter and the handoff, so a narrow sound has something to give in every band. Drive / Fold = harmonics, Octave = an octave up, Sub = an octave down, Shift = the whole spectrum moved up by a fixed Hz, Ring = ring modulation");
        knob ("fxAmt", "Amount"); knob ("fxMix", "Mix");
        // 效果：這裡放最常碰的（壓平的開關、延遲和空間各一顆），其他的在下面 FX 那一頁
        knob ("dlyMix", "Delay"); knob ("revMix", "Reverb");
        knobs[8]->slider.setTooltip ("Delay on this track. 0 = off, 100 % = only the echoes. Note / Feedback are on the FX page. Turning it down stops feeding it; what is already in there rings out");
        knobs[9]->slider.setTooltip ("How far this track sits in the room. All four share one room, so they sound like one place. Decay / Tone are on the FX page");
        addAndMakeVisible (level);
        level.setTooltip ("Evens out a sound that jumps between loud and quiet: quiet parts come up, loud parts are held down. How strongly = Amount on the FX page");
        push.setJustificationType (juce::Justification::centred);
        push.setInterceptsMouseClicks (false, false);
        addAndMakeVisible (push);
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (4);
        auto left = r.removeFromLeft (44);
        auto ms = left.removeFromBottom (22).reduced (1, 0);
        mute.setBounds (ms.removeFromLeft (20));
        solo.setBounds (ms.removeFromRight (20));
        left.removeFromBottom (4);
        liveBtn.setBounds (left.removeFromBottom (22).reduced (1, 0));
        pad.setBounds (r.removeFromRight (132).reduced (0, 1));
        auto right = r.removeFromRight (682);
        wave = r.reduced (4, 0);
        ruler = wave.removeFromTop (9);
        auto tools = wave.reduced (5, 4).removeFromTop (18).removeFromRight (196);
        bars.setBounds (tools.removeFromRight (76));
        tools.removeFromRight (4);
        quant.setBounds (tools.removeFromRight (40));
        tools.removeFromRight (4);
        rec.setBounds (tools);
        auto more = wave.reduced (5, 4).removeFromTop (18).withTrimmedRight (200).removeFromRight (88);
        snapBtn.setBounds (more.removeFromRight (42));
        more.removeFromRight (4);
        linkBtn.setBounds (more);
        auto rt = wave.reduced (5, 4).removeFromBottom (18).withTrimmedRight (92).removeFromRight (150);
        retrig.setBounds (rt.removeFromRight (72));
        rt.removeFromRight (4);
        retrigMs.setBounds (rt);

        // 一排：這條軌道自己的六顆，最右邊是濾波器的種類（緊貼著濾波器面板）。LFO 在下面那一條，四軌共用。
        auto lv = right.removeFromLeft (52).withSizeKeepingCentre (48, 42);
        level.setBounds (lv.removeFromTop (26));
        push.setBounds (lv);
        const int w = 52, wf = 50;
        for (int k = 0; k < 6; ++k) knobs[k]->setBounds (right.removeFromLeft (w).reduced (1, 1));
        fxType->setBounds (right.removeFromLeft (wf + 6));
        for (int k = 6; k < 10; ++k) knobs[k]->setBounds (right.removeFromLeft (wf).reduced (1, 1));
        filtType->setBounds (right);
    }

    void tick()
    {
        const bool live = proc.isLive (track);
        const bool any = hasContent();
        if (auto s = proc.getSample (track); s != nullptr && s->id != shownId) { shownId = s->id; viewA = 0.0; viewB = 1.0; }   // 換了檔：從頭看整個檔
        showPush (push, proc, track, level.getToggleState());
        linkBtn.setVisible (any); snapBtn.setVisible (any);
        liveBtn.show (proc.sendLevel[track].load());
        retrig.setVisible (any); retrigMs.setVisible (any && retrig.getSelectedItemIndex() == 9);
        if (linkBtn.getToggleState() != proc.winLink) linkBtn.setToggleState (proc.winLink, juce::dontSendNotification);
        if (snapBtn.getToggleState() != proc.winSnap) snapBtn.setToggleState (proc.winSnap, juce::dontSendNotification);
        rec.setVisible (live);
        bars.setVisible (live);
        quant.setVisible (live);
        // 紅 = 正在收音、藍 = FREEZE、黃 = 鎖住。顏色跟著真的狀態走，不是跟著開關
        const bool wants = rec.getToggleState(), taking = proc.engine.view.liveRec.load() || proc.engine.view.tapeGen.load() == 0;
        const bool ice = wants && proc.frozen();
        const auto text = proc.engine.view.liveWait.load() ? "WAIT" : ice ? "FROZEN" : wants && taking ? "LIVE" : "LOCKED";
        if (rec.getButtonText() != text) rec.setButtonText (text);
        const auto onCol = ice ? kFrozen : taking ? kRec : kLocked;
        if (rec.findColour (juce::TextButton::buttonOnColourId) != onCol) rec.setColour (juce::TextButton::buttonOnColourId, onCol);
        const auto off = live && locked() ? kLocked : getLookAndFeel().findColour (juce::TextButton::buttonColourId);
        if (rec.findColour (juce::TextButton::buttonColourId) != off)
        {
            rec.setColour (juce::TextButton::buttonColourId, off);
            rec.setColour (juce::TextButton::textColourOffId, live && locked() ? kBg : getLookAndFeel().findColour (juce::TextButton::textColourOffId));
        }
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
        cachedId = s.id; cA = viewA; cB = viewB;
    }

    void paint (juce::Graphics& g) override
    {
        g.setColour (kPanel);
        g.fillRoundedRectangle (getLocalBounds().toFloat().reduced (1.0f), 5.0f);

        // 左邊：軌道編號，亮度跟著音量
        const float lvl = juce::jlimit (0.0f, 1.0f, proc.engine.view.level[track].load() * 3.0f);
        g.setColour (col.withAlpha (0.35f + 0.65f * lvl));
        g.setFont (juce::Font (juce::FontOptions (20.0f, juce::Font::bold)));
        g.drawText (juce::String (track + 1), 4, 6, 44, 26, juce::Justification::centred);

        g.setColour (dropping ? col.withAlpha (0.18f) : kWaveBg);
        g.fillRoundedRectangle (wave.toFloat(), 4.0f);

        paintContent (g);
        if (hasContent() && proc.silenced (track)) { g.setColour (kWaveBg.withAlpha (0.6f)); g.fillRect (wave); }   // 被 M 或別條的 S 關掉：波形變暗
        // 剛剛丟進來的檔怎麼了（讀不了、或是 IN 開著所以還聽不到）：蓋在最上面，幾秒就消失
        if (const auto say = proc.noteFor (track); say.isNotEmpty())
        {
            g.setFont (juce::Font (juce::FontOptions (13.0f, juce::Font::bold)));
            const auto r = wave.withSizeKeepingCentre (juce::jmin (wave.getWidth() - 12, 470), 24);
            g.setColour (kText); g.fillRoundedRectangle (r.toFloat(), 4.0f);
            g.setColour (kBg); g.drawFittedText (say, r.reduced (8, 0), juce::Justification::centred, 1, 0.75f);
        }
    }

    void paintContent (juce::Graphics& g)
    {
        auto sample = proc.getSample (track);
        const bool live = proc.isLive (track);
        g.setFont (juce::Font (juce::FontOptions (13.0f)));
        if (! live && sample == nullptr)
        {
            const auto miss = proc.getMissingPath (track);
            if (proc.isLoading (track)) { g.setColour (kDim); g.drawText ("Loading...", wave, juce::Justification::centred); }
            else if (miss.isNotEmpty()) { g.setColour (juce::Colour (0xffe05a4f)); g.drawText ("Missing: " + miss, wave.reduced (8), juce::Justification::centred); }
            else { g.setColour (kDim); g.drawText (proc.sendLevel[track].load() >= 0.0f ? "Nong Send is connected: press IN" : "Drop an audio file here (or double-click)   /   press IN to use audio from Live", wave, juce::Justification::centred); }
            return;
        }

        if (live)
        {
            // 錄音帶：最近這幾小節，右邊 = 最新。在錄的時候一直往左流，鎖住就停在那裡。
            const auto& lv = proc.engine.view;
            const int per = kLiveLen / kLiveCols;
            const int tape = proc.tapeOf (track);
            const long long newest = lv.liveWritten.load() / per, oldest = (lv.tapeFrom[tape].load() + per - 1) / per;
            const double spanCols = juce::jmax (1.0, (double) lv.liveSpan.load() / per);
            const float mid = (float) wave.getCentreY(), sc = 0.9f * wave.getHeight() * 0.5f;
            g.setColour (col.withAlpha (0.75f));
            for (int x = 0; x < wave.getWidth(); ++x)
            {
                const double n0 = viewA + (viewB - viewA) * x / wave.getWidth(), n1 = viewA + (viewB - viewA) * (x + 1) / wave.getWidth();
                const long long c0 = newest - (long long) std::ceil ((1.0 - n0) * spanCols);
                const long long c1 = juce::jlimit (c0, c0 + 64, newest - 1 - (long long) ((1.0 - n1) * spanCols));
                float lo = 1.0f, hi = -1.0f;
                for (long long c = c0; c <= c1; ++c)
                    if (c >= oldest && c < newest) { lo = juce::jmin (lo, lv.liveMn[tape][c & (kLiveCols - 1)]); hi = juce::jmax (hi, lv.liveMx[tape][c & (kLiveCols - 1)]); }
                if (hi < lo) continue;
                lo = juce::jlimit (-1.0f, 1.0f, lo); hi = juce::jlimit (-1.0f, 1.0f, hi);
                g.drawVerticalLine (wave.getX() + x, mid - hi * sc, juce::jmax (mid - lo * sc, mid - hi * sc + 1.0f));
            }
        }
        else
        {
            if (cachedId != sample->id || cA != viewA || cB != viewB || waveImg.getWidth() != wave.getWidth() || waveImg.getHeight() != wave.getHeight())
                renderWave (*sample);
            g.drawImageAt (waveImg, wave.getX(), wave.getY());
        }

        // cue 的尺：點一下 = cue 放在那裡，這條立刻從那裡播
        {
            g.setColour (kWaveBg.brighter (0.12f));
            g.fillRect (ruler.withTrimmedBottom (1));
            const float cp = proc.cuePos[track].load();
            if (cp >= 0.0f && cp >= viewA && cp <= viewB)
            {
                const float cx = xOf (cp);
                juce::Path tri; tri.addTriangle (cx - 5.0f, (float) ruler.getY(), cx + 5.0f, (float) ruler.getY(), cx, (float) ruler.getBottom());
                g.setColour (juce::Colours::white); g.fillPath (tri);
                g.setColour (juce::Colours::white.withAlpha (0.55f));
                for (float y = (float) wave.getY(); y < (float) wave.getBottom(); y += 5.0f) g.fillRect (cx - 0.5f, y, 1.0f, 3.0f);
            }
            else if (cp < 0.0f && hasContent())
            {
                g.setColour (kDim.withAlpha (0.7f)); g.setFont (juce::Font (juce::FontOptions (8.0f)));
                g.drawText ("CUE: click here", ruler.withTrimmedLeft (4), juce::Justification::centredLeft);
            }
        }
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

        // 鎖住：整條框起來，站遠也看得出來
        const bool ice = live && locked() && proc.frozen() && rec.getToggleState();   // 停住是因為 FREEZE，不是你鎖的
        if (live && locked()) { g.setColour (ice ? kFrozen : kLocked); g.drawRect (wave.toFloat(), 2.0f); }

        // 檔名與長度
        g.setFont (juce::Font (juce::FontOptions (11.0f)));
        if (live)
        {
            const double sr = proc.getSampleRate() > 1000.0 ? proc.getSampleRate() : 48000.0, secs = (double) v.liveSpan.load() / sr;
            const bool recNow = v.liveRec.load();
            const int tape = proc.tapeOf (track);
            const juce::String from (tape > 0 ? "SEND  " : "AUDIO IN  ");
            g.setColour (kText.withAlpha (0.85f));
            g.drawText (from + (recNow ? (v.liveWait.load() ? "(locking at the next bar...)" : "LIVE  (right edge = now)")
                               : ice ? juce::String ("FROZEN  (FREEZE is on)")
                               : proc.tapeSaved (tape) ? "LOCKED  (saved as " + proc.tapeFileName (tape) + ")" : juce::String ("LOCKED  (will be saved when you save the set)")),
                        wave.reduced (6, 3), juce::Justification::topLeft);
            g.setColour (kDim);
            g.drawText ("tape " + juce::String (secs, 1) + " s   window " + juce::String (ln * secs, ln * secs < 10.0 ? 2 : 1) + " s, ends "
                        + juce::String (juce::jmax (0.0, 1.0 - st - ln) * secs, 2) + (recNow ? " s ago" : " s before the end"), wave.reduced (6, 3), juce::Justification::bottomLeft);
            paintMem (g);
            return;
        }
        const double secs = sample->buf.getNumSamples() / sample->sampleRate;
        g.setColour (kText.withAlpha (0.85f));
        g.drawText (sample->file.getFileNameWithoutExtension(), wave.reduced (6, 3), juce::Justification::topLeft);
        g.setColour (kDim);
        g.drawText (juce::String::formatted ("%d:%02d", (int) secs / 60, (int) secs % 60) + "   window " + juce::String (ln * secs, ln * secs < 10.0 ? 2 : 1) + " s"
                        + (proc.engine.view.skipping[track].load() ? "   (fades skipped)" : ""),
                    wave.reduced (6, 3), juce::Justification::bottomLeft);
        paintMem (g);
    }

    void paintMem (juce::Graphics& g)
    {
        g.setFont (juce::Font (juce::FontOptions (10.0f, juce::Font::bold)));
        for (int k = 0; k < 4; ++k)
        {
            const auto r = memRect (k).toFloat();
            const bool used = proc.winMem[track][memAt (k)][0] >= 0.0f;
            g.setColour (used ? col.withAlpha (0.85f) : kBg.withAlpha (0.6f));
            g.fillRoundedRectangle (r, 3.0f);
            g.setColour (used ? kBg : kDim);
            g.drawText (juce::String::charToString ((juce::juce_wchar) ('A' + k)), r, juce::Justification::centred);
        }
    }

    // ----- 滑鼠 -----
    enum Drag { None, Move, Left, Right, Draw, Cue };
    bool locked() const { return ! proc.engine.view.liveRec.load() && proc.engine.view.tapeGen.load() > 0; }
    bool hasContent() const { return proc.isLive (track) || proc.getSample (track) != nullptr; }

    // 一拍在這條軌道上佔多少（0..1）。算不出來 = 0
    double beatNorm() const
    {
        double secs = 0.0;
        if (proc.isLive (track)) secs = (double) proc.engine.view.liveSpan.load() / juce::jmax (1.0, proc.sampleRateNow());
        else if (auto s = proc.getSample (track)) secs = s->buf.getNumSamples() / s->sampleRate;
        return secs > 0.0 ? 60.0 / juce::jmax (20.0, (double) proc.bpmNow.load()) / secs : 0.0;
    }

    void setWindow (double start, double len, bool snapStart = true, bool snapEnd = true)
    {
        len = juce::jlimit (0.0005, 1.0, len);
        start = juce::jlimit (0.0, 1.0 - len, start);
        if (const double b = beatNorm(); proc.winSnap && b > 0.0)
        {   // 吸附：畫面上一拍太窄就吸整小節，夠寬就吸到十六分音符
            const double px = b / (viewB - viewA) * wave.getWidth();
            const double grid = px < 6.0 ? b * 4.0 : px > 120.0 ? b * 0.25 : b;
            double end = start + len;
            if (snapStart) start = std::round (start / grid) * grid;
            if (snapEnd) end = std::round (end / grid) * grid;
            if (snapStart && ! snapEnd) end = start + len;          // 整個搬：長度不變
            len = juce::jlimit (juce::jmin (grid, 1.0), 1.0, end - start);
            start = juce::jlimit (0.0, 1.0 - len, start);
        }
        if (proc.winLink && ! holding) hold();
        setParam (pLen, len);
        setParam (pStart, start);
        if (proc.winLink)   // 連動：其他三條搬一樣多、長度變一樣的倍數。從按下去那一刻的位置算，撞到頭再拖回來相對位置還在
            for (int t = 0; t < kTracks; ++t)
            {
                if (t == track || proc.windowPinned (t) || ! (proc.isLive (t) || proc.getSample (t) != nullptr)) continue;   // 正在收音的那條不跟著搬
                const double nl = juce::jlimit (0.0005, 1.0, heldLen[t] * len / juce::jmax (1.0e-6, heldLen[track]));
                setParam (proc.apvts.getParameter (ids::tr (t, "length")), nl);
                setParam (proc.apvts.getParameter (ids::tr (t, "start")), juce::jlimit (0.0, 1.0 - nl, heldStart[t] + start - heldStart[track]));
            }
    }

    // 記下四條的窗現在在哪（LINK 拖動時的起點）
    void hold()
    {
        for (int t = 0; t < kTracks; ++t) { heldStart[t] = getParam (proc.apvts.getParameter (ids::tr (t, "start"))); heldLen[t] = getParam (proc.apvts.getParameter (ids::tr (t, "length"))); }
    }

    // 記憶點：波形右下角四個小格。點 = 跳過去；Shift-點 = 把現在的窗存進去；Alt-點 = 清掉
    int memAt (int k) const { return k + (proc.isLive (track) ? 4 : 0); }   // 音檔和 Audio In 各有自己的 A–D
    juce::Rectangle<int> memRect (int k) const { return { wave.getRight() - 6 - (4 - k) * 20, wave.getBottom() - 20, 17, 15 }; }

    void mouseMove (const juce::MouseEvent& e) override
    {
        if (! wave.contains (e.getPosition()) || ! hasContent()) { setMouseCursor (juce::MouseCursor::NormalCursor); return; }
        const double st = getParam (pStart), ln = getParam (pLen);
        const float x = (float) e.x;
        if (std::abs (x - xOf (st)) < 6.0f || std::abs (x - xOf (st + ln)) < 6.0f) setMouseCursor (juce::MouseCursor::LeftRightResizeCursor);
        else setMouseCursor (juce::MouseCursor::DraggingHandCursor);
    }

    // 點尺：cue 放在那裡（在窗外的話，窗跟著搬過去），這條立刻從那裡播。Alt-點 = 拿掉 cue
    void setCue (const juce::MouseEvent& e)
    {
        if (e.mods.isAltDown()) { proc.cuePos[track] = -1.0f; proc.cueAt[track] = 0.0; proc.cueSerial[track].fetch_add (1); proc.touched(); repaint(); return; }
        const double n = juce::jlimit (0.0, 1.0, normAt ((float) e.x)), st = getParam (pStart), ln = getParam (pLen);
        if (n < st || n > st + ln) { const bool sn = proc.winSnap; proc.winSnap = false; setWindow (juce::jlimit (0.0, 1.0 - ln, n), ln); proc.winSnap = sn; }
        proc.cuePos[track] = (float) n;
        proc.cueTrack (track);
        proc.touched();
        repaint();
    }

    // 有一格 LFO 在等：點一下沒拖 = 推窗的位置（按著 Shift = 推窗的長度）；拖 = 照常拉窗
    void mouseDown (const juce::MouseEvent& e) override
    {
        picking = proc.mapLfo >= 0 && ! e.mods.isPopupMenu() && (wave.contains (e.getPosition()) || ruler.contains (e.getPosition()));
        if (! picking) press (e);
    }

    void press (const juce::MouseEvent& e)
    {
        drag = None;
        if (ruler.contains (e.getPosition()) && hasContent() && ! e.mods.isPopupMenu()) { drag = Cue; setCue (e); return; }
        if (! wave.contains (e.getPosition())) return;
        if (e.mods.isPopupMenu()) { menu(); return; }
        if (! hasContent()) return;
        for (int k = 0; k < 4; ++k)
            if (memRect (k).contains (e.getPosition()))
            {
                auto& m = proc.winMem[track][memAt (k)];
                if (e.mods.isAltDown()) m[0] = -1.0f;
                else if (e.mods.isShiftDown() || m[0] < 0.0f) { m[0] = (float) getParam (pStart); m[1] = (float) getParam (pLen); }
                else { const bool sn = proc.winSnap; proc.winSnap = false; setWindow (m[0], m[1]); proc.winSnap = sn; }
                proc.touched();
                repaint();
                return;
            }

        const double st = getParam (pStart), ln = getParam (pLen), n = normAt ((float) e.x);
        const float x = (float) e.x;
        pStart->beginChangeGesture();
        pLen->beginChangeGesture();
        hold(); holding = true;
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
        if (picking)
        {
            if (e.getDistanceFromDragStart() < 4) return;
            picking = false;
            press (e.withNewPosition (e.mouseDownPosition));
        }
        if (drag == None) return;
        if (drag == Cue) { if (! e.mods.isAltDown()) setCue (e); return; }
        const double n = juce::jlimit (0.0, 1.0, normAt ((float) e.x)), ln = getParam (pLen);
        if (drag == Move) setWindow (n - anchor, ln, true, false);
        else if (drag == Left) { const double s = juce::jmin (n, anchor - 0.0005); setWindow (s, anchor - s); }
        else if (drag == Right) setWindow (anchor, n - anchor);
        else if (drag == Draw) setWindow (juce::jmin (n, anchor), std::abs (n - anchor));
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        if (picking) { picking = false; proc.assignMod (e.mods.isShiftDown() ? MLength : MStart, e.mods.isAltDown() ? track : -1); return; }
        if (drag != None && drag != Cue) { pStart->endChangeGesture(); pLen->endChangeGesture(); }
        holding = false;
        drag = None;
    }

    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        if (wave.contains (e.getPosition()) && ! hasContent()) choose();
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
        m.addItem (1, "Choose audio file...");
        m.addItem (2, "Show whole file");
        m.addItem (3, "Zoom to window", hasContent());
        if (proc.hasOwnFades (track)) m.addItem (5, "Loop without the file's own fade in / out", true, proc.skipFades[track].load());
        m.addItem (4, "Clear this track", proc.getSample (track) != nullptr);
        juce::Component::SafePointer<Lane> safe (this);   // 選單開著時視窗可能已經關了
        m.showMenuAsync ({}, [safe] (int r) { if (safe != nullptr) safe->pick (r); });
    }

    void pick (int r)
    {
        if (r == 1) choose();
        else if (r == 2) { viewA = 0.0; viewB = 1.0; }
        else if (r == 3)
        {
            const double st = getParam (pStart), ln = getParam (pLen), pad = ln * 0.5;
            viewA = juce::jmax (0.0, st - pad); viewB = juce::jmin (1.0, st + ln + pad);
        }
        else if (r == 4) proc.emptyTrack (track);
        else if (r == 5) proc.setSkipFades (track, ! proc.skipFades[track].load());
        repaint();
    }

    void choose()
    {
        chooser = std::make_unique<juce::FileChooser> ("Choose audio file", lastDir(), "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.m4a;*.ogg");
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles, [safe = juce::Component::SafePointer<Lane> (this)] (const juce::FileChooser& fc)
        {
            const auto f = fc.getResult();
            if (safe != nullptr && f.existsAsFile()) { lastDir() = f.getParentDirectory(); safe->proc.openFile (safe->track, f); safe->repaint(); }
        });
    }

    static juce::File& lastDir() { static juce::File d; return d; }

    bool isInterestedInFileDrag (const juce::StringArray&) override { return true; }
    void fileDragEnter (const juce::StringArray&, int, int) override { dropping = true; repaint(); }
    void fileDragExit (const juce::StringArray&) override { dropping = false; repaint(); }
    void filesDropped (const juce::StringArray& files, int, int) override
    {
        dropping = false;
        // 一次丟好幾個：從這一條開始往下放，一條一個
        NongProcessor::Action act (proc, files.size() > 1 ? "Load " + juce::String (juce::jmin (files.size(), kTracks - track)) + " files" : juce::String ("Load ") + juce::File (files[0]).getFileName());
        for (int k = 0; k < files.size() && track + k < kTracks; ++k) proc.openFile (track + k, juce::File (files[k]));
        repaint();
    }

    NongProcessor& proc;
    int track;
    juce::Colour col;
    juce::RangedAudioParameter* pStart = nullptr, *pLen = nullptr;
    Toggle mute;
    SoloButton solo;
    InButton liveBtn;
    FilterPad pad;
    TapeButton rec;
    Toggle quant, level;
    juce::Label push;   // 壓平現在推了幾 dB
    juce::TextButton linkBtn, snapBtn;
    juce::ComboBox retrig;
    juce::Slider retrigMs;
    std::unique_ptr<APVTS::ComboBoxAttachment> retrigAtt;
    std::unique_ptr<APVTS::SliderAttachment> retrigMsAtt;
    juce::ComboBox bars;
    std::unique_ptr<APVTS::ComboBoxAttachment> barsAtt;
    juce::OwnedArray<Knob> knobs;
    std::unique_ptr<Choice> filtType, fxType;
    juce::Rectangle<int> wave, ruler;
    juce::Image waveImg;
    int cachedId = 0, shownId = 0;
    double viewA = 0.0, viewB = 1.0, cA = -1.0, cB = -1.0, anchor = 0.0;
    Drag drag = None;
    bool dropping = false, picking = false, holding = false;
    double heldStart[kTracks] = {}, heldLen[kTracks] = {};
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
        pOffset = p.apvts.getParameter ("dealOffset");
        pPull = p.apvts.getParameter ("dealPull");
    }
    ~PhaseRing() override { letGo(); }

    juce::Point<float> at (double frac, float r) const
    {
        const double a = frac * juce::MathConstants<double>::twoPi;
        const auto c = getLocalBounds().toFloat().getCentre();
        return { c.x + r * (float) std::sin (a), c.y - r * (float) std::cos (a) };
    }

    float radius() const { return juce::jmin (getWidth(), getHeight()) * 0.5f - 18.0f; }
    static double dotFrac (double phase) { double f = 0.5 - phase; return f - std::floor (f); }
    static double near (double d) { return d - std::round (d); }

    // 球的家（自己轉的話，家也跟著轉），和球現在真正在哪（加上推拉、LFO）
    double homeOf (int t) const { return dotFrac (getParam (pPhase[t]) - (double) proc.engine.view.ballSpin[t].load()); }
    double ballAt (int t) const
    {
        const auto& v = proc.engine.view;
        const double pull = t == grabbed && moved ? 0.0 : (double) v.ballPull[t].load();
        return dotFrac (getParam (pPhase[t]) - (double) v.ballSpin[t].load() - pull - (double) v.ballLfo[t].load());
    }

    void paint (juce::Graphics& g) override
    {
        const float R = radius();
        const auto c = getLocalBounds().toFloat().getCentre();
        g.setColour (kLine);
        g.drawEllipse (c.x - R, c.y - R, R * 2.0f, R * 2.0f, 1.5f);

        const auto& v = proc.engine.view;
        paintLines (g, R);
        const double spread = getParam (pSpread);
        for (int t = 0; t < kTracks; ++t)
        {
            const bool on = (proc.getSample (t) != nullptr || proc.isLive (t)) && ! proc.silenced (t);
            const double f = ballAt (t), home = homeOf (t);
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
            if (std::abs (near (f - home)) > 0.012)   // 離家了：家在哪留一個小記號
            {
                const auto h = at (home, R);
                g.setColour (kBg); g.fillEllipse (h.x - 3.5f, h.y - 3.5f, 7.0f, 7.0f);
                g.setColour (col.withAlpha (0.8f)); g.drawEllipse (h.x - 3.5f, h.y - 3.5f, 7.0f, 7.0f, 1.3f);
            }
        }
        for (int t = 0; t < kTracks; ++t)
        {
            const bool on = (proc.getSample (t) != nullptr || proc.isLive (t)) && ! proc.silenced (t);
            const auto col = trackColour (t);
            float share = 0.0f;
            for (int b = 0; b < kBands; ++b) share += v.share[t][b].load();
            share /= (float) kBands;
            const float r = on ? 8.0f + 9.0f * share : 7.0f;
            const auto p = at (ballAt (t), R);
            if (t == picked) { g.setColour (kText); g.drawEllipse (p.x - r - 3.0f, p.y - r - 3.0f, r * 2.0f + 6.0f, r * 2.0f + 6.0f, 1.8f); }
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

        if (editLines)
        {
            g.setFont (juce::Font (juce::FontOptions (11.0f)));
            g.setColour (picked >= 0 ? kText : kDim);
            g.drawText (picked >= 0 ? juce::String (picked + 1) + " pulls / pushes: click a ball" : juce::String ("click 2 balls = a line"),
                        getLocalBounds().removeFromBottom (13), juce::Justification::centredLeft);
        }
    }

    // 線：從會影響別人的那顆，畫到被影響的那顆（箭頭）。實線 = 拉過來，虛線 = 推開。越亮 = Interplay 越大
    void paintLines (juce::Graphics& g, float R)
    {
        float w[kTracks][kTracks];
        proc.readLines (w);
        const float strong = (float) getParam (pPull);
        const auto c = getLocalBounds().toFloat().getCentre();
        for (int a = 0; a < kTracks; ++a)
            for (int b = 0; b < kTracks; ++b)
            {
                if (a == b || w[a][b] == 0.0f) continue;
                const auto p = at (ballAt (a), R - 13.0f), q = at (ballAt (b), R - 17.0f);
                const auto d = q - p;
                const float len = juce::jmax (1.0f, d.getDistanceFromOrigin());
                if (len < 10.0f) continue;
                const juce::Point<float> side (-d.y / len, d.x / len);    // 來回兩條線各彎一邊，不會疊在一起
                const auto m = (p + q) * 0.5f, mid = m + (c - m) * 0.25f + side * (0.10f * len);
                juce::Path line, drawn;
                line.startNewSubPath (p); line.quadraticTo (mid, q);
                const auto col = trackColour (a).withAlpha (0.18f + 0.62f * strong);
                g.setColour (col);
                const juce::PathStrokeType st (1.5f);
                if (w[a][b] < 0.0f) { const float dash[] = { 4.0f, 4.0f }; st.createDashedStroke (drawn, line, dash, 2); g.fillPath (drawn); }
                else g.strokePath (line, st);
                const auto e = q - mid; const float el = juce::jmax (1.0f, e.getDistanceFromOrigin());
                const juce::Point<float> u (e.x / el, e.y / el), n (-u.y, u.x);
                juce::Path head;
                head.addTriangle (q + u * 3.0f, q - u * 4.0f + n * 3.5f, q - u * 4.0f - n * 3.5f);
                g.fillPath (head);
            }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        // 沒抓到圓點 = 抓針（改的是 Offset）。兩種都是「從現在的位置開始轉」：手轉多少它就轉多少，點一下不會動
        grabbed = dotAt (e.position);
        needle = grabbed < 0;
        moved = false;
        lastAng = angleOf (e.position);
        turn = needle ? getParam (pOffset) : getParam (pPhase[grabbed]);
        (needle ? pOffset : pPhase[grabbed])->beginChangeGesture();
    }

    int dotAt (juce::Point<float> p) const
    {
        int hit = -1;
        float best = 22.0f;
        for (int t = 0; t < kTracks; ++t)
        {
            const float d = at (ballAt (t), radius()).getDistanceFrom (p);
            if (d < best) { best = d; hit = t; }
        }
        return hit;
    }

    double angleOf (juce::Point<float> p) const
    {
        const auto d = p - getLocalBounds().toFloat().getCentre();
        return std::atan2 ((double) d.x, (double) -d.y) / juce::MathConstants<double>::twoPi;
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (grabbed < 0 && ! needle) return;
        if (! moved && e.getDistanceFromDragStart() < 4) return;
        if (! moved && grabbed >= 0)
        {
            // 手拿住一顆球：它就不再被別人推拉，現在的位置變成它的家。別顆照樣會被它帶著跑
            turn -= (double) proc.engine.view.ballPull[grabbed].load();
            spinAt = (double) proc.engine.view.ballSpin[grabbed].load();
            proc.ballHeld.fetch_or (1u << grabbed);
        }
        moved = true;
        const double a = angleOf (e.position);
        const double d = near (a - lastAng);        // 走近的那一邊
        lastAng = a;
        turn += needle ? d : -d;    // 圓點的位置 = 0.5 − 相位，所以反過來
        put();
    }

    // 拖著一顆自己會轉的球：它一邊轉，家就一邊往回挪，球才會留在滑鼠下面
    void tick()
    {
        if (! editLines || (picked >= 0 && ! isShowing())) picked = -1;
        if (grabbed >= 0 && moved) put();
        repaint();
    }

    void put()
    {
        if (grabbed >= 0)
        {
            const double s = (double) proc.engine.view.ballSpin[grabbed].load(), d = near (s - spinAt);
            spinAt = s;
            turn += d;
        }
        turn -= std::floor (turn);
        auto* p = needle ? pOffset : pPhase[grabbed];
        if (std::abs (getParam (p) - turn) > 1.0e-6) setParam (p, turn);
    }

    void letGo() { if (grabbed >= 0) proc.ballHeld.fetch_and (~(1u << grabbed)); }

    void mouseUp (const juce::MouseEvent&) override
    {
        const int hit = moved ? -1 : grabbed;
        if (grabbed >= 0) { letGo(); pPhase[grabbed]->endChangeGesture(); }
        if (needle) pOffset->endChangeGesture();
        const bool ball = grabbed >= 0;
        grabbed = -1;
        needle = false;
        if (! editLines || moved) return;
        // MOVE 頁：點一顆、再點另一顆 = 第一顆對第二顆的線換一種（沒有 → 拉 → 推 → 沒有）
        if (! ball || picked == hit) picked = -1;
        else if (picked < 0) picked = hit;
        else { proc.cycleLine (picked, hit); picked = -1; }
    }
    void mouseDoubleClick (const juce::MouseEvent& e) override   // 圓點 = 那條軌道的相位回原位；其他地方 = 針撥回原位
    {
        const int t = dotAt (e.position);
        auto* p = t >= 0 ? pPhase[t] : pOffset;
        p->setValueNotifyingHost (p->getDefaultValue());
    }

    NongProcessor& proc;
    juce::RangedAudioParameter* pPhase[kTracks] = {};
    juce::RangedAudioParameter* pSpread = nullptr, *pOffset = nullptr, *pPull = nullptr;
    int grabbed = -1, picked = -1;
    bool needle = false, moved = false, editLines = false;
    double lastAng = 0.0, turn = 0.0, spinAt = 0.0;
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
        g.drawText ("low", foot, juce::Justification::centredLeft);
        g.drawText ("which track holds each band", foot, juce::Justification::centred);
        g.drawText ("high", foot, juce::Justification::centredRight);
    }

    NongProcessor& proc;
};

// ---------- 序列 ----------
// 一排 16 格，切在最後的輸出上。亮的格子會打一下；格子裡畫的是那一格自己的包絡（照實際的時間比例）。
// 點 = 開／關，按住拖 = 一路畫過去。「全部」關掉時：先點一下是選那一格，包絡面板就只改它。

const juce::Colour kSeq { 0xffe6dcc8 };

juce::String msText (float secs)
{
    return secs < 0.9995f ? juce::String ((int) std::lround (secs * 1000.0f)) + " ms" : juce::String (secs, 1) + " s";
}

struct SeqCells : juce::Component
{
    SeqCells (NongProcessor& p, int& sel) : proc (p), selected (sel)
    {
        pOn = p.apvts.getParameter ("seqOn"); pRate = p.apvts.getParameter ("seqRate"); pLen = p.apvts.getParameter ("seqLen");
        int k = 0;
        for (const char* r : { "RP", "LP", "HP", "BT", "SR" }) pRowLen[k++] = p.apvts.getParameter ("seqLen" + juce::String (r));
    }
    int rowLen (int r, int len) const { const int v = (int) std::lround (getParam (pRowLen[r])); return v > 0 ? v : len; }

    // 六排：RP、LP、HP、BT、SR、GATE。左邊是名字，右邊每排一個 R（亂數）。
    static constexpr int kRows = 6;
    static constexpr float kLabelW = 36.0f, kRndW = 18.0f, kRndGap = 10.0f;   // R 會蓋掉整排，跟第 16 格之間留一段點了沒事的空白
    juce::Rectangle<float> rowRect (int r) const
    {
        const float H = (float) getHeight(), rpH = 22.0f, fxH = 12.0f;
        if (r == 0) return { 0.0f, 0.0f, (float) getWidth(), rpH };
        if (r <= 4) return { 0.0f, rpH + 3.0f + (float) (r - 1) * (fxH + 1.0f), (float) getWidth(), fxH };
        const float y = rpH + 3.0f + 4.0f * (fxH + 1.0f) + 2.0f;
        return { 0.0f, y, (float) getWidth(), H - y };
    }

    juce::Rectangle<float> cell (int i, int row = 5) const
    {
        const auto rr = rowRect (row);
        const float gap = 7.0f, w = ((float) getWidth() - kLabelW - kRndW - kRndGap - 3.0f * gap) / (float) kSteps;
        return { kLabelW + (float) i * w + (float) (i / 4) * gap + 1.0f, rr.getY(), w - 2.0f, rr.getHeight() };
    }

    int rowAt (float y) const
    {
        for (int r = 0; r < kRows; ++r)
            if (y >= rowRect (r).getY() - 1.0f && y <= rowRect (r).getBottom() + 1.0f) return r;
        return -1;
    }

    int cellAt (float x) const
    {
        for (int i = 0; i < kSteps; ++i)
            if (x >= cell (i).getX() - 1.0f && x <= cell (i).getRight() + 1.0f) return i;
        return -1;
    }

    void paintRows (juce::Graphics& g, bool running, int len, int now)
    {
        static const char* names[kRows] = { "RP", "LP", "HP", "BT", "SR", "GATE" };
        static const juce::Colour cols[5] = { juce::Colour (0xffe8a33d), juce::Colour (0xff5aa0d8), juce::Colour (0xff5aa0d8),
                                              juce::Colour (0xffd9655b), juce::Colour (0xffd9655b) };
        g.setFont (juce::Font (juce::FontOptions (10.0f, juce::Font::bold)));
        for (int r = 0; r < kRows; ++r)
        {
            const auto rr = rowRect (r);
            g.setColour (kDim);
            // 這一排自己繞幾格：跟 Steps 不一樣時寫在名字後面（在名字上上下拖來改）
            const bool own = r < 5 && (int) std::lround (getParam (pRowLen[r])) > 0;
            if (own) g.setColour (cols[r]);
            g.drawText (own ? juce::String (names[r]) + " " + juce::String (rowLen (r, len)) : juce::String (names[r]), rr.withWidth (kLabelW - 4.0f), juce::Justification::centredRight);
            g.setColour (kDim.withAlpha (0.7f));
            g.drawText ("R", rr.withLeft (rr.getRight() - kRndW + 2.0f), juce::Justification::centred);
            if (r == 5) continue;
            for (int i = 0; i < kSteps; ++i)
            {
                const auto c = cell (i, r);
                const auto& st = proc.steps[i];
                const float dim = (i < rowLen (r, len) ? 1.0f : 0.25f) * (running ? 1.0f : 0.55f);
                const bool playing = running && i == now;
                g.setColour (playing ? kLine.brighter (0.25f) : kWaveBg);
                g.fillRoundedRectangle (c, 2.0f);
                if (r == 0)
                {
                    const int v = st.rp.load();
                    if (v <= 0) continue;
                    const float h = c.getHeight() * (0.25f + 0.1875f * (float) v);
                    g.setColour ((playing ? juce::Colours::white : cols[0]).withAlpha (dim));
                    g.fillRoundedRectangle (c.withTop (c.getBottom() - h), 2.0f);
                    g.setColour (kBg.withAlpha (dim));
                    g.drawText ("x" + juce::String (kRpDiv[v]), c.withTop (c.getBottom() - juce::jmax (h, 11.0f)), juce::Justification::centred);
                }
                else if (st.fx[r - 1].load())
                {
                    g.setColour ((playing ? juce::Colours::white : cols[r]).withAlpha (dim));
                    g.fillRoundedRectangle (c.reduced (0.0f, 1.0f), 2.0f);
                }
            }
        }
    }

    void paint (juce::Graphics& g) override
    {
        const bool running = getParam (pOn) > 0.5;
        const int len = (int) std::lround (getParam (pLen));
        const int now = proc.engine.view.seqStep.load();
        const double stepSec = (double) ids::seqBeats ((int) std::lround (getParam (pRate))) * 60.0 / juce::jmax (20.0, (double) proc.bpmNow.load());
        paintRows (g, running, len, now);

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
                const float prob = s.prob.load();
                g.setColour ((playing ? juce::Colours::white : kSeq).withAlpha (dim * (0.35f + 0.65f * prob)));
                g.fillPath (p);
                g.fillRect (c.getX(), c.getBottom() - 3.0f, c.getWidth(), 3.0f);
                if (prob < 0.995f)
                {   // 機率不是 100 % 的格子：上面寫出來
                    g.setColour (kText.withAlpha (dim));
                    g.setFont (juce::Font (juce::FontOptions (9.0f)));
                    g.drawText (juce::String (juce::roundToInt (prob * 100.0f)), c.withHeight (11.0f), juce::Justification::centred);
                }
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
        lenDrag = probDrag = false;
        row = rowAt (e.position.y);
        if (row < 0) return;
        if (e.position.x < kLabelW && row < 5)   // 在排的名字上拖 = 這一排自己繞幾格（拖到 0 或雙擊 = 跟 Steps 一樣）
        {
            lenDrag = true;
            lenStart = (int) std::lround (getParam (pRowLen[row]));
            if (lenStart == 0) lenStart = (int) std::lround (getParam (pLen));
            if (e.getNumberOfClicks() > 1) { setParam (pRowLen[row], 0.0); lenDrag = false; }
            return;
        }
        if (e.position.x > (float) getWidth() - kRndW) { proc.randomizeRow (row); return; }   // 這一排的 R
        const int i = cellAt (e.position.x);
        if (i < 0) return;
        auto& st = proc.steps[i];
        if (row == 0)        // RP：點一下換下一種（關 → x2 → x3 → x4 → x8 → 關），右鍵直接關
            paintRp = e.mods.isPopupMenu() ? 0 : (st.rp.load() + 1) % 5;
        else if (row <= 4)
            paintVal = ! st.fx[row - 1].load();
        else
        {
            const bool on = st.on.load();
            if (e.mods.isAltDown() && on) { probDrag = true; probCell = i; probStart = st.prob.load(); return; }   // Alt-上下拖 = 這一格的機率
            if (! proc.seqAll && selected != i && on) { selected = i; return; }   // 單格模式：先選到它
            selected = i;
            paintVal = ! on;
        }
        painting = true;
        put (i);
    }

    void put (int i)
    {
        auto& st = proc.steps[i];
        if (row == 0) st.rp = paintRp;
        else if (row <= 4) st.fx[row - 1] = paintVal;
        else st.on = paintVal;
        proc.drawn();
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (lenDrag) { setParam (pRowLen[row], (double) juce::jlimit (0, kSteps, lenStart - e.getDistanceFromDragStartY() / 8)); return; }
        if (probDrag) { proc.steps[probCell].prob = juce::jlimit (0.0f, 1.0f, probStart - (float) e.getDistanceFromDragStartY() / 80.0f); proc.drawn(); repaint(); return; }
        const int i = cellAt (e.position.x);
        if (painting && i >= 0) put (i);
    }

    NongProcessor& proc;
    int& selected;
    juce::RangedAudioParameter* pOn = nullptr, *pRate = nullptr, *pLen = nullptr;
    juce::RangedAudioParameter* pRowLen[5] = {};
    bool painting = false, paintVal = true, lenDrag = false, probDrag = false;
    int row = 5, paintRp = 0, lenStart = 0, probCell = 0;
    float probStart = 1.0f;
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
        g.drawText ("A " + msText (s.a.load()) + "   D " + msText (s.d.load()) + "   S " + juce::String ((int) std::lround (s.s.load() * 100.0f)) + " %   Gate "
                    + juce::String ((int) std::lround (s.gate.load() * 100.0f)) + " %   R " + msText (s.r.load()),
                    a.reduced (6.0f, 2.0f), juce::Justification::topLeft);
        g.setColour (kDim);
        g.drawText (proc.seqAll ? juce::String ("all steps") : "step " + juce::String (selected + 1), a.reduced (6.0f, 2.0f), juce::Justification::topRight);
    }

    // All：十六格一起動，但各自的差別留著——時間照同一個倍數變長變短，持續音量一起加減。都從按下去那一刻算，拖過頭再拖回來就是原樣。
    void set (int which, float v)
    {
        static const float lo[5] = { 0.0005f, 0.001f, 0.0f, 0.001f, 0.02f }, hi[5] = { kMaxA, kMaxD, 1.0f, kMaxR, kMaxGate };
        const int sel = juce::jlimit (0, kSteps - 1, selected);
        v = juce::jlimit (lo[which], hi[which], v);
        if (! proc.seqAll) { val (proc.steps[sel], which) = v; return; }
        const float was = from[sel][which];
        for (int i = 0; i < kSteps; ++i)
            val (proc.steps[i], which) = i == sel ? v : juce::jlimit (lo[which], hi[which], which == 2 ? from[i][2] + v - was : from[i][which] * v / juce::jmax (lo[which], was));
    }

    static std::atomic<float>& val (StepData& s, int which) { return which == 0 ? s.a : which == 1 ? s.d : which == 2 ? s.s : which == 3 ? s.r : s.gate; }

    void apply (const juce::MouseEvent& e)
    {
        const auto G = geo();
        proc.drawn();
        const float x = e.position.x + grabOff.x, lvl = juce::jlimit (0.0f, 1.0f, (G.bot - e.position.y - grabOff.y) / (G.bot - G.top));
        if (grabbed == 0) set (0, fromT ((x - G.x[0]) / G.seg, kMaxA));
        else if (grabbed == 1) { set (1, fromT ((x - G.x[1]) / G.seg, kMaxD)); set (2, lvl); }
        else if (grabbed == 2) { set (4, fromT ((x - G.x[2]) / G.seg, kMaxGate)); set (2, lvl); }
        else if (grabbed == 3) set (3, fromT ((x - G.x[3]) / G.seg, kMaxR));
    }

    void menu()
    {
        juce::PopupMenu m;
        m.addItem (1, "Give every step the envelope of step " + juce::String (selected + 1));
        juce::Component::SafePointer<EnvPad> safe (this);
        m.showMenuAsync ({}, [safe] (int r)
        {
            if (safe == nullptr || r != 1) return;
            auto& p = safe->proc;
            NongProcessor::Action act (p, "Same envelope");
            auto& s = p.steps[juce::jlimit (0, kSteps - 1, safe->selected)];
            for (auto& d : p.steps) for (int k = 0; k < 5; ++k) val (d, k) = val (s, k).load();
            p.drawn();
        });
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        grabbed = -1;
        if (e.mods.isPopupMenu()) { menu(); return; }
        const auto G = geo();
        float best = 1.0e9f;
        for (int i = 0; i < 4; ++i)
        {
            const float d = point (G, i).getDistanceFrom (e.position);
            if (d < best) { best = d; grabbed = i; }
        }
        grabOff = point (G, grabbed) - e.position;   // 從哪裡抓都一樣，點不會跳到滑鼠上
        for (int i = 0; i < kSteps; ++i) for (int k = 0; k < 5; ++k) from[i][k] = val (proc.steps[i], k).load();
        picking = proc.mapLfo >= 0;
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (picking && e.getDistanceFromDragStart() < 4) return;
        picking = false;
        if (grabbed < 0) return;
        if (proc.seqAll && act == nullptr) act = std::make_unique<NongProcessor::Action> (proc, "Envelope (all steps)");   // 一次動十六格：算一步
        apply (e);
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        // 有一格 LFO／Macro 在等：點哪個點就推那一段。四個點 = Attack、Decay、Gate（音長）、Release；按著 Shift 點 = Sustain
        if (picking && grabbed >= 0)
        {
            static const int tg[4] = { MSeqA, MSeqD, MSeqGate, MSeqR };
            proc.assignMod (e.mods.isShiftDown() ? (int) MSeqS : tg[grabbed], -1);
        }
        picking = false;
        grabbed = -1;
        act.reset();
    }

    NongProcessor& proc;
    int& selected;
    int grabbed = -1;
    bool picking = false;
    juce::Point<float> grabOff;
    float from[kSteps][5] = {};
    std::unique_ptr<NongProcessor::Action> act;
};

// 序列的預設：◀ 名字 ▶，點名字開清單
struct PresetBox : juce::Component
{
    explicit PresetBox (NongProcessor& p) : proc (p)
    {
        prev.setButtonText ("<"); next.setButtonText (">");
        for (auto* b : { &prev, &name, &next }) addAndMakeVisible (*b);
        label.setText ("Pattern", juce::dontSendNotification);
        label.setJustificationType (juce::Justification::centred);
        addAndMakeVisible (label);
        prev.onClick = [this] { step (-1); };
        next.onClick = [this] { step (1); };
        name.onClick = [this]
        {
            juce::PopupMenu m;
            for (int i = 0; i < NongProcessor::numSeqPresets(); ++i)
                m.addItem (i + 1, juce::String (i + 1).paddedLeft ('0', 2) + "  " + NongProcessor::seqPresetName (i), true, i == proc.seqPreset);
            m.addSeparator();
            m.addSectionHeader ("Yours  (kept automatically, newest first)");
            if (proc.numCustoms() == 0) m.addItem (8999, "(nothing drawn yet)", false);
            for (int k = 0; k < proc.numCustoms(); ++k) m.addItem (9000 + k, proc.customPreview (k));
            juce::Component::SafePointer<PresetBox> safe (this);
            m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&name), [safe] (int r)
            {
                if (safe == nullptr || r <= 0) return;
                auto& p = safe->proc;
                if (r >= 9000) { NongProcessor::Action act (p, "Custom steps"); p.restoreCustomSeq (r - 9000); }
                else { p.pickPattern (r - 1); safe->last = r - 1; }
            });
        };
    }

    void step (int d)
    {
        const int n = NongProcessor::numSeqPresets();
        const int from = proc.seqPreset >= 0 ? proc.seqPreset : (d > 0 ? last - 1 : last + 1);
        last = ((from + d) % n + n) % n;
        proc.pickPattern (last);
    }

    void tick()
    {
        const auto t = proc.seqPreset >= 0 ? juce::String (proc.seqPreset + 1).paddedLeft ('0', 2) + "  " + NongProcessor::seqPresetName (proc.seqPreset) : juce::String ("Custom");
        if (name.getButtonText() != t) name.setButtonText (t);
    }

    void resized() override
    {
        auto r = getLocalBounds();
        auto c = r.withSizeKeepingCentre (r.getWidth() - 4, 38);
        auto row = c.removeFromTop (22);
        prev.setBounds (row.removeFromLeft (20));
        next.setBounds (row.removeFromRight (20));
        name.setBounds (row.reduced (2, 0));
        label.setBounds (c);
    }

    NongProcessor& proc;
    juce::TextButton prev, name, next;
    juce::Label label;
    int last = 0;
};
} // namespace

// ---------- 總 LFO ----------
// 可以推旋鈕的八個來源的顏色：四顆 LFO，接著四顆 Macro
const juce::Colour kSrcCol[kSources] = { juce::Colour (0xffb5d44a), juce::Colour (0xff58b7e8), juce::Colour (0xffe87aa6), juce::Colour (0xffd8c690),
                                         juce::Colour (0xfff08a4b), juce::Colour (0xff7fd6c2), juce::Colour (0xffb69cf0), juce::Colour (0xfff0d04b),
                                         juce::Colour (0xffffffff) };
const juce::Colour kLfoCol[kLfos] = { juce::Colour (0xffb5d44a), juce::Colour (0xff58b7e8), juce::Colour (0xffe87aa6), juce::Colour (0xffd8c690) };

// 一顆 LFO 的一個去處：［推哪裡］［哪條軌道］［推多少］
struct SlotRow : juce::Component, juce::SettableTooltipClient
{
    SlotRow (NongProcessor& p, int l, int k) : proc (p), lfo (l), slot (k), col (kSrcCol[l])
    {
        amt.setSliderStyle (juce::Slider::LinearBar);
        amt.setTextBoxIsEditable (false);
        calmBar (amt, 200);
        amt.setColour (juce::Slider::trackColourId, col.withAlpha (0.4f));
        amt.setColour (juce::Slider::backgroundColourId, kWaveBg);
        amt.setColour (juce::Slider::textBoxTextColourId, kText);
        amt.setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
        addAndMakeVisible (amt);
        att = std::make_unique<APVTS::SliderAttachment> (p.apvts, ids::amt (l, k), amt);
        setTooltip ("Click, then click any knob (or a waveform / filter panel) to send this LFO / Macro there. It pushes all four tracks; click the small box (All / 1-4) to pick one track, or Alt-click the knob. The x on the left removes the mapping. Right-click = list");
    }

    bool armed() const { return proc.mapLfo == lfo && proc.mapSlot == slot; }
    int target() const { return proc.mods[lfo][slot].target.load(); }
    juce::Rectangle<int> amtArea() const { return getLocalBounds().removeFromRight (54); }
    juce::Rectangle<int> scopeArea() const { return getLocalBounds().withTrimmedRight (56).removeFromRight (28); }
    juce::Rectangle<int> tgtArea() const { return getLocalBounds().withTrimmedRight (86); }
    juce::Rectangle<int> clearArea() const { return tgtArea().removeFromLeft (18); }   // 有指派時左邊的 ×：取消這一格

    void resized() override { amt.setBounds (amtArea()); }

    void tick()
    {
        const int now = target() * 16 + proc.mods[lfo][slot].track.load() + 1 + (armed() ? 1000 : 0);
        if (now == shown) return;
        shown = now;
        amt.setAlpha (target() != MNone ? 1.0f : 0.3f);
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        const int t = target(), trk = proc.mods[lfo][slot].track.load();
        const bool on = t != MNone, arm = armed();
        const auto a = tgtArea().toFloat();
        g.setColour (arm ? col : kWaveBg);
        g.fillRoundedRectangle (a, 3.0f);
        g.setColour (arm ? kBg : on ? kText : kDim);
        g.setFont (juce::Font (juce::FontOptions (11.0f)));
        g.drawFittedText (arm ? "click a knob" : on ? modSpec (t).name : "Map", (on && ! arm ? a.withTrimmedLeft (14.0f) : a).toNearestInt().reduced (4, 0), juce::Justification::centred, 1, 0.7f);
        if (on && perTrackTarget (t))
        {
            const auto sc = scopeArea().toFloat().reduced (1.0f, 0.0f);
            g.setColour (kWaveBg);
            g.fillRoundedRectangle (sc, 3.0f);
            g.setColour (trk < 0 ? kDim : trackColour (trk));
            g.drawText (trk < 0 ? juce::String ("All") : juce::String (trk + 1), sc, juce::Justification::centred);
        }
        if (on && ! arm)
        {
            g.setColour (kDim);
            g.setFont (juce::Font (juce::FontOptions (13.0f, juce::Font::bold)));
            g.drawText (juce::String::fromUTF8 ("\xc3\x97"), clearArea(), juce::Justification::centred);
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        const int t = target();
        if (scopeArea().contains (e.getPosition()))
        {
            // 這一格推哪條軌道：All → 1 → 2 → 3 → 4 → All
            if (perTrackTarget (t))
            {
                const int trk = proc.mods[lfo][slot].track.load();
                proc.setMod (lfo, slot, t, trk + 1 >= kTracks ? -1 : trk + 1);
            }
            return;
        }
        if (! tgtArea().contains (e.getPosition())) return;
        if (e.mods.isPopupMenu()) { menu(); return; }
        if (t != MNone && ! armed() && clearArea().contains (e.getPosition())) { proc.setMod (lfo, slot, MNone, -1); proc.touched(); return; }   // × = 取消
        if (armed()) proc.mapLfo = proc.mapSlot = -1;
        else { proc.mapLfo = lfo; proc.mapSlot = slot; }
    }

    void menu()
    {
        const int cur = target();
        juce::PopupMenu m;
        // 軌道的參數：一定要選是哪一條（或四條），不會默默變成四條都推
        const int curTrk = proc.mods[lfo][slot].track.load();
        m.addSectionHeader ("Per track");
        for (int t = MNone + 1; t < kNumTargets; ++t)
        {
            if (! perTrackTarget (t)) continue;
            juce::PopupMenu sub;
            for (int k = 0; k < kTracks; ++k) sub.addItem (100 + t * 8 + k, "Track " + juce::String (k + 1), true, t == cur && curTrk == k);
            sub.addSeparator();
            sub.addItem (100 + t * 8 + 7, "All four tracks", true, t == cur && curTrk < 0);
            m.addSubMenu (modSpec (t).name, sub, true, nullptr, t == cur);
        }
        m.addSectionHeader ("Global");
        for (int t = MNone + 1; t < kNumTargets; ++t)
            if (! perTrackTarget (t)) m.addItem (t, modSpec (t).name, true, t == cur);
        m.addSeparator();
        m.addItem (1000, "Clear", cur != MNone);
        juce::Component::SafePointer<SlotRow> safe (this);
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this), [safe] (int r)
        {
            if (safe == nullptr || r <= 0) return;
            auto& p = safe->proc;
            if (r == 1000) { p.setMod (safe->lfo, safe->slot, MNone, -1); return; }
            p.mapLfo = safe->lfo; p.mapSlot = safe->slot;
            if (r >= 100) { const int k = (r - 100) % 8; p.assignMod ((r - 100) / 8, k == 7 ? -1 : k); }
            else p.assignMod (r, -1);
        });
    }

    NongProcessor& proc;
    int lfo, slot, shown = -1;
    juce::Colour col;
    juce::Slider amt;
    std::unique_ptr<APVTS::SliderAttachment> att;
};

struct LfoPanel : juce::Component
{
    LfoPanel (NongProcessor& p, int n) : proc (p), index (n), col (kLfoCol[n]),
        mode (p.apvts, ids::lfo (n, "sync")), rate (p.apvts, ids::lfo (n, "rate"), "Bars"), wave (p.apvts, ids::lfo (n, "wave"), "Wave"),
        phase (p.apvts, ids::lfo (n, "phase"), "Phase", kLfoCol[n]), depth (p.apvts, ids::lfo (n, "depth"), "Depth", kLfoCol[n]),
        spread (p.apvts, ids::lfo (n, "spread"), "Spread", kLfoCol[n]), smooth (p.apvts, ids::lfo (n, "smooth"), "Smooth", kLfoCol[n]),
        jitter (p.apvts, ids::lfo (n, "jitter"), "Jitter", kLfoCol[n]), steps (p.apvts, ids::lfo (n, "steps"), "Steps", kLfoCol[n]),
        hold (p.apvts, ids::lfo (n, "hold"), "HOLD", kLfoCol[n])
    {
        hz.setSliderStyle (juce::Slider::LinearBar);
        hz.setTextBoxIsEditable (false);
        calmBar (hz);
        hz.setColour (juce::Slider::trackColourId, col.withAlpha (0.4f));
        hz.setColour (juce::Slider::backgroundColourId, kWaveBg);
        hz.setColour (juce::Slider::textBoxTextColourId, kText);
        hz.setColour (juce::Slider::textBoxOutlineColourId, kLine);
        hzAtt = std::make_unique<APVTS::SliderAttachment> (p.apvts, ids::lfo (n, "hz"), hz);
        for (juce::Component* c : std::initializer_list<juce::Component*> { &mode, &rate, &hz, &wave, &phase, &depth, &spread, &smooth, &jitter, &steps, &hold }) addAndMakeVisible (c);
        pSteps = p.apvts.getRawParameterValue (ids::lfo (n, "steps"));
        jitter.slider.setTooltip ("Adds an irregular wobble on top of the wave. Each track wobbles on its own. Tied to Seed, so it repeats the same way");
        steps.slider.setTooltip ("Chops the wave into this many levels (Off = smooth)");
        hold.setTooltip ("Freezes this LFO at its current value. Release and it rejoins where the wave has got to");
        for (int k = 0; k < kSlots; ++k) { rows.add (new SlotRow (p, n, k)); addAndMakeVisible (rows.getLast()); }
        pWave = p.apvts.getRawParameterValue (ids::lfo (n, "wave"));
        pDepth = p.apvts.getRawParameterValue (ids::lfo (n, "depth"));
        pSeed = p.apvts.getRawParameterValue ("seed");
        spread.slider.setTooltip ("0 % = the four tracks move together. 100 % = each track is offset by its own Phase (the ring), so they take turns");
        smooth.slider.setTooltip ("Rounds off the edges of Square / Step Rnd");
        depth.slider.setTooltip ("Scales everything this LFO does");
    }

    void resized() override
    {
        auto r = getLocalBounds();
        auto left = r.removeFromLeft (150);
        r.removeFromLeft (8);
        const int rh = r.getHeight() / kSlots;
        for (auto* row : rows) row->setBounds (r.removeFromTop (rh).reduced (0, 3));

        auto top = left.removeFromTop (24);
        titleArea = top.removeFromLeft (42);
        mode.setBounds (top.removeFromLeft (66).reduced (0, 2));
        scopeArea = top.reduced (4, 2);
        auto mid = left.removeFromTop (42);
        auto ra = mid.removeFromLeft (75);
        rate.setBounds (ra);
        hz.setBounds (ra.withSizeKeepingCentre (ra.getWidth() - 4, 38).removeFromTop (22));
        hzLabel = ra.withSizeKeepingCentre (ra.getWidth() - 4, 38).removeFromBottom (16);
        wave.setBounds (mid);
        const int w = left.getWidth() / 4;
        auto row1 = left.removeFromTop (left.getHeight() / 2), row2 = left;
        for (auto* k : { &phase, &depth, &spread, &smooth }) k->setBounds (row1.removeFromLeft (w));
        for (auto* k : { &jitter, &steps }) k->setBounds (row2.removeFromLeft (w));
        hold.setBounds (row2.withSizeKeepingCentre (58, 22));
    }

    void tick()
    {
        rate.setVisible (mode.isSync);
        hz.setVisible (! mode.isSync);
        for (auto* row : rows) row->tick();
        repaint (0, 0, 150, 66);
    }

    void paint (juce::Graphics& g) override
    {
        g.setColour (col);
        g.setFont (juce::Font (juce::FontOptions (12.0f, juce::Font::bold)));
        g.drawText ("LFO " + juce::String (index + 1), titleArea, juce::Justification::centredLeft);
        if (! mode.isSync)
        {
            g.setColour (kDim);
            g.setFont (juce::Font (juce::FontOptions (11.0f)));
            g.drawText ("Rate", hzLabel, juce::Justification::centred);
        }

        // 小示波器：一圈的形狀，點 = 現在走到哪（高度是真的送出去的值）
        const auto a = scopeArea.toFloat();
        const int wv = (int) std::lround (pWave->load());
        const float dp = pDepth->load();
        const int ns = (int) std::lround (pSteps->load());
        const uint32_t seed = (uint32_t) std::lround (pSeed->load()) + 100 + (uint32_t) index;
        juce::Path path;
        for (int x = 0; x <= (int) a.getWidth(); ++x)
        {
            float raw = 2.0f * waveShape (wv, (double) x / a.getWidth() * 0.999, seed) - 1.0f;
            if (ns >= 2) raw = std::round ((raw + 1.0f) * 0.5f * (float) (ns - 1)) / (float) (ns - 1) * 2.0f - 1.0f;
            const float v = raw * dp;
            const float y = a.getCentreY() - v * a.getHeight() * 0.45f;
            if (x == 0) path.startNewSubPath (a.getX(), y); else path.lineTo (a.getX() + (float) x, y);
        }
        g.setColour (col.withAlpha (0.6f));
        g.strokePath (path, juce::PathStrokeType (1.2f));
        const float ph = proc.engine.view.lfoPhase[index].load(), now = proc.engine.view.lfo[index][kTracks].load();
        g.setColour (juce::Colours::white);
        g.fillEllipse (a.getX() + ph * a.getWidth() - 2.5f, a.getCentreY() - now * a.getHeight() * 0.45f - 2.5f, 5.0f, 5.0f);
    }

    NongProcessor& proc;
    int index;
    juce::Colour col;
    ModeSwitch mode;
    Choice rate, wave;
    juce::Slider hz;
    std::unique_ptr<APVTS::SliderAttachment> hzAtt;
    Knob phase, depth, spread, smooth, jitter, steps;
    Toggle hold;
    juce::OwnedArray<SlotRow> rows;
    juce::Rectangle<int> titleArea, scopeArea, hzLabel;
    std::atomic<float>* pWave = nullptr, *pDepth = nullptr, *pSeed = nullptr, *pSteps = nullptr;
};

// 左鍵做事、右鍵開選單的按鈕
struct RightButton : juce::TextButton
{
    std::function<void()> onRight;
    void mouseDown (const juce::MouseEvent& e) override { if (e.mods.isPopupMenu()) { if (onRight) onRight(); return; } juce::TextButton::mouseDown (e); }
    void mouseUp (const juce::MouseEvent& e) override { if (! e.mods.isPopupMenu()) juce::TextButton::mouseUp (e); }
};

// ---------- Macro ----------
// 一顆大旋鈕同時推四個地方。指派方式跟 LFO 一樣：按 Map，再點旋鈕。
struct MacroPanel : juce::Component
{
    MacroPanel (NongProcessor& p, int n) : index (n), knob (p.apvts, ids::mac (n), "Macro " + juce::String (n + 1), kSrcCol[kLfos + n])
    {
        addAndMakeVisible (knob);
        knob.slider.setTooltip ("One knob that pushes up to four things at once. At 0 % nothing is pushed; the bars on the right set how far each one goes at 100 %");
        for (int k = 0; k < kSlots; ++k) { rows.add (new SlotRow (p, kLfos + n, k)); addAndMakeVisible (rows.getLast()); }
    }
    void resized() override
    {
        auto r = getLocalBounds();
        knob.setBounds (r.removeFromLeft (150).reduced (18, 22));
        r.removeFromLeft (8);
        const int rh = r.getHeight() / kSlots;
        for (auto* row : rows) row->setBounds (r.removeFromTop (rh).reduced (0, 3));
    }
    void tick() { for (auto* row : rows) row->tick(); }
    int index;
    Knob knob;
    juce::OwnedArray<SlotRow> rows;
};

// ---------- 音量跟隨 ----------
// Audio In 越大聲，推得越多。三顆旋鈕、一條現在的值、四個去處。
// FX 那一頁：一條軌道一格。上排壓平、空間；下排延遲。每一格的最右邊那一欄是「加多少」，跟軌道上那兩顆是同一顆
struct FxPanel : juce::Component
{
    FxPanel (NongProcessor& p, int t)
        : proc (p), track (t), col (trackColour (t)), level (p.apvts, ids::tr (t, "lvl"), "LEVEL", col), amt (p.apvts, ids::tr (t, "lvlAmt"), "Amount", col),
          rev (p.apvts, ids::tr (t, "revMix"), "Reverb", col), note (p.apvts, ids::tr (t, "dlyTime"), "Delay Note"), ms (p.apvts, ids::tr (t, "dlyMs"), "Time", col),
          fb (p.apvts, ids::tr (t, "dlyFb"), "Feedback", col), dly (p.apvts, ids::tr (t, "dlyMix"), "Delay", col)
    {
        for (juce::Component* c : std::initializer_list<juce::Component*> { &level, &push, &amt, &rev, &note, &ms, &fb, &dly }) addAndMakeVisible (c);
        push.setJustificationType (juce::Justification::centred);
        level.setTooltip ("Evens out a sound that jumps between loud and quiet: quiet parts come up, loud parts are held down. The number shows how much it is pushing right now");
        amt.slider.setTooltip ("How strongly Level works. 100 % = everything ends up about equally loud, 50 % = half the difference is left");
        note.box.setTooltip ("Time between echoes, in notes of Live's tempo. Free = the Time knob, in ms");
        ms.slider.setTooltip ("Time between echoes in ms. Only works when Delay Note is Free");
        fb.slider.setTooltip ("How much of each echo comes back again. 100 % = it never dies (it cannot blow up); turn it down to let go");
        dly.slider.setTooltip ("Delay on this track. 0 = off, 100 % = only the echoes");
        rev.slider.setTooltip ("How far this track sits in the room. All four share one room (Decay / Tone on the right)");
    }
    void resized() override
    {
        auto r = getLocalBounds().withTrimmedTop (16);
        const int w = r.getWidth() / 4;
        auto top = r.removeFromTop (r.getHeight() / 2);
        auto lv = top.removeFromLeft (w).withSizeKeepingCentre (54, 42);
        level.setBounds (lv.removeFromTop (26));
        push.setBounds (lv);
        amt.setBounds (top.removeFromLeft (w).reduced (2, 1));
        rev.setBounds (top.removeFromRight (w).reduced (2, 1));
        note.setBounds (r.removeFromLeft (w));
        ms.setBounds (r.removeFromLeft (w).reduced (2, 1));
        fb.setBounds (r.removeFromLeft (w).reduced (2, 1));
        dly.setBounds (r.reduced (2, 1));
    }
    void paint (juce::Graphics& g) override
    {
        g.setColour (col); g.setFont (juce::Font (juce::FontOptions (12.0f, juce::Font::bold)));
        g.drawText ("TRACK " + juce::String (track + 1), getLocalBounds().removeFromTop (15).withTrimmedLeft (6), juce::Justification::centredLeft);
        g.setColour (kLine); g.fillRect (getLocalBounds().removeFromTop (15).withTrimmedLeft (64).withSizeKeepingCentre (getWidth() - 76, 1));
    }
    void tick()
    {
        showPush (push, proc, track, level.getToggleState());
        auto dim = [] (juce::Component& c, bool on) { const float a = on ? 1.0f : 0.32f; if (c.getAlpha() != a) c.setAlpha (a); };
        const bool d = dly.slider.getValue() > 0.0 || dly.modOn;
        dim (amt, level.getToggleState());
        dim (note, d); dim (fb, d); dim (ms, d && note.box.getSelectedItemIndex() == 9);
    }
    bool inRoom() const { return rev.slider.getValue() > 0.0 || rev.modOn; }
    NongProcessor& proc;
    int track;
    juce::Colour col;
    Toggle level;
    juce::Label push;
    Knob amt, rev;
    Choice note;
    Knob ms, fb, dly;
};

struct RoomPanel : juce::Component
{
    explicit RoomPanel (NongProcessor& p) : decay (p.apvts, "revDecay", "Decay", kText), tone (p.apvts, "revTone", "Tone", kText)
    {
        addAndMakeVisible (decay); addAndMakeVisible (tone);
        decay.slider.setTooltip ("How long the room rings");
        tone.slider.setTooltip ("0 % = dark (the highs die first), 100 % = bright");
    }
    void resized() override
    {
        auto r = getLocalBounds().withTrimmedTop (16);
        decay.setBounds (r.removeFromTop (r.getHeight() / 2).withSizeKeepingCentre (64, r.getHeight() - 2));
        tone.setBounds (r.withSizeKeepingCentre (64, r.getHeight() - 2));
    }
    void paint (juce::Graphics& g) override
    {
        g.setColour (kText); g.setFont (juce::Font (juce::FontOptions (12.0f, juce::Font::bold)));
        g.drawText ("ROOM (shared)", getLocalBounds().removeFromTop (15), juce::Justification::centred);
    }
    Knob decay, tone;
};

struct EnvPanel : juce::Component
{
    explicit EnvPanel (NongProcessor& p) : proc (p), gain (p.apvts, "envGain", "Sens", kText), atk (p.apvts, "envAtk", "Attack", kText), rel (p.apvts, "envRel", "Release", kText)
    {
        for (auto* k : { &gain, &atk, &rel }) addAndMakeVisible (k);
        for (int k = 0; k < kSlots; ++k) { rows.add (new SlotRow (p, kEnvSrc, k)); addAndMakeVisible (rows.getLast()); }
    }
    void resized() override
    {
        auto r = getLocalBounds();
        auto right = r.removeFromRight (r.getWidth() / 2).reduced (6, 0);
        const int rh = right.getHeight() / kSlots;
        for (auto* row : rows) row->setBounds (right.removeFromTop (rh).reduced (0, 3));
        r.removeFromTop (22);
        meter = r.removeFromBottom (26).reduced (10, 6);
        const int w = r.getWidth() / 3;
        for (auto* k : { &gain, &atk, &rel }) k->setBounds (r.removeFromLeft (w).reduced (8, 2));
    }
    void paint (juce::Graphics& g) override
    {
        g.setColour (kText); g.setFont (juce::Font (juce::FontOptions (12.0f, juce::Font::bold)));
        g.drawText ("FOLLOWER   (Audio In level pushes knobs)", getLocalBounds().removeFromTop (18).withTrimmedLeft (8), juce::Justification::centredLeft);
        g.setColour (kWaveBg); g.fillRoundedRectangle (meter.toFloat(), 3.0f);
        g.setColour (kText.withAlpha (0.8f)); g.fillRoundedRectangle (meter.toFloat().withWidth ((float) meter.getWidth() * shownVal), 3.0f);
    }
    void tick()
    {
        for (auto* row : rows) row->tick();
        const float v = proc.envValue.load();
        if (std::abs (v - shownVal) > 0.004f) { shownVal = v; repaint (meter); }
    }
    NongProcessor& proc;
    Knob gain, atk, rel;
    juce::OwnedArray<SlotRow> rows;
    juce::Rectangle<int> meter;
    float shownVal = 0.0f;
};

// 一條橫的滑桿綁一個參數，字自己寫（放在最上面那一排用）
struct BarParam : juce::Component
{
    BarParam (APVTS& s, const juce::String& id, juce::Colour col, std::function<juce::String (double)> text)
    {
        bar.setSliderStyle (juce::Slider::LinearBar);
        bar.setTextBoxIsEditable (false);
        calmBar (bar);
        bar.setColour (juce::Slider::trackColourId, col.withAlpha (0.55f));
        bar.setColour (juce::Slider::backgroundColourId, kWaveBg);
        bar.setColour (juce::Slider::textBoxTextColourId, kText);
        bar.setColour (juce::Slider::textBoxOutlineColourId, kLine);
        addAndMakeVisible (bar);
        att = std::make_unique<APVTS::SliderAttachment> (s, id, bar);
        bar.textFromValueFunction = std::move (text);
        bar.updateText();
    }
    void resized() override { bar.setBounds (getLocalBounds()); }
    juce::Slider bar;
    std::unique_ptr<APVTS::SliderAttachment> att;
};

// ---------- 場景 ----------
// 八格。點有東西的格子 = 旋鈕全部回到那一格。點空的格子 = 把現在存進去。
// SAVE 亮著時點任何一格 = 存（蓋掉）。TO 亮著時點一格 = 它變成 Morph 要滑過去的目標。
struct SceneBar : juce::Component, juce::SettableTooltipClient
{
    explicit SceneBar (NongProcessor& p) : proc (p)
    {
        setTooltip ("Scenes: click a filled slot to jump there, an empty slot to store. SAVE then a slot = overwrite. TO then a slot = Morph slides towards it. Alt-click = clear. MIDI notes C5-G5 (84-91) = scenes 1-8");
    }
    static constexpr int kCell = 30;
    juce::Rectangle<int> cell (int n) const { return juce::Rectangle<int> (n * kCell, 0, kCell - 3, getHeight()); }
    juce::Rectangle<int> saveArea() const { return juce::Rectangle<int> (kScenes * kCell + 4, 0, 46, getHeight()); }
    juce::Rectangle<int> toArea() const { return juce::Rectangle<int> (kScenes * kCell + 54, 0, 34, getHeight()); }
    void tick()
    {
        int now = (armSave ? 1 : 0) + (armTo ? 2 : 0) + proc.currentScene() * 4 + proc.morphTarget() * 64;
        for (int n = 0; n < kScenes; ++n) now = now * 2 + (proc.sceneUsed (n) ? 1 : 0);
        if (now != shown) { shown = now; repaint(); }
        if ((armSave || armTo) && juce::Time::getMillisecondCounter() - armedAt > 5000) armSave = armTo = false;   // 忘了關：五秒自己熄，不然下一次按場景會把它蓋掉
    }
    void paint (juce::Graphics& g) override
    {
        g.setFont (juce::Font (juce::FontOptions (12.0f, juce::Font::bold)));
        const int cur = proc.currentScene(), to = proc.morphTarget();
        for (int n = 0; n < kScenes; ++n)
        {
            const auto a = cell (n).toFloat();
            const bool used = proc.sceneUsed (n);
            g.setColour (n == cur && used ? kText : used ? kLine : kWaveBg);
            g.fillRoundedRectangle (a, 3.0f);
            if (n == to && used) { g.setColour (juce::Colour (0xfff08a4b)); g.drawRoundedRectangle (a.reduced (1.0f), 3.0f, 2.0f); }
            g.setColour (n == cur && used ? kBg : used ? kText : kDim.withAlpha (0.5f));
            g.drawText (juce::String (n + 1), a, juce::Justification::centred);
        }
        auto button = [&] (juce::Rectangle<int> r, const char* text, bool on, juce::Colour c)
        {
            g.setColour (on ? c : kWaveBg); g.fillRoundedRectangle (r.toFloat(), 3.0f);
            g.setColour (on ? kBg : kDim); g.setFont (juce::Font (juce::FontOptions (10.5f, juce::Font::bold)));
            g.drawText (text, r, juce::Justification::centred);
        };
        button (saveArea(), "SAVE", armSave, juce::Colour (0xffe0483e));
        button (toArea(), "TO", armTo, juce::Colour (0xfff08a4b));
    }
    void mouseDown (const juce::MouseEvent& e) override
    {
        armedAt = juce::Time::getMillisecondCounter();
        if (saveArea().contains (e.getPosition())) { armSave = ! armSave; armTo = false; return; }
        if (toArea().contains (e.getPosition())) { armTo = ! armTo; armSave = false; return; }
        const int n = e.x / kCell;
        if (n < 0 || n >= kScenes) return;
        if (armTo && ! e.mods.isAltDown() && ! proc.sceneUsed (n)) return;   // TO 只能指到存過的格子：空的不理它，繼續等
        if (e.mods.isAltDown()) proc.clearScene (n);
        else if (armSave || ! proc.sceneUsed (n)) { NongProcessor::Action act (proc, "Save scene " + juce::String (n + 1)); proc.storeScene (n); proc.selectScene (n); }
        else if (armTo) proc.setMorphTarget (n);
        else proc.selectScene (n);
        armSave = armTo = false;
    }
    NongProcessor& proc;
    bool armSave = false, armTo = false;
    juce::uint32 armedAt = 0;
    int shown = -1;
};

// ---------- 總輸出表 ----------
// 量的是軟限幅之前的大小。−3 dB 那條線以上限幅開始壓（聲音會開始變髒），超過 0 dB 亮紅燈。
struct Meter : juce::Component, juce::SettableTooltipClient
{
    explicit Meter (NongProcessor& p) : proc (p) { setTooltip ("Output level before the limiter. Above the line (-3 dB) the limiter starts squashing; red = over 0 dB"); }
    void tick()
    {
        const float pk = proc.engine.view.outPeak.exchange (0.0f);
        shown = juce::jmax (pk, shown * 0.82f);
        if (pk > 1.0f) clipHold = 45;
        else if (clipHold > 0) --clipHold;
        repaint();
    }
    static float xOfDb (float db) { return juce::jlimit (0.0f, 1.0f, (db + 48.0f) / 54.0f); }
    void paint (juce::Graphics& g) override
    {
        auto r = getLocalBounds().toFloat().reduced (1.0f, 7.0f);
        auto lamp = r.removeFromRight (30.0f); r.removeFromRight (4.0f);
        g.setColour (kWaveBg); g.fillRoundedRectangle (r, 2.0f);
        const float db = juce::Decibels::gainToDecibels (shown, -100.0f), w = xOfDb (db) * r.getWidth();
        const float limit = xOfDb (-3.1f) * r.getWidth(), zero = xOfDb (0.0f) * r.getWidth();
        g.setColour (juce::Colour (0xff6fc48a)); g.fillRect (r.withWidth (juce::jmin (w, limit)));
        if (w > limit) { g.setColour (juce::Colour (0xffe8a33d)); g.fillRect (r.withLeft (r.getX() + limit).withRight (r.getX() + juce::jmin (w, zero))); }
        if (w > zero) { g.setColour (juce::Colour (0xffe0483e)); g.fillRect (r.withLeft (r.getX() + zero).withRight (r.getX() + w)); }
        g.setColour (kText.withAlpha (0.6f)); g.fillRect (r.getX() + limit, r.getY() - 2.0f, 1.0f, r.getHeight() + 4.0f);
        g.setColour (clipHold > 0 ? juce::Colour (0xffe0483e) : kLine); g.fillRoundedRectangle (lamp, 2.0f);
        g.setColour (clipHold > 0 ? juce::Colours::white : kDim); g.setFont (juce::Font (juce::FontOptions (9.5f, juce::Font::bold)));
        g.drawText ("OVER", lamp, juce::Justification::centred);
    }
    NongProcessor& proc;
    float shown = 0.0f;
    int clipHold = 0;
};

template <typename F> void eachKnob (juce::Component& c, F&& f)
{
    for (auto* ch : c.getChildren())
    {
        if (auto* k = dynamic_cast<Knob*> (ch)) f (*k);
        else eachKnob (*ch, f);
    }
}

// ---------- 等你點旋鈕時，跟著滑鼠走的字條 ----------
// 換到哪一頁、那一格看不看得到都沒關係：手在哪，字就在哪
constexpr int kW = 1480, kH = 940;   // 版面照這個大小排，整個再等比例縮放

struct MapHint : juce::Component
{
    explicit MapHint (NongProcessor& p) : proc (p) { setInterceptsMouseClicks (false, false); setAlwaysOnTop (true); }
    void no (const juce::String& what) { why = what + " can't be mapped"; whyLeft = 45; repaint(); }
    void tick (juce::Component& editor, float scale)
    {
        const int src = proc.mapLfo;
        if (src < 0) { if (isVisible()) setVisible (false); whyLeft = 0; return; }
        if (whyLeft > 0 && --whyLeft == 0) repaint();
        if (src != shown || ! isVisible()) { shown = src; repaint(); }
        const auto area = juce::Rectangle<int> (0, 0, kW, kH);
        const auto m = (editor.getMouseXYRelative().toFloat() / scale).toInt();
        const bool inside = area.contains (m);
        auto r = juce::Rectangle<int> (inside ? m.x + 16 : 8, inside ? m.y + 18 : 40, 268, 22);
        setBounds (r.constrainedWithin (area));
        if (! isVisible()) { setVisible (true); toFront (false); }
    }
    static juce::String sourceName (int s) { return s < kLfos ? "LFO " + juce::String (s + 1) : s < kEnvSrc ? "Macro " + juce::String (s - kLfos + 1) : juce::String ("Follower"); }
    void paint (juce::Graphics& g) override
    {
        const bool bad = whyLeft > 0;
        g.setColour (bad ? kText : kSrcCol[juce::jlimit (0, kSources - 1, shown)]);
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 4.0f);
        g.setColour (kBg);
        g.setFont (juce::Font (juce::FontOptions (12.0f, juce::Font::bold)));
        g.drawText (bad ? why : sourceName (shown) + "  >  click a knob     (Esc = cancel)", getLocalBounds().reduced (8, 0), juce::Justification::centredLeft);
    }
    NongProcessor& proc;
    int shown = -1, whyLeft = 0;
    juce::String why;
};

// ---------- 整個視窗 ----------

struct NongEditor::Impl
{
    explicit Impl (NongProcessor& p)
        : proc (p), hint (p), ring (p), strip (p), play (p), meter (p), env (p), room (p), scenes (p),
          morph (p.apvts, "morph", juce::Colour (0xfff08a4b), [&p] (double v)
                 { const int a = p.currentScene(), b = p.morphTarget(); return "Morph  " + (a >= 0 && b >= 0 ? juce::String (a + 1) + " > " + juce::String (b + 1) + "  " : juce::String()) + juce::String (juce::roundToInt (v * 100.0)) + " %"; }),
          dealSync (p.apvts, "dealSync"), dealRate (p.apvts, "dealRate", "Bars / Cycle"), dealHz (p.apvts, "dealHz", "Rate", kText),
          dealWave (p.apvts, "dealWave", "Wave"), hardness (p.apvts, "hardness", "Hardness", kText),
          dealListen (p.apvts, "dealListen", "Listen", kText), dealCross (p.apvts, "dealCross", "Cross", kText), dealDrift (p.apvts, "dealDrift", "Drift", kText), dealSmear (p.apvts, "dealSmear", "Smear", kText), dealSpace (p.apvts, "dealSpace", "Space", kText),
          dealLines (p.apvts, "dealLines", "Lines"), dealReturn (p.apvts, "dealReturn", "Return (bars)"), dealPull (p.apvts, "dealPull", "Interplay", kText), dealRoam (p.apvts, "dealRoam", "Roam", kText), dealKick (p.apvts, "dealKick", "Kick", kText),
          dealOffset (p.apvts, "dealOffset", "Offset", kText), dealHold (p.apvts, "dealHold", "HOLD", kText), freeze (p.apvts, "freeze", "FREEZE", kFrozen), spread (p.apvts, "spread", "Band Spread", kText),
          spreadMode (p.apvts, "spreadMode", "Spread Mode"), depth (p.apvts, "dealDepth", "Depth", kText),
          grainOn (p.apvts, "grainOn", "Grain", juce::Colour (0xffe8a33d)), grainSync (p.apvts, "grainSync"),
          grainRate (p.apvts, "grainRate", "Note"), grainHz (p.apvts, "grainHz", "Rate", kText), grainSize (p.apvts, "grainSize", "Size", kText),
          chaos (p.apvts, "chaos", "Chaos", kText), spray (p.apvts, "spray", "Spray", kText), scatter (p.apvts, "scatter", "Scatter", kText), grainRev (p.apvts, "grainRev", "Reverse", kText), grainShape (p.apvts, "grainShape", "Shape", kText), grainPitchRnd (p.apvts, "grainPitchRnd", "Pitch Rnd", kText), grainScale (p.apvts, "grainScale", "Scale"),
          grainAtk (p.apvts, "grainAtk", "Attack", kText), grainRel (p.apvts, "grainRel", "Release", kText), grainJitter (p.apvts, "grainJitter", "Jitter", kText), grainDens (p.apvts, "grainDens", "Density", kText),
          grainSizeRnd (p.apvts, "grainSizeRnd", "Size Rnd", kText), grainLevelRnd (p.apvts, "grainLevelRnd", "Level Rnd", kText), grainFiltType (p.apvts, "grainFiltType", "Grain Filter"),
          grainFiltHz (p.apvts, "grainFiltHz", "Freq", kText), grainFiltQ (p.apvts, "grainFiltQ", "Q", kText), grainFiltRnd (p.apvts, "grainFiltRnd", "Filt Rnd", kText), grainFiltEnv (p.apvts, "grainFiltEnv", "Filt Env", kText),
          seed (p.apvts, "seed", "Seed", kText), master (p.apvts, "master", "Master", kText),
          seqOn (p.apvts, "seqOn", "Seq", kSeq), seqRate (p.apvts, "seqRate", "Step"),
          seqLen (p.apvts, "seqLen", "Steps", kSeq), seqSwing (p.apvts, "seqSwing", "Swing", kSeq), seqDepth (p.apvts, "seqDepth", "Depth", kSeq),
          seqLP (p.apvts, "seqLP", "LP", juce::Colour (0xff5aa0d8)), seqHP (p.apvts, "seqHP", "HP", juce::Colour (0xff5aa0d8)),
          seqBits (p.apvts, "seqBits", "Bits", juce::Colour (0xffd9655b)), seqSR (p.apvts, "seqSR", "SR", juce::Colour (0xffd9655b)), seqWet (p.apvts, "seqWet", "Mix", kSeq),
          cells (p, selStep), pad (p, selStep), presets (p)
    {
        for (int t = 0; t < kTracks; ++t) { lanes.add (new Lane (p, t)); fxs.add (new FxPanel (p, t)); spins.add (new Knob (p.apvts, ids::tr (t, "spin"), "Spin " + juce::String (t + 1), trackColour (t))); }
        for (int n = 0; n < kLfos; ++n)
        {
            lfos.add (new LfoPanel (p, n));
            pDepth[n] = p.apvts.getRawParameterValue (ids::lfo (n, "depth"));
        }
        for (int n = 0; n < kSources; ++n)
            for (int k = 0; k < kSlots; ++k) pAmt[n][k] = p.apvts.getRawParameterValue (ids::amt (n, k));
        for (int n = 0; n < kMacros; ++n)
        {
            macs.add (new MacroPanel (p, n));
            pMac[n] = p.apvts.getRawParameterValue (ids::mac (n));
            macBars.add (new BarParam (p.apvts, ids::mac (n), kSrcCol[kLfos + n], [n] (double v) { return "M" + juce::String (n + 1) + "  " + juce::String (juce::roundToInt (v * 100.0)) + " %"; }));
        }
    }

    NongProcessor& proc;
    Look look;
    MapHint hint;
    juce::OwnedArray<Lane> lanes;
    Meter meter;
    PhaseRing ring;
    BandStrip strip;
    PlayButton play;
    SpaceKey space;
    juce::Component::SafePointer<juce::Component> keyTarget;
    juce::OwnedArray<LfoPanel> lfos;
    std::vector<Knob*> knobs;                 // 視窗裡所有的旋鈕
    std::atomic<float>* pDepth[kLfos] = {}, *pAmt[kSources][kSlots] = {}, *pMac[kMacros] = {};
    EnvPanel env;
    juce::OwnedArray<FxPanel> fxs;
    RoomPanel room;
    SceneBar scenes;
    BarParam morph;
    juce::OwnedArray<BarParam> macBars;
    juce::OwnedArray<MacroPanel> macs;
    juce::TextButton tabLfo, tabMac, tabEnv, tabFx;
    int undoShown = -1;
    int page = 0;   // LFO 那一區現在看哪一頁：0 LFO、1 Macro、2 音量跟隨、3 每軌的效果
    ModeSwitch dealSync; Choice dealRate; Knob dealHz; Choice dealWave; Knob hardness, dealListen, dealCross, dealDrift, dealSmear, dealSpace, dealOffset;
    juce::TextButton hTabWheel, hTabBlend, hTabMove; int dealPage = 0;   // HANDOFF 區三頁：0 = 輪子；1 = 其他的融合方式；2 = 球自己動
    juce::OwnedArray<Knob> spins; Choice dealLines, dealReturn; Knob dealPull, dealRoam, dealKick; juce::TextButton homeBtn;
    juce::TextButton cueBtn;
    Toggle dealHold, freeze; Knob spread; Choice spreadMode; Knob depth;
    Toggle grainOn; ModeSwitch grainSync; Choice grainRate; Knob grainHz, grainSize, chaos, spray, scatter, seed, master;
    Knob grainRev, grainShape, grainPitchRnd; Choice grainScale;
    Knob grainAtk, grainRel, grainJitter, grainDens, grainSizeRnd, grainLevelRnd; Choice grainFiltType; Knob grainFiltHz, grainFiltQ, grainFiltRnd, grainFiltEnv;
    juce::TextButton gTabTime, gTabTone; int grainPage = 0;   // GRAIN 區兩頁：0 = 什麼時候出、出多少；1 = 每一顆長什麼樣
    int selStep = 0;
    Toggle seqOn; Choice seqRate; Knob seqLen, seqSwing, seqDepth, seqLP, seqHP, seqBits, seqSR, seqWet;
    SeqCells cells;
    juce::TextButton allBtn, rndBtn, undoBtn;
    RightButton rndAll;
    juce::TextButton presetBtn;   // 現在的 preset；點開是清單、存檔
    EnvPad pad;
    PresetBox presets;
    juce::TooltipWindow tips;
    juce::Rectangle<int> dealBox, grainBox, ringBox, seqBox, lfoBox;
    juce::StringArray testClicks;             // 獨立版測試用：--click=x,y;x,y,alt（視窗座標，每半秒點一個）
    int testTick = 0;
};

NongEditor::NongEditor (NongProcessor& p) : AudioProcessorEditor (p), proc (p), impl (std::make_unique<Impl> (p))
{
    setLookAndFeel (&impl->look);
    juce::LookAndFeel::setDefaultLookAndFeel (&impl->look);
    auto& i = *impl;
    for (auto* l : i.lanes) addAndMakeVisible (l);
    for (auto* l : i.lfos) addAndMakeVisible (l);
    for (auto* m : i.macs) addChildComponent (m);
    for (auto* m : i.macBars) addAndMakeVisible (m);
    addAndMakeVisible (i.scenes);
    addAndMakeVisible (i.dealOffset);
    addAndMakeVisible (i.dealHold);
    addAndMakeVisible (i.freeze);
    i.cueBtn.setButtonText ("CUE");
    i.cueBtn.setTooltip ("All four tracks jump to their cue points and play from there, together. Set a track's cue by clicking the thin strip above its waveform (Alt-click removes it); a track with no cue starts from the beginning of its window. MIDI note E4 does the same");
    i.cueBtn.onClick = [this] { proc.cueAll(); };
    addAndMakeVisible (i.cueBtn);
    i.dealHold.setTooltip ("Stops the handoff needle where it is. Drag the needle in the PHASE ring (or turn Offset) to choose by hand whose turn it is");
    i.freeze.setTooltip ("Everything stands still: the Audio In tape locks, all four LFOs hold, the handoff needle stops. Click again to let go. MIDI note D4 does the same while held");
    addAndMakeVisible (i.morph);
    i.morph.bar.setTooltip ("Slides the knobs from the current scene towards the TO scene. Menus and switches do not slide: click the scene to land on it");
    // LFO 那一條的兩頁：四顆 LFO，或四顆 Macro 的指派
    addChildComponent (i.env);
    for (auto* f : i.fxs) addChildComponent (f);
    addChildComponent (i.room);
    i.tabFx.setButtonText ("FX");
    i.tabFx.setTooltip ("Each track's Level, Delay and Reverb");
    i.tabFx.onClick = [this] { if (impl->tabFx.getToggleState()) showPage (3); };
    i.tabEnv.setButtonText ("ENV");
    i.tabEnv.setTooltip ("Envelope follower: the louder the Audio In, the further it pushes whatever you map it to");
    i.tabEnv.onClick = [this] { if (impl->tabEnv.getToggleState()) showPage (2); };
    for (auto* b : { &i.tabLfo, &i.tabMac, &i.tabEnv, &i.tabFx })
    {
        addAndMakeVisible (b);
        b->setClickingTogglesState (true);
        b->setRadioGroupId (77);
    }
    i.hTabWheel.setButtonText ("WHEEL"); i.hTabBlend.setButtonText ("BLEND");
    i.hTabWheel.setTooltip ("The wheel: one LFO hands each band from track to track");
    i.hTabBlend.setTooltip ("Other ways for the tracks to merge. All at 0 = the wheel alone");
    i.hTabMove.setButtonText ("MOVE");
    i.hTabMove.setTooltip ("The four balls in the PHASE ring move by themselves: each one spins, wanders, pulls and pushes the others, gets kicked by the needle. While this page is open, click one ball and then another to draw a line between them");
    i.hTabMove.onClick = [this] { if (impl->hTabMove.getToggleState()) { impl->dealPage = 2; resized(); } };
    for (auto* k : i.spins)
    {
        addAndMakeVisible (k);
        k->slider.setTooltip ("This ball goes round by itself. 100 % would be as fast as the needle: + runs with it (this track stays in front longer), - runs against it (comes round more often). Still = stays where you put it. LFO on Phase = back and forth instead of round");
    }
    i.dealLines.box.setTooltip ("Who pulls and who pushes whom. Repel: all keep away. Attract: all gather. Chase: each runs after the next one. Pairs: 1-2 and 3-4 stick together. Hunt: 2, 3, 4 go after 1. Own: lines you drew by clicking balls in the ring");
    i.dealPull.slider.setTooltip ("How strong the lines are. The one knob to ride live: map it to a Macro, an LFO or MIDI");
    i.dealRoam.slider.setTooltip ("The balls wander at random. Same Seed and same place in the song = same path");
    i.dealKick.slider.setTooltip ("The needle knocks a ball away when it reaches it. Its lines drag the others along");
    i.dealReturn.box.setTooltip ("Every so many bars the balls let go of what the lines, Roam and Kick did, slide back home and set off again, so the same bar moves the same way every time. (Spin does not need it: it follows the song position.) Off = never: it keeps growing and never repeats");
    i.homeBtn.setButtonText ("HOME");
    i.homeBtn.setTooltip ("Now: the balls let go of what the lines, Roam and Kick did and slide back home, then set off again. A spinning ball keeps going round with the song (with Return Off it goes home too)");
    i.homeBtn.onClick = [this] { if (auto* p = proc.apvts.getParameter ("dealHome")) p->setValueNotifyingHost (1.0f); };
    addAndMakeVisible (i.homeBtn);
    i.seqWet.slider.setTooltip ("Fades the whole sequence in and out: gate and all glitch rows together. 0 % = the sound before the sequencer. (Depth only sets how far the gate closes)");
    for (auto* b : { &i.hTabWheel, &i.hTabBlend, &i.hTabMove }) { addAndMakeVisible (b); b->setClickingTogglesState (true); b->setRadioGroupId (79); }
    i.hTabWheel.setToggleState (true, juce::dontSendNotification);
    i.hTabWheel.onClick = [this] { if (impl->hTabWheel.getToggleState()) { impl->dealPage = 0; resized(); } };
    i.hTabBlend.onClick = [this] { if (impl->hTabBlend.getToggleState()) { impl->dealPage = 1; resized(); } };
    i.dealListen.slider.setTooltip ("Listen to the sound instead of the clock. Right: each band goes to whichever track is loudest there. Left: to the quietest (tracks fill each other's holes). Centre = wheel only. The wheel still leans the choice");
    i.dealCross.slider.setTooltip ("Each track takes on the spectral shape of the others while keeping its own detail: the tracks become one sound instead of taking turns");
    i.dealDrift.slider.setTooltip ("Every band's wheel turns at its own speed (up to 30 % apart), so the pattern takes a very long time to repeat");
    i.dealSmear.slider.setTooltip ("A band that is handed away does not fade: it freezes and blurs into a tail");
    i.dealSpace.slider.setTooltip ("Bands move across the stereo field as they change hands: in from the left, out to the right");
    i.gTabTime.setButtonText ("TIME"); i.gTabTone.setButtonText ("TONE");
    i.gTabTime.setTooltip ("When grains appear and how many: rate, size, jitter, density, which track, where in the sound");
    i.gTabTone.setTooltip ("What each grain is like: its own envelope, filter, pitch, level, direction");
    for (auto* b : { &i.gTabTime, &i.gTabTone }) { addAndMakeVisible (b); b->setClickingTogglesState (true); b->setRadioGroupId (78); }
    i.gTabTime.setToggleState (true, juce::dontSendNotification);
    i.gTabTime.onClick = [this] { if (impl->gTabTime.getToggleState()) { impl->grainPage = 0; resized(); } };
    i.gTabTone.onClick = [this] { if (impl->gTabTone.getToggleState()) { impl->grainPage = 1; resized(); } };
    i.grainAtk.slider.setTooltip ("How much of each grain is fade-in. 0 % = hard cut (clicks). Attack + Release under 100 % leaves a flat top = fuller, louder grains");
    i.grainRel.slider.setTooltip ("How much of each grain is fade-out. 0 % = hard cut");
    i.grainJitter.slider.setTooltip ("Grains leave the grid: each one is delayed by a random part of its slot. 0 % = machine gun, 100 % = rain. Same Seed = same rain every time");
    i.grainDens.slider.setTooltip ("Chance that a slot actually plays a grain. Turn down for sparse, broken textures");
    i.grainSizeRnd.slider.setTooltip ("Each grain is randomly shortened by up to this much");
    i.grainLevelRnd.slider.setTooltip ("Each grain is randomly quieter by up to this much");
    i.grainFiltRnd.slider.setTooltip ("Each grain gets its own cutoff, up to this many octaves above or below Freq");
    i.grainFiltEnv.slider.setTooltip ("Cutoff follows the grain's own envelope: each grain opens (+) or closes (-) by this many octaves");
    i.tabLfo.setButtonText ("LFO");
    i.tabMac.setButtonText ("MAC");
    i.tabMac.setTooltip ("Show where the four Macro knobs (M1-M4 at the top) are sent");
    i.tabLfo.setToggleState (true, juce::dontSendNotification);
    i.tabLfo.onClick = [this] { if (impl->tabLfo.getToggleState()) showPage (0); };
    i.tabMac.onClick = [this] { if (impl->tabMac.getToggleState()) showPage (1); };
    for (juce::Component* c : std::initializer_list<juce::Component*> { &i.ring, &i.strip, &i.dealSync, &i.dealRate, &i.dealHz, &i.dealWave, &i.hardness,
             &i.dealListen, &i.dealCross, &i.dealDrift, &i.dealSmear, &i.dealSpace, &i.dealLines, &i.dealReturn, &i.dealPull, &i.dealRoam, &i.dealKick, &i.seqWet,
             &i.spread, &i.spreadMode, &i.depth, &i.grainOn, &i.grainSync, &i.grainRate, &i.grainHz, &i.grainSize, &i.chaos, &i.spray, &i.scatter, &i.grainRev, &i.grainShape, &i.grainPitchRnd, &i.grainScale,
             &i.grainAtk, &i.grainRel, &i.grainJitter, &i.grainDens, &i.grainSizeRnd, &i.grainLevelRnd, &i.grainFiltType, &i.grainFiltHz, &i.grainFiltQ, &i.grainFiltRnd, &i.grainFiltEnv,
             &i.seed, &i.master, &i.play, &i.meter, &i.seqOn, &i.seqRate, &i.seqLen, &i.seqSwing, &i.seqDepth, &i.cells, &i.allBtn, &i.rndBtn, &i.pad, &i.presets, &i.seqLP, &i.seqHP, &i.seqBits, &i.seqSR })
        addAndMakeVisible (c);
    addAndMakeVisible (i.presetBtn);
    i.presetBtn.setTooltip ("Presets: the whole way of playing (every knob, LFO / Macro mappings, the sequence). They never touch the sounds you loaded, the windows, Mute, Audio In or Master. Click: pick one, or save your own");
    i.presetBtn.onClick = [this]
    {
        juce::PopupMenu m;
        // 內建：照分類排成子選單
        juce::StringArray cats;
        for (int n = 0; n < NongProcessor::numFactoryPresets(); ++n) cats.addIfNotAlreadyThere (NongProcessor::factoryPresetCategory (n));
        m.addSectionHeader ("Factory");
        for (const auto& c : cats)
        {
            juce::PopupMenu sub;
            for (int n = 0; n < NongProcessor::numFactoryPresets(); ++n)
                if (NongProcessor::factoryPresetCategory (n) == c) sub.addItem (1000 + n, NongProcessor::factoryPresetName (n), true, proc.presetName == NongProcessor::factoryPresetName (n));
            m.addSubMenu (c, sub);
        }
        const auto users = NongProcessor::userPresets();
        m.addSectionHeader ("Yours");
        if (users.isEmpty()) m.addItem (1, "(none yet)", false);
        for (int n = 0; n < users.size(); ++n) m.addItem (5000 + n, users[n], true, proc.presetName == users[n]);
        m.addSeparator();
        m.addItem (2, "Save as...");
        if (users.contains (proc.presetName)) m.addItem (3, "Save over \"" + proc.presetName + "\"");
        m.addItem (4, "Show presets folder");
        juce::Component::SafePointer<NongEditor> safe (this);
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&impl->presetBtn), [safe, users] (int r)
        {
            if (safe == nullptr || r == 0) return;
            auto& p = safe->proc;
            if (r >= 5000) p.loadUserPreset (users[r - 5000]);
            else if (r >= 1000) p.loadFactoryPreset (r - 1000);
            else if (r == 3) p.saveUserPreset (p.presetName);
            else if (r == 4) { NongProcessor::presetDir().createDirectory(); NongProcessor::presetDir().revealToUser(); }
            else if (r == 2)
            {
                auto* w = new juce::AlertWindow ("Save preset", "Name for this preset. Same name = replace it.", juce::MessageBoxIconType::NoIcon, safe.getComponent());
                w->addTextEditor ("name", NongProcessor::userPresets().contains (p.presetName) ? p.presetName : juce::String(), "");
                w->addButton ("Save", 1, juce::KeyPress (juce::KeyPress::returnKey));
                w->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
                w->enterModalState (true, juce::ModalCallbackFunction::create ([safe, w] (int ok)
                {
                    if (ok == 1 && safe != nullptr) safe->proc.saveUserPreset (w->getTextEditorContents ("name"));
                }), true);
            }
        });
    };
    addAndMakeVisible (i.rndAll);
    i.rndAll.setButtonText ("RND");
    i.rndAll.setTooltip ("Nudges every knob a little, at random. Volumes and on/off switches are left alone. Right-click: how far, which sections");
    addAndMakeVisible (i.undoBtn);
    i.undoBtn.setButtonText ("Undo");
    i.undoBtn.onClick = [this] { proc.undo(); };
    i.rndAll.onClick = [this] { proc.randomizeAll(); };
    i.rndAll.onRight = [this]
    {
        juce::PopupMenu m;
        const int cur = juce::roundToInt (proc.apvts.getRawParameterValue ("rndAmt")->load() * 100.0f);
        m.addSectionHeader ("How far");
        for (int pc : { 5, 10, 25, 50, 100 }) m.addItem (pc, juce::String (pc) + " %", true, pc == cur);
        m.addSectionHeader ("Which sections");
        const std::pair<int, const char*> secs[] = { { NongProcessor::RndTracks, "Tracks (window, speed, pitch, pan, phase)" }, { NongProcessor::RndFilters, "Track filters" },
                                                     { NongProcessor::RndHandoff, "Handoff" }, { NongProcessor::RndGrain, "Grain" },
                                                     { NongProcessor::RndLfo, "LFOs and Macro amounts" }, { NongProcessor::RndSeq, "Seq knobs" }, { NongProcessor::RndSends, "Level, Delay, Reverb" } };
        for (const auto& sc : secs) m.addItem (1000 + sc.first, sc.second, true, (proc.rndMask & sc.first) != 0);
        juce::Component::SafePointer<NongEditor> safe (this);
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&impl->rndAll), [safe] (int r)
        {
            if (safe == nullptr) return;
            auto& p = safe->proc;
            if (r > 1000) { p.rndMask ^= (r - 1000); p.touched(); }
            else if (r > 0) if (auto* prm = p.apvts.getParameter ("rndAmt")) prm->setValueNotifyingHost ((float) r / 100.0f);
        });
    };
    i.rndBtn.setButtonText ("Rnd");
    i.rndBtn.setTooltip ("Randomise the GATE row (keeps each step's envelope). Each row also has its own R on the right");
    i.rndBtn.onClick = [this] { proc.randomizeSeq(); };
    i.allBtn.setTooltip ("On: the envelope panel edits every step. Off: click a step to select it, then edit only that one");
    i.allBtn.setButtonText ("All");
    i.allBtn.setClickingTogglesState (true);
    i.allBtn.setToggleState (proc.seqAll, juce::dontSendNotification);
    i.allBtn.onClick = [this] { proc.seqAll = impl->allBtn.getToggleState(); };
    i.space.proc = &proc;

    // 每顆旋鈕是 LFO 的哪個去處：照參數的名字對（t3_pitch → 第 3 軌的 Pitch）
    eachKnob (*this, [&] (Knob& k)
    {
        i.knobs.push_back (&k);
        const bool perTrack = k.paramId.length() > 3 && k.paramId[0] == 't' && k.paramId[2] == '_' && k.paramId[1] >= '1' && k.paramId[1] <= '4';
        const auto name = perTrack ? k.paramId.substring (3) : k.paramId;
        for (int t = MNone + 1; t < kNumTargets; ++t)
            if (name == modSpec (t).id && perTrack == perTrackTarget (t))
            {
                k.target = t;
                k.track = perTrack ? k.paramId[1] - '1' : -1;
            }
        // 軌道上的旋鈕：點了 = 四條都推（之後在那一格的小框切 All／1／2／3／4）；Alt-點 = 只推這一條
        k.onPick = [this] (Knob& kk, bool alt)
        {
            if (kk.target == MNone) { impl->hint.no (kk.name); return; }   // 這顆指不過去：說出來，繼續等
            proc.assignMod (kk.target, perTrackTarget (kk.target) && alt ? kk.track : -1);
        };
    });
    if (proc.wrapperType == juce::AudioProcessor::wrapperType_Standalone)
        for (const auto& a : juce::JUCEApplicationBase::getCommandLineParameterArray())
        {
            if (a.startsWith ("--click=")) i.testClicks = juce::StringArray::fromTokens (a.substring (8), ";", "");
            if (a.startsWith ("--scale=")) proc.uiScale = a.substring (8).getFloatValue();   // 測試用：開起來就是這個縮放
        }
    // 視窗可以拉：右下角拖，整個介面等比例縮放（0.6 到 1.5 倍），大小跟著 set 存
    const float sc = juce::jlimit (0.6f, 1.5f, proc.uiScale);   // 先讀：下面設限制時視窗會先被撐到最小，那一下會改到 uiScale
    setResizable (true, true);
    getConstrainer()->setFixedAspectRatio ((double) kW / kH);
    setResizeLimits (kW * 6 / 10, kH * 6 / 10, kW * 3 / 2, kH * 3 / 2);
    setSize (juce::roundToInt ((float) kW * sc), juce::roundToInt ((float) kH * sc));
    addChildComponent (i.hint);
    proc.cancelMap();
    startTimerHz (30);
    timerCallback();
}

void NongEditor::showPage (int n)
{
    if (n != impl->page && n != 3) proc.cancelMap();   // 在等的那一格看不到了，就不等了（FX 頁例外：就是要去那裡點旋鈕）
    impl->page = n;
    resized();
}

bool NongEditor::keyPressed (const juce::KeyPress& k)
{
    if (k != juce::KeyPress::escapeKey || proc.mapLfo < 0) return false;   // 其他的鍵照樣交給 Live
    proc.cancelMap();
    return true;
}

NongEditor::~NongEditor()
{
    stopTimer();
    proc.cancelMap();
    if (impl->keyTarget != nullptr) impl->keyTarget->removeKeyListener (&impl->space);
    juce::LookAndFeel::setDefaultLookAndFeel (nullptr);
    setLookAndFeel (nullptr);
}

void NongEditor::paint (juce::Graphics& g)
{
    g.fillAll (kBg);
    g.addTransform (juce::AffineTransform::scale ((float) getWidth() / (float) kW));   // 版面一律照 kW×kH 排，再整個縮放
    g.setColour (kText);
    g.setFont (juce::Font (juce::FontOptions (22.0f, juce::Font::bold)));
    g.drawText (u8 ("弄"), 14, 6, 40, 30, juce::Justification::centredLeft);
    for (auto box : { impl->ringBox, impl->dealBox, impl->grainBox, impl->seqBox, impl->lfoBox })
    {
        g.setColour (kPanel);
        g.fillRoundedRectangle (box.toFloat(), 5.0f);
    }
    g.setColour (kDim);
    g.setFont (juce::Font (juce::FontOptions (12.0f, juce::Font::bold)));
    g.drawText ("HANDOFF", impl->dealBox.reduced (10, 6), juce::Justification::topLeft);
    g.drawText ("GRAIN", impl->grainBox.reduced (10, 6), juce::Justification::topLeft);
    g.drawText ("Pitch / Scan / Count: on each track", impl->grainBox.reduced (10, 6), juce::Justification::topRight);
    g.drawText ("PHASE", impl->ringBox.reduced (10, 6), juce::Justification::topLeft);
}

void NongEditor::resized()
{
    auto& i = *impl;
    // 版面一律照 kW×kH 排；視窗被拉大拉小時，每個元件整個等比例縮放
    const float sc = (float) getWidth() / (float) kW;
    if (getWidth() > 100) proc.uiScale = sc;
    for (auto* c : getChildren())
        if (dynamic_cast<juce::ResizableCornerComponent*> (c) == nullptr) c->setTransform (juce::AffineTransform::scale (sc));
    auto r = juce::Rectangle<int> (0, 0, kW, kH).reduced (8);
    auto topBar = r.removeFromTop (32);
    i.play.setBounds (topBar.removeFromRight (100).withTrimmedBottom (5));
    topBar.removeFromRight (8);
    i.meter.setBounds (topBar.removeFromRight (108).withTrimmedBottom (5));
    topBar.removeFromLeft (38);
    topBar = topBar.withTrimmedBottom (6).withTrimmedTop (1);
    i.scenes.setBounds (topBar.removeFromLeft (SceneBar::kCell * kScenes + 90));
    topBar.removeFromLeft (8);
    i.morph.setBounds (topBar.removeFromLeft (112));
    topBar.removeFromLeft (14);
    for (auto* m : i.macBars) { m->setBounds (topBar.removeFromLeft (66)); topBar.removeFromLeft (4); }
    topBar.removeFromLeft (8);
    i.freeze.setBounds (topBar.removeFromLeft (60));
    topBar.removeFromLeft (4);
    i.cueBtn.setBounds (topBar.removeFromLeft (40));
    topBar.removeFromLeft (4);
    i.rndAll.setBounds (topBar.removeFromLeft (40));
    topBar.removeFromLeft (4);
    i.undoBtn.setBounds (topBar.removeFromLeft (44));
    topBar.removeFromLeft (8);
    topBar.removeFromRight (8);
    i.presetBtn.setBounds (topBar);
    auto bottom = r.removeFromBottom (226);
    i.seqBox = r.removeFromBottom (140).withTrimmedTop (4);
    {
        auto b = i.seqBox.reduced (8, 6);
        // 左邊：上排是開關、一格多長、預設；下排是六顆旋鈕（步數、深度，和 glitch 四排各自的量）
        auto left = b.removeFromLeft (336);
        auto top = left.removeFromTop (left.getHeight() / 2 - 4);
        i.seqOn.setBounds (top.removeFromLeft (62).withSizeKeepingCentre (54, 28));
        i.seqRate.setBounds (top.removeFromLeft (78).reduced (2, 6));
        i.presets.setBounds (top.reduced (2, 6));
        const int kw = left.getWidth() / 8;
        for (auto* k : { &i.seqLen, &i.seqSwing, &i.seqDepth, &i.seqLP, &i.seqHP, &i.seqBits, &i.seqSR, &i.seqWet }) k->setBounds (left.removeFromLeft (kw).reduced (1, 0));
        b.removeFromLeft (4);
        i.pad.setBounds (b.removeFromRight (270).withTrimmedTop (30));
        auto col = b.removeFromRight (54).withTrimmedTop (30).withSizeKeepingCentre (44, 54);
        i.allBtn.setBounds (col.removeFromTop (24));
        i.rndBtn.setBounds (col.removeFromBottom (24));
        i.cells.setBounds (b.reduced (0, 2));
    }
    // 四顆總 LFO：在軌道和序列中間，一顆一格
    i.lfoBox = r.removeFromBottom (190).withTrimmedTop (4);
    {
        auto b = i.lfoBox.reduced (8, 6);
        auto tabs = b.removeFromLeft (38).withSizeKeepingCentre (36, 124);
        for (auto* t : { &i.tabLfo, &i.tabMac, &i.tabEnv, &i.tabFx }) t->setBounds (tabs.removeFromTop (31).withTrimmedBottom (3));
        {
            auto fx = b;
            i.room.setBounds (fx.removeFromRight (110));
            const int fw = fx.getWidth() / kTracks;
            for (auto* f : i.fxs) { f->setBounds (fx.removeFromLeft (fw).reduced (8, 0)); f->setVisible (i.page == 3); }
            i.room.setVisible (i.page == 3);
        }
        i.env.setBounds (b.withWidth (b.getWidth() / 2).reduced (6, 0));
        i.env.setVisible (i.page == 2);
        const int w = b.getWidth() / kLfos;
        for (int n = 0; n < kLfos; ++n)
        {
            const auto cellArea = b.removeFromLeft (w).reduced (6, 0);
            i.lfos[n]->setBounds (cellArea);
            i.macs[n]->setBounds (cellArea);
            i.lfos[n]->setVisible (i.page == 0);
            i.macs[n]->setVisible (i.page == 1);
        }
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
        auto head = i.dealBox.reduced (8, 4).removeFromTop (18).withTrimmedLeft (70);
        i.hTabWheel.setBounds (head.removeFromLeft (52));
        head.removeFromLeft (3);
        i.hTabBlend.setBounds (head.removeFromLeft (52));
        head.removeFromLeft (3);
        i.hTabMove.setBounds (head.removeFromLeft (52));
        auto row1 = b.removeFromTop (b.getHeight() / 2), row2 = b;
        const bool pg0 = i.dealPage == 0;
        for (juce::Component* c : std::initializer_list<juce::Component*> { &i.dealSync, &i.dealRate, &i.dealHz, &i.dealWave, &i.spreadMode, &i.hardness, &i.spread, &i.depth, &i.dealOffset, &i.dealHold }) c->setVisible (pg0);
        for (juce::Component* c : std::initializer_list<juce::Component*> { &i.dealListen, &i.dealCross, &i.dealDrift, &i.dealSmear, &i.dealSpace }) c->setVisible (i.dealPage == 1);
        for (juce::Component* c : std::initializer_list<juce::Component*> { &i.dealLines, &i.dealReturn, &i.dealPull, &i.dealRoam, &i.dealKick, &i.homeBtn }) c->setVisible (i.dealPage == 2);
        for (auto* k : i.spins) k->setVisible (i.dealPage == 2);
        i.ring.editLines = i.dealPage == 2;
        if (pg0)
        {
            const int w = row1.getWidth() / 4;
            i.dealSync.setBounds (row1.removeFromLeft (w).withSizeKeepingCentre (78, 24));
            auto rate = row1.removeFromLeft (w).reduced (2, 6);
            i.dealRate.setBounds (rate);
            i.dealHz.setBounds (rate);
            i.dealWave.setBounds (row1.removeFromLeft (w).reduced (2, 6));
            i.spreadMode.setBounds (row1.removeFromLeft (w).reduced (2, 6));
            const int w2 = row2.getWidth() / 5;
            i.hardness.setBounds (row2.removeFromLeft (w2).reduced (2, 2));
            i.spread.setBounds (row2.removeFromLeft (w2).reduced (2, 2));
            i.depth.setBounds (row2.removeFromLeft (w2).reduced (2, 2));
            i.dealOffset.setBounds (row2.removeFromLeft (w2).reduced (2, 2));
            i.dealHold.setBounds (row2.withSizeKeepingCentre (52, 24));
        }
        else if (i.dealPage == 2)
        {
            // 上排：每顆球自己轉；下排：球跟球、球跟針之間的事
            const int w = 60;
            for (auto* k : i.spins) k->setBounds (row1.removeFromLeft (w).reduced (1, 2));
            i.homeBtn.setBounds (row1.withSizeKeepingCentre (56, 24));
            i.dealLines.setBounds (row2.removeFromLeft (76).reduced (1, 6));
            i.dealPull.setBounds (row2.removeFromLeft (56).reduced (1, 2));
            i.dealRoam.setBounds (row2.removeFromLeft (56).reduced (1, 2));
            i.dealKick.setBounds (row2.removeFromLeft (56).reduced (1, 2));
            i.dealReturn.setBounds (row2.reduced (1, 6));
        }
        else
        {
            // 上排：誰拿到頻段的規則（聽聲音、揉在一起）；下排：疊在上面的（不重複、拖尾巴、在空間裡走）
            const int w = row1.getWidth() / 2;
            i.dealListen.setBounds (row1.removeFromLeft (w).reduced (2, 2));
            i.dealCross.setBounds (row1.reduced (2, 2));
            const int w2 = row2.getWidth() / 3;
            i.dealDrift.setBounds (row2.removeFromLeft (w2).reduced (2, 2));
            i.dealSmear.setBounds (row2.removeFromLeft (w2).reduced (2, 2));
            i.dealSpace.setBounds (row2.reduced (2, 2));
        }
    }
    bottom.removeFromLeft (6);

    i.grainBox = bottom;
    {
        auto head = i.grainBox.reduced (8, 4).removeFromTop (18).withTrimmedLeft (50);
        i.gTabTime.setBounds (head.removeFromLeft (44));
        head.removeFromLeft (3);
        i.gTabTone.setBounds (head.removeFromLeft (44));
        auto b = i.grainBox.reduced (8).withTrimmedTop (18);
        auto row1 = b.removeFromTop (b.getHeight() / 2), row2 = b;
        const int w = row1.getWidth() / 6;
        const bool pg0 = i.grainPage == 0;
        // 兩頁都有：Grain 開關（最左）、Master（最右）
        for (juce::Component* c : std::initializer_list<juce::Component*> { &i.grainSync, &i.grainRate, &i.grainHz, &i.grainSize, &i.grainJitter, &i.grainDens, &i.chaos, &i.grainSizeRnd, &i.spray, &i.scatter, &i.seed }) c->setVisible (pg0);
        for (juce::Component* c : std::initializer_list<juce::Component*> { &i.grainFiltType, &i.grainFiltHz, &i.grainFiltQ, &i.grainScale, &i.grainAtk, &i.grainRel, &i.grainLevelRnd, &i.grainRev, &i.grainPitchRnd, &i.grainFiltRnd, &i.grainFiltEnv }) c->setVisible (! pg0);
        i.grainShape.setVisible (false);   // 被 Attack／Release 取代；參數還在，舊專案和已經指過去的 LFO 照舊
        i.grainOn.setBounds (row1.removeFromLeft (w).withSizeKeepingCentre (56, 30));
        const int w2 = row2.getWidth() / 7;
        if (pg0)
        {
            i.grainSync.setBounds (row1.removeFromLeft (w).withSizeKeepingCentre (62, 24));
            auto rate = row1.removeFromLeft (w).reduced (2, 6);
            i.grainRate.setBounds (rate);
            i.grainHz.setBounds (rate);
            i.grainSize.setBounds (row1.removeFromLeft (w).reduced (2, 2));
            row1.removeFromLeft (w);
            for (auto* k : { &i.grainJitter, &i.grainDens, &i.chaos, &i.grainSizeRnd, &i.spray, &i.scatter, &i.seed }) k->setBounds (row2.removeFromLeft (w2).reduced (1, 2));
        }
        else
        {
            i.grainFiltType.setBounds (row1.removeFromLeft (w).reduced (1, 6));
            i.grainFiltHz.setBounds (row1.removeFromLeft (w).reduced (2, 2));
            i.grainFiltQ.setBounds (row1.removeFromLeft (w).reduced (2, 2));
            i.grainScale.setBounds (row1.removeFromLeft (w).reduced (1, 6));
            for (auto* k : { &i.grainAtk, &i.grainRel, &i.grainLevelRnd, &i.grainRev, &i.grainPitchRnd, &i.grainFiltRnd, &i.grainFiltEnv }) k->setBounds (row2.removeFromLeft (w2).reduced (1, 2));
        }
        i.master.setBounds (row1.reduced (2, 2));
    }
}

void NongEditor::timerCallback()
{
    if (impl->presetBtn.getButtonText() != proc.presetName) impl->presetBtn.setButtonText (proc.presetName);
    auto& i = *impl;
    if (! i.testClicks.isEmpty() && ++i.testTick >= 60 && i.testTick % 15 == 0)
    {
        const auto f = juce::StringArray::fromTokens (i.testClicks[0], ",", "");
        i.testClicks.remove (0);
        const juce::Point<int> pt (f[0].getIntValue(), f[1].getIntValue());
        if (auto* c = getComponentAt (pt))
        {
            const auto rel = c->getLocalPoint (this, pt).toFloat();
            const juce::ModifierKeys mods (juce::ModifierKeys::leftButtonModifier | (f.size() > 2 ? juce::ModifierKeys::altModifier : 0));
            const juce::MouseEvent e (juce::Desktop::getInstance().getMainMouseSource(), rel, mods, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                                      c, c, juce::Time::getCurrentTime(), rel, juce::Time::getCurrentTime(), 1, false);
            c->mouseDown (e);
            c->mouseUp (e);
        }
    }
    const bool ds = i.dealSync.isSync, gs = i.grainSync.isSync;
    i.dealRate.setVisible (ds && i.dealPage == 0);
    i.dealHz.setVisible (! ds && i.dealPage == 0);
    i.grainRate.setVisible (gs && i.grainPage == 0);
    i.grainHz.setVisible (! gs && i.grainPage == 0);
    for (auto* l : i.lanes) { l->tick(); l->repaint (l->wave.expanded (4).withLeft (0).withTop (0)); l->pad.repaint(); }
    for (auto* l : i.lfos) l->tick();
    for (auto* m : i.macs) m->tick();
    i.env.tick();
    { bool wet = false; for (auto* f : i.fxs) { f->tick(); wet = wet || f->inRoom(); } if (const float a = wet ? 1.0f : 0.32f; i.room.getAlpha() != a) i.room.setAlpha (a); }
    i.scenes.tick();
    if (const int n = proc.undoCount(); n != i.undoShown)
    {
        i.undoShown = n;
        i.undoBtn.setEnabled (n > 0);
        i.undoBtn.setAlpha (n > 0 ? 1.0f : 0.4f);
        i.undoBtn.setTooltip (n > 0 ? "Undo: " + proc.undoName() + "   (" + juce::String (n) + (n == 1 ? " step" : " steps") + " back). Only puts back what that step changed; knobs you turned since then stay"
                                    : juce::String ("Undo: RND, presets, scenes, patterns, Rnd / R, clearing or loading a track. Nothing to undo yet"));
    }
    i.morph.bar.updateText();
    i.meter.tick();

    // 現在沒作用的控制變暗（還是可以轉，只是提醒你它現在聽不到）
    {
        auto dim = [] (juce::Component& c, bool active) { const float a = active ? 1.0f : 0.32f; if (c.getAlpha() != a) c.setAlpha (a); };
        const bool grain = i.grainOn.getToggleState(), seq = i.seqOn.getToggleState();
        int sounding = 0;
        for (auto* l : i.lanes) sounding += l->hasContent() && ! proc.silenced (l->track) ? 1 : 0;
        for (juce::Component* c : std::initializer_list<juce::Component*> { &i.grainSync, &i.grainRate, &i.grainHz, &i.grainSize, &i.chaos, &i.spray, &i.scatter, &i.grainRev, &i.grainShape, &i.grainPitchRnd, &i.grainScale,
               &i.grainAtk, &i.grainRel, &i.grainJitter, &i.grainDens, &i.grainSizeRnd, &i.grainLevelRnd, &i.grainFiltType }) dim (*c, grain);
        {
            const bool gf = grain && i.grainFiltType.box.getSelectedItemIndex() > 0;
            for (juce::Component* c : std::initializer_list<juce::Component*> { &i.grainFiltHz, &i.grainFiltQ, &i.grainFiltRnd, &i.grainFiltEnv }) dim (*c, gf);
        }
        for (auto* l : i.lanes)
        {
            dim (*l->knobs[4], grain);   // Count
            { const bool fxOn = l->fxType->box.getSelectedItemIndex() > 0; dim (*l->knobs[6], fxOn); dim (*l->knobs[7], fxOn); }
            // 開粒子時 Speed 只管讀的位置走多快，不動音高（跟 Pitch 分開）：換個名字讓人看得到
            const bool g2 = grain && l->knobs[4]->slider.getValue() >= 1.0;
            const char* nm = g2 ? "Scan" : "Speed";
            if (l->knobs[3]->name != nm)
            {
                l->knobs[3]->name = nm;
                l->knobs[3]->refresh();
                l->knobs[3]->slider.setTooltip (g2 ? "Grain on: how fast the read position travels through the sound. It does not change pitch (Pitch does). 0 = stay on one spot, negative = backwards"
                                            : "Playback speed. Without Grain it also shifts pitch, like a turntable; turn Grain on and Speed / Pitch become independent");
            }
        }
        for (juce::Component* c : std::initializer_list<juce::Component*> { &i.seqRate, &i.seqLen, &i.seqSwing, &i.seqDepth, &i.seqLP, &i.seqHP, &i.seqBits, &i.seqSR, &i.seqWet, &i.cells, &i.pad, &i.presets }) dim (*c, seq);
        for (juce::Component* c : std::initializer_list<juce::Component*> { &i.dealSync, &i.dealRate, &i.dealHz, &i.dealWave, &i.hardness, &i.spread, &i.spreadMode, &i.depth, &i.strip, &i.ring, &i.dealListen, &i.dealCross, &i.dealDrift, &i.dealSmear, &i.dealSpace, &i.dealLines, &i.dealRoam, &i.dealKick, &i.homeBtn }) dim (*c, sounding >= 2);
        for (auto* k : i.spins) dim (*k, sounding >= 2);
        {
            float w[kTracks][kTracks]; proc.readLines (w);
            bool lines = false; for (const auto& row : w) for (float v : row) lines = lines || v != 0.0f;
            dim (i.dealPull, sounding >= 2 && lines);   // 沒有線 = 沒有東西可以推拉
            dim (i.dealReturn, sounding >= 2 && (lines || i.dealRoam.slider.getValue() > 0.0 || i.dealKick.slider.getValue() > 0.0));
        }
    }

    // 每顆旋鈕：滑鼠在上面時顯示數值；有 LFO 推它就畫出推的範圍和現在的位置；有一格 LFO 在等的時候變成可以點
    const bool armed = proc.mapLfo >= 0;
    i.hint.tick (*this, (float) getWidth() / (float) kW);
    if (armed != getWantsKeyboardFocus())   // 只有在等的時候才收鍵盤（為了 Esc）；平常鍵盤都是 Live 的
    {
        setWantsKeyboardFocus (armed);
        if (armed && isShowing()) grabKeyboardFocus(); else if (hasKeyboardFocus (true)) giveAwayKeyboardFocus();
    }
    const auto& view = proc.engine.view;
    for (auto* k : i.knobs)
    {
        k->tick();
        k->setArmed (armed);
        if (k->target == MNone) continue;
        float amount = 0.0f, now = 0.0f;
        int first = -1;
        for (int l = 0; l < kSources; ++l)
            for (int n = 0; n < kSlots; ++n)
            {
                const auto& m = proc.mods[l][n];
                if (m.target.load() != k->target) continue;
                const int trk = m.track.load();
                if (k->track >= 0 && trk >= 0 && trk != k->track) continue;
                const float a = i.pAmt[l][n]->load();
                if (a == 0.0f) continue;
                if (l < kLfos) { amount += std::abs (a) * i.pDepth[l]->load(); now += a * view.lfo[l][k->track >= 0 ? k->track : kTracks].load(); }
                else if (l < kEnvSrc) { amount += std::abs (a); now += a * i.pMac[l - kLfos]->load(); }   // Macro：值就是旋鈕的位置
                else { amount += std::abs (a); now += a * proc.envValue.load(); }                        // 音量跟隨
                if (first < 0) first = l;
            }
        const float push = proc.morphPush (k->target, k->track);   // 場景漸變也畫在旋鈕上
        if (push != 0.0f) { amount = juce::jmax (amount, std::abs (push)); now += push; }
        k->setMod (first >= 0 || push != 0.0f, amount, now, first >= 0 ? kSrcCol[first] : juce::Colour (0xfff08a4b));
    }
    i.presets.tick();

    // 獨立版：空白鍵 = 暫停／繼續。在 Live 裡不接鍵盤，空白鍵還是 Live 的。
    if (i.keyTarget == nullptr && isShowing() && proc.wrapperType == juce::AudioProcessor::wrapperType_Standalone)
        if (auto* top = getTopLevelComponent(); top != nullptr && top != this)
        {
            top->addKeyListener (&i.space);
            i.keyTarget = top;
        }
    i.ring.tick();
    i.play.tick();
    i.strip.repaint();
    i.cells.repaint();
    i.pad.repaint();
    if (i.allBtn.getToggleState() != proc.seqAll) i.allBtn.setToggleState (proc.seqAll, juce::dontSendNotification);
}
