"""Read individual native MCP resources in a large show and during a real recording."""
import argparse
import json
from pathlib import Path
import subprocess
import time

import numpy as np
import psutil

from studio_mcp import Studio
from studio_windows import ForegroundWatch, check_window


def resource(name):
    entry, = studio.rpc('resources/read', uri='studio://' + name)['contents']
    return json.loads(entry['text'])


def comparable(health):
    # These two requests can straddle the one-second render-rate refresh.
    assert 'render_fps' in health and health['render_fps'] >= 0
    return {k: v for k, v in health.items() if k != 'render_fps'}


def large_show():
    call('workspace.set', mode='studio')
    wall = [dict(x=i % 6 * 16, y=i // 6 * 25, w=16, h=25) for i in range(24)]
    data = json.dumps(dict(obsScenes=['Guest wall'], layouts=[wall]))
    sid = call('layout.import', data=data)['scenes'][0]['id']
    call('scene.select', id=sid)
    call('scene.take', transition='cut')
    slots = [item['source'] for item in resource('preflight')['issues'] if item['code'] == 'placeholder']
    assert len(set(slots)) == 24
    for name in ('setup', 'health'):
        picture = studio.screenshot(name, 1280)
        picture.save(studio.report / (name + '.png'))
        expanded = studio.screenshot(name, 1280, expand_warnings=True)
        expanded.save(studio.report / (name + '-expanded.png'))
        assert expanded.tobytes() != picture.tobytes()
        # Only the snapshot's copy of the warning list is expanded.
        restored = studio.screenshot(name, 1280)
        bounds = (0, 0, 540, 218)
        assert picture.crop(bounds).tobytes() == restored.crop(bounds).tobytes()
    time.sleep(.24)
    invalid = studio.tool('screenshot', target='program', expand_warnings=True)
    assert invalid.get('isError')
    if args.cli:
        cli = [str(studio.exe.parent / 'tools/mcp/studio-cli.mjs'), '--discovery', studio.session['discovery']]

        def invoke(*args):
            return subprocess.run(['node', *cli, *args], capture_output=True, timeout=20,
                                  creationflags=subprocess.CREATE_NO_WINDOW)

        health = invoke('status', '--resource', 'health')
        assert health.returncode == 0
        result = json.loads(health.stdout)
        assert set(result) == {'health'} and comparable(result['health']) == comparable(resource('health'))
        assert invoke('status', '--resource', 'no-such-resource').returncode != 0
        path = studio.report / 'cli.png'
        result = invoke('screenshot', 'health', '--out', str(path), '--expand-warnings')
        assert result.returncode == 0 and path.read_bytes().startswith(b'\x89PNG')
    for i in range(23):
        call('scene.duplicate', id=sid, name='Act ' + str(i))
    call('rundown.set', items=[dict(scene=sid, title='Segment ' + str(i), seconds=10) for i in range(128)])
    time.sleep(.6)
    state = resource('state')
    groups = dict(sources={'sources', 'selected_source'},
                  scenes={'scenes', 'preview', 'program', 'program_name', 'program_background',
                          'program_layers', 'transitioning'})
    assert len(state['scenes']) >= 24 and len(state['rundown']['items']) == 128
    for key in resources:
        part = resource(key)
        expected = {k: state[k] for k in groups[key]} if key in groups else state[key]
        if key == 'health':
            part, expected = comparable(part), comparable(expected)
        assert part == expected, key
    print('PASS large layout, 128 segments and resource parity with full status', flush=True)


def benchmark():
    # Record measurements for comparisons, with no machine-specific speed threshold.
    adapter = psutil.Process(studio.server.pid)

    def cpu_seconds():
        return sum(sum(p.cpu_times()[:2]) for p in (adapter, studio.process))

    metrics = {}
    for label, keys, count in [('mixed', resources[:-1], 270), ('health', ['health'], 100),
                               ('state', ['state'], 20)]:
        costs = []
        initial = cpu_seconds()
        for n in range(count):
            start = time.perf_counter()
            resource(keys[n % len(keys)])
            costs.append((time.perf_counter() - start) * 1000)
        metrics[label] = dict(reads=count, cpu_seconds=round(cpu_seconds() - initial, 3),
                              median_ms=round(float(np.median(costs)), 2),
                              p95_ms=round(float(np.percentile(costs, 95)), 2))
        print(label, metrics[label], flush=True)
    (studio.report / 'metrics.json').write_text(json.dumps(metrics, indent=2), encoding='utf-8')


def ffmpeg(*args):
    return subprocess.run([studio.exe.parent / 'ffmpeg/bin/ffmpeg.exe', '-nostdin', '-v', 'error', *args],
                          check=True, capture_output=True, timeout=40,
                          creationflags=subprocess.CREATE_NO_WINDOW).stdout


def record():
    movie = studio.report / 'motion.mp4'
    output = studio.report / 'live.mkv'
    ffmpeg('-f', 'lavfi', '-i', 'testsrc2=s=1280x720:r=30', '-f', 'lavfi', '-i',
           'sine=frequency=731:sample_rate=48000', '-t', '12', '-c:v', 'libopenh264',
           '-b:v', '4000k', '-pix_fmt', 'yuv420p', '-c:a', 'aac', movie)
    sid = call('scene.add', name='Movie')['id']
    media = call('source.add', kind='media', name='Interview', locator=str(movie))['id']
    call('wait_for', condition='source.frame', source=media)
    call('rundown.set', items=[dict(scene=sid, title='Interview', seconds=3)])
    call('rundown.stage', index=0)
    assert resource('scenes')['program'] != sid
    call('scene.take', transition='cut')
    assert resource('scenes')['program'] == sid
    assert not any(row['code'] == 'placeholder' for row in resource('preflight')['issues'])
    call('record.start', path=str(output))
    call('wait_for', condition='recording.started', timeoutMs=20000)
    start = time.monotonic()
    durations, frames, seconds = [], [], []
    while time.monotonic() - start < 6:
        rec = resource('recording')
        assert rec['program_active'] and not rec['program_failed']
        durations.append(rec['duration_ms'])
        frames.append(next(s['frames'] for s in resource('sources')['sources'] if s['id'] == media))
        seconds.append(resource('rundown')['remaining_seconds'])
        assert not resource('output')['active']
        assert not resource('health')['live_destinations']
    call('record.stop')
    call('wait_for', condition='recording.idle', timeoutMs=20000)
    assert not resource('recording')['busy']
    assert durations[-1] - durations[0] > 4000 and frames[-1] - frames[0] > 100
    assert seconds[-1] < 0 and seconds[0] > seconds[-1]
    video = ffmpeg('-xerror', '-i', output, '-an', '-vf', 'scale=96:54', '-fps_mode', 'passthrough',
                   '-pix_fmt', 'gray', '-f', 'rawvideo', '-')
    pixels = np.frombuffer(video, dtype=np.uint8).reshape(-1, 54, 96)
    assert len(pixels) >= 150
    changes = np.abs(np.diff(pixels.astype(np.int16), axis=0)).mean(axis=(1, 2))
    assert (changes > .25).sum() > 110
    audio = ffmpeg('-xerror', '-i', output, '-vn', '-ac', '1', '-ar', '8000', '-f', 'f32le', '-')
    tone = np.frombuffer(audio, dtype='<f4')
    assert len(tone) > 40000
    for n in range(1, 5):
        part = tone[n * 8000:(n + 1) * 8000]
        assert np.std(part) > .02 and np.argmax(abs(np.fft.rfft(part))) == 731
    print('PASS', len(frames) * 5, 'live reads, changing counters, overtime, motion and audio', flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--package', type=Path, required=True)
    parser.add_argument('--report', type=Path, required=True)
    parser.add_argument('--window-state', choices=['minimized', 'tray', 'headless'], default='tray')
    parser.add_argument('--benchmark', action='store_true')
    parser.add_argument('--cli', action='store_true', help='Also check packaged Node CLI resource and screenshot options')
    args = parser.parse_args()
    resources = ['health', 'preflight', 'rundown', 'replay', 'recording', 'output', 'sources',
                 'encoders', 'chat', 'scenes']
    with ForegroundWatch() as focus, Studio(args.package, args.report) as studio:
        pid = studio.launch(args.window_state)['pid']
        call = studio.call
        large_show()
        if args.benchmark:
            benchmark()
        record()
        check_window(studio, args.window_state)
    assert not {pid, studio.server.pid}.intersection(focus.pids)
    print('PASS background MCP resources with zero foreground events')
