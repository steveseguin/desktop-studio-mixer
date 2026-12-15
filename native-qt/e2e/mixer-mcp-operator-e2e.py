"""Run a private show through packaged Studio's native MCP server, without taking focus."""
import argparse
import json
from pathlib import Path
import subprocess
import time

from studio_mcp import Studio
from studio_windows import ForegroundWatch, check_window


def status():
    return call('status')


def reject(op, **args):
    assert app.tool(op, **args).get('isError'), op


def resource(name):
    entry, = app.rpc('resources/read', uri='studio://' + name)['contents']
    return json.loads(entry['text'])


def wait(check, seconds=12):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        snapshot = status()
        if check(snapshot):
            return snapshot
        time.sleep(.15)
    raise AssertionError('Studio did not reach the expected state')


def picture(kind, name):
    app.screenshot(kind, 1280).save(app.report / (name + '.png'))


def rundown():
    call('workspace.set', mode='single')
    ids = []
    for title, color in [('Opening', '#113366'), ('Interview', '#992244'), ('Questions', '#207040')]:
        ids.append(call('scene.add', name=title, background=color)['id'])
        call('source.add', kind='color', locator=color, name=title + ' background')
    cues = [dict(scene=ids[i], title=t, seconds=s) for i, t, s in
            [(0, 'Intro • 東京', 1), (1, 'Guest joins', 210), (2, 'Audience Q&A', 180), (0, 'Goodnight', 30)]]
    call('rundown.set', items=cues)
    for bad in [dict(scene='missing'), dict(title=' '), dict(seconds=0), dict(seconds=1.5), dict(extra=0)]:
        reject('rundown.set', items=[*cues, {**cues[0], **bad}])
    assert resource('rundown')['items'] == cues
    reject('rundown.stage', index=0)
    call('workspace.set', mode='studio')
    reject('rundown.stage', index=len(cues))
    before = app.screenshot('program', 640).tobytes()
    call('rundown.stage', index=0)
    assert app.screenshot('program', 640).tobytes() == before
    opening = app.screenshot('preview', 640).tobytes()
    assert opening != before
    call('scene.take', transition='cut')
    call('rundown.stage', index=1)
    over = wait(lambda s: s['rundown']['remaining_seconds'] < 0)
    assert over['program'] == ids[0] and over['preview'] == ids[1]
    assert over['rundown']['current'] == 0 and over['rundown']['staged'] == 1
    assert app.screenshot('program', 640).tobytes() == opening
    picture('rundown', 'planned')
    picture('window', 'overrun')
    call('scene.take', transition='fade')
    call('wait_for', condition='transition.idle')
    assert resource('rundown')['current'] == 1
    call('rundown.stage', index=2)
    call('scene.select', id=ids[0])
    assert resource('rundown')['staged'] == -1
    path = app.report / 'plan.mixer.json'
    call('show.save', path=str(path))
    call('scene.remove', id=ids[0])
    assert resource('rundown')['items'] == cues[1:3]
    call('show.open', path=str(path), activate=True)
    plan = resource('rundown')
    assert plan['items'] == cues and plan['current'] == plan['staged'] == -1
    broken = app.report / 'invalid.mixer.json'
    data = json.loads(path.read_bytes())
    data['rundown'][1]['scene'] = 'missing'
    broken.write_text(json.dumps(data), encoding='utf-8')
    reject('show.open', path=str(broken), activate=True)
    assert resource('rundown') == plan and Path(status()['project_path']) == path
    call('rundown.set', items=[])
    print('PASS stage, Take, overrun, repeat scene, removal, malformed input and persistence', flush=True)


