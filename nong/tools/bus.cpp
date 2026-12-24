// 從外面看 Nong Send 的通道：nong_bus <行程編號>。只讀，不會動到正在跑的 Live。
#include "../source/Bus.h"
#include <cstdlib>
#include <vector>
using namespace nong::bus;

int main (int argc, char** argv)
{
    if (argc < 2) { std::printf ("nong_bus <pid>\n"); return 2; }
    char name[32]; segmentName (name, (pid_t) std::atoi (argv[1]));
    const int fd = shm_open (name, O_RDONLY, 0);
    if (fd < 0) { std::printf ("no channel in process %s\n", argv[1]); return 1; }
    auto* s = static_cast<const Shared*> (mmap (nullptr, sizeof (Shared), PROT_READ, MAP_SHARED, fd, 0));
    if (s == MAP_FAILED) { std::printf ("cannot map\n"); return 1; }
    std::printf ("magic %s, plugins attached %d\n", s->magic.load() == kMagic ? "ok" : "WRONG", s->refs.load());
    for (int i = 0; i < kRxs; ++i)
        if (s->rx[i].used.load()) std::printf ("  Nong %d: %llu blocks, realigned %u times\n", i, (unsigned long long) s->rx[i].count.load(), s->rx[i].resync.load());
    std::vector<int> on;
    for (int i = 0; i < kSlots; ++i)
        if (s->slot[i].used.load() == 1)
        {
            const auto& c = s->slot[i];
            on.push_back (i);
            std::printf ("  Send %d -> track %d: %llu blocks, max %d, peak %.4f\n", i, c.chan.load() + 1, (unsigned long long) c.count.load(), c.maxN.load(), c.peak.load());
        }
    // 每顆 Send 是不是都認得同一輪
    if (on.size() < 2) return 0;
    const auto& a = s->slot[on[0]];
    const uint64_t n = a.count.load();
    int turn = 0, pos = 0, both = 0, playing = 0;
    for (uint64_t k = n > 40 ? n - 40 : 0; k + 4 < n; ++k)
    {
        const uint64_t h = a.st[k % kStamps].turn.load(); const int64_t p = a.st[k % kStamps].pos.load();
        playing += p >= 0;
        for (size_t j = 1; j < on.size(); ++j)
        {
            ++both;
            bool mh = false, mp = false;
            for (const auto& y : s->slot[on[j]].st) { mh = mh || y.turn.load() == h; mp = mp || (p >= 0 && y.pos.load() == p); }
            turn += mh; pos += mp;
        }
    }
    std::printf ("last 36 blocks: %d while playing. Same turn seen by the other Sends %d/%d, same song position %d/%d\n", playing, turn, both, pos, both);
    return 0;
}
