"""Record a late scene cut and verify the last picture, sound and media clock.

STUDIO_STOP_FORMAT selects the canvas (0 = 720p30, 2 = 1080p60).
Set STUDIO_STOP_MODES to a comma-separated list of available encoders.
"""
from pathlib import Path
import runpy

exec(Path(__file__).with_name('mixer-automation-e2e.py').read_text(encoding='utf-8').split('\ntry:\n    target=')[0])
inspect = runpy.run_path(str(Path(__file__).with_name('mixer-verify-timeline.py')))['inspect']
os.environ['VIDEO_MIXER_DATA_DIR'] = str(report / 'profile')
canvas = int(os.environ.get('STUDIO_STOP_FORMAT', '0'))
modes = os.environ.get('STUDIO_STOP_MODES', 'qsv,nvenc,amf,auto,software').split(',')
assert all(mode in ('qsv', 'nvenc', 'amf', 'auto', 'software') for mode in modes)
fps = 60 if canvas in (2, 3, 6, 7) else 30


def check_cut(mode):
    command('scene.select', id=red)
    command('record.encoder', mode=mode)
    path = report / (mode + '.mkv')
    command('record.start', path=str(path))
    until(lambda: state()['recording']['status'].startswith('Recording:'), 'Opening encoder')
    time.sleep(3)
    # A file can decode cleanly even if the entire last scene was lost.
    command('scene.select', id=green)
    time.sleep(.105)
    now = time.monotonic()
    command('record.stop')
    until(lambda: not state()['recording']['busy'], 'Recording finalized')
    delay = time.monotonic() - now
    recording = state()['recording']
    stats = inspect(ffmpeg, path)
    # The file's timestamp span excludes the display time of its last picture.
    expected_ms = 1000 * (stats['videoSeconds'] + 1 / fps)
    rgb = run([ffmpeg, '-v', 'error', '-i', path, '-an', '-vf', 'scale=16:9',
               '-fps_mode', 'passthrough', '-pix_fmt', 'rgb24', '-f', 'rawvideo', '-'], timeout=30)
    assert not rgb.returncode and not rgb.stderr, rgb.stderr
    pixels = np.frombuffer(rgb.stdout, dtype=np.uint8).reshape((-1, 9, 16, 3))
    mask = np.all((pixels[..., 1] > 130) & (pixels[..., 0] < 70) & (pixels[..., 2] < 85), axis=(1, 2))
    result = {
        **decode(path), 'mode': mode, 'encoder': recording['encoder'], 'stopMs': round(delay * 1000),
        'durationMs': recording['duration_ms'], 'fileDurationMs': round(expected_ms),
        'startupReplaced': recording['startup_replaced_frames'], 'dropped': recording['dropped_frames'],
        'greenPictures': int(mask.sum()), 'lastGreen': bool(mask[-1]), 'lastVideoMinusAudioMs': stats['lastVideoMinusAudioMs'],
    }
    print(json.dumps(result), flush=True)
    result['passed'] = (
        recording['mode'] == mode and bool(recording['encoder'])
        and 0 <= result['startupReplaced'] <= result['dropped']
        and abs(result['durationMs'] - expected_ms) <= 2
        and len(mask) == stats['frames'] and result['lastGreen'] and 1 <= result['greenPictures'] <= 12
        and abs(stats['lastVideoMinusAudioMs']) <= 95 and not stats['nonpositiveIntervals']
        and not stats['decodeErrorBytes'] and stats['maxVideoGapMs'] <= 70
    )
    return result


try:
    target = cli_call('launch', '--headless', '--show', str(show))
    root = psutil.Process(target['pid'])
    command('workspace.set', mode='single')
    command('canvas.set', format=canvas)
    media = report / 'source.mp4'
    made = run([ffmpeg, '-v', 'error', '-y', '-f', 'lavfi', '-i', 'testsrc2=s=640x360:r=30',
                '-f', 'lavfi', '-i', 'sine=frequency=731:sample_rate=48000', '-t', '8',
                '-c:v', 'libopenh264', '-pix_fmt', 'yuv420p', '-c:a', 'aac', media], timeout=40)
    assert not made.returncode, made.stderr
    command('source.add', kind='media', name='Motion and tone', locator=str(media))
    until(lambda: state()['sources'][0]['frames'] > 25, 'Media')
    cases = [check_cut(mode) for mode in modes]
    (report / 'record-stop.json').write_text(json.dumps(cases, indent=2))
    failures = [case['mode'] for case in cases if not case['passed']]
    assert not failures, failures
    print('PASS final cut and audio across all requested encoders')
finally:
    if target:
        cli_call('quit')
        root.wait(25)
    winreg.CloseKey(settings)
    assert (hashlib.sha256(user_show.read_bytes()).hexdigest() if user_show.exists() else None) == original_hash
