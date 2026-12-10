#!/usr/bin/env python3
"""Generate spectrum comparison frames from C++-generated WAV files."""

import numpy as np
import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
from scipy.io import wavfile
from scipy.signal.windows import flattop
import os
import shutil

# Color palette
RED = "#EE6677"
BLUE = "#4477AA"
DARKGRAY = "#222222"

SAMPLE_RATE = 48000.0
FREQ_START = 100
FREQ_END = 20000
FREQ_STEP = 100


def compute_spectrum(filename):
    sr, data = wavfile.read(filename)
    if data.dtype == np.int16:
        data = data.astype(np.float64) / 32768.0
    N = len(data)
    window = flattop(N)
    spectrum = np.fft.rfft(data * window)
    magnitude_db = 20 * np.log10(np.abs(spectrum) / N + 1e-12)
    freqs = np.fft.rfftfreq(N, 1.0 / sr)
    return freqs, magnitude_db


def main():
    frames_dir = 'frames_2'
    waves_dir = 'waves'

    if not os.path.exists(waves_dir):
        print(f"Error: {waves_dir}/ not found. Run: g++ -O2 -o generate_all_waves generate_all_waves.cpp && ./generate_all_waves")
        return

    if os.path.exists(frames_dir):
        shutil.rmtree(frames_dir)
    os.makedirs(frames_dir)

    frequencies = list(range(FREQ_START, FREQ_END + 1, FREQ_STEP))
    total = len(frequencies)
    print(f"Generating {total} frames ({FREQ_START} Hz to {FREQ_END} Hz, step {FREQ_STEP} Hz)...")

    for i, freq in enumerate(frequencies):
        naive_file = f'{waves_dir}/naive_{freq:05d}.wav'
        polyblep_file = f'{waves_dir}/polyblep_{freq:05d}.wav'

        if not os.path.exists(naive_file) or not os.path.exists(polyblep_file):
            print(f"  Skipping {freq} Hz (WAV not found)")
            continue

        freqs_n, mag_n = compute_spectrum(naive_file)
        freqs_p, mag_p = compute_spectrum(polyblep_file)

        # Theoretical 1/k anchored to naive fundamental
        idx_fund = np.argmin(np.abs(freqs_n - freq))
        fund_db = mag_n[idx_fund]
        k_max = int(SAMPLE_RATE / 2 / freq)
        k_vals = np.arange(1, max(k_max + 1, 2), 2)
        k_freqs = k_vals * freq
        theoretical_db = fund_db - 20 * np.log10(k_vals)

        # Clip to floor
        floor_db = -100
        mag_n = np.maximum(mag_n, floor_db)
        mag_p = np.maximum(mag_p, floor_db)

        # Continuous 1/k envelope from fundamental to 24 kHz
        env_freqs = np.linspace(freq, 24000, 500)
        env_db = np.maximum(fund_db - 20 * np.log10(env_freqs / freq), floor_db)

        fig, ax = plt.subplots(1, 1, figsize=(10, 5))
        ax.plot(freqs_n / 1000, mag_n, color=RED, linewidth=1.0, linestyle=':', label='Naive')
        ax.plot(freqs_p / 1000, mag_p, color=BLUE, linewidth=1.2, label='PolyBLEP')
        ax.plot(env_freqs / 1000, env_db, '--', color=DARKGRAY, linewidth=1.0, alpha=0.6, label='Theoretical $1/k$')

        ax.set_xlabel('Frequency (kHz)')
        ax.set_ylabel('Magnitude (dB)')
        if freq < 1000:
            ax.set_title(f'Naive vs PolyBLEP square wave \u2014 {freq} Hz')
        else:
            ax.set_title(f'Naive vs PolyBLEP square wave \u2014 {freq/1000:.1f} kHz')
        ax.set_xlim(0.02, 20)
        ax.set_ylim(-100, 0)
        ax.legend(loc='upper right')
        ax.grid(True, alpha=0.3)

        fig.tight_layout()
        fig.savefig(f'{frames_dir}/frame_{i:05d}.png', dpi=120, bbox_inches='tight')
        plt.close(fig)

        if (i + 1) % 10 == 0:
            print(f"  {i + 1}/{total} ({(i + 1) * 100 // total}%)")

    print(f"Done. Frames in {frames_dir}/")
    print(f"To encode: ffmpeg -y -framerate 10 -i {frames_dir}/frame_%05d.png -c:v libx264 -pix_fmt yuv420p -crf 20 polyblep_frequency_steps.mp4")


if __name__ == '__main__':
    main()