def warnings():
    def codes(s):
        return {issue['code'] for issue in s['preflight']['issues']}

    call('workspace.set', mode='single')
    call('scene.add', name='Monitor')
    assert 'no_video' in codes(status())
    clip = app.report / 'chart.mp4'
    result = subprocess.run([app.exe.parent / 'ffmpeg/bin/ffmpeg.exe', '-nostdin', '-v', 'error',
                             '-f', 'lavfi', '-i', 'testsrc2=s=640x360:r=30:d=12', '-c:v', 'libopenh264',
                             '-g', '30', '-pix_fmt', 'yuv420p', clip], creationflags=subprocess.CREATE_NO_WINDOW,
                            timeout=35, capture_output=True)
    assert result.returncode == 0, result.stderr
    sid = call('source.add', kind='media', name='Guest reel', locator=str(clip))['id']
    call('wait_for', condition='source.frame', source=sid)
    call('media.set', id=sid, paused=True, loop=False)
    time.sleep(3.5)
    assert not {'no_video', 'no_picture', 'stalled'}.intersection(codes(status()))
    call('media.set', id=sid, restart=True)
    wait(lambda s: any(row['id'] == sid and row['positionMs'] > 250 for row in s['sources']))
    # Suspend only the owned media worker to distinguish a frozen feed from a deliberate pause.
    workers = [p for p in app.process.children(recursive=True)
               if '--studio-worker' in p.cmdline() and 'media' in p.cmdline()]
    worker, = workers
    assert Path(worker.exe()).samefile(app.exe)
    worker.suspend()
    try:
        wait(lambda s: 'stalled' in codes(s), 6)
        assert any(i.get('source') == sid and i['code'] == 'stalled' for i in resource('preflight')['issues'])
        picture('setup', 'stall')
    finally:
        if worker.is_running():
            worker.resume()
    wait(lambda s: 'stalled' not in codes(s))
    call('media.set', id=sid, seekMs=11600)
    wait(lambda s: 'ended' in codes(s))
    call('production.set', privateBreak=True)
    call('chat.practice.set', enabled=True)
    assert {'private_break', 'practice', 'ended'} <= codes(status())
    picture('setup', 'warnings')
    picture('health', 'health')
    call('production.set', privateBreak=False)
    call('chat.practice.set', enabled=False)
    call('media.set', id=sid, restart=True)
    wait(lambda s: not {'private_break', 'practice', 'ended', 'stalled'}.intersection(codes(s)))
    print('PASS intentional pause, stalled worker, recovery, EOF, break and practice warnings', flush=True)


def compare():
    call('canvas.set', format=2, renderer='gpu')
    prior = status()['recording']['mode']
    call('encoder.compare')
    reject('encoder.compare')
    wait(lambda s: not s['encoders']['busy'], 180)
    report = resource('encoders')
    (app.report / 'encoders.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
    picture('encoders', 'encoders')
    assert report['state'] == 'complete' and report['current'] and len(report['results']) == 5
    verified = {r['mode'] for r in report['results'] if r['passed'] and r['passes'] == 2 and min(r['startup_ms']) >= 0}
    assert report['recommended'] in verified
    if 'pair' in report:
        pair = report['pair']
        assert pair['stream'] != pair['recording'] and {pair['stream'], pair['recording']} <= verified
        assert any(r['passed'] and r['overlap_ms'] >= 2000 and r['stream'] == pair['stream'] and
                   r['recording'] == pair['recording'] for r in report['pairs'])
    assert not status()['output']['active'] and status()['recording']['mode'] == prior
    call('canvas.set', format=0)
    stale = resource('encoders')
    assert not stale['current'] and not {'recommended', 'pair'}.intersection(stale)
    call('encoder.compare')
    time.sleep(.3)
    call('encoder.cancel')
    wait(lambda s: s['encoders']['state'] == 'cancelled')
    print('PASS two trials per encoder, recommendations, stale results and cancellation', flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--package', type=Path, required=True)
    parser.add_argument('--report', type=Path, required=True)
    parser.add_argument('--encoders', action='store_true')
    parser.add_argument('--window-state', default='tray', choices=['tray', 'minimized', 'headless'])
    args = parser.parse_args()
    with ForegroundWatch() as focus, Studio(args.package, args.report) as app:
        pid = app.launch(args.window_state)['pid']
        call = app.call
        rundown()
        warnings()
        if args.encoders:
            compare()
        check_window(app, args.window_state)
    assert not {pid, app.server.pid}.intersection(focus.pids)
    print('PASS private operator workflows with zero foreground events')
