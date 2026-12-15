"""Rehearse a private show through the packaged MCP server, including actual media output."""
import argparse
import json
from pathlib import Path
import subprocess
import time

import numpy as np

from studio_mcp import Studio
from studio_windows import ForegroundWatch, check_window


def reject(name, **fields):
    assert studio.tool(name, **fields).get('isError'), f'Unexpected success for {name}'


def wait(condition, **fields):
    return call('wait_for', condition=condition, timeoutMs=20000, **fields)


def frame(source):
    state = wait('source.frame', source=source)
    assert next(s for s in state['sources'] if s['id'] == source)['has_frame']


def picture(target='program'):
    return studio.screenshot(target, 640)


def scenes():
    # Delete a row before the current one in single mode. Even a brief
    # selection change here can send the wrong scene to a live output.
    ids = [row['id'] for row in call('status')['scenes']]
    call('workspace.set', mode='single')
    call('scene.select', id=ids[1])
    before = picture()
    call('scene.remove', id=ids[0])
    state = call('status')
    assert state['program'] == state['preview'] == ids[1]
    assert before.tobytes() == picture().tobytes()

    call('workspace.set', mode='studio', layout='production')
    original = call('scene.add', name='Studio', background='#152333')['id']
    left = call('source.add', kind='color', name='Left', locator='#cc1010')['id']
    right = call('source.add', kind='color', name='Right', locator='#1122dd')['id']
    call('layer.set', source=left, w=.5, fit='stretch')
    call('layer.set', source=right, x=.5, w=.5, fit='stretch')
    call('layer.order', source=right, index=0)
    call('scene.take', transition='fade')
    wait('transition.idle')
    split = picture()
    assert split.getpixel((100, 130)) == (204, 16, 16) and split.getpixel((500, 130)) == (17, 34, 221)
    copy = call('scene.duplicate', id=original)['id']
    state = call('status')
    assert state['program'] == original and state['preview'] == copy != original
    assert state['scenes'][-1]['layers'] == state['program_layers']
    assert state['program_layers'][0]['source'] == right
    call('scene.rename', id=copy, name='Rehearsal')
    call('scene.background', id=copy, color='#406020')
    call('layer.set', source=left, locked=True)
    reject('layer.remove', source=left)
    reject('layer.order', source=left, index=0)
    reject('layer.set', source=left, opacity=.2)
    call('layer.set', source=left, locked=False)
    reject('layer.set', source=left, cropX=.8, cropW=.3)
    call('layer.remove', source=left)
    reject('layer.remove', source=left)
    assert call('status')['selected_source'] == right
    reject('source.remove', id=left)
    assert call('status')['selected_source'] == right
    assert picture('preview').getpixel((100, 130)) == (64, 96, 32)
    assert picture().tobytes() == split.tobytes()
    # Program is a snapshot, even if its original scene is removed.
    call('scene.remove', id=original)
    resource = studio.rpc('resources/read', uri='studio://scenes')
    live = json.loads(resource['contents'][0]['text'])
    assert live['program_name'] == 'Studio' and live['program_background'] == '#ff152333'
    assert live['preview'] == copy and live['program_layers'] == state['program_layers']
    assert picture().tobytes() == split.tobytes()
    studio.screenshot('window', 1280).save(report / 'staged.png')
    call('scene.take')
    call('source.remove', id=left)
    assert call('status')['selected_source'] == right
    call('source.update', id=right, name='Coral', locator='#ff6543')
    assert picture().getpixel((500, 130)) == (255, 101, 67)
    reject('wait_for', condition='source.frame', timeoutMs=100)
    reject('wait_for', condition='source.frame', source=left)
    reject('wait_for', condition='transition.idle', source=right)
    reject('wait_for', condition='chat.ready', seconds=1)
    frame(right)
    print('PASS scene selection, fade, duplication, layer isolation, locks and Program resource', flush=True)


