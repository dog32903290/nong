#pragma once
// Nong Send → Nong 的通道。
//
// Live 只給插件「主輸入＋一組 sidechain」，四條軌道送不進來。所以每條 Live 軌道放一顆 Nong Send，
// 把聲音寫進一塊共用記憶體，Nong 從那裡讀，不走 Live 的線路。
//
// 兩顆插件是兩個不同的檔（VST3 和 AU 又各是各的），彼此看不到對方的變數，所以用作業系統的共用記憶體，
// 名字帶著 Live 的行程編號：同一個 Live 裡才看得到，獨立版或另一個程式聽不到。
//
// 時間：同一個 block 裡，Live 可能先算 Send 也可能先算 Nong，而且每次可以不一樣。
// 所以 Nong 固定讀「上一個 block」：不管誰先，延遲都一樣，不會忽前忽後。
// 誰先誰後怎麼認：Live 停著的時候不給時間（VST3 量過，12.3.7），所以插件們自己數。每一輪第一個被叫到的開新的一輪，
// 其他的加入。一輪裡每顆只會被叫一次，所以「我上次就是這一輪」= 新的一輪開始了。播放時再拿歌的位置多對一次。

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <fcntl.h>
#include <libproc.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

namespace nong::bus
{
constexpr int kSlots = 16;            // 一個 set 裡最多幾顆 Send
constexpr int kRing = 1 << 15;        // 每顆留多少聲音（取樣點，48k 時 0.68 秒）
constexpr int kStamps = 64;
constexpr int kRxs = 8;
constexpr uint32_t kMagic = 0x4e6f4232u;   // 這塊記憶體的格式。改了結構就要換一個

// 這個 block 是哪一個。turn = 第幾輪（用那一輪開始的時刻當編號）；pos = 在歌的第幾個取樣點（沒在播就是 -1）
struct Clock
{
    uint64_t turn = 0;
    int64_t pos = -1;
};

struct Stamp
{
    std::atomic<uint64_t> turn, start;
    std::atomic<int64_t> pos;
    std::atomic<int32_t> n;
};

struct Slot
{
    std::atomic<uint32_t> used;       // 1 = 有一顆 Send 佔著
    std::atomic<uint32_t> gen;        // 換人、或重新準備播放就加一
    std::atomic<int32_t> chan;        // 送到第幾軌（0..3）
    std::atomic<int32_t> maxN;        // 這顆的 block 最大多長
    std::atomic<uint64_t> count;      // 寫了幾個 block
    std::atomic<float> peak;
    Stamp st[kStamps];
    float ring[kRing][2];
};

struct RxSlot
{
    std::atomic<uint32_t> used;
    std::atomic<uint64_t> count;      // Nong 跑了幾個 block（Send 用來知道有沒有人在聽）
    std::atomic<uint64_t> turn;
    std::atomic<int64_t> pos;
    std::atomic<uint32_t> resync;     // 對過幾次位置（診斷用：一直增加就是對不準）
};

struct Shared
{
    std::atomic<uint32_t> magic;
    std::atomic<int32_t> refs;        // 幾顆插件接著。-1 = 最後一顆正在收掉它
    std::atomic<uint64_t> turn;       // 現在這一輪
    std::atomic<uint64_t> born;       // 行程的啟動時間：當掉之後編號被別人拿去用，也認得出是舊的
    RxSlot rx[kRxs];
    Slot slot[kSlots];
};

inline uint64_t processBirth (pid_t pid)
{
    proc_bsdinfo b {};
    if (proc_pidinfo (pid, PROC_PIDTBSDINFO, 0, &b, sizeof (b)) != (int) sizeof (b)) return 1;
    return b.pbi_start_tvsec * 1000000ull + b.pbi_start_tvusec;
}
inline uint64_t nowNs() { return clock_gettime_nsec_np (CLOCK_UPTIME_RAW); }

// 我這次被叫，是哪一輪？mine = 我上一次是哪一輪。
// 我上次就是現在這一輪 → 新的一輪，我是第一個。不是 → 別人已經開了，加入；
// 除非那一輪已經開了快一個 block 那麼久（我中間停過，剛好又是第一個回來的）。匯出時不看時間，因為算得比真的時間快或慢。
inline uint64_t enterTurn (Shared& s, uint64_t mine, double blockNs, bool offline)
{
    const uint64_t t = nowNs();
    uint64_t c = s.turn.load (std::memory_order_acquire);
    for (;;)
    {
        if (c != 0 && mine != c && (offline || (double) (int64_t) (t - c) < 0.9 * blockNs)) return c;
        const uint64_t next = std::max (t, c + 1);
        if (s.turn.compare_exchange_weak (c, next, std::memory_order_acq_rel)) return next;
    }
}
inline void segmentName (char (&out)[32], pid_t pid) { std::snprintf (out, sizeof (out), "/nong-send-%d", (int) pid); }

// 接上共用記憶體。只能在介面執行緒（插件建立、刪除時）用。接不上時 get() 是空的，插件照常跑，只是沒有這條通道。
class Link
{
public:
    Link()
    {
        char name[32]; segmentName (name, getpid());
        const uint64_t born = processBirth (getpid());
        for (int attempt = 0; attempt < 200 && s == nullptr; ++attempt)
        {
            bool mine = true;
            int fd = shm_open (name, O_RDWR | O_CREAT | O_EXCL, 0600);
            if (fd < 0) { mine = false; fd = shm_open (name, O_RDWR, 0600); }
            if (fd < 0) { usleep (1000); continue; }
            if (mine && ftruncate (fd, (off_t) sizeof (Shared)) != 0) { close (fd); shm_unlink (name); return; }
            struct stat sb {};
            if (fstat (fd, &sb) != 0 || sb.st_size < (off_t) sizeof (Shared))
            {   // 別人剛開好還沒設長度：等一下。一直太短 = 舊格式留下來的
                close (fd);
                if (attempt == 100) shm_unlink (name);
                usleep (1000); continue;
            }
            void* m = mmap (nullptr, sizeof (Shared), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            close (fd);
            if (m == MAP_FAILED) return;
            auto* p = static_cast<Shared*> (m);
            if (mine) { p->born = born; p->refs = 1; p->magic.store (kMagic, std::memory_order_release); s = p; return; }
            for (int w = 0; w < 100 && p->magic.load (std::memory_order_acquire) == 0; ++w) usleep (1000);
            if (p->magic.load() != kMagic || p->born.load() != born) { munmap (m, sizeof (Shared)); shm_unlink (name); continue; }
            int r = p->refs.load();
            while (r > 0 && ! p->refs.compare_exchange_weak (r, r + 1)) {}
            if (r > 0) { s = p; return; }
            munmap (m, sizeof (Shared));   // 剛好碰上最後一顆在收：等它收完再開新的
            usleep (1000);
        }
    }
    ~Link()
    {
        if (s == nullptr) return;
        int one = 1;
        bool last = false;
        while (! last)
        {
            int r = s->refs.load();
            if (r <= 1) { one = r; last = s->refs.compare_exchange_strong (one, -1); if (! last) continue; }
            else if (s->refs.compare_exchange_strong (r, r - 1)) break;
        }
        munmap (s, sizeof (Shared));
        if (last) { char name[32]; segmentName (name, getpid()); shm_unlink (name); }
    }
    Link (const Link&) = delete;
    Link& operator= (const Link&) = delete;
    Shared* get() const { return s; }

private:
    Shared* s = nullptr;
};

// 送的那一邊
class Tx
{
public:
    Tx()
    {
        if (auto* s = link.get())
            for (auto& c : s->slot)
            {
                uint32_t free = 0;
                if (c.used.compare_exchange_strong (free, 2))   // 2 = 佔了但還沒準備好
                {
                    c.chan = 0; c.maxN = 0; c.count = 0; c.peak = 0.0f;
                    c.gen.fetch_add (1);
                    c.used.store (1, std::memory_order_release);
                    slot = &c;
                    break;
                }
            }
    }
    ~Tx() { if (slot != nullptr) slot->used.store (0, std::memory_order_release); }

