"""Prepare the exhibit's CC0 audio library as mono 32 kHz PCM16 WAVs.

Run `python -I scripts/prepare_audio.py --gestures-only` for the seven gesture cues.
Use --deagle-release-from MP3 to build just that cue from the verified local preview.
With neither option the full library is built. Use --output-dir for a separate build.
The reference build used Python 3.13.15, NumPy 2.5.3, SciPy 1.18.1 and FFmpeg
n9.0.1-11-ge47273f4d9. The credits and source time ranges are in assets/CREDITS.md.
"""

from __future__ import annotations

import argparse
import hashlib
import io
import math
import shutil
import subprocess
import sys
import tempfile
import urllib.parse
import urllib.request
import wave
from contextlib import contextmanager
from pathlib import Path

import numpy as np
from scipy.signal import butter, resample_poly, sosfilt

ROOT_DIR = Path(__file__).resolve().parent.parent
OUT_DIR = ROOT_DIR / "assets" / "audio"
RAW_BASE = "https://raw.githubusercontent.com/buddingmonkey/FreeFirearmsSFXLibrary/beb2f4041f3d6740fa0aeaf0e71159bd65a78c1b/"
PREVIEWS = "https://cdn.freesound.org/previews/"
TARGET_SR = 32000


def read_wav_mono_float(raw_bytes: bytes) -> tuple[int, np.ndarray]:
    with wave.open(io.BytesIO(raw_bytes), "rb") as wf:
        sr = wf.getframerate()
        ch = wf.getnchannels()
        sw = wf.getsampwidth()
        nframes = wf.getnframes()
        pcm = wf.readframes(nframes)

    if sw == 2:
        arr = np.frombuffer(pcm, dtype=np.int16).astype(np.float32) / 32768.0
    elif sw == 3:
        b = np.frombuffer(pcm, dtype=np.uint8).reshape(-1, 3)
        signed = (b[:, 0].astype(np.int32) | (b[:, 1].astype(np.int32) << 8) | (b[:, 2].astype(np.int32) << 16))
        signed = np.where(signed >= 0x800000, signed - 0x1000000, signed)
        arr = signed.astype(np.float32) / 8388608.0
    elif sw == 4:
        arr = np.frombuffer(pcm, dtype=np.int32).astype(np.float32) / 2147483648.0
    else:
        raise ValueError(f"Unsupported sample width: {sw}")

    if ch > 1:
        arr = arr.reshape(-1, ch).mean(axis=1)
    return sr, arr


