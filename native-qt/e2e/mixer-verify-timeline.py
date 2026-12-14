"""Decode a finished endurance recording and all its replay clips with the shipped FFmpeg.

Example: python mixer-verify-timeline.py --package PORTABLE --report ENDURANCE_REPORT
Use --file NAME.mkv repeatedly to check individual recordings in the report instead.
"""
import argparse
import json
from pathlib import Path
import subprocess

import numpy as np


def inspect(ffmpeg, path):
    video, audio = [], []
    unique = set()
    previous = None
    repeat = longest = 0
    last_duration = 0
    errors = path.with_suffix('.decode.txt')
    # Retain presentation timestamps. Default constant frame rate conversion
    # would silently fill holes by repeating the preceding frame.
    command = [
        str(ffmpeg), '-nostdin', '-v', 'error', '-i', str(path),
        '-map', '0:v:0', '-map', '0:a:0', '-vf', 'scale=48:28',
        '-fps_mode', 'passthrough', '-enc_time_base:v', '1:1000000',
        '-enc_time_base:a', '1:48000', '-f', 'framemd5', '-'
    ]
    with errors.open('wb') as err, subprocess.Popen(
            command, stdout=subprocess.PIPE, stderr=err, text=True,
            creationflags=subprocess.CREATE_NO_WINDOW) as job:
        for line in job.stdout:
            if line.startswith('#'):
                continue
            parts = line.split(',')
            if int(parts[0]) == 0:
                video.append(int(parts[2]))
                digest = parts[-1].strip()
                unique.add(digest)
                repeat = repeat + 1 if digest == previous else 0
                previous = digest
                longest = max(longest, repeat)
            else:
                audio.append(int(parts[2]))
                last_duration = int(parts[3])
        code = job.wait(timeout=30)
    if code or len(video) < 2 or len(audio) < 2:
        raise RuntimeError(f'Could not decode {path.name}. See {errors}')
    vd, ad = np.diff(video), np.diff(audio)
    result = {
        'file': path.name,
        'frames': len(video),
        'distinct': len(unique),
        'longestRepeat': longest,
        'videoStartMs': round(video[0] / 1000, 3),
        'audioStartMs': round(audio[0] / 48, 3),
        'lastVideoMinusAudioMs': round(video[-1] / 1000 - (audio[-1] + last_duration) / 48, 3),
        'videoSeconds': round((video[-1] - video[0]) / 1e6, 3),
        'audioSeconds': round((audio[-1] - audio[0] + last_duration) / 48000, 3),
        'maxVideoGapMs': float(vd.max()) / 1000,
        'videoGapsOver50Ms': int((vd > 50000).sum()),
        'maxAudioGapMs': round(float(ad.max()) / 48, 3),
        'nonpositiveIntervals': int((vd <= 0).sum() + (ad <= 0).sum()),
        'decodeErrorBytes': errors.stat().st_size,
    }
    path.with_suffix('.decode.json').write_text(json.dumps(result, indent=2))
    print(json.dumps(result), flush=True)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--package', type=Path, required=True)
    parser.add_argument('--report', type=Path, required=True)
    parser.add_argument('--file', action='append')
    args = parser.parse_args()
    expected = None
    if args.file:
        files = args.file
    else:
        summary = json.loads((args.report / 'summary.json').read_text())
        if not summary.get('complete'):
            raise RuntimeError('Wait for the endurance run to finish.')
        expected = summary['duration']
        files = ['program.mkv', *summary['clips']]
    failed = []
    for name in files:
        if Path(name).name != name or Path(name).suffix.lower() != '.mkv':
            raise ValueError('Expected an MKV file name inside the report.')
        data = inspect(args.package / 'ffmpeg/bin/ffmpeg.exe', args.report / name)
        if (data['decodeErrorBytes'] or data['nonpositiveIntervals'] or
                data['maxVideoGapMs'] > 250 or data['maxAudioGapMs'] > 100 or
                abs(data['videoStartMs'] - data['audioStartMs']) > 400 or
                abs(data['lastVideoMinusAudioMs']) > 400 or
                abs(data['audioSeconds'] - data['videoSeconds']) > .4 or
                (name == 'program.mkv' and expected and data['videoSeconds'] < expected - 1)):
            failed.append(name)
    if failed:
        raise SystemExit('Inspect timing or decode failures in ' + ', '.join(failed))


if __name__ == '__main__':
    main()
