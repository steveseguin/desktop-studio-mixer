"""Private packaged Studio. Verify pacing, disk budgeting and two crash windows."""
import argparse
from pathlib import Path
import subprocess
import time

import psutil

from studio_mcp import Studio
from studio_windows import ForegroundWatch, check_window


def restart_after_crash():
    # Only interrupt the disposable Studio child started by this client.
    assert studio.process.pid in owned and Path(studio.process.exe()).samefile(studio.exe)
    studio.process.kill()
    studio.process.wait(15)
    studio.session = None
    deadline = time.monotonic() + 12
    while True:
        children = [p.pid for p in psutil.process_iter(['ppid', 'name'])
                    if p.info['ppid'] in owned and p.info['name'] == 'desktop-studio.exe']
        if not children:
            break
        assert time.monotonic() < deadline, ('Orphan worker after crash', children)
        time.sleep(.2)
    owned.add(studio.launch('tray')['pid'])
    return call('status')['recording']


def pacing():
    call('workspace.set', mode='studio', monitorRate='auto')
    assert studio.tool('window.set', state='tray', width=820)['isError']
    call('window.set', state='background', width=860, height=638)
    time.sleep(.8)
    assert not call('status')['health']['monitors_reduced']
    for _ in range(13):
        studio.process.suspend()
        try:
            time.sleep(.19)
        finally:
            studio.process.resume()
        time.sleep(.16)
    assert call('status')['health']['monitors_reduced']
    studio.screenshot('health', 980).save(studio.report / 'limited.png')
    end = time.monotonic() + 16
    while call('status')['health']['monitors_reduced']:
        assert time.monotonic() < end
        time.sleep(.4)
    call('workspace.set', monitorRate='full')
    assert not call('status')['health']['monitors_reduced']
    call('window.set', state='tray', width=810, height=545)
    for w, h in [(810, 545), (1024, 650), (1250, 790)]:
        result = call('window.set', state='tray', width=w, height=h)
        assert result['window']['width'] == w and result['window']['height'] == h
        studio.screenshot('window', 1400).save(studio.report / f'window-{w}.png')
    print('PASS pressure response, restoration and compact sizing', flush=True)


def recording():
    def ffmpeg(*options):
        return subprocess.run([studio.exe.parent / 'ffmpeg/bin/ffmpeg.exe', '-nostdin', '-v', 'error',
                               *options], timeout=45, check=True, capture_output=True,
                              creationflags=subprocess.CREATE_NO_WINDOW).stdout

    path = studio.report
    motion = path / 'pattern.mp4'
    ffmpeg('-f', 'lavfi', '-i', 'testsrc2=s=640x360:r=30', '-f', 'lavfi', '-i',
           'sine=frequency=731:sample_rate=48000', '-t', '10', '-c:v', 'libopenh264', '-c:a', 'aac', motion)
    call('workspace.set', mode='single', monitorRate='reduced')
    call('canvas.set', format=2)
    media = call('source.add', kind='media', name='Chart', locator=str(motion))['id']
    call('wait_for', condition='source.frame', source=media)
    good = path / 'good.mkv'
    call('record.start', path=str(good), audioSources=[media], isoSources=[media])
    call('wait_for', condition='recording.started', timeoutMs=25000)
    time.sleep(3)
    status = call('status')
    rec = status['recording']
    assert status['health']['monitor_fps_limit'] == 15 and status['canvas']['fps'] == 60
    budget = 24000 + 12000 + 3 * 192
    assert rec['available_bytes'] > 0 and rec['estimated_kbps'] == budget, rec
    assert rec['remaining_seconds_estimate'] == (rec['available_bytes'] - 128 * 1024**2) // (budget * 125)
    call('record.stop')
    done = call('wait_for', condition='recording.idle', timeoutMs=25000)['recording']
    assert done['separate_videos'][0]['saved'] and not done['recovery_pending']
    for file in [good, done['separate_videos'][0]['path']]:
        raw = ffmpeg('-xerror', '-i', file, '-map', '0:v:0', '-fps_mode', 'passthrough',
                     '-vf', 'scale=64:36', '-f', 'framemd5', '-')
        assert sum(line.startswith(b'0,') for line in raw.splitlines()) > 140
    print('PASS 1080p60 Program, separate camera, 3 audio streams and disk estimate', flush=True)
    call('record.encoder', mode='qsv')
    empty = path / 'no-first-frame.mkv'
    call('record.start', path=str(empty))
    restored = restart_after_crash()
    assert not empty.exists() or empty.stat().st_size == 0, 'Writer started before interruption'
    assert Path(restored['last_path']) == good and not restored['recovery_pending']
    print('PASS previous recording restored after interrupted startup', flush=True)
    call('wait_for', condition='source.frame', source=media)
    broken = path / 'interrupted.mkv'
    call('record.start', path=str(broken))
    call('wait_for', condition='recording.started', timeoutMs=25000)
    time.sleep(6)
    restored = restart_after_crash()
    assert [Path(p) for p in restored['recovery_pending']] == [broken]
    saved = broken.read_bytes()
    recovered = path / 'copy.mp4'
    call('record.export', input=str(broken), path=str(recovered))
    done = call('wait_for', condition='export.idle', timeoutMs=25000)['recording']
    assert done['export_state'] == 'succeeded' and not done['recovery_pending'], done
    assert broken.read_bytes() == saved
    ffmpeg('-xerror', '-i', recovered, '-map', '0', '-f', 'null', '-')
    print('PASS interrupted MKV recovery, decoded MP4 and unchanged original', flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--package', type=Path, required=True)
    parser.add_argument('--report', type=Path, required=True)
    parser.add_argument('--pacing-only', action='store_true')
    args = parser.parse_args()
    with ForegroundWatch() as focus, Studio(args.package, args.report) as studio:
        owned = {studio.launch('tray')['pid']}
        call = studio.call
        pacing()
        if not args.pacing_only:
            recording()
        check_window(studio, 'tray')
    assert not (owned | {studio.server.pid}).intersection(focus.pids)
    print('PASS zero foreground events')
