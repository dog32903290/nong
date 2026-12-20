#!/opt/homebrew/bin/python3.14
"""花蟲弄插件 — 對照試聽原型（離線）。

拿兩個錄音，用幾種不同的「交錯」方法各算一段，讓耳朵比較。
這是原型，不是插件本體；活下來的機制才會寫進 C++ 引擎。

用法：
  python3.14 算試聽.py --a 城市.wav --a-start 4 --b 鳥.wav --b-start 20 --out 輸出
"""
import argparse
import os
import subprocess
import tempfile

import numpy as np
from scipy.io import wavfile

SR = 48000
N = 2048          # 頻譜視窗
HOP = 512
BPM = 120.0
BAR = 4 * 60.0 / BPM          # 一小節幾秒
PERIOD = 4 * BAR              # 換手 LFO 一圈 = 4 小節 = 8 秒
NB = 24                       # 頻段數
TARGET_DB = -26.0             # 響度對齊的目標

WIN = np.sqrt(np.hanning(N + 1)[:-1])
FREQS = np.fft.rfftfreq(N, 1 / SR)


# ---------- 讀寫 ----------

def load(path, start, dur):
    """用 ffmpeg 取一段、轉成 48k 浮點立體聲。"""
    with tempfile.TemporaryDirectory() as d:
        tmp = os.path.join(d, "x.wav")
        subprocess.run(
            ["ffmpeg", "-v", "error", "-y", "-ss", str(start), "-t", str(dur),
             "-i", path, "-ar", str(SR), "-ac", "2", "-c:a", "pcm_f32le", tmp],
            check=True)
        sr, x = wavfile.read(tmp)
    assert sr == SR
    return x.astype(np.float64)


def save(path, x):
    wavfile.write(path, SR, x.astype(np.float32))


# ---------- 響度 ----------

def gated_power(x):
    """只算「有聲音的時候」的平均功率（400ms 一格，比平均小 10dB 的不算）。"""
    f, h = int(0.4 * SR), int(0.1 * SR)
    m = x.mean(axis=1)
    p = np.array([np.mean(m[i:i + f] ** 2) for i in range(0, len(m) - f, h)])
    return p[p > p.mean() * 0.1].mean()


def match(x, target_db=TARGET_DB):
    return x * np.sqrt(10 ** (target_db / 10) / gated_power(x))


def short_term_db(x):
    f, h = int(0.4 * SR), int(0.1 * SR)
    m = x.mean(axis=1)
    p = np.array([np.mean(m[i:i + f] ** 2) for i in range(0, len(m) - f, h)])
    return 10 * np.log10(p + 1e-20)


# ---------- 頻譜 ----------

def stft(x):
    xp = np.concatenate([np.zeros(N), x, np.zeros(N + HOP)])
    nf = 1 + (len(xp) - N) // HOP
    idx = np.arange(N)[None, :] + HOP * np.arange(nf)[:, None]
    return np.fft.rfft(xp[idx] * WIN, axis=1)


def istft(X, length):
    frames = np.fft.irfft(X, n=N, axis=1) * WIN
    out = np.zeros(N + HOP * (X.shape[0] - 1))
    for i in range(X.shape[0]):
        out[i * HOP:i * HOP + N] += frames[i]
    return (out / (N / HOP / 2))[N:N + length]


def spec(x):
    """立體聲 → [聲道][格, 頻點]"""
    return [stft(x[:, c]) for c in range(2)]


def unspec(X, length):
    return np.stack([istft(X[c], length) for c in range(2)], axis=1)


def frame_times(nf):
    return (np.arange(nf) * HOP - N / 2) / SR


# 頻段：50Hz–20kHz 對數等分；每個頻點的份量由相鄰頻段內插（邊界不會有接縫）
EDGES = np.geomspace(50, 20000, NB + 1)
CENTERS = np.sqrt(EDGES[:-1] * EDGES[1:])
_lf = np.log(np.maximum(FREQS, 1.0))
BAND2BIN = np.stack([np.interp(_lf, np.log(CENTERS), np.eye(NB)[b]) for b in range(NB)], axis=1)
BIN_BAND = np.clip(np.searchsorted(EDGES, FREQS) - 1, 0, NB - 1)