def portability():
    # Use an MCP-rendered image to exercise the actual image worker, without
    # relying on the user's media folders or on an already mounted asset.
    asset = report / 'Studio art – 画像.png'
    original = picture()
    original.save(asset)
    scene = call('scene.add', name='Artwork')['id']
    art = call('source.add', kind='image', name='Studio art', locator=str(asset))['id']
    frame(art)
    call('source.reconnect', id=art)
    frame(art)
    assert picture('preview').getpixel((500, 130)) == (255, 101, 67)
    archive = report / 'Rehearsal.mixer.json'
    call('show.saveAs', path=str(archive))
    assert Path(call('status')['project_path']) == archive
    collected = report / 'Travel'
    call('show.collect', path=str(collected))
    wait('collection.idle')
    show = collected / 'show.mixer.json'
    document = json.loads(show.read_text(encoding='utf-8'))
    item = next(s for s in document['sources'] if s['id'] == art)
    assert not Path(item['locator']).is_absolute()
    assert (collected / item['locator']).read_bytes() == asset.read_bytes()
    reject('show.collect', path=str(collected))
    call('show.open', path=str(show), activate=True)
    call('scene.select', id=scene)
    frame(art)
    assert picture('preview').getpixel((100, 130)) == (64, 96, 32)

    # Create a second show with one offline file. Do not move the original.
    broken = report / 'Offline.mixer.json'
    item['locator'] = str(report / 'missing' / asset.name)
    broken.write_text(json.dumps(document), encoding='utf-8')
    call('show.open', path=str(broken), activate=True)
    call('scene.select', id=scene)
    assert call('show.relink', path=str(report))['relinked'] == 1
    assert call('show.relink', path=str(report))['relinked'] == 0
    frame(art)
    call('scene.take')
    assert picture().getpixel((500, 130)) == (255, 101, 67)
    print('PASS image reconnect, Save As, portable assets, Open and Relink', flush=True)


def comments():
    call('scene.add', name='Bright slate', background='#eeeeee')
    call('scene.take')
    baseline = np.asarray(picture())
    call('chat.practice.set', enabled=True)
    wait('chat.ready')
    call('chat.inject', message={'chatname': 'Presenter', 'chatmessage': 'Check the picture'})
    end = time.monotonic() + 12
    while time.monotonic() < end:
        message = next((m for m in call('chat.messages')['messages'] if m['chatname'] == 'Presenter'), None)
        if message:
            break
        time.sleep(.1)
    assert message
    mid = message['id']
    call('chat.select')
    layer = call('chat.status')['layer']
    reject('chat.show', style='big')
    assert call('chat.status')['layer'] == layer
    reject('chat.layer.set')
    reject('chat.layer.set', x=.2, w=.9, enabled=False)
    assert call('chat.status')['layer'] == layer
    call('chat.layer.set', enabled=False)
    reject('chat.show', id=mid, style='big')
    chat = call('chat.status')
    assert not chat['selected'] and chat['layer']['style'] == layer['style']
    call('chat.layer.set', enabled=True, x=.5, y=.5, w=.5, h=.5)
    call('chat.select', id=mid)
    call('chat.show', style='bar')
    wait('chat.shown')
    call('chat.keep', enabled=True)
    featured = picture()
    featured.save(report / 'featured.png')
    delta = np.any(np.asarray(featured) != baseline, axis=2)
    assert delta[180:, 320:].sum() > 2000 and not delta[:179].any() and not delta[:, :319].any()
    call('production.set', privateBreak=True, microphonesMuted=True)
    status = call('status')
    assert status['private_break'] and status['microphones_muted']
    assert status['chat']['hidden_by_private_break'] and not status['chat']['on_screen']
    assert np.any(np.asarray(picture()) != baseline)
    call('production.set', privateBreak=False, microphonesMuted=False)
    wait('chat.shown')
    assert featured.tobytes() == picture().tobytes()
    call('chat.layer.set', x=0, y=0)
    shifted = np.any(np.asarray(picture()) != baseline, axis=2)
    assert shifted[:180, :320].sum() > 2000 and not shifted[181:].any()
    call('chat.hide')
    assert not wait('chat.hidden')['chat']['kept']
    assert np.array_equal(np.asarray(picture()), baseline)
    call('chat.practice.set', enabled=False)
    settings = report / 'Positioned.mixer.json'
    call('show.save', path=str(settings))
    call('chat.layer.set', enabled=False, w=1, h=1)
    call('show.open', path=str(settings), activate=True)
    assert call('chat.status')['layer'] == dict(enabled=True, style='bar', x=0, y=0, w=.5, h=.5)
    print('PASS practice comment placement, rejected commands, private break, Hide and show reload', flush=True)