def process_clip(
    raw_bytes: bytes,
    max_dur_s: float,
    target_peak: float = 0.92,
    onset_thresh: float = 0.035,
    silence_db: float = -44.0,
    keep_first_burst_s: float | None = None,
) -> np.ndarray:
    sr, mono = read_wav_mono_float(raw_bytes)
    mono = mono - float(np.mean(mono))
    peak = float(np.max(np.abs(mono)))
    if peak < 1e-6:
        raise ValueError("Audio clip is silent")
    mono = mono / peak

    # Resample cleanly to TARGET_SR
    if sr != TARGET_SR:
        g = math.gcd(sr, TARGET_SR)
        mono = resample_poly(mono, TARGET_SR // g, sr // g).astype(np.float32)

    # Trim leading silence (keep 2ms pre-attack)
    abs_m = np.abs(mono)
    hits = np.where(abs_m >= onset_thresh)[0]
    start = max(0, int(hits[0]) - int(0.002 * TARGET_SR)) if len(hits) else 0
    clip = mono[start:]

    if keep_first_burst_s is not None:
        clip = clip[: int(keep_first_burst_s * TARGET_SR)]

    # Trim trailing silence below silence_db (checked in 10ms RMS windows)
    win = int(0.010 * TARGET_SR)
    thresh_lin = 10.0 ** (silence_db / 20.0)
    end_idx = len(clip)
    for pos in range(len(clip), win, -win):
        rms = float(np.sqrt(np.mean(clip[pos - win : pos] ** 2)))
        if rms >= thresh_lin:
            end_idx = min(len(clip), pos + int(0.035 * TARGET_SR))
            break
    clip = clip[: min(end_idx, int(max_dur_s * TARGET_SR))]

    # Smooth 2ms fade-in & 28ms fade-out
    fi = min(len(clip), int(0.002 * TARGET_SR))
    fo = min(len(clip), int(0.028 * TARGET_SR))
    if fi > 0:
        clip[:fi] *= np.linspace(0.0, 1.0, fi, dtype=np.float32)
    if fo > 0:
        clip[-fo:] *= np.linspace(1.0, 0.0, fo, dtype=np.float32)

    p = float(np.max(np.abs(clip)))
    if p > 1e-6:
        clip = clip * (target_peak / p)
    return np.clip(clip, -0.99, 0.99)


def write_wav(path: Path, samples: np.ndarray) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    pcm16 = np.round(samples * 32767.0).astype("<i2")
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(TARGET_SR)
        wf.writeframes(pcm16.tobytes())


def verify_source(path: Path, digest: str) -> None:
    if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
        raise ValueError(f"Source SHA-256 mismatch for {path.name}")


@contextmanager
def downloaded(url: str, digest: str | None = None):
    with tempfile.TemporaryDirectory(prefix="exhibit-audio-source-") as folder:
        path = Path(folder) / Path(urllib.parse.urlsplit(url).path).name
        req = urllib.request.Request(url, headers={"User-Agent": "ExhibitAudio/1.0"})
        with urllib.request.urlopen(req, timeout=30) as response, path.open("xb") as dest:
            shutil.copyfileobj(response, dest)
        if digest:
            verify_source(path, digest)
        yield path


def fetch_raw(repo_rel: str, digest: str | None = None) -> bytes:
    with downloaded(RAW_BASE + urllib.parse.quote(repo_rel), digest) as path:
        return path.read_bytes()


# Each cut is (output filename, source start ms, exclusive end ms, peak).
DEAGLE_RELEASE_TAKE = (
    PREVIEWS + "151/151070_2732486-hq.mp3",
    "0d01b0df774f31a4df3f205ef24fdfce49e2e2480c871a1cec1f5a3dd9dbbac8",
    (("slide-release-deagle.wav", 78, 220, 0.90),),
)
GESTURE_TAKES = (
    (PREVIEWS + "842/842731_15508415-hq.mp3",
     "0722885975cf1ae577cac3848705f40db4eb468c3b99883418ae08ec8dde6a2f", (
         ("slide-pull-glock.wav", 19_101, 19_261, 0.86),
         ("slide-release-glock.wav", 21_324, 21_407, 0.88),
     )),
    (RAW_BASE + "Master%20Tracks/AK-47/C_0.wav",
     "55fb54357909093dd0909d8a068c58ac0b31c3e0d9e2c0efa6095d1ba77485f3", (
         ("slide-pull-deagle.wav", 326, 472, 0.88),
     )),
    DEAGLE_RELEASE_TAKE,
    (PREVIEWS + "795/795318_2825355-hq.mp3",
     "f4287ce4cca79162acacbc1930bd7a3f2dd3c0ed28de9c5dc78adc7274bea6a2", (
         ("rev-step.wav", 2458, 2498, 0.82),
     )),
)


def decode_audio_to_mono_32k(path: Path, ffmpeg: str | None) -> np.ndarray:
    """Decode WAV/MP3 sources to mono 32 kHz float32 using WAV reader, FFmpeg, or Windows MediaTranscoder."""
    if path.suffix.lower() == ".wav":
        sr, mono = read_wav_mono_float(path.read_bytes())
        if sr != TARGET_SR:
            g = math.gcd(sr, TARGET_SR)
            mono = resample_poly(mono, TARGET_SR // g, sr // g).astype(np.float32)
        return mono
    if ffmpeg:
        pcm = subprocess.check_output([
            ffmpeg, "-nostdin", "-v", "error", "-i", str(path.resolve()), "-vn", "-ac", "1",
            "-ar", str(TARGET_SR), "-f", "f32le", "pipe:1",
        ], cwd=ROOT_DIR)
        return np.frombuffer(pcm, dtype="<f4")
    if sys.platform == "win32":
        with tempfile.TemporaryDirectory(prefix="exhibit-winrt-") as tmp:
            out_wav = Path(tmp) / "decoded.wav"
            ps_script = (
                "Add-Type -AssemblyName System.Runtime.WindowsRuntime; "
                "$null = [Windows.Media.Transcoding.MediaTranscoder, Windows.Media.Transcoding, ContentType=WindowsRuntime]; "
                "$null = [Windows.Media.MediaProperties.MediaEncodingProfile, Windows.Media.MediaProperties, ContentType=WindowsRuntime]; "
                "$null = [Windows.Storage.StorageFile, Windows.Storage, ContentType=WindowsRuntime]; "
                "$asOp = ([System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object { $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1' })[0]; "
                "$asProg = ([System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object { $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncActionWithProgress`1' })[0]; "
                "function Await($op, [Type]$t) { $tk = $asOp.MakeGenericMethod($t).Invoke($null, @($op)); $tk.Wait(); return $tk.Result }; "
                "function AwaitProg($op, [Type]$t) { $tk = $asProg.MakeGenericMethod($t).Invoke($null, @($op)); $tk.Wait() }; "
                f"$src = Await ([Windows.Storage.StorageFile]::GetFileFromPathAsync('{str(path.resolve()).replace(chr(39), chr(39)*2)}')) ([Windows.Storage.StorageFile]); "
                f"$fld = Await ([Windows.Storage.StorageFolder]::GetFolderFromPathAsync('{str(Path(tmp).resolve()).replace(chr(39), chr(39)*2)}')) ([Windows.Storage.StorageFolder]); "
                "$dst = Await ($fld.CreateFileAsync('decoded.wav', [Windows.Storage.CreationCollisionOption]::ReplaceExisting)) ([Windows.Storage.StorageFile]); "
                "$prof = [Windows.Media.MediaProperties.MediaEncodingProfile]::CreateWav([Windows.Media.MediaProperties.AudioEncodingQuality]::High); "
                "$tr = New-Object Windows.Media.Transcoding.MediaTranscoder; "
                "$prep = Await ($tr.PrepareFileTranscodeAsync($src, $dst, $prof)) ([Windows.Media.Transcoding.PrepareTranscodeResult]); "
                "AwaitProg ($prep.TranscodeAsync()) ([double])"
            )
            subprocess.check_call(["powershell", "-NoProfile", "-Command", ps_script], cwd=ROOT_DIR)
            sr, mono = read_wav_mono_float(out_wav.read_bytes())
            if sr != TARGET_SR:
                g = math.gcd(sr, TARGET_SR)
                mono = resample_poly(mono, TARGET_SR // g, sr // g).astype(np.float32)
            # Windows MediaTranscoder retains the ~12 ms MP3 encoder delay that FFmpeg strips.
            if path.suffix.lower() == ".mp3":
                mono = mono[int(round(0.012 * TARGET_SR)):]
            return mono
    raise RuntimeError("FFmpeg is required on non-Windows platforms.")


def shape_deagle_pull(clip: np.ndarray) -> np.ndarray:
    """Shape heavy steel rotating-bolt pull without >7 kHz condenser hiss."""
    band = butter(2, (110, 6800), btype="bandpass", fs=TARGET_SR, output="sos")
    shaped = sosfilt(band, clip).astype(np.float32)
    body = butter(1, 1500, btype="lowpass", fs=TARGET_SR, output="sos")
    shaped += 0.65 * sosfilt(body, shaped).astype(np.float32)
    return shaped


def shape_deagle_release(clip: np.ndarray) -> np.ndarray:
    """Preserve the real Desert Eagle .50 AE release and bolt lockup slam while tightening room echo."""
    frames_per_ms = TARGET_SR // 1000
    time_ms = np.arange(len(clip), dtype=np.float32) / frames_per_ms
    band = butter(2, (110, 7200), btype="bandpass", fs=TARGET_SR, output="sos")
    shaped = sosfilt(band, clip).astype(np.float32)
    body = butter(1, 1350, btype="lowpass", fs=TARGET_SR, output="sos")
    shaped += 0.55 * sosfilt(body, shaped).astype(np.float32)
    shaped *= np.exp(-np.maximum(time_ms - 82.0, 0.0) / 38.0)
    return shaped


def render_gesture_take(
    ffmpeg: str | None, path: Path, cuts: tuple[tuple[str, int, int, float], ...]
) -> dict[str, np.ndarray]:
    mono = decode_audio_to_mono_32k(path, ffmpeg)
    clips = {}
    for name, start_ms, end_ms, target_peak in cuts:
        start, end = start_ms * TARGET_SR // 1000, end_ms * TARGET_SR // 1000
        if not 0 <= start < end <= len(mono):
            raise ValueError(f"{name} lies outside its source recording")
        clip = mono[start:end].copy()
        clip -= np.mean(clip)
        if name == "slide-pull-deagle.wav":
            clip = shape_deagle_pull(clip)
        elif name == "slide-release-deagle.wav":
            clip = shape_deagle_release(clip)
        attack, tail = 2 * TARGET_SR // 1000, 8 * TARGET_SR // 1000
        clip[:attack] *= np.linspace(0, 1, attack, dtype=np.float32)
        clip[-tail:] *= np.linspace(1, 0, tail, dtype=np.float32)
        peak = float(np.max(np.abs(clip)))
        if not np.isfinite(peak) or peak < 1e-5:
            raise ValueError(f"{name} contains no usable signal")
        clip = clip * (target_peak / peak)
        clip[0] = 0.0
        clip[-1] = 0.0
        clips[name] = clip
    return clips


def prepare_gestures(ffmpeg: str | None) -> dict[str, np.ndarray]:
    # Keep the two verified 1911 masters and their original onset-based edits.
    pull = fetch_raw(
        "Master Tracks/1911/A_6.wav", "dfc7d4169c74992f1c66ed959d1d574585caa23aea58977c688e04f1489449be"
    )
    release = fetch_raw(
        "Master Tracks/1911/A_9.wav", "a858093234c8b105ec6504d1ed3c286a14a91fcf0ab285ac1967a504ff22ad14"
    )
    clips = {
        "slide-pull-steel.wav": process_clip(pull, 0.42, 0.88, 0.04, keep_first_burst_s=0.42),
        "slide-release-steel.wav": process_clip(release, 0.36, 0.90, 0.04, keep_first_burst_s=0.36),
    }
    for url, digest, cuts in GESTURE_TAKES:
        with downloaded(url, digest) as path:
            clips.update(render_gesture_take(ffmpeg, path, cuts))
    return clips


# (output_name, repo_path, max_dur_s, target_peak, onset_thresh, keep_first_burst_s)
OTHER_CUES: list[tuple[str, str, float, float, float, float | None]] = [
    # Gunshots (near distance recordings)
    ("shot-deagle.wav", "Prepared SFX/1917/B_24P.wav", 0.95, 0.96, 0.05, None),
    ("shot-glock.wav", "Prepared SFX/Walther PPQ/X_39P.wav", 0.72, 0.92, 0.05, None),
    ("shot-1911.wav", "Prepared SFX/1911/A_42P.wav", 0.80, 0.94, 0.05, None),
    # Magazine insert / detach
    ("mag-out-steel.wav", "Master Tracks/1911/A_5.wav", 0.32, 0.85, 0.04, 0.32),
    ("mag-in-steel.wav", "Master Tracks/1911/A_4.wav", 0.35, 0.88, 0.04, 0.35),
    ("mag-out-poly.wav", "Master Tracks/Walther PPQ/X_5.wav", 0.30, 0.84, 0.04, 0.30),
    ("mag-in-poly.wav", "Master Tracks/Walther PPQ/X_4.wav", 0.34, 0.86, 0.04, 0.34),
    # Dry fire
    ("dry-1911.wav", "Master Tracks/1911/A_19.wav", 0.16, 0.85, 0.06, 0.16),
    ("dry-poly.wav", "Master Tracks/Walther PPQ/X_18.wav", 0.15, 0.84, 0.06, 0.15),
    ("dry-revolver.wav", "Master Tracks/Smith & Wesson 642/V_5.wav", 0.18, 0.85, 0.06, 0.18),
    # Revolver cylinder mechanical cues
    ("rev-open.wav", "Master Tracks/Smith & Wesson 642/V_9.wav", 0.32, 0.86, 0.04, 0.32),
    ("rev-load.wav", "Master Tracks/Smith & Wesson 642/V_18.wav", 0.24, 0.86, 0.05, 0.24),
    ("rev-close.wav", "Master Tracks/Smith & Wesson 642/V_10.wav", 0.30, 0.88, 0.04, 0.30),
]


def build_revolver_magnum_shot() -> np.ndarray:
    """Layer supersonic Model 1894 blast + close-mic S&W revolver cylinder-gap snap into a crisp .357 Magnum shot."""
    primary = process_clip(fetch_raw("Prepared SFX/Model 1894/L_17P.wav"), 0.88, 0.92, 0.05)
    snap_len_s = 0.11
    snap = process_clip(fetch_raw("Prepared SFX/Smith & Wesson 642/V_22P.wav"), 0.14, 0.92, 0.05, keep_first_burst_s=snap_len_s)
    n_snap = min(len(primary), len(snap))
    t = np.linspace(0.0, 1.0, n_snap, dtype=np.float32)
    win = np.exp(-3.2 * t) * (1.0 - t)
    mixed = primary.copy()
    mixed[:n_snap] += 0.38 * snap[:n_snap] * win
    mixed = np.tanh(1.45 * mixed)
    fo = min(len(mixed), int(0.030 * TARGET_SR))
    if fo > 0:
        mixed[-fo:] *= np.linspace(1.0, 0.0, fo, dtype=np.float32)
    peak = float(np.max(np.abs(mixed)))
    if peak > 1e-6:
        mixed = mixed * (0.98 / peak)
    return np.clip(mixed, -0.99, 0.99)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", type=Path, default=OUT_DIR)
    parser.add_argument("--ffmpeg", default="ffmpeg", help="FFmpeg executable for decoding the source recordings")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--gestures-only", action="store_true", help="build only the seven gesture cues")
    mode.add_argument("--deagle-release-from", type=Path, metavar="MP3",
                      help="build only the Desert Eagle release from vabadus's local HQ preview")
    args = parser.parse_args()
    ffmpeg = shutil.which(args.ffmpeg)
    if not ffmpeg and sys.platform != "win32":
        parser.error("FFmpeg is required. Put it on PATH or pass --ffmpeg with its full path.")
    if args.deagle_release_from is not None:
        _, digest, cuts = DEAGLE_RELEASE_TAKE
        verify_source(args.deagle_release_from, digest)
        clips = render_gesture_take(ffmpeg, args.deagle_release_from, cuts)
    else:
        clips = prepare_gestures(ffmpeg)
        if not args.gestures_only:
            for name, source, duration, peak, onset, burst in OTHER_CUES:
                clips[name] = process_clip(fetch_raw(source), duration, peak, onset, keep_first_burst_s=burst)
            clips["shot-revolver.wav"] = build_revolver_magnum_shot()

    args.output_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output_dir, prefix=".prepare-") as folder:
        staged = Path(folder)
        for name, clip in clips.items():
            rms = float(np.sqrt(np.mean(clip ** 2)))
            if len(clip) <= 400 or not np.isfinite(rms) or rms < 0.01:
                raise ValueError(f"{name} failed the audio level check")
            write_wav(staged / name, clip)
        for name, clip in clips.items():
            out = args.output_dir / name
            candidate = staged / name
            if not out.exists() or out.read_bytes() != candidate.read_bytes():
                candidate.replace(out)
            print(f"{name:24s} {len(clip) * 1000 / TARGET_SR:6.1f} ms")


if __name__ == "__main__":
    main()
