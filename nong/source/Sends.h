// 弄 — 每軌的壓平（Leveler）、延遲（Echo），和四軌共用的空間（Room）
// 純 C++20，不依賴 JUCE；記憶體只在 prepare() 配置
//
// Leveler 在最前面（Colour、濾波器、發牌之前）：素材忽大忽小，後面每一段都會跟著亂。
// Echo 和 Room 在發牌之後：放在前面的話，一個頻段交出去的時候尾巴會跟著被切掉；
// 放在後面，這條交出去了、它的尾巴還在響，接手的那條就疊在尾巴上，聽起來是同一個聲音。
// Room 只有一個：四條在同一個房間裡。各開各的房間反而會把四條分開。
#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace nong
{
// ---------- 壓平 ----------
// 量現在多大聲，往同一個目標推：太小聲的拉上來、太大聲的壓下去。amt = 推多少（1 = 全部推到目標）。
struct Leveler
{
    static constexpr double kTarget = -20.0;   // dB（RMS）
    static constexpr int kEvery = 16;

    void prepare (double sampleRate) noexcept
    {
        sr = sampleRate > 1000.0 ? sampleRate : 48000.0;
        kHp   = (float) (1.0 - std::exp (-6.283185307 * 120.0 / sr));
        const double w = std::tan (3.14159265 * 30.0 / sr), n0 = 1.0 / (1.0 + 1.41421356 * w + w * w);   // 30 Hz 二階低切
        cb = n0; ca1 = 2.0 * (w * w - 1.0) * n0; ca2 = (1.0 - 1.41421356 * w + w * w) * n0;
        kFast = (float) (1.0 - std::exp (-1.0 / (0.010 * sr)));
        kSlow = (float) (1.0 - std::exp (-1.0 / (0.200 * sr)));
        pkRel = (float) std::exp (-1.0 / (0.050 * sr));
        onStep = (float) (1.0 / (0.030 * sr));
        reset();
    }

    void reset() noexcept
    {
        hp[0] = hp[1] = 0.0f;
        for (auto& z : cz) z[0] = z[1] = 0.0;
        eFast = eSlow = eAll = 0.0f;
        pk = 0.0f;
        db = 0.0; ref = -100.0; loud = -30.0;
        g = gTo = 1.0f; gStep = 0.0f;
        x = 0.0f;
        n = 0; warm = 0;
    }

    // 關著的時候只量、不碰聲音（一個位元都不改），所以一按下去就是對的音量，不用等它追。
    // maxUp：最多拉上來幾 dB。沒鎖的 Audio In 要小一點，不然你一停下來它就把麥克風推到嘯叫。
    void process (bool on, float amt, float maxUp, float& l, float& r) noexcept
    {
        // 先切掉 30 Hz 以下：吹氣、碰到麥克風的晃動聽不太到，推上來卻會把整個音量吃光
        const float il = cut (0, std::isfinite (l) ? l : 0.0f), ir = cut (1, std::isfinite (r) ? r : 0.0f);
        hp[0] += kHp * (il - hp[0]); hp[1] += kHp * (ir - hp[1]);   // 量的時候低音只算一部分（風、冷氣的隆隆聲）
        const float a = il - hp[0], b = ir - hp[1], e = 0.5f * (a * a + b * b);
        eAll += kSlow * (0.5f * (il * il + ir * ir) - eAll);
        eFast += kFast * (e - eFast);
        eSlow += (warm < 8192 ? 6.0f * kSlow : kSlow) * (e - eSlow);
        pk = std::max ({ std::abs (il), std::abs (ir), pk * pkRel });
        if (warm < 8192) ++warm;

        if (n-- <= 0)
        {
            n = kEvery - 1;
            const double dt = (double) kEvery / sr;
            // 平均的大小；突然冒出來的那一下允許比平均高 4 dB，再高就馬上壓
            const double body = 10.0 * std::log10 (std::max (1.0e-12, (double) std::max (eSlow, 0.4f * eFast)));
            const double lows = 10.0 * std::log10 (std::max (1.0e-12, (double) eAll)) - body;   // 低音比其他的大多少
            const double lv = body + std::max (0.0, lows - 8.0);
            ref = std::max (lv, ref - 10.0 * dt);
            loud = std::max (body, loud - 0.5 * dt);                                             // 這段素材大聲的時候多大聲
            double want = kTarget - lv;
            if (want > 0.0)
            {
                // 比大聲的時候小 28 dB 以上 = 底噪，不拉。整個檔都很小聲的話，這條線會跟著下去
                const double floor = std::clamp (loud - 28.0, -70.0, -48.0);
                want *= std::clamp ((body - floor + 8.0) / 8.0, 0.0, 1.0) * std::clamp ((18.0 - lows) / 8.0, 0.0, 1.0);   // 只剩隆隆聲也不拉
            }
            want = std::clamp (want * (double) amt, -40.0, (double) maxUp);
            if (want < db) db += (want - db) * (1.0 - std::exp (-dt / 0.004));   // 往下壓：4 ms
            else
            {
                // 往上拉：比剛剛小很多（一句話的停頓）就慢慢來，不然每個空隙的底噪都會被吸上來
                const double rate = lv < ref - 22.0 ? 4.0 : 120.0;
                db += std::min ((want - db) * (1.0 - std::exp (-dt / 0.090)), rate * dt);
            }
            gTo = (float) std::pow (10.0, db / 20.0);
            gStep = (gTo - g) / (float) kEvery;
        }
        g += gStep;

        if (on) x = std::min (1.0f, x + onStep); else if (x > 0.0f) x = std::max (0.0f, x - onStep);
        if (x <= 0.0f) return;
        // 拉上來的時候不讓任何一個尖峰超過 −6 dB（本來就更大的，不再加大）
        const float lim = g > 1.0f ? std::min (g, std::max (1.0f, 0.5f / std::max (1.0e-6f, pk))) : g;
        // 剛按下去的那 30 ms 從原本的聲音滑過來
        l = (std::isfinite (l) ? l : 0.0f) * (1.0f - x) + il * lim * x;
        r = (std::isfinite (r) ? r : 0.0f) * (1.0f - x) + ir * lim * x;
    }

    float shownDb() const noexcept { return x > 0.0f ? (float) db : 0.0f; }   // 給介面看：現在推了多少

private:
    float cut (int c, float v) noexcept
    {
        auto& z = cz[c];
        const double y = cb * v + z[0];
        z[0] = -2.0 * cb * v - ca1 * y + z[1];
        z[1] = cb * v - ca2 * y;
        return (float) y;
    }

    double sr = 48000.0, db = 0.0, ref = -100.0, loud = -30.0;
    double cb = 1.0, ca1 = 0.0, ca2 = 0.0, cz[2][2] = {};
    float eAll = 0.0f;
    float kHp = 0.0f, kFast = 0.0f, kSlow = 0.0f, pkRel = 0.0f, onStep = 0.0f;
    float hp[2] = {}, eFast = 0.0f, eSlow = 0.0f, pk = 0.0f, g = 1.0f, gTo = 1.0f, gStep = 0.0f, x = 0.0f;
    int n = 0, warm = 0;
};

// ---------- 延遲 ----------
// 送進來多少由外面決定：不送了，已經在裡面的還會自己響完。
struct Echo
{
    static constexpr int kLen = 1 << 18;       // 48k 時約 5.4 秒

    void prepare (double sampleRate)
    {
        sr = sampleRate > 1000.0 ? sampleRate : 48000.0;
        for (auto& b : buf) b.assign (kLen, 0.0f);
        kLp = (float) (1.0 - std::exp (-6.283185307 * std::min (7000.0, 0.4 * sr) / sr));
        kHp = (float) (1.0 - std::exp (-6.283185307 * 80.0 / sr));
        reset();
    }

    void reset() noexcept
    {
        w = filled = 0;
        for (int c = 0; c < 2; ++c) lp[c] = hp[c] = 0.0f;
        cur = old = -1.0; xf = 0;
        idle = 0; live = false;
    }

    bool ringing() const noexcept { return live; }

    // target：延遲幾個取樣點。小的變化用滑的（像轉錄音帶的馬達），跳很遠就 40 ms 交叉過去，不會咻一聲。
    void process (const float* in, double target, float fb, float* out) noexcept
    {
        target = std::clamp (target, 32.0, (double) (kLen - 8));
        if (cur < 0.0) cur = target;
        if (xf > 0) --xf;
        const double d = target - cur;
        if (std::abs (d) > 0.2 * cur) { if (xf == 0) { old = cur; cur = target; xf = xfLen(); } }
        else if (std::abs (d) < 0.01) cur = target;
        else cur += std::clamp (d * 12.0 / sr, -0.5, 0.5);

        float peak = 0.0f;
        const float u = xf > 0 ? (float) xf / (float) xfLen() : 0.0f;
        const float gn = 1.0f - u * u * (3.0f - 2.0f * u);
        for (int c = 0; c < 2; ++c)
        {
            float v = read (c, cur);
            if (xf > 0) v = v * gn + read (c, old) * (1.0f - gn);
            // 每繞一圈暗一點、薄一點，才會往後退，不會一直跟新的聲音搶
            lp[c] += kLp * (v - lp[c]);
            hp[c] += kHp * (lp[c] - hp[c]);
            v = lp[c] - hp[c];
            out[c] = v;
            const float y = in[c] + std::clamp (fb, 0.0f, 1.0f) * v;
            buf[c][(size_t) (w & (kLen - 1))] = std::isfinite (y) ? soft (y) : 0.0f;   // 回授開到底也不會越滾越大
            peak = std::max ({ peak, std::abs (in[c]), std::abs (v) });
        }
        ++w; if (filled < kLen) ++filled;
        if (peak > 1.0e-5f) { idle = 0; live = true; }
        else if (live && ++idle > (long long) cur + 4800) { live = false; filled = 0; lp[0] = lp[1] = hp[0] = hp[1] = 0.0f; }   // 響完了：留著的東西不要了
    }

private:
    int xfLen() const noexcept { return (int) (0.040 * sr); }
    static float soft (float v) noexcept { const float a = std::abs (v); if (a <= 0.7f) return v; const float y = 0.7f + 0.5f * (a - 0.7f) / (a - 0.2f); return v < 0.0f ? -y : y; }   // 0.7 以下原樣，最多到 1.2

    float read (int c, double back) const noexcept
    {
        const double p = (double) w - back;
        const long long i = (long long) std::floor (p);
        const float f = (float) (p - (double) i);
        auto at = [&] (long long k) { return w - k <= filled && k < w ? buf[c][(size_t) (k & (kLen - 1))] : 0.0f; };
        const float a = at (i - 1), b = at (i), d = at (i + 1), e = at (i + 2);
        if (f == 0.0f) return b;
        const float c1 = 0.5f * (d - a), c2 = a - 2.5f * b + 2.0f * d - 0.5f * e, c3 = 0.5f * (e - a) + 1.5f * (b - d);
        return ((c3 * f + c2) * f + c1) * f + b;
    }

    double sr = 48000.0, cur = -1.0, old = -1.0;
    std::vector<float> buf[2];
    long long w = 0, filled = 0, idle = 0;
    float kLp = 0.5f, kHp = 0.01f, lp[2] = {}, hp[2] = {};
    int xf = 0;
    bool live = false;
};

// ---------- 空間 ----------
// 八條長短不一的延遲互相餵（FDN），前面先用全通把一下打散。長短很慢地晃，尾巴才不會有金屬聲。
struct Room
{
    static constexpr int kLines = 8, kDiff = 4;

    void prepare (double sampleRate)
    {
        sr = sampleRate > 1000.0 ? sampleRate : 48000.0;
        static const double ms[kLines] = { 31.3, 36.7, 41.9, 48.7, 55.3, 63.1, 72.7, 84.1 };
        static const double dm[2][kDiff] = { { 4.77, 3.59, 12.73, 9.31 }, { 5.03, 3.83, 12.11, 9.89 } };
        for (int i = 0; i < kLines; ++i)
        {
            len[i] = ms[i] * 0.001 * sr;
            int n = 1; while (n < (int) len[i] + 64) n <<= 1;
            line[i].assign ((size_t) n, 0.0f); mask[i] = n - 1;
        }
        for (int c = 0; c < 2; ++c)
            for (int k = 0; k < kDiff; ++k)
            {
                dLen[c][k] = std::max (1, (int) (dm[c][k] * 0.001 * sr));
                int n = 1; while (n <= dLen[c][k]) n <<= 1;
                diff[c][k].assign ((size_t) n, 0.0f); dMask[c][k] = n - 1;
            }
        kHp = (float) (1.0 - std::exp (-6.283185307 * 70.0 / sr));
        reset();
    }

    void reset() noexcept
    {
        for (auto& l : line) std::fill (l.begin(), l.end(), 0.0f);
        for (auto& c : diff) for (auto& d : c) std::fill (d.begin(), d.end(), 0.0f);
        for (int i = 0; i < kLines; ++i) { damp[i] = 0.0f; ph[i] = 0.13 * i; off[i] = offStep[i] = 0.0; }
        hp[0] = hp[1] = 0.0f;
        w = 0; n = 0; idle = 0; live = false; seconds = tone = -1.0f;
        for (int i = 0; i < kLines; ++i) gainStep[i] = poleStep[i] = 0.0f;
    }

    bool ringing() const noexcept { return live; }

    // decay：小到 60 dB 以下要幾秒。bright：0 = 高頻很快就沒了，1 = 跟低頻一樣久
    void process (const float* in, float decay, float bright, float* out) noexcept
    {
        if (n-- <= 0) { n = 31; control (decay, bright); }

        float x[2];
        for (int c = 0; c < 2; ++c)
        {
            float v = std::isfinite (in[c]) ? in[c] : 0.0f;
            hp[c] += kHp * (v - hp[c]); v -= hp[c];      // 隆隆聲不進房間，不然尾巴會糊成一團
            for (int k = 0; k < kDiff; ++k)
            {
                auto& d = diff[c][k];
                const float z = d[(size_t) ((w - dLen[c][k]) & dMask[c][k])], g = k < 2 ? 0.7f : 0.6f, y = z - g * v;
                d[(size_t) (w & dMask[c][k])] = v + g * y;
                v = y;
            }
            x[c] = v;
        }

        float s[kLines];
        for (int i = 0; i < kLines; ++i)
        {
            off[i] += offStep[i]; gain[i] += gainStep[i]; pole[i] += poleStep[i];
            const double p = (double) w - len[i] - off[i];
            const long long k = (long long) std::floor (p);
            const float f = (float) (p - (double) k);
            const float a = line[i][(size_t) (k & mask[i])], b = line[i][(size_t) ((k + 1) & mask[i])];
            const float v = a + (b - a) * f;
            damp[i] = v + pole[i] * (damp[i] - v);       // 高頻衰減得比較快
            s[i] = damp[i];
        }
        const float ol = s[0] - s[1] + s[2] - s[3] + s[4] - s[5] + s[6] - s[7];
        const float orr = s[0] + s[1] - s[2] - s[3] + s[4] + s[5] - s[6] - s[7];

        // Hadamard：每一條都平均地餵給八條，能量不增不減
        for (int i = 0; i < kLines; ++i) s[i] *= gain[i];
        for (int h = 1; h < kLines; h <<= 1)
            for (int i = 0; i < kLines; i += h << 1)
                for (int j = i; j < i + h; ++j) { const float a = s[j], b = s[j + h]; s[j] = a + b; s[j + h] = a - b; }
        for (int i = 0; i < kLines; ++i)
        {
            const float v = s[i] * 0.35355339f + x[i & 1] * (i & 2 ? -1.0f : 1.0f);
            line[i][(size_t) (w & mask[i])] = std::isfinite (v) ? v : 0.0f;
        }
        ++w;
        level += 0.001f * (levelTo - level);
        out[0] = ol * level; out[1] = orr * level;

        const float peak = std::max ({ std::abs (in[0]), std::abs (in[1]), std::abs (out[0]), std::abs (out[1]) });
        if (peak > 1.0e-6f) { idle = 0; live = true; }
        else if (live && ++idle > (int) (0.25 * sr)) live = false;
    }

private:
    void control (float decay, float bright) noexcept
    {
        for (int i = 0; i < kLines; ++i)
        {
            // 每條各自很慢地晃 ±5 個取樣點左右
            ph[i] += (0.23 + 0.071 * i) * 32.0 / sr;
            if (ph[i] >= 1.0) ph[i] -= 1.0;
            const double t = 4.0 * std::abs (ph[i] - 0.5) - 1.0;                    // 三角波：速度固定，音高幾乎不動
            offStep[i] = (t * 5.0 * sr / 48000.0 - off[i]) / 32.0;
        }
        // 轉 Decay、Tone（或 LFO 在推）時滑過去，不會一格一格的
        const bool first = seconds < 0.0f, still = decay == seconds && bright == tone;
        if (still && settled) return;
        const float k = first ? 1.0f : (float) (1.0 - std::exp (-32.0 / (0.030 * sr)));
        if (first) { seconds = decay; tone = bright; }
        else
        {
            seconds += k * (decay - seconds); if (std::abs (decay - seconds) < 0.001f * decay) seconds = decay;
            tone += k * (bright - tone);      if (std::abs (bright - tone) < 0.001f) tone = bright;
        }
        settled = still || first;
        const double T = std::clamp ((double) seconds, 0.1, 60.0), hi = 0.08 + 0.92 * std::clamp ((double) tone, 0.0, 1.0);   // 高頻的時間是低頻的幾倍
        double keep = 0.0;
        for (int i = 0; i < kLines; ++i)
        {
            const double db = -60.0 * (len[i] / sr) / T;                             // 繞一圈掉幾 dB
            const float g = (float) std::pow (10.0, db / 20.0);
            const double ratio = std::pow (10.0, db * (1.0 / hi - 1.0) / 20.0);      // 最高頻要再多掉多少
            const float q = (float) std::clamp ((1.0 - ratio) / (1.0 + ratio), 0.0, 0.8);
            if (settled) { gain[i] = g; pole[i] = q; }   // 到了就停在剛好的值，不留一點點誤差一直加上去
            gainStep[i] = (g - gain[i]) / 32.0f; poleStep[i] = (q - pole[i]) / 32.0f;
            keep += std::pow (10.0, db / 10.0) / kLines;
        }
        // 拉長 Decay 時能量會越積越多：往回收大部分，留一點（長的房間本來就比較滿）
        const double lost = 1.0 - keep;
        levelTo = (float) (1.2 * std::sqrt (0.25 / 8.0) * std::pow (lost / 0.25, 0.35));
        if (level <= 0.0f) level = levelTo;
    }

    double sr = 48000.0;
    std::vector<float> line[kLines], diff[2][kDiff];
    double len[kLines] = {}, ph[kLines] = {}, off[kLines] = {}, offStep[kLines] = {};
    int mask[kLines] = {}, dLen[2][kDiff] = {}, dMask[2][kDiff] = {};
    float gain[kLines] = {}, gainStep[kLines] = {}, pole[kLines] = {}, poleStep[kLines] = {}, damp[kLines] = {}, hp[2] = {};
    float kHp = 0.01f, seconds = -1.0f, tone = -1.0f, level = 0.0f, levelTo = 0.0f;
    long long w = 0;
    int n = 0, idle = 0;
    bool live = false, settled = false;
};
}