def band_energy(X):
    """長時間來看，這個聲音在每個頻段有多少能量。"""
    p = sum(np.mean(np.abs(Xc) ** 2, axis=0) for Xc in X)
    return np.array([p[BIN_BAND == b].sum() for b in range(NB)])


# ---------- 換手 LFO 與發牌 ----------

def lfo(phase):
    """正弦，0 起、半圈到頂。相位單位是「圈」。"""
    return 0.5 - 0.5 * np.cos(2 * np.pi * phase)


def deal(times, track_phase, spread, band_off, presence=None, hard=1.0):
    """回傳每軌、每格、每頻段的增益。

    相位 = 時間/週期 + 軌道相位 + 頻段展開 × 頻段偏移
    同一頻段內各軌份量加起來 = 1（總能量不變）。
    presence：補洞。某軌在某頻段沒聲音，輪到它時把份量還給有聲音的軌。
    """
    spread = np.broadcast_to(np.asarray(spread, dtype=float), times.shape)
    ph = times[:, None] / PERIOD + spread[:, None] * band_off[None, :]
    raw = np.stack([lfo(ph + tp) for tp in track_phase]) ** hard
    raw /= raw.sum(axis=0) + 1e-12
    if presence is None:
        share = raw
    else:
        p = presence[:, None, :]
        leftover = (raw * (1 - p)).sum(axis=0)
        share = raw * p + leftover * p / (p.sum(axis=0) + 1e-12)
    return np.sqrt(share)


def apply_bands(X, g):
    """g: [格, 頻段] → 內插到頻點後乘上去。"""
    gb = g @ BAND2BIN.T
    return [Xc * gb for Xc in X]


def mix(*Xs):
    return [sum(X[c] for X in Xs) for c in range(2)]


# ---------- 場 / 事件 ----------

