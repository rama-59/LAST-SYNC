"""旧来の合成効果音を比較用の Artifacts/SyntheticSounds/*.wav へ書き出します。

採用中の Data/Sounds は変更しません。すべての音を標準ライブラリだけで合成します。
乱数は音ごとに固定シードを使うため、何度実行しても同じバイト列になります。

使い方（リポジトリ直下で）:
    python Tools/Generate/GenerateSounds.py

出力形式: 44.1kHz / 16bit / モノラル PCM（AudioSystem のボイスを全音で共有できる形式）
"""

from __future__ import annotations

import math
import random
import struct
import wave
from pathlib import Path

SAMPLE_RATE = 44100
# 採用済みの第三者音源を上書きしないよう、旧合成音は比較用フォルダーへ出力します。
OUTPUT_DIR = Path(__file__).resolve().parents[2] / "Artifacts" / "SyntheticSounds"


# ---------------------------------------------------------------------------
# 合成の部品
# ---------------------------------------------------------------------------

def Silence(_seconds: float) -> list[float]:
    return [0.0] * int(SAMPLE_RATE * _seconds)


def Envelope(_n: int, _attack: float, _decayRate: float) -> list[float]:
    """立ち上がり attack 秒の後、exp(-decay_rate * t) で減衰する包絡線。"""
    attackSamples = max(1, int(SAMPLE_RATE * _attack))
    out = []
    for i in range(_n):
        t = i / SAMPLE_RATE
        a = min(1.0, i / attackSamples)
        out.append(a * math.exp(-_decayRate * t))
    return out


def Noise(_n: int, _rng: random.Random) -> list[float]:
    return [_rng.uniform(-1.0, 1.0) for _ in range(_n)]


def LowPass(_samples: list[float], _cutoffHz: float) -> list[float]:
    """1次のローパス。"""
    dt = 1.0 / SAMPLE_RATE
    rc = 1.0 / (2.0 * math.pi * _cutoffHz)
    alpha = dt / (rc + dt)
    out = []
    prev = 0.0
    for s in _samples:
        prev = prev + alpha * (s - prev)
        out.append(prev)
    return out


def HighPass(_samples: list[float], _cutoffHz: float) -> list[float]:
    """1次のハイパス。"""
    dt = 1.0 / SAMPLE_RATE
    rc = 1.0 / (2.0 * math.pi * _cutoffHz)
    alpha = rc / (rc + dt)
    out = []
    prevIn = 0.0
    prevOut = 0.0
    for s in _samples:
        prevOut = alpha * (prevOut + s - prevIn)
        prevIn = s
        out.append(prevOut)
    return out


def Sweep(_n: int, _startHz: float, _endHz: float, _shape: str = "sine") -> list[float]:
    """周波数を指数的に変化させるオシレーター。"""
    out = []
    phase = 0.0
    for i in range(_n):
        ratio = i / max(1, _n - 1)
        freq = _startHz * (_endHz / _startHz) ** ratio
        phase += 2.0 * math.pi * freq / SAMPLE_RATE
        if _shape == "square":
            if math.sin(phase) >= 0.0:
                out.append(1.0)
            else:
                out.append(-1.0)
        elif _shape == "triangle":
            out.append(2.0 / math.pi * math.asin(math.sin(phase)))
        else:
            out.append(math.sin(phase))
    return out


def Tone(_seconds: float, _freq: float, _attack: float, _decay: float, _shape: str = "sine",
         _harmonics: tuple[float, ...] = ()) -> list[float]:
    n = int(SAMPLE_RATE * _seconds)
    base = Sweep(n, _freq, _freq, _shape)
    for k, amp in enumerate(_harmonics, start=2):
        h = Sweep(n, _freq * k, _freq * k)
        base = [b + amp * x for b, x in zip(base, h)]
    env = Envelope(n, _attack, _decay)
    return [b * e for b, e in zip(base, env)]


def Mul(_samples: list[float], _gains: list[float]) -> list[float]:
    return [s * g for s, g in zip(_samples, _gains)]


