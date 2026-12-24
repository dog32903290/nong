// 弄 — 每條軌道的「長出新頻率」效果器（純 C++20，不依賴 JUCE，不配置記憶體）
//
// 目的是把窄頻的素材撐開，之後才有東西可以進 24 頻段發牌。
//
// Drive／Fold 先把聲音除以自己的包絡再彎，彎完乘回去：
// 小聲的粒子和大聲的粒子長出一樣多的泛音，而且不會把底噪放大。
// Drive／Fold／Octave 的彎曲用「反導函數差分」（ADAA）壓摺疊雜音，濕的一路因此晚半個取樣點。
#pragma once

#include <algorithm>
#include <cmath>

namespace nong
{
struct TrackFx
{
    void prepare (double sampleRate) noexcept
    {
        sr = sampleRate > 1000.0 ? sampleRate : 48000.0;
        kSmooth  = 1.0 - std::exp (-1.0 / (0.020 * sr));
        envRel   = std::exp (-1.0 / (0.120 * sr));
        envFast  = std::exp (-1.0 / (0.040 * sr));
        detRel   = std::exp (-1.0 / (0.015 * sr));
        subFade  = std::exp (-1.0 / (0.005 * sr));
        mixStep  = 1.0 / (0.020 * sr);
        kDc      = 1.0 - std::exp (-kTwoPi * 10.0 / sr);
        kOctHp   = 1.0 - std::exp (-kTwoPi * 25.0 / sr);
        kDet     = 1.0 - std::exp (-kTwoPi * 500.0 / sr);
        holdStep = 1.0 / (0.010 * sr);
        reset();
    }

    void reset() noexcept
    {
        clearState();
        cur = 0;
        fresh = true;
        mixS = 0.0;
        hold = 0.0;
        lastL = lastR = 0.0;
    }

    // type: 0 Off, 1 Drive, 2 Fold, 3 Octave, 4 Sub, 5 Shift, 6 Ring。amt、mix 都是 0..1。
    void process (int type, float amt, float mix, float& l, float& r) noexcept
    {
        if (type < Drive || type > Ring) type = Off;
        const double a = amt > 0.0f ? std::min (1.0, (double) amt) : 0.0;   // NaN 也會變 0
        const double m = mix > 0.0f ? std::min (1.0, (double) mix) : 0.0;

        if (type != cur)
        {
            // 換種類：狀態全清，從上一個輸出值滑 10 ms 過去（只是一個定值，不是上一種的尾巴）
            const bool audible = mixS > 0.0 || (cur == Off && ! fresh);
            clearState();
            if (cur == Off || fresh) mixS = m;
            hold = audible && type != Off && m > 0.0 ? 1.0 : 0.0;
            heldL = lastL;
            heldR = lastR;
            amtS = a;
            setShape (type, a);
            cur = type;
        }
        fresh = false;

        if (type == Off || (m <= 0.0 && mixS <= 0.0))
        {
            lastL = finite (l);
            lastR = finite (r);
            return;                      // l、r 一個位元都沒碰
        }

        // 旋鈕磨平。mix 走直線，全程 20 ms，到 0 之後才是位元相同
        if (mixS != m)
        {
            mixS = m > mixS ? std::min (m, mixS + mixStep) : std::max (m, mixS - mixStep);
            if (mixS <= 0.0)             // 收到底了：清乾淨，下次打開從頭來
            {
                clearState();
                hold = 0.0;
                lastL = finite (l);
                lastR = finite (r);
                return;
            }
        }
        if (amtS != a)
        {
            amtS += kSmooth * (a - amtS);
            if (std::abs (a - amtS) < 1.0e-5) amtS = a;
            setShape (type, amtS);
        }

        const double x[2] = { finite (l), finite (r) };
        double w[2] = { 0.0, 0.0 };
        switch (type)
        {
            case Drive:  drive (x, w);  break;
            case Fold:   fold (x, w);   break;
            case Octave: octave (x, w); break;
            case Sub:    sub (x, w);    break;
            case Shift:  shift (x, w);  break;
            default:     ring (x, w);   break;
        }

        double out[2];
        for (int c = 0; c < 2; ++c)
        {
            dc[c] += kDc * (w[c] - dc[c]);
            out[c] = x[c] + mixS * (w[c] - dc[c] - x[c]);
        }
        if (hold > 0.0)
        {
            const double h = hold * hold * (3.0 - 2.0 * hold);
            out[0] += h * (heldL - out[0]);
            out[1] += h * (heldR - out[1]);
            hold = std::max (0.0, hold - holdStep);
        }
        lastL = out[0];
        lastR = out[1];
        l = (float) out[0];
        r = (float) out[1];
    }

private:
    enum Type { Off = 0, Drive, Fold, Octave, Sub, Shift, Ring };
    static constexpr double kTwoPi = 6.283185307179586;