def ffmpeg(*args):
    result = subprocess.run([package / 'ffmpeg/bin/ffmpeg.exe', '-nostdin', '-v', 'error', *args],
                            capture_output=True, timeout=45, creationflags=subprocess.CREATE_NO_WINDOW)
    assert not result.returncode and not result.stderr, result.stderr
    return result.stdout


def audio(path, index):
    raw = ffmpeg('-i', path, '-map', f'0:a:{index}', '-ac', '1', '-ar', '48000', '-f', 'f32le', '-')
    samples = np.frombuffer(raw, dtype=np.float32)
    # Compare the middle of the break with one second of regular output.
    one = samples[24000:72000]
    assert len(one) == 48000
    assert np.argmax(abs(np.fft.rfft(one))) == 731 and np.std(one) > .02
    assert np.max(abs(samples[3*48000:4*48000])) < .001, f'Audio leaked into private break on track {index}'
    assert np.std(samples[-48000:-12000]) > .02


def video(path):
    raw = ffmpeg('-i', path, '-an', '-vf', 'scale=96:54', '-fps_mode', 'passthrough',
                 '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-')
    return np.frombuffer(raw, dtype=np.uint8).reshape(-1, 54, 96, 3)


def record():
    clip = report / 'motion.mp4'
    ffmpeg('-f', 'lavfi', '-i', 'testsrc2=s=640x360:r=60',
           '-f', 'lavfi', '-i', 'sine=frequency=731:sample_rate=48000', '-t', '16',
           '-c:v', 'libopenh264', '-pix_fmt', 'yuv420p', '-c:a', 'aac', clip)
    call('workspace.set', mode='studio')
    call('canvas.set', format=3, renderer='cpu')
    call('scene.add', name='Rolling')
    media = call('source.add', kind='media', name='Chart', locator=str(clip))['id']
    frame(media)
    call('audio.set', source=media, gain=.9, monitored=False, followsScene=True)
    call('voice.set', source=media, role='background')
    call('monitor.set', enabled=False, gain=.35)
    call('media.set', id=media, restartOnTake=True, loop=True)
    call('scene.take')
    call('record.encoder', mode='auto')
    reject('wait_for', condition='replay.buffered', seconds=1)
    call('replay.set', enabled=True, seconds=15)
    reject('wait_for', condition='replay.buffered', seconds=16)
    assert wait('replay.buffered', seconds=3)['replay']['seconds'] >= 3
    replay = report / 'replay.mkv'
    call('replay.save', path=str(replay))
    wait('replay.idle')
    reject('replay.save', path=str(replay))
    call('replay.set', enabled=False)
    assert len(video(replay)) > 90

    output = report / 'program.mkv'
    call('record.start', path=str(output), audioSources=[media], isoSources=[media])
    status = wait('recording.started')['recording']
    iso, = status['separate_videos']
    assert iso['source'] == media and status['audio_sources'] == [media]
    reject('canvas.set', format=2)
    reject('record.encoder', mode='software')
    reject('chat.practice.set', enabled=True)

    def recorded(ms):
        end = time.monotonic() + 12
        while time.monotonic() < end:
            state = call('status')['recording']
            assert state['program_active'], state['status']
            if state['duration_ms'] >= ms:
                return
            time.sleep(.1)
        raise AssertionError('Recording stopped advancing')

    recorded(2000)
    call('production.set', privateBreak=True)
    recorded(5000)
    call('production.set', privateBreak=False)
    recorded(7000)
    call('record.stop')
    wait('recording.idle')
    reject('record.start', path=str(output))
    for index in (0, 1):
        audio(output, index)
    program = video(output)
    isolated = video(Path(iso['path']))
    for frames in (program, isolated):
        assert len(frames) > 350 and frames[50:80].std() > 30 and frames[-60:-20].std() > 30
        assert frames[180:240].std() < 25
    assert isolated[180:240].max() < 5, 'Separate video leaked during break'
    print('PASS replay, separate video, both audio tracks, private break and recovery', flush=True)
    rehearsal(media)