def Scale(_samples: list[float], _gain: float) -> list[float]:
    return [s * _gain for s in _samples]


def Mix(*_tracks: list[float]) -> list[float]:
    length = max(len(t) for t in _tracks)
    out = [0.0] * length
    for t in _tracks:
        for i, s in enumerate(t):
            out[i] += s
    return out


def Concat(*_tracks: list[float]) -> list[float]:
    out: list[float] = []
    for t in _tracks:
        out.extend(t)
    return out


def Offset(_track: list[float], _seconds: float) -> list[float]:
    return Silence(_seconds) + _track


def Normalize(_samples: list[float], _peak: float) -> list[float]:
    current = max((abs(s) for s in _samples), default=0.0)
    # 無音は倍率を計算せず、そのまま返してゼロ除算を避けます。
    if current <= 0.0:
        return _samples
    return [s * _peak / current for s in _samples]


def FadeTail(_samples: list[float], _seconds: float = 0.01) -> list[float]:
    """末尾のプツ音を防ぐ短いフェードアウト。"""
    n = min(len(_samples), int(SAMPLE_RATE * _seconds))
    out = list(_samples)
    for i in range(n):
        out[len(out) - n + i] *= 1.0 - (i + 1) / n
    return out


def SoftClip(_samples: list[float], _drive: float) -> list[float]:
    return [math.tanh(s * _drive) for s in _samples]


# ---------------------------------------------------------------------------
# 各効果音
# ---------------------------------------------------------------------------

def MakeFire() -> list[float]:
    rng = random.Random(1001)
    n = int(SAMPLE_RATE * 0.32)
    # 破裂: 高域ノイズの鋭いアタック
    crack = Mul(HighPass(Noise(n, rng), 1800.0), Envelope(n, 0.0005, 38.0))
    # 胴鳴り: 低音の沈み込み
    body = Mul(Sweep(n, 150.0, 45.0), Envelope(n, 0.001, 14.0))
    # 中域の厚み
    mid = Mul(LowPass(Noise(n, rng), 900.0), Envelope(n, 0.001, 22.0))
    out = Mix(Scale(crack, 0.9), Scale(body, 1.1), Scale(mid, 1.4))
    return FadeTail(Normalize(SoftClip(out, 2.2), 0.9))


def MakeImpactWall() -> list[float]:
    rng = random.Random(1002)
    n = int(SAMPLE_RATE * 0.16)
    tick = Mul(HighPass(Noise(n, rng), 2500.0), Envelope(n, 0.0003, 70.0))
    knock = Mul(Sweep(n, 900.0, 300.0), Envelope(n, 0.0005, 45.0))
    debris = Offset(Mul(LowPass(Noise(n, rng), 3000.0), Envelope(n, 0.004, 30.0)), 0.015)
    out = Mix(Scale(tick, 1.0), Scale(knock, 0.5), Scale(debris, 0.35))
    return FadeTail(Normalize(out, 0.7))


def MakeImpactPlayer() -> list[float]:
    rng = random.Random(1003)
    n = int(SAMPLE_RATE * 0.18)
    thud = Mul(Sweep(n, 180.0, 70.0), Envelope(n, 0.001, 28.0))
    slap = Mul(LowPass(Noise(n, rng), 1500.0), Envelope(n, 0.0005, 55.0))
    out = Mix(Scale(thud, 1.0), Scale(slap, 0.9))
    return FadeTail(Normalize(SoftClip(out, 1.6), 0.75))


def MakeHitConfirm() -> list[float]:
    # 命中確認: 短く高い2重の金属音
    a = Tone(0.07, 2100.0, 0.0005, 60.0, _harmonics=(0.3,))
    b = Offset(Tone(0.06, 3150.0, 0.0005, 70.0), 0.012)
    return FadeTail(Normalize(Mix(a, Scale(b, 0.6)), 0.6))


