"""生成模拟器本地提示音 timer_alarm.wav（三音上行提示，48kHz/16bit/单声道）。

用法：
    python simulator/assets/gen_alarm_wav.py
"""
import math
import os
import struct
import wave

RATE = 48000


def tone(freq, dur, amp=0.32):
    count = int(RATE * dur)
    samples = []
    for i in range(count):
        t = i / RATE
        envelope = math.exp(-4.5 * t) * min(1.0, t / 0.008)
        wave_value = math.sin(2 * math.pi * freq * t) + 0.35 * math.sin(4 * math.pi * freq * t)
        samples.append(amp * envelope * wave_value / 1.35)
    return samples


def silence(dur):
    return [0.0] * int(RATE * dur)


def main():
    signal = (
        tone(880.00, 0.18)
        + silence(0.05)
        + tone(1108.73, 0.18)
        + silence(0.05)
        + tone(1318.51, 0.35)
    )
    frames = b"".join(
        struct.pack("<h", int(max(-1.0, min(1.0, value)) * 32767)) for value in signal
    )
    out_path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "timer_alarm.wav")
    with wave.open(out_path, "wb") as handle:
        handle.setnchannels(1)
        handle.setsampwidth(2)
        handle.setframerate(RATE)
        handle.writeframes(frames)
    print("wrote", out_path, len(frames), "bytes")


if __name__ == "__main__":
    main()