    static double finite (float v) noexcept { return std::isfinite (v) ? (double) v : 0.0; }

    void clearState() noexcept
    {
        env[0] = env[1] = env2[0] = env2[1] = 0.0;
        dc[0] = dc[1] = 0.0;
        for (int c = 0; c < 2; ++c)
        {
            u1[c] = v1[c] = 0.0;
            for (auto& z : hpA[c]) z = 0.0;
            for (auto& z : hpB[c]) z = 0.0;
            subLp[c][0] = subLp[c][1] = 0.0;
            subEnv1[c] = 0.0;
            qDelay[c] = 0.0;
            for (auto& ch : ap[c]) for (auto& s : ch) for (auto& z : s) z = 0.0;
        }
        det[0] = det[1] = detEnv = detPrev = 0.0;
        armed = true;
        sq = 0.0;
        sqOut = 0.0;
        sinceFlip = 0.0;
        subHz = subHzT = 200.0;
        phase = 0.0;
    }

    // 旋鈕 0..1 換成每一種自己的量（只有旋鈕在動時才算）
    void setShape (int type, double a) noexcept
    {
        switch (type)
        {
            case Drive:                                         // 推 1 倍到 50 倍
                p0 = std::pow (50.0, a);
                p1 = std::sqrt (1.0 + p0 * p0) / p0;            // 推多大都讓峰值留在原地
                break;
            case Fold:  p0 = 0.25 * kTwoPi * (1.0 + 11.0 * a); break;   // 0 = 剛好不摺，1 = 12 個四分之一圈
            case Octave: p0 = a; break;
            case Sub:   p0 = 1.5 * std::pow (30.0, a); break;   // 低通在低八度基頻的幾倍
            case Shift: p0 = kTwoPi * std::min (std::pow (3000.0, a), 0.45 * sr) / sr; break;
            case Ring:  p0 = kTwoPi * std::min (10.0 * std::pow (500.0, a), 0.45 * sr) / sr; break;
            default: break;
        }
    }

    // 兩聲道共用一個包絡（左右的位置不會跑）：立刻跟上、120 ms 放開
    double follow (const double* x) noexcept
    {
        env[0] = std::max ({ std::abs (x[0]), std::abs (x[1]), env[0] * envRel, 1.0e-9 });
        return env[0];
    }

    // ---- 彎曲函數和它的反導函數 ----
    static double satF (double u) noexcept { return u / std::sqrt (1.0 + u * u); }
    static double satI (double u) noexcept { return std::sqrt (1.0 + u * u); }
    static double sinF (double u) noexcept { return std::sin (u); }
    static double sinI (double u) noexcept { return -std::cos (u); }
    static double absF (double u) noexcept { return std::abs (u); }
    static double absI (double u) noexcept { return 0.5 * u * std::abs (u); }

    template <double (*F) (double), double (*I) (double)>
    static double adaa (double u, double& z) noexcept
    {
        const double d = u - z;
        const double y = std::abs (d) < 1.0e-5 ? F (0.5 * (u + z)) : (I (u) - I (z)) / d;
        z = u;
        return y;
    }

    void drive (const double* x, double* w) noexcept
    {
        const double e = follow (x), k = p0 / e;
        for (int c = 0; c < 2; ++c) w[c] = e * p1 * adaa<satF, satI> (x[c] * k, u1[c]);
    }