    bool ok() const { return slot != nullptr; }
    void setChan (int c) { if (slot != nullptr) slot->chan = std::clamp (c, 0, 3); }
    void prepare (double sampleRate) { sr = sampleRate; if (slot != nullptr) { slot->maxN = 0; slot->gen.fetch_add (1); } }

    // 音訊執行緒：把這個 block 寫進去。songPos：在歌的第幾個取樣點，沒在播給 -1
    void write (const float* l, const float* r, int n, int64_t songPos, bool offline)
    {
        if (slot == nullptr || n <= 0 || n > kRing / 4) return;
        mine = enterTurn (*link.get(), mine, 1.0e9 * n / sr, offline);
        const uint64_t k = slot->count.load (std::memory_order_relaxed);
        float pk = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            auto& d = slot->ring[(at + (uint64_t) i) & (kRing - 1)];
            const float a = std::isfinite (l[i]) ? l[i] : 0.0f, b = std::isfinite (r[i]) ? r[i] : 0.0f;
            d[0] = a; d[1] = b;
            pk = std::max (pk, std::max (std::abs (a), std::abs (b)));
        }
        auto& s = slot->st[k % kStamps];
        s.turn.store (mine, std::memory_order_relaxed); s.pos.store (songPos, std::memory_order_relaxed);
        s.start.store (at, std::memory_order_relaxed); s.n.store (n, std::memory_order_relaxed);
        if (n > slot->maxN.load (std::memory_order_relaxed)) slot->maxN.store (n, std::memory_order_relaxed);
        slot->peak.store (std::max (pk, slot->peak.load (std::memory_order_relaxed) * 0.9f), std::memory_order_relaxed);
        slot->count.store (k + 1, std::memory_order_release);   // 最後才說寫好了
        at += (uint64_t) n;
    }

