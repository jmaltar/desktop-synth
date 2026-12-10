#!/usr/bin/env python3
"""Generate a single 4-panel spectrum comparison figure: 100 Hz, 1 kHz, 5 kHz, 10 kHz."""

import numpy as np
import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
from scipy.io import wavfile
from scipy.signal.windows import flattop

# Color palette
RED = "#EE6677"
BLUE = "#4477AA"
DARKGRAY = "#222222"

SAMPLE_RATE = 48000.0
FLOOR_DB = -100
FREQUENCIES = [100, 1000, 5000, 10000]


def compute_spectrum(filename):
    sr, data = wavfile.read(filename)
    if data.dtype == np.int16:
        data = data.astype(np.float64) / 32768.0
    N = len(data)
    window = flattop(N)
    window_scale = np.sum(window) / N
    spectrum = np.fft.rfft(data * window)
    magnitude_db = 20 * np.log10(np.abs(spectrum) / (N * window_scale) + 1e-12)
    magnitude_db = np.clip(magnitude_db, FLOOR_DB, None)
    freqs = np.fft.rfftfreq(N, 1.0 / sr)
    return freqs, magnitude_db


def format_freq(freq):
    if freq >= 1000:
        return f'{freq/1000:.0f} kHz'
    return f'{freq} Hz'


def main():
    fig, axes = plt.subplots(2, 2, figsize=(10, 7), sharex=True, sharey=True)
    axes = axes.flatten()

    for i, freq in enumerate(FREQUENCIES):
        ax = axes[i]
        naive_file = f'waves/naive_{freq:05d}.wav'
        polyblep_file = f'waves/polyblep_{freq:05d}.wav'

        freqs_n, mag_n = compute_spectrum(naive_file)
        freqs_p, mag_p = compute_spectrum(polyblep_file)

        # Theoretical 1/k envelope
        idx_fund = np.argmin(np.abs(freqs_n - freq))
        fund_db = mag_n[idx_fund]
        env_freqs = np.linspace(freq, 20000, 500)
        env_db = np.clip(fund_db - 20 * np.log10(env_freqs / freq), FLOOR_DB, None)

        ax.plot(freqs_n / 1000, mag_n, color=RED, linewidth=0.8, linestyle=':', alpha=1.0, label='Naive')
        ax.plot(freqs_p / 1000, mag_p, color=BLUE, linewidth=1.0, alpha=1.0, label='PolyBLEP')
        ax.plot(env_freqs / 1000, env_db, '--', color=DARKGRAY, linewidth=0.8, alpha=0.6, label='Theoretical $1/k$')

        ax.set_title(format_freq(freq), fontsize=11)
        ax.set_xlim(0.02, 20)
        ax.set_ylim(FLOOR_DB, 0)
        ax.grid(True, alpha=0.2)

        if i >= 2:
            ax.set_xlabel('Frequency (kHz)')
        if i % 2 == 0:
            ax.set_ylabel('Magnitude (dB)')

    # Single shared legend at bottom
    handles, labels = axes[0].get_legend_handles_labels()
    fig.legend(handles, labels, loc='lower center', ncol=3, fontsize='small',
               bbox_to_anchor=(0.5, -0.02))

    fig.suptitle('Naive vs PolyBLEP square wave — frequency spectrum comparison', fontsize=12, y=0.98)
    fig.tight_layout(rect=[0, 0.03, 1, 0.95])
    fig.savefig('spectrum_combined.png', dpi=200, bbox_inches='tight')
    fig.savefig('spectrum_combined.pdf', bbox_inches='tight')
    print('Saved spectrum_combined.png / .pdf')


if __name__ == '__main__':
    main()