    void fold (const double* x, double* w) noexcept
    {
        const double e = follow (x), k = p0 / e;
        for (int c = 0; c < 2; ++c) w[c] = e * adaa<sinF, sinI> (x[c] * k, u1[c]);
    }

    double highpass (double v, double* z) const noexcept
    {
        z[0] += kOctHp * (v - z[0]);
        v -= z[0];
        z[1] += kOctHp * (v - z[1]);
        return v - z[1];
    }

    void octave (const double* x, double* w) noexcept
    {
        for (int c = 0; c < 2; ++c)
        {
            // 整流會多出一塊直流。先照包絡猜一個減掉（正弦的平均是峰值的 2/pi），
            // 剩下的才交給高通：不然每顆粒子開頭都會被那塊直流頂一下
            env[c] = std::max (std::abs (x[c]), env[c] * envFast);
            const double y1 = highpass (1.5 * (adaa<absF, absI> (x[c], u1[c]) - 0.6366 * env[c]), hpA[c]);
            env2[c] = std::max (std::abs (y1), env2[c] * envFast);
            const double y2 = highpass (1.5 * (adaa<absF, absI> (y1, v1[c]) - 0.42 * env2[c]), hpB[c]);
            w[c] = y1 * (1.0 - 0.6 * p0) + 1.2 * p0 * y2;
        }
    }

    void sub (const double* x, double* w) noexcept
    {
        // 找過零點：左右合成一條（比例不同，反相的立體聲才不會抵銷掉），低通後看
        const double d = x[0] + 0.6 * x[1];
        det[0] += kDet * (d - det[0]);
        det[1] += kDet * (det[0] - det[1]);
        const double v = det[1];
        detEnv = std::max ({ std::abs (v), detEnv * detRel, 1.0e-9 });
        const double th = 0.15 * detEnv;
        sinceFlip += 1.0;

        double now = sq, before = sqOut;
        if (armed && v > th)
        {
            // 每往上穿一次翻一次面 = 除以二。交叉點落在兩個取樣點之間，用 polyBLEP 把邊磨掉
            const double frac = std::clamp ((v - th) / std::max (v - detPrev, 1.0e-12), 0.0, 1.0);   // 過了多久
            const double old = sq;
            sq = old > 0.0 ? -1.0 : 1.0;         // 0 = 還沒遇到第一個過零點，先不出聲
            const double step = sq - old;
            before += 0.5 * step * frac * frac;
            now = sq - 0.5 * step * (1.0 - frac) * (1.0 - frac);
            armed = false;
            if (old != 0.0) subHzT = std::clamp (0.5 * sr / sinceFlip, 10.0, 0.25 * sr);
            sinceFlip = 0.0;
        }
        else if (v < -th) armed = true;
        else if (sinceFlip > 0.06 * sr)          // 太久沒翻面：那已經不是低音，是一塊直流，收掉
        {
            sq = std::abs (sq) > 1.0e-6 ? sq * subFade : 0.0;
            now = sq;
        }
        detPrev = v;
        sqOut = now;

        subHz += kSmooth * (subHzT - subHz);
        const double wc = std::min (kTwoPi * p0 * subHz / sr, 2.0);
        const double k = wc / (1.0 + wc);
        for (int c = 0; c < 2; ++c)
        {
            env[c] = std::max (std::abs (x[c]), env[c] * envFast);   // 放得快，粒子停了低八度就跟著停
            subLp[c][0] += k * (before * subEnv1[c] - subLp[c][0]);
            subLp[c][1] += k * (subLp[c][0] - subLp[c][1]);
            subEnv1[c] = env[c];
            w[c] = subLp[c][1];
        }
    }

    // 兩條全通鏈，出來的兩路在整個頻帶上差 90 度（Olli Niemitalo 的係數）
    static double allpass (double v, double (&s)[4][4], const double* k) noexcept
    {
        for (int i = 0; i < 4; ++i)
        {
            const double y = k[i] * (v + s[i][3]) - s[i][1];
            s[i][1] = s[i][0]; s[i][0] = v;
            s[i][3] = s[i][2]; s[i][2] = y;
            v = y;
        }
        return v;
    }

