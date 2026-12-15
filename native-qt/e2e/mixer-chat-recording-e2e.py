"""Record a moving private show with a featured practice comment at 1080p60."""
import argparse
import json
from pathlib import Path
import subprocess
import time

import numpy as np

from studio_mcp import Studio
from studio_windows import ForegroundWatch, check_window


def run(argv, **kwargs):
    return subprocess.run(argv, capture_output=True, creationflags=subprocess.CREATE_NO_WINDOW, **kwargs)


def until(check, label):
    end = time.monotonic() + 30
    while time.monotonic() < end:
        result = check()
        if result:
            return result
        time.sleep(.15)
    raise AssertionError('Timed out waiting for ' + label)


def decode(path):
    raw = run([ffmpeg, '-v', 'error', '-i', path, '-vn', '-f', 'f32le', '-ac', '1', '-ar', '48000', 'pipe:1'], timeout=30)
    assert not raw.returncode and not raw.stderr, raw.stderr
    audio = np.frombuffer(raw.stdout, dtype=np.float32)
    samples = audio[48000:96000]
    assert len(samples) == 48000
    tone = float(abs(np.sum(samples * np.exp(-2j * np.pi * 731 * np.arange(len(samples)) / 48000))) * 2 / len(samples))
    assert tone > .015, tone
    rms = [float(np.sqrt(np.mean(audio[n:n+24000] ** 2))) for n in range(24000, len(audio)-48000, 24000)]
    assert rms and min(rms) > .005, rms
    return dict(file=path.name, bytes=path.stat().st_size, tone731Hz=tone, minimumHalfSecondRms=min(rms), fullDecode='clean')


def capture_during_recording():
    # Exercise the native MCP image tool. Program carries
    # the pinned card while Preview still shows the underlying moving chart.
    started = time.monotonic()
    previous = None
    for target, width in [('program', 1920), ('preview', 1280), ('program', 640)] * 4:
        picture = studio.screenshot(target, width)
        assert picture.size == (width, width * 9 // 16)
        sample = np.asarray(picture.resize((320, 180)), dtype=np.int16)
        band = sample[146:165, 182:282].mean()
        assert (band < 55 if target == 'program' else band > 75), (target, width, band)
        if previous is not None:
            assert np.abs(sample[:130] - previous[:130]).mean() > .35, 'Stale screenshot'
        previous = sample
    time.sleep(max(0, 4 - (time.monotonic() - started)))


def record_card(backend):
    command('canvas.set', format=2, renderer=backend)
    command('media.set', id=source, paused=False, restart=True)
    command('chat.show', id=comment, style='bar')
    command('wait_for', condition='chat.shown')
    command('chat.keep', enabled=True)
    time.sleep(.6)
    path = report / (backend + '.mkv')
    command('record.start', path=str(path), acknowledgePractice=True)
    command('wait_for', condition='recording.started')
    capture_during_recording()
    command('chat.hide')
    time.sleep(1.2)
    command('record.stop')
    command('wait_for', condition='recording.idle', timeoutMs=25000)
    check_window(studio, args.window_state)

    result = decode(path)
    frames = run([ffmpeg, '-v', 'error', '-i', path, '-an', '-vf', 'scale=320:180',
                  '-fps_mode', 'passthrough', '-f', 'rawvideo', '-pix_fmt', 'rgb24', 'pipe:1'], timeout=30)
    assert not frames.returncode and not frames.stderr, frames.stderr
    video = np.frombuffer(frames.stdout, dtype=np.uint8).reshape(-1, 180, 320, 3)
    assert len(video) >= 280, len(video)
    # The right end of the bar covers bright color bars until Hide.
    brightness = video[:, 146:165, 182:282].mean(axis=(1, 2, 3))
    assert brightness[:180].max() < 55 and brightness[-40:].min() > 75
    # Inspect the moving chart outside the card. Timestamps alone can look
    # correct while the recorder holds the same picture over multiple slots.
    top = video[:, :130].astype(np.int16)
    motion = np.abs(np.diff(top, axis=0)).mean(axis=(1, 2, 3))
    repeats = int((motion < .05).sum())
    status = command('status')
    recording = status['recording']
    startup = recording['startup_replaced_frames']
    result.update(renderer=status['canvas']['active_renderer'], frames=len(video), repeats=repeats,
                  encoder=recording['encoder'], startupReplaced=startup,
                  recorderRepeats=recording['repeated_frames'], recorderDrops=recording['dropped_frames'] - startup)
    print(result, flush=True)
    assert result['renderer'] == backend, result
    assert repeats < len(video) * .05, result
    return result


parser = argparse.ArgumentParser()
parser.add_argument('--report', type=Path, required=True)
parser.add_argument('--package', type=Path, default=Path('dist/desktop-studio-portable'))
parser.add_argument('--window-state', choices=('headless', 'minimized', 'tray', 'background'), default='headless')
args = parser.parse_args()
ffmpeg = args.package.resolve() / 'ffmpeg/bin/ffmpeg.exe'
with ForegroundWatch() as focus, Studio(args.package, args.report) as studio:
    report = studio.report
    fixture = report / 'chart.mp4'
    made = run([ffmpeg, '-v', 'error', '-f', 'lavfi', '-i', 'testsrc2=s=1280x720:r=60',
                '-f', 'lavfi', '-i', 'sine=frequency=731:sample_rate=48000', '-t', '8',
                '-c:v', 'libopenh264', '-b:v', '8000k', '-pix_fmt', 'yuv420p', '-c:a', 'aac', fixture],
               timeout=50)
    assert not made.returncode, made.stderr
    session = studio.launch(args.window_state)
    pids = {studio.server.pid, session['pid']}
    check_window(studio, args.window_state)
    command = studio.call
    command('workspace.set', mode='studio')
    command('chat.practice.set', enabled=True)
    command('wait_for', condition='chat.ready', timeoutMs=25000)
    command('chat.inject', message={'chatname': 'Jules', 'chatmessage': 'Show that layout again?'})
    comment = until(lambda: next((m['id'] for m in command('chat.messages')['messages']
                                  if m['chatname'] == 'Jules'), None), 'Practice comment')
    source = command('source.add', kind='media', name='Motion', locator=str(fixture))['id']
    until(lambda: any(s['id'] == source and s['frames'] > 20 for s in command('status')['sources']),
          'Moving picture')
    command('scene.take')
    results = [record_card(renderer) for renderer in ('gpu', 'cpu')]
    (report / 'recordings.json').write_text(json.dumps(results, indent=2))
assert not pids.intersection(focus.pids), 'Studio took focus'
print('PASS MCP screenshots, featured comment, moving video, Hide, continuous audio and zero foreground events')