    // 有幾個 Nong 在這個 set 裡（介面用）
    int listeners() const
    {
        int n = 0;
        if (auto* s = link.get()) for (auto& r : s->rx) n += r.used.load() == 1 ? 1 : 0;
        return n;
    }
    // 除了自己，這一軌還有幾顆 Send 指著
    int others (int track) const
    {
        int n = 0;
        if (auto* s = link.get()) for (auto& c : s->slot) n += &c != slot && c.used.load() == 1 && c.chan.load() == track ? 1 : 0;
        return n;
    }
    float peak() const { return slot != nullptr ? slot->peak.load() : 0.0f; }

private:
    Link link;
    Slot* slot = nullptr;
    uint64_t at = 0, mine = 0;
    double sr = 48000.0;
};

// 收的那一邊
class Rx
{
public:
    Rx()
    {
        if (auto* s = link.get())
            for (auto& c : s->rx)
            {
                uint32_t free = 0;
                if (c.used.compare_exchange_strong (free, 1)) { me = &c; me->count = 0; me->resync = 0; break; }
            }
    }
    ~Rx() { if (me != nullptr) me->used.store (0); }

    void prepare (double sampleRate) { sr = sampleRate; for (auto& q : rd) q = {}; maxN = 0; now = prev = {}; blocks = 0; }

    // 每個 block 開頭叫一次
    void begin (int n, int64_t songPos, bool offline)
    {
        if (link.get() == nullptr || n <= 0) return;
        prev = now;
        now = { enterTurn (*link.get(), prev.turn, 1.0e9 * n / sr, offline), songPos };
        maxN = std::max (maxN, n);
        ++blocks;
        if (me != nullptr)
        {
            me->turn.store (now.turn, std::memory_order_relaxed); me->pos.store (now.pos, std::memory_order_relaxed);
            me->count.store (blocks, std::memory_order_release);
        }
    }

    // 有沒有 Send 指到這一軌（只要那顆插件還在就算，關掉或沒聲音也算）
    bool has (int track) const
    {
        if (auto* s = link.get())
            for (auto& c : s->slot) if (c.used.load (std::memory_order_relaxed) == 1 && c.chan.load (std::memory_order_relaxed) == track) return true;
        return false;
    }

    // 這個 block 要不要叫 read：有 Send，或是剛拔掉還沒磨完
    bool busy (int track) const
    {
        for (auto& q : rd) if (q.track == track) return true;
        return has (track);
    }

    // 指到這一軌的 Send 全部加起來，寫進 l、r。指到別軌的不動。
    void read (int track, float* l, float* r, int n)
    {
        std::fill (l, l + n, 0.0f); std::fill (r, r + n, 0.0f);
        auto* s = link.get();
        if (s == nullptr) return;
        for (int k = 0; k < kSlots; ++k)
        {
            auto& q = rd[k];
            auto& c = s->slot[k];
            const bool on = c.used.load (std::memory_order_acquire) == 1 && c.chan.load (std::memory_order_relaxed) == track;
            if (! on)
            {
                if (q.track != track) continue;      // 剛被拔掉、或改送別軌：最後一點聲音磨到 0 才放手
                if (q.active) { q.active = false; q.dl = q.left; q.dr = q.right; }
                for (int i = 0; i < n; ++i) out (q, 0.0f, 0.0f, l, r, i);
                if (q.dl == 0.0f && q.dr == 0.0f) q.track = -1;
                continue;
            }
            if (q.track != track) { if (q.track >= 0) continue; q = {}; q.track = track; }
            one (c, q, l, r, n);
        }
    }