    void advance() noexcept
    {
        phase += p0;
        if (phase >= kTwoPi) phase -= kTwoPi;
    }

    void shift (const double* x, double* w) noexcept
    {
        static constexpr double sqr[2][4] = {
            { 0.6923878 * 0.6923878, 0.9360654322959 * 0.9360654322959, 0.9882295226860 * 0.9882295226860, 0.9987488452737 * 0.9987488452737 },
            { 0.4021921162426 * 0.4021921162426, 0.8561710882420 * 0.8561710882420, 0.9722909545651 * 0.9722909545651, 0.9952884791278 * 0.9952884791278 } };
        const double co = std::cos (phase), si = std::sin (phase);
        for (int c = 0; c < 2; ++c)
        {
            const double i = qDelay[c];                          // 第一條多晚一個取樣點
            qDelay[c] = allpass (x[c], ap[c][0], sqr[0]);
            const double q = allpass (x[c], ap[c][1], sqr[1]);
            w[c] = i * co + q * si;
        }
        advance();
    }

    void ring (const double* x, double* w) noexcept
    {
        const double s = 1.25 * std::sin (phase);
        w[0] = x[0] * s;
        w[1] = x[1] * s;
        advance();
    }

    double sr = 48000.0;
    double kSmooth = 0.001, envRel = 0.9998, envFast = 0.9995, detRel = 0.999, subFade = 0.996, mixStep = 0.001, kDc = 0.0013, kOctHp = 0.0033, kDet = 0.063, holdStep = 0.002;

    int cur = 0;
    bool fresh = true;
    double amtS = 0.0, mixS = 0.0, p0 = 1.0, p1 = 1.0;
    double hold = 0.0, heldL = 0.0, heldR = 0.0, lastL = 0.0, lastR = 0.0;

    double env[2] = {}, env2[2] = {}, dc[2] = {}, u1[2] = {}, v1[2] = {}, hpA[2][2] = {}, hpB[2][2] = {};
    double det[2] = {}, detEnv = 0.0, detPrev = 0.0, sq = 0.0, sqOut = 0.0, sinceFlip = 0.0;
    double subHz = 200.0, subHzT = 200.0, subLp[2][2] = {}, subEnv1[2] = {};
    bool armed = true;
    double ap[2][2][4][4] = {}, qDelay[2] = {}, phase = 0.0;
};

// 換種類時舊的那一種再跑 10 ms，跟新的對著淡，不會爆一聲。沒在換的時候 = 直接就是 TrackFx。
struct TrackFxSwap
{
    void prepare (double sampleRate) noexcept { now.prepare (sampleRate); old.prepare (sampleRate); step = 1.0f / (float) std::max (16.0, 0.010 * sampleRate); reset(); }
    void reset() noexcept { now.reset(); old.reset(); type = oldType = 0; x = 0.0f; fresh = true; }

    void process (int t, float amt, float mix, float& l, float& r) noexcept
    {
        if (t < 0 || t > 6) t = 0;
        if (t != type && x <= 0.0f)   // 上一次還沒淡完就再等一下（最多 10 ms）
        {
            if (! fresh) { old = now; oldType = type; oldAmt = lastAmt; oldMix = lastMix; x = 1.0f; }
            now.reset();
            type = t;
        }
        fresh = false;
        lastAmt = amt; lastMix = mix;
        if (type == 0 && x <= 0.0f) return;   // 關著：一個位元都不碰
        float ol = l, orr = r;
        if (type > 0) now.process (type, amt, mix, l, r);
        if (x <= 0.0f) return;
        if (oldType > 0) old.process (oldType, oldAmt, oldMix, ol, orr);
        const float g = x * x * (3.0f - 2.0f * x);
        l += (ol - l) * g; r += (orr - r) * g;
        x -= step;
    }

private:
    TrackFx now, old;
    int type = 0, oldType = 0;
    float lastAmt = 0.0f, lastMix = 0.0f, oldAmt = 0.0f, oldMix = 0.0f, x = 0.0f, step = 0.002f;
    bool fresh = true;
};
}
