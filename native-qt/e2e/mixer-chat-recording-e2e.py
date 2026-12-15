"""Record a moving private show with a featured practice comment at 1080p60."""
import base64
import io
from pathlib import Path

exec(Path(__file__).with_name('mixer-import-layouts-e2e.py').read_text(encoding='utf-8').split('\ntry:\n    start()')[0])


def capture_during_recording():
    # Exercise the same PNG endpoint used by the CLI and MCP. Program carries
    # the pinned card while Preview still shows the underlying moving chart.
    started = time.monotonic()
    previous = None
    for target, width in [('program', 1920), ('preview', 1280), ('program', 640)] * 4:
        time.sleep(.24)
        reply = api('/studio/screenshot', {'target': target, 'max_width': width})
        assert reply['target'] == target and reply['mime_type'] == 'image/png'
        with Image.open(io.BytesIO(base64.b64decode(reply['data']))) as picture:
            assert picture.format == 'PNG'
            assert picture.size == (reply['width'], reply['height']) == (width, width * 9 // 16)
            sample = np.asarray(picture.convert('RGB').resize((320, 180)), dtype=np.int16)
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
    until(lambda: command('chat.status')['on_screen'], 'Featured comment')
    command('chat.keep', enabled=True)
    time.sleep(.6)
    path = report / (backend + '.mkv')
    command('record.start', path=str(path), acknowledgePractice=True)
    until(lambda: state()['recording']['status'].startswith('Recording:'), 'Recording')
    capture_during_recording()
    command('chat.hide')
    time.sleep(1.2)
    command('record.stop')
    until(lambda: not state()['recording']['busy'], 'Recording finalized')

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
    result.update(renderer=state()['canvas']['active_renderer'], frames=len(video), repeats=repeats)
    print(result, flush=True)
    assert repeats < len(video) * .05, result
    return result


try:
    fixture = report / 'chart.mp4'
    made = run([ffmpeg, '-v', 'error', '-f', 'lavfi', '-i', 'testsrc2=s=1280x720:r=60',
                '-f', 'lavfi', '-i', 'sine=frequency=731:sample_rate=48000', '-t', '8',
                '-c:v', 'libopenh264', '-b:v', '8000k', '-pix_fmt', 'yuv420p', '-c:a', 'aac', fixture],
               timeout=50)
    assert not made.returncode, made.stderr
    start()
    window.maximize()
    command('workspace.set', mode='studio')
    command('chat.practice.set', enabled=True)
    until(lambda: command('chat.status')['ready'], 'Practice chat')
    command('chat.inject', message={'chatname': 'Jules', 'chatmessage': 'Show that layout again?'})
    comment = until(lambda: next((m['id'] for m in command('chat.messages')['messages']
                                  if m['chatname'] == 'Jules'), None), 'Practice comment')
    source = command('source.add', kind='media', name='Motion', locator=str(fixture))['id']
    until(lambda: state()['sources'][0]['frames'] > 20, 'Moving picture')
    command('scene.take')
    results = [record_card(renderer) for renderer in ('gpu', 'cpu')]
    (report / 'recordings.json').write_text(json.dumps(results, indent=2))
    print('PASS live screenshots, featured comment, moving video, Hide and continuous audio')

finally:
    if target:stop()
    winreg.CloseKey(settings)
    assert (hashlib.sha256(user_show.read_bytes()).hexdigest() if user_show.exists() else None)==original_hash