def rehearsal(media):
    # Recording choices persist with the show. Rehearsal must still require
    # explicit consent to capture sources the audience cannot currently see.
    current = call('status')['program']
    tracks = dict(audioSources=[media], isoSources=[media])
    empty = dict(audioSources=[], isoSources=[])
    call('record.tracks', **tracks)
    reject('record.tracks', audioSources=[], isoSources=['missing'])
    reject('record.tracks', audioSources=[media, media], isoSources=[])
    reject('record.tracks', audioSources=[])
    project = report / 'tracks.mixer.json'
    call('show.save', path=str(project))
    call('record.tracks', **empty)
    call('show.open', path=str(project), activate=True)
    call('workspace.set', mode='single')
    call('scene.select', id=current)
    frame(media)
    rec = call('status')['recording']
    assert rec['configured_audio_sources'] == rec['configured_iso_sources'] == [media]
    studio.screenshot('setup', 1024).save(report / 'setup-before.png')

    path = report / 'program-only.mkv'
    call('replay.set', enabled=True)
    reject('record.rehearse', path=str(path))
    call('replay.set', enabled=False)
    call('chat.practice.set', enabled=True)
    reject('record.rehearse', path=str(path))
    assert not path.exists()
    call('record.rehearse', path=str(path), acknowledgePractice=True)
    rec = wait('recording.started')['recording']
    assert rec['rehearsal'] and not rec['audio_sources'] and not rec['separate_videos']
    reject('record.tracks', **empty)
    call('record.stop')
    assert not wait('recording.idle')['recording']['program_failed']
    assert not list(report.glob('program-only-source-*.mkv'))
    call('chat.practice.set', enabled=False)

    output = report / 'rehearsal.mkv'
    call('media.set', id=media, restart=True)
    call('record.rehearse', path=str(output), includeShowTracks=True)
    started = wait('recording.started')
    assert not started['output']['active'] and started['recording']['audio_sources'] == [media]
    reject('record.rehearse', path=str(report / 'duplicate.mkv'))
    studio.screenshot('setup', 1024).save(report / 'setup-recording.png')
    done = wait('recording.idle')
    rec = done['recording']
    assert not done['output']['active'] and not rec['program_failed'] and rec['rehearsal']
    assert 10000 <= rec['duration_ms'] < 11000 and not rec['recovery_pending'], rec
    iso, = rec['separate_videos']
    assert iso['saved'] and iso['source'] == media, iso
    studio.screenshot('setup', 1024).save(report / 'setup-saved.png')
    for file, tracks in [(output, 2), (Path(iso['path']), 1)]:
        frames = video(file)
        assert len(frames) > 500 and len(np.unique(frames[::20], axis=0)) > 20, file
        for index in range(tracks):
            raw = ffmpeg('-i', file, '-map', f'0:a:{index}', '-ac', '1', '-ar', '48000', '-f', 'f32le', '-')
            samples = np.frombuffer(raw, dtype=np.float32)
            assert len(samples) > 8*48000
            for second in (1, 7):
                part = samples[second*48000:(second+1)*48000]
                assert np.argmax(abs(np.fft.rfft(part))) == 731 and np.std(part) > .02
    print('PASS saved tracks, Program-only default, timed rehearsal and decoded extra tracks', flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--package', type=Path, required=True)
    parser.add_argument('--report', type=Path, required=True)
    parser.add_argument('--window-state', choices=('headless', 'tray', 'minimized', 'background'), default='headless')
    args = parser.parse_args()
    package = args.package.resolve()
    report = args.report.resolve()
    with ForegroundWatch() as focus, Studio(package, report) as studio:
        session = studio.launch(args.window_state)
        call = studio.call
        for workflow in (scenes, portability, comments, record):
            workflow()
            check_window(studio, args.window_state)
    assert not {session['pid'], studio.server.pid}.intersection(focus.pids)
    print('PASS native MCP rehearsal without foreground activation')