def MakeKillConfirm() -> list[float]:
    a = Tone(0.16, 880.0, 0.002, 18.0, _harmonics=(0.4, 0.15))
    b = Offset(Tone(0.32, 1320.0, 0.002, 10.0, _harmonics=(0.4, 0.15)), 0.09)
    return FadeTail(Normalize(Mix(a, b), 0.7))


def MakeHurt() -> list[float]:
    rng = random.Random(1004)
    n = int(SAMPLE_RATE * 0.28)
    thump = Mul(Sweep(n, 110.0, 40.0), Envelope(n, 0.002, 12.0))
    grit = Mul(LowPass(Noise(n, rng), 600.0), Envelope(n, 0.001, 25.0))
    out = Mix(Scale(thump, 1.2), Scale(grit, 0.9))
    return FadeTail(Normalize(SoftClip(out, 2.0), 0.8))


def MakeDeath() -> list[float]:
    n = int(SAMPLE_RATE * 0.9)
    fall = Mul(Sweep(n, 420.0, 70.0, "triangle"), Envelope(n, 0.01, 3.5))
    low = Mul(Sweep(n, 110.0, 40.0), Envelope(n, 0.01, 4.0))
    return FadeTail(Normalize(Mix(Scale(fall, 0.7), low), 0.7), 0.05)


def MakeReload() -> list[float]:
    rng = random.Random(1005)

    def Click(_freq: float, _decay: float) -> list[float]:
        n = int(SAMPLE_RATE * 0.07)
        body = Mul(Sweep(n, _freq, _freq * 0.7), Envelope(n, 0.0003, _decay))
        tick = Mul(HighPass(Noise(n, rng), 3000.0), Envelope(n, 0.0002, _decay * 1.6))
        return Mix(Scale(body, 0.6), Scale(tick, 0.8))

    def Slide(_seconds: float) -> list[float]:
        n = int(SAMPLE_RATE * _seconds)
        s = LowPass(HighPass(Noise(n, rng), 1500.0), 5000.0)
        env = [math.sin(math.pi * i / n) for i in range(n)]
        return Mul(s, env)

    out = Mix(
        Click(700.0, 55.0),                       # マガジン抜き
        Offset(Scale(Slide(0.12), 0.35), 0.08),
        Offset(Click(520.0, 45.0), 0.42),         # マガジン挿入
        Offset(Scale(Slide(0.09), 0.3), 0.62),
        Offset(Click(1100.0, 60.0), 0.74),        # コッキング
    )
    return FadeTail(Normalize(out, 0.7))


def MakeEmpty() -> list[float]:
    rng = random.Random(1006)
    n = int(SAMPLE_RATE * 0.06)
    tick = Mul(HighPass(Noise(n, rng), 2500.0), Envelope(n, 0.0002, 90.0))
    body = Mul(Sweep(n, 1500.0, 900.0), Envelope(n, 0.0002, 80.0))
    return FadeTail(Normalize(Mix(tick, Scale(body, 0.5)), 0.5))


def MakeJump() -> list[float]:
    rng = random.Random(1007)
    n = int(SAMPLE_RATE * 0.14)
    scuff = Mul(LowPass(HighPass(Noise(n, rng), 300.0), 2500.0), Envelope(n, 0.004, 30.0))
    return FadeTail(Normalize(scuff, 0.35))


def MakeLand() -> list[float]:
    rng = random.Random(1008)
    n = int(SAMPLE_RATE * 0.2)
    thud = Mul(Sweep(n, 120.0, 55.0), Envelope(n, 0.001, 22.0))
    scuff = Mul(LowPass(Noise(n, rng), 1800.0), Envelope(n, 0.001, 40.0))
    return FadeTail(Normalize(Mix(thud, Scale(scuff, 0.7)), 0.5))


def MakeFootstep(_seed: int, _pitch: float) -> list[float]:
    rng = random.Random(_seed)
    n = int(SAMPLE_RATE * 0.12)
    heel = Mul(Sweep(n, 140.0 * _pitch, 70.0 * _pitch), Envelope(n, 0.001, 45.0))
    grit = Mul(LowPass(HighPass(Noise(n, rng), 400.0), 3500.0), Envelope(n, 0.002, 50.0))
    return FadeTail(Normalize(Mix(Scale(heel, 0.8), grit), 0.35))