    uint32_t resyncs() const { return me != nullptr ? me->resync.load() : 0; }

private:
    struct Reader
    {
        int track = -1;
        uint32_t gen = 0;
        bool active = false;
        uint64_t at = 0;                    // 讀到哪
        int good = 0, bad = 0;              // 連續幾個 block 對得上時間戳／對不上
        uint64_t lastCount = 0;
        float left = 0.0f, right = 0.0f;    // 上一個輸出（接不上的時候從這裡磨過去，不會爆一聲）
        float dl = 0.0f, dr = 0.0f;
    };

    static bool same (const Stamp& a, const Clock& b)
    {
        if (b.turn != 0 && a.turn.load (std::memory_order_relaxed) == b.turn) return true;
        const auto p = a.pos.load (std::memory_order_relaxed);
        return p >= 0 && p == b.pos;
    }

    void out (Reader& q, float a, float b, float* l, float* r, int i)
    {
        q.dl *= 0.99f; q.dr *= 0.99f;       // 約 2 ms
        if (std::abs (q.dl) + std::abs (q.dr) < 1.0e-7f) q.dl = q.dr = 0.0f;
        q.left = a + q.dl; q.right = b + q.dr;
        l[i] += q.left; r[i] += q.right;
    }

    void one (Slot& c, Reader& q, float* l, float* r, int n)
    {
        const uint32_t gen = c.gen.load (std::memory_order_acquire);
        if (gen != q.gen) { q.gen = gen; q.active = false; q.good = q.bad = 0; q.lastCount = c.count.load(); }
        const uint64_t cnt = c.count.load (std::memory_order_acquire);
        const bool moved = cnt != q.lastCount;
        q.lastCount = cnt;
        const uint64_t D = (uint64_t) std::max (maxN, c.maxN.load (std::memory_order_relaxed));   // 固定晚這麼多
        bool ready = false;
        uint64_t want = q.at;
        if (cnt > 0)
        {
            const auto& s = c.st[(cnt - 1) % kStamps];
            const uint64_t start = s.start.load (std::memory_order_relaxed), end = start + (uint64_t) s.n.load (std::memory_order_relaxed);
            const bool ran = same (s, now), before = ! ran && same (s, prev);
            if (ran || before) { ++q.good; q.bad = 0; } else { if (moved) ++q.bad; q.good = 0; }
            if (ran || before)
            {   // 認得出是同一個 block：這個 block 的開頭往前 D
                const uint64_t cur = ran ? start : end;
                if (cur >= D && q.good > 1 + (int) (D / (uint64_t) std::max (1, n))) { want = cur - D; ready = true; }
            }
            else if (q.bad > 8 || q.active)
            {   // 沒有可用的時間戳：照自己的步伐讀，不夠了就往後退一個 block
                if (moved || (q.active && q.at + (uint64_t) n <= end))
                {
                    if (! q.active || q.at + (uint64_t) n > end || end - q.at > 3 * D + (uint64_t) n) want = end >= D ? end - D : 0;
                    ready = want + (uint64_t) n <= end && end >= D;
                }
            }
        }
        if (! ready)
        {
            if (q.active) { q.dl = q.left; q.dr = q.right; q.active = false; }
            if (q.dl != 0.0f || q.dr != 0.0f) for (int i = 0; i < n; ++i) out (q, 0.0f, 0.0f, l, r, i);
            return;
        }
        if (! q.active || want != q.at)
        {
            const auto& f = c.ring[want & (kRing - 1)];
            q.dl = q.left - f[0]; q.dr = q.right - f[1];
            if (q.active && me != nullptr) me->resync.fetch_add (1);
            q.active = true; q.at = want;
        }
        for (int i = 0; i < n; ++i)
        {
            const auto& f = c.ring[(q.at + (uint64_t) i) & (kRing - 1)];
            out (q, f[0], f[1], l, r, i);
        }
        q.at += (uint64_t) n;
    }

    Link link;
    RxSlot* me = nullptr;
    Reader rd[kSlots];
    Clock now, prev;
    int maxN = 0;
    uint64_t blocks = 0;
    double sr = 48000.0;
};
} // namespace nong::bus