def split_bed_event(X, win_s=4.0, lo=1.5, hi=4.0):
    """把聲音分成「場」（持續的底）和「事件」（比底大聲的部分）。

    每個頻點取前後 4 秒內偏小的音量當成底；比底大 1.5 倍開始算事件，4 倍以上全算。
    """
    from scipy.ndimage import uniform_filter
    mag = sum(np.abs(Xc) for Xc in X) / 2
    nf = mag.shape[0]
    half = int(win_s * SR / HOP / 2)
    step = max(1, half // 4)
    pts = np.arange(0, nf, step)
    floor_pts = np.stack([np.percentile(mag[max(0, i - half):i + half + 1], 30, axis=0) for i in pts])
    floor = np.stack([np.interp(np.arange(nf), pts, floor_pts[:, k]) for k in range(mag.shape[1])], axis=1)
    m = np.clip((mag / (floor + 1e-12) - lo) / (hi - lo), 0, 1)
    m = uniform_filter(m, size=(3, 5))
    return [Xc * (1 - m) for Xc in X], [Xc * m for Xc in X]


# ---------- 粒子 ----------

def grains(srcs, n, size_s, overlap, pattern, chaos=0.0, jitter_s=0.0, scatter=False, seed=1):
    """共用時鐘的粒子：照 pattern 輪流從各軌取一格。"""
    rng = np.random.default_rng(seed)
    S = int(size_s * SR)
    hop = S // overlap
    win = np.hanning(S + 1)[:-1][:, None]
    out = np.zeros((n + S, 2))
    for k, n0 in enumerate(range(0, n, hop)):
        t = rng.integers(len(srcs)) if rng.random() < chaos else pattern[k % len(pattern)]
        j = int(rng.uniform(-1, 1) * jitter_s * SR)
        a = int(np.clip(n0 + j, 0, len(srcs[t]) - S))
        g = srcs[t][a:a + S] * win
        if scatter:
            mono, pan = g.mean(axis=1), rng.random()
            g = np.stack([mono * np.cos(pan * np.pi / 2), mono * np.sin(pan * np.pi / 2)], axis=1) * np.sqrt(2)
        out[n0:n0 + S] += g
    return out[:n] / (overlap / 2)


# ---------- 主程式 ----------

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--a", required=True)
    ap.add_argument("--a-start", type=float, default=0)
    ap.add_argument("--b", required=True)
    ap.add_argument("--b-start", type=float, default=0)
    ap.add_argument("--out", required=True)
    ap.add_argument("--seed", type=int, default=7)
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)

    LONG = 48
    A = match(load(args.a, args.a_start, LONG + 2))
    B = match(load(args.b, args.b_start, LONG + 2))
    nl, ns = LONG * SR, 32 * SR
    XA, XB = spec(A[:nl]), spec(B[:nl])
    nf = XA[0].shape[0]
    t = frame_times(nf)
    rng = np.random.default_rng(args.seed)
    off_scatter = rng.random(NB)                     # 「散」：每個頻段一個固定的亂數相位
    EA, EB = band_energy(XA), band_energy(XB)
    pres = np.sqrt(np.stack([EA, EB]) / np.maximum(EA, EB))
    PH = [0.0, 0.5]                                  # 兩軌相位差半圈

    clips = {}
    clips["0a_原始_A"] = A[:ns]
    clips["0b_原始_B"] = B[:ns]
    clips["0c_直接疊在一起"] = (A + B)[:ns]

    # 1 土炮：每軌一顆 LFO 推音量 + 低通濾波器頻率（整條一起動）
    w = np.stack([lfo(t / PERIOD + p) for p in PH])
    def hack(X, wt):
        fc = 300 * 40 ** wt
        g = np.sqrt(wt)[:, None] / np.sqrt(1 + (FREQS[None, :] / fc[:, None]) ** 4)
        return [Xc * g for Xc in X]
    clips["1_土炮_音量加濾波"] = unspec(mix(hack(XA, w[0]), hack(XB, w[1])), nl)[:ns]

    # 2 粒子
    S2 = [A, B]
    clips["2a_粒子_400ms_兩格配兩格"] = grains(S2, ns, 0.4, 2, [0, 0, 1, 1])
    clips["2b_粒子_80ms_一配一"] = grains(S2, ns, 0.08, 2, [0, 1])
    clips["2c_粒子_15ms_二配一_照排"] = grains(S2, ns, 0.015, 2, [0, 0, 1])
    clips["2d_粒子_15ms_加亂度和散開"] = grains(S2, ns, 0.015, 4, [0, 0, 1], chaos=1.0,
                                       jitter_s=0.04, scatter=True, seed=args.seed)

    # 3 頻段發牌：每個頻段各自的相位
    def dealt(XA_, XB_, spread, presence):
        g = deal(t, PH, spread, off_scatter, presence)
        return mix(apply_bands(XA_, g[0]), apply_bands(XB_, g[1]))
    clips["3_頻段發牌"] = unspec(dealt(XA, XB, 1.0, None), nl)[:ns]
    clips["3b_頻段展開_從0推到滿"] = unspec(dealt(XA, XB, np.clip(t / LONG, 0, 1), None), nl)
    clips["3c_頻段發牌_補洞"] = unspec(dealt(XA, XB, 1.0, pres), nl)[:ns]

    # 4/5 場不動，事件才發牌
    bedA, evA = split_bed_event(XA)
    bedB, evB = split_bed_event(XB)
    bed = mix(bedA, bedB)
    clips["4_場不動_事件整條輪流"] = unspec(mix(bed, dealt(evA, evB, 0.0, None)), nl)[:ns]
    clips["5_場不動_事件按頻段發牌"] = unspec(mix(bed, dealt(evA, evB, 1.0, None)), nl)[:ns]
    clips["x_只有場"] = unspec(bed, nl)[:ns]
    clips["x_只有事件"] = unspec(mix(evA, evB), nl)[:ns]

    # 每段對齊到同樣響度再比（不然大聲的會顯得比較好）；全部共用一個不爆音的總增益
    ref = gated_power(clips["0c_直接疊在一起"])
    for k in clips:
        if not k.startswith(("0a", "0b", "x_")):
            clips[k] = clips[k] * np.sqrt(ref / gated_power(clips[k]))
    peak = max(np.abs(c).max() for c in clips.values())
    gain = 10 ** (-1 / 20) / peak
    print(f"總增益 {20 * np.log10(gain):+.1f} dB\n")
    print(f"{'檔名':<28}{'峰值dB':>8}{'響度dB':>8}{'呼吸dB':>8}")
    for k, c in clips.items():
        c = c * gain
        save(os.path.join(args.out, k + ".wav"), c)
        st = short_term_db(c)
        print(f"{k:<28}{20 * np.log10(np.abs(c).max()):>8.1f}"
              f"{10 * np.log10(gated_power(c)):>8.1f}{st.std():>8.2f}")


if __name__ == "__main__":
    main()