def MakeMatchStart() -> list[float]:
    notes = [(523.25, 0.0), (659.25, 0.12), (783.99, 0.24), (1046.5, 0.36)]
    tracks = []
    for i, (f, t) in enumerate(notes):
        # 最後の音だけ長く響かせ、開始合図の終わりを聞き取りやすくします。
        if i == 3:
            duration = 0.5
            decay = 6.0
        else:
            duration = 0.2
            decay = 14.0
        track = Tone(duration, f, 0.004, decay, _harmonics=(0.35, 0.12))
        tracks.append(Offset(track, t))
    return FadeTail(Normalize(Mix(*tracks), 0.65), 0.05)


def MakeMatchEnd() -> list[float]:
    chord = [523.25, 659.25, 783.99]
    tracks = [Offset(Tone(0.18, f, 0.004, 10.0, _harmonics=(0.3,)), 0.0) for f in chord]
    tracks += [Offset(Tone(1.1, f * 2 ** (2 / 12), 0.006, 2.8, _harmonics=(0.3, 0.1)), 0.2)
               for f in chord]
    return FadeTail(Normalize(Mix(*tracks), 0.65), 0.1)


def MakeCountdown() -> list[float]:
    return FadeTail(Normalize(Tone(0.12, 1046.5, 0.002, 25.0, _harmonics=(0.2,)), 0.45))


def MakeUiHover() -> list[float]:
    return FadeTail(Normalize(Tone(0.035, 1800.0, 0.001, 90.0), 0.25))


def MakeUiClick() -> list[float]:
    a = Tone(0.05, 1200.0, 0.0008, 60.0, _harmonics=(0.25,))
    b = Offset(Tone(0.07, 1800.0, 0.0008, 50.0), 0.03)
    return FadeTail(Normalize(Mix(a, Scale(b, 0.7)), 0.45))


def MakeUiBack() -> list[float]:
    a = Tone(0.05, 1500.0, 0.0008, 60.0)
    b = Offset(Tone(0.08, 1000.0, 0.0008, 45.0), 0.035)
    return FadeTail(Normalize(Mix(Scale(a, 0.7), b), 0.4))


SOUNDS = {
    "fire": MakeFire,
    "impact_wall": MakeImpactWall,
    "impact_player": MakeImpactPlayer,
    "hit_confirm": MakeHitConfirm,
    "kill_confirm": MakeKillConfirm,
    "hurt": MakeHurt,
    "death": MakeDeath,
    "reload": MakeReload,
    "empty": MakeEmpty,
    "jump": MakeJump,
    "land": MakeLand,
    "footstep_a": lambda: MakeFootstep(1101, 1.0),
    "footstep_b": lambda: MakeFootstep(1102, 0.9),
    "match_start": MakeMatchStart,
    "match_end": MakeMatchEnd,
    "countdown": MakeCountdown,
    "ui_hover": MakeUiHover,
    "ui_click": MakeUiClick,
    "ui_back": MakeUiBack,
}


def WriteWave(_path: Path, _samples: list[float]) -> None:
    frames = b"".join(
        struct.pack("<h", int(max(-1.0, min(1.0, s)) * 32767.0)) for s in _samples)
    with wave.open(str(_path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(SAMPLE_RATE)
        w.writeframes(frames)


def Main() -> None:
    OUTPUT_DIR.mkdir(parents=True, exist_ok=True)
    for name, factory in SOUNDS.items():
        samples = factory()
        path = OUTPUT_DIR / f"{name}.wav"
        WriteWave(path, samples)
        print(f"{path.relative_to(OUTPUT_DIR.parent.parent)}  {len(samples) / SAMPLE_RATE:.2f}s")


if __name__ == "__main__":
    Main()
