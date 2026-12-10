#!/usr/bin/env python3
"""Generate comparison spectrum and spectrograms for naive vs PolyBLEP square wave at 5 kHz."""

import numpy as np
import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
from scipy.io import wavfile
from scipy.signal import spectrogram, get_window
import sys
import os

# Color palette
RED = "#EE6677"
BLUE = "#4477AA"
DARKGRAY = "#222222"

FREQ = 5000.0
FLOOR_DB = -100


def plot_spectrogram(ax, filename, title):
    sr, data = wavfile.read(filename)
    if data.dtype == np.int16:
        data = data.astype(np.float64) / 32768.0

    f, t, Sxx = spectrogram(data, fs=sr, nperseg=2048, noverlap=1536, window='hann')
    Sxx_db = 10 * np.log10(Sxx + 1e-12)

    im = ax.pcolormesh(t, f / 1000, Sxx_db, shading='gouraud', cmap='inferno', vmin=-100, vmax=0)
    ax.set_ylabel('Frequency (kHz)')
    ax.set_xlabel('Time (s)')
    ax.set_title(title)
    ax.set_ylim(0, 24)
    return im


def plot_spectrum(ax, filename, color, label, linewidth=1.0, linestyle='-'):
    sr, data = wavfile.read(filename)
    if data.dtype == np.int16:
        data = data.astype(np.float64) / 32768.0

    N = len(data)
    window = get_window('flattop', N)
    # Normalize window so that peak amplitude is preserved
    window_scale = np.sum(window) / N
    spectrum = np.fft.rfft(data * window)
    magnitude_db = 20 * np.log10(np.abs(spectrum) / (N * window_scale) + 1e-12)
    magnitude_db = np.clip(magnitude_db, FLOOR_DB, None)
    freqs = np.fft.rfftfreq(N, 1.0 / sr)

    ax.plot(freqs / 1000, magnitude_db, color=color, linewidth=linewidth,
            linestyle=linestyle, label=label, alpha=1.0)
    return freqs, magnitude_db


def main():
    naive_file = 'naive_square.wav'
    polyblep_file = 'polyblep_square.wav'

    for f in [naive_file, polyblep_file]:
        if not os.path.exists(f):
            print(f"Error: {f} not found. Run generate_waves first.")
            sys.exit(1)

    # ---- Figure 1: Overlaid frequency spectra ----
    fig, ax = plt.subplots(1, 1, figsize=(8, 4))
    freqs_n, mag_n = plot_spectrum(ax, naive_file, RED, 'Naive', linewidth=1.0, linestyle=':')
    freqs_p, mag_p = plot_spectrum(ax, polyblep_file, BLUE, 'PolyBLEP', linewidth=1.2)

    # Theoretical 1/k envelope anchored to naive fundamental
    idx_fund = np.argmin(np.abs(freqs_n - FREQ))
    fund_db = mag_n[idx_fund]
    env_freqs = np.linspace(FREQ, 20000, 500)
    env_db = fund_db - 20 * np.log10(env_freqs / FREQ)
    env_db = np.clip(env_db, FLOOR_DB, None)
    ax.plot(env_freqs / 1000, env_db, '--', color=DARKGRAY, linewidth=1.0, alpha=0.6, label='Theoretical $1/k$')

    ax.set_xlabel('Frequency (kHz)')
    ax.set_ylabel('Magnitude (dB)')
    ax.set_title(f'Naive vs PolyBLEP square wave — {FREQ/1000:.0f} kHz')
    ax.set_xlim(0.02, 20)
    ax.set_ylim(FLOOR_DB, 0)
    ax.grid(True, alpha=0.3)
    ax.legend(fontsize='small', loc='upper right')
    fig.tight_layout()
    fig.savefig('spectrum_5khz.png', dpi=200, bbox_inches='tight')
    fig.savefig('spectrum_5khz.pdf', bbox_inches='tight')
    print('Saved spectrum_5khz.png / .pdf')

    # ---- Figure 2: Side-by-side spectrograms ----
    fig2, (ax1, ax2) = plt.subplots(1, 2, figsize=(12, 4.5), sharey=True)
    im1 = plot_spectrogram(ax1, naive_file, f'Naive square wave ({FREQ/1000:.0f} kHz)')
    im2 = plot_spectrogram(ax2, polyblep_file, f'PolyBLEP square wave ({FREQ/1000:.0f} kHz)')
    ax2.set_ylabel('')
    fig2.subplots_adjust(right=0.88)
    cbar_ax = fig2.add_axes([0.90, 0.15, 0.02, 0.7])
    fig2.colorbar(im2, cax=cbar_ax, label='Power (dB)')
    fig2.savefig('spectrogram_comparison.png', dpi=200, bbox_inches='tight')
    fig2.savefig('spectrogram_comparison.pdf', bbox_inches='tight')
    print('Saved spectrogram_comparison.png / .pdf')


if __name__ == '__main__':
    main()
