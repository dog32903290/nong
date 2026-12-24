#pragma once
// 相位環上四顆球自己動：各自轉（Spin）、亂走（Roam）、互相推拉（Lines × Interplay）、被針撞飛（Kick）。
//
// 時間的單位是「針轉了幾圈」，不是秒：針停住球就停住，針轉快整個環一起快。
// 位置的單位是圈，順時針為正（跟針同方向）。球畫在 家 + spin + pull：
//   家   = 使用者放的位置（Phase 旋鈕）
//   spin = 自己轉到哪。跟歌的位置綁在一起（速度 × 針走過的圈數），所以重播一樣
//   pull = 亂走、推拉、被撞加起來偏離家多遠。會互相影響，只能一步一步算；每隔幾小節滑回家再出發，
//          跳到歌的中間時從上一次回家的地方快轉過來，所以同一小節每次一樣
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace nong
{
struct Orbit
{
    static constexpr int N = 4;

    struct In
    {
        double home[N] = {};        // 家（圈，順時針）
        float speed[N] = {};        // 自己轉多快，針的幾倍。最多 0.75：再快針就追不上它，那一軌永遠輪不到
        float roam = 0.0f, pull = 0.0f, kick = 0.0f;
        float line[N][N] = {};      // line[a][b] > 0：a 把 b 拉過來；< 0：a 把 b 推開
        double needle = 0.0;        // 針畫在哪（圈）
        double turns = 0.0;         // 針從歌的開頭走了幾圈（沒加 Offset）
        double beat = 0.0;
        double perBeat = 0.25;      // 一拍走幾圈
        double backBeats = 32.0;    // 每幾拍回家一次（0 = 不回家）
        bool hold = false, jump = false;   // jump：歌跳了位置（開始播、loop 回頭、放開 HOLD 回到歌的位置）
        uint32_t held = 0;          // 使用者的手正按著哪幾顆（那幾顆的 pull 是 0）
        uint32_t seed = 1;
    };

    double spin[N] = {}, off[N] = {};   // 現在的 spin 和 pull

    void reset() { *this = Orbit(); }
    void goHome() { homing = 170; }     // HOME 鍵：不到一秒全部滑回家，再重新出發

    void frame (const In& q)
    {
        const double d = q.turns - lastTurns;
        const bool jump = q.jump || fresh || std::abs (d) > 0.5 || d < 0.0, back = q.backBeats > 0.0;
        lastTurns = q.turns;
        fresh = false;

        // ---- 自己轉 ----
        for (int i = 0; i < N; ++i)
        {
            sp[i] = std::abs (q.speed[i]) < 0.004f ? 0.0 : std::clamp ((double) q.speed[i], -2.0, 0.75);
            if (jump && back) spin[i] = sp[i] * q.turns;
            else if (sp[i] == 0.0) ease (spin[i], kEase);   // 轉回 0：滑回家
            else if (! jump) spin[i] += sp[i] * d;
            if (homing > 0 && ! back) ease (spin[i], kHome);
        }

        // ---- 互相影響的部分 ----
        bool lines = false;
        for (const auto& row : q.line) for (float v : row) lines = lines || v != 0.0f;
        lines = lines && q.pull > 0.0f;
        if (! lines && q.roam <= 0.0f && q.kick <= 0.0f)
        {
            for (double& v : off) ease (v, kEase);
            idle = true;
            homing = std::max (0, homing - 1);
            return;
        }

        // 多久回家一次。針轉得非常快的時候，一段切成兩段、四段…，跳位置時要快轉的步數才不會太多
        win = back ? q.backBeats * q.perBeat : 0.0;
        while (win > 64.0) win *= 0.5;
        const double wpos = back ? q.beat * q.perBeat / win : 0.0;
        const long long w = (long long) std::floor (wpos);
        const double prog = wpos - (double) w;
        double want = 1.0 / 128.0;
        while (want > q.perBeat * 0.125 && want > 1.0e-6) want *= 0.5;   // 一步最多 1/8 拍，轉旋鈕才跟手
        const bool again = back && (jump || (w != lastWin && ! q.hold && ! idle));
        lastWin = w;
        if (again) { for (double& v : off) v = 0.0; now = 0.0; }
        if (again || idle || want != h) { h = want; restart(); }
        idle = false;
        slow = std::exp (-h / kFly);
        sink = back ? std::exp (-56.0 * h / win) : 1.0;
        const double target = again ? prog * win : now + (jump ? 0.0 : d);
        while (next <= target) step (q, next - target, back ? prog + (next - target) / win : 0.0, lines);
        now = target;
        const double f = std::clamp (1.0 - (next - now) / h, 0.0, 1.0);
        for (int i = 0; i < N; ++i)
        {
            if ((q.held >> i & 1u) != 0) a[i] = b[i] = vel[i] = 0.0;
            if (homing > 0) { a[i] *= kHome; b[i] *= kHome; vel[i] = 0.0; if (homing == 1) a[i] = b[i] = 0.0; }
            off[i] = a[i] + (b[i] - a[i]) * f;
        }
        homing = std::max (0, homing - 1);
    }

private:
    static constexpr double kEase = 0.9737, kHome = 0.96;   // 每次 frame 乘一次：約 200 ms、130 ms
    static constexpr double kGap = 0.09;        // 球跟球之間保留多少（圈）
    static constexpr double kFly = 0.05;        // 被撞飛之後多久慢下來（圈）

    static void ease (double& v, double k) { v -= std::floor (v + 0.5); v *= k; if (std::abs (v) < 1.0e-4) v = 0.0; }
    static double wrap (double d) { return d - std::floor (d + 0.5); }
    static double wave (double d) { return 8.0 * d * (1.0 - 2.0 * std::abs (d)); }   // sin (2πd) 的拋物線近似，d 在 ±0.5
    static float rnd (uint32_t seed, long long k, int i)
    {
        uint32_t x = seed * 374761393u + (uint32_t) k * 668265263u + (uint32_t) (k >> 32) * 2246822519u + (uint32_t) i * 3266489917u;
        x = (x ^ (x >> 13)) * 1274126177u; x ^= x >> 16; x *= 2654435761u; x ^= x >> 15;
        return (float) (x & 0xffffffu) / 8388608.0f - 1.0f;
    }

    void restart()   // 從 off 現在的位置、now 這個時間重新開始算
    {
        for (int i = 0; i < N; ++i) { a[i] = b[i] = off[i]; vel[i] = 0.0; armed[i] = true; gapTo[i] = 9.0; }
        next = now;
    }

    void step (const In& q, double t, double prog, bool lines)
    {
        // 最後 1/8 段：推拉慢慢放掉，滑回家
        const double r = std::clamp ((prog - 0.875) * 8.0, 0.0, 1.0);
        const double live = homing > 0 ? 0.0 : 1.0 - r * r * (3.0 - 2.0 * r);
        const double needle = q.needle + t, turn = q.turns + t;
        double th[N], f[N] = {};
        for (int i = 0; i < N; ++i) { a[i] = b[i]; th[i] = q.home[i] + spin[i] + sp[i] * t + b[i]; }
        if (lines)
            for (int i = 0; i < N; ++i)
                for (int j = i + 1; j < N; ++j)
                {
                    const double d = wrap (th[j] - th[i]), s = wave (d) * kPull * q.pull;
                    f[i] += s * q.line[j][i];
                    f[j] -= s * q.line[i][j];
                    // 有拉線的時候球之間保留一點距離：疊在一起 = 四軌同時響，沒有人在最前面
                    const double g = std::abs (d) < kGap ? (1.0 - std::abs (d) / kGap) * kPush * q.pull * (d < 0.0 ? -1.0 : 1.0) : 0.0;
                    f[i] -= g; f[j] += g;
                }
        if (q.roam > 0.0f)
        {
            const double u = turn * 8.0, k0 = std::floor (u);
            const long long k = (long long) k0;
            if (k != knot) { knot = k; for (int i = 0; i < N; ++i) { n0[i] = rnd (q.seed, k, i); n1[i] = rnd (q.seed, k + 1, i); } }
            double s = u - k0; s = s * s * (3.0 - 2.0 * s);
            for (int i = 0; i < N; ++i) f[i] += (double) q.roam * kRoam * (n0[i] + (n1[i] - n0[i]) * s);
        }
        for (int i = 0; i < N; ++i)
        {
            if ((q.held >> i & 1u) != 0) { a[i] = b[i] = vel[i] = 0.0; gapTo[i] = 9.0; continue; }
            // 針從後面追上來碰到球：撞飛出去。飛出去的球等一下還會再遇到同一根針，那一次讓它過（不然會一路被推著走，永遠都是它）
            const double x = wrap (needle - th[i] - 1.0e-6);   // 差一點點：球的家剛好在針上時，不要看捨入的運氣決定撞不撞
            if (q.kick > 0.0f && gapTo[i] < 0.0 && x >= 0.0 && x < 0.25)
            {
                if (armed[i]) vel[i] += (double) q.kick * kThrow * live / kFly;
                armed[i] = ! armed[i];
            }
            gapTo[i] = x;
            b[i] += f[i] * live * h + vel[i] * kFly * (1.0 - slow);
            vel[i] *= slow;
            if (r > 0.0) b[i] *= sink;
            const double n = std::floor (b[i] + 0.5);
            a[i] -= n; b[i] -= n;
        }
        next += h;
    }

    static constexpr double kPull = 1.6, kPush = 6.0, kRoam = 3.6, kThrow = 0.35;
    double sp[N] = {}, a[N] = {}, b[N] = {}, vel[N] = {}, gapTo[N] = { 9.0, 9.0, 9.0, 9.0 };   // a、b：前一步和後一步的位置，中間用直線補
    bool armed[N] = { true, true, true, true };
    float n0[N] = {}, n1[N] = {};
    long long knot = -(1LL << 62), lastWin = -(1LL << 62);
    double now = 0.0, next = 0.0, h = 1.0 / 128.0, win = 0.0, slow = 0.0, sink = 1.0, lastTurns = 0.0;   // now、next：從上一次回家算起，針走了幾圈
    int homing = 0;
    bool fresh = true, idle = true;
};

// 內建的拉線方式。line[a][b]：a 對 b
enum { LinesNone, LinesRepel, LinesAttract, LinesChase, LinesPairs, LinesHunt, LinesOwn, kNumLines };
inline void linePattern (int kind, float (&w)[Orbit::N][Orbit::N])
{
    static const int next[4] = { 2, 3, 1, 0 };   // 照環上的順序：1 追 3、3 追 2、2 追 4、4 追 1
    for (int x = 0; x < 4; ++x)
        for (int y = 0; y < 4; ++y)
        {
            float v = 0.0f;
            if (x != y)
                switch (kind)
                {
                    case LinesRepel:   v = -1.0f; break;
                    case LinesAttract: v = 1.0f; break;
                    case LinesChase:   v = next[y] == x ? 1.0f : next[x] == y ? -1.0f : 0.0f; break;   // y 追它的下一個、躲後面追它的
                    case LinesPairs:   v = (x >> 1) == (y >> 1) ? 1.0f : -1.0f; break;                 // 1-2 一對、3-4 一對
                    case LinesHunt:    v = x == 0 ? 1.0f : y == 0 ? -1.0f : 0.0f; break;               // 2、3、4 追 1，1 逃
                    default: break;
                }
            w[x][y] = v;
        }
}
} // namespace nong
