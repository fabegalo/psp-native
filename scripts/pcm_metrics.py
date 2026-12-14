"""Measure optional PSP_NATIVE_PCM_TRACE_DIR taps without processing the signal."""
from array import array
from pathlib import Path
import argparse
import math
import sys


def measure(raw):
    samples = array("h", raw)
    if sys.byteorder != "little":
        samples.byteswap()
    if not samples or len(samples) % 2:
        raise ValueError("Expected complete stereo S16LE frames")
    peak = max(-min(samples), max(samples))
    rails = samples.count(32767) + samples.count(-32768)
    rms = math.sqrt(sum(s * s for s in samples) / len(samples))
    jumps = sum(abs(a - b) >= 16384 for a, b in zip(samples, samples[2:]))
    return f"frames={len(samples)//2} peak={peak} rms={rms:.2f} rail_samples={rails} jumps_ge_16384={jumps}"


def compare(mix, device):
    # Capture may start with earlier frames queued. Match a non-silent
    # block, then check the entire common suffix including any silence.
    for i in range(0, len(mix), 4096):
        key = mix[i:i + 4096]
        if len(key) < 4096 or len(set(key)) < 16:
            continue
        pos = device.find(key, max(0, i - 4 * 8192), i + 4 * 8192 + len(key))
        if pos < 0 or pos % 4:
            continue
        shift = pos - i
        a, b = mix[max(-shift, 0):], device[max(shift, 0):]
        n = min(len(a), len(b))
        result = f"offset_frames={shift//4} compared={n//4}"
        if a[:n] == b[:n]:
            return result + " identical=True"
        frame = next(j for j in range(0, n, 4) if a[j:j+4] != b[j:j+4]) // 4
        return result + f" identical=False first_mix_frame={frame + max(0, -shift//4)}"
    return "No reliable alignment"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    args = parser.parse_args()
    for path in sorted(args.directory.glob("*.pcm")):
        if path.stat().st_size:
            print(path.stem, measure(path.read_bytes()), flush=True)
    print(compare((args.directory / "mix0.pcm").read_bytes(),
                  (args.directory / "device0.pcm").read_bytes()))
