"""Interrupt a private packaged Studio recording, then recover it through native MCP."""
from pathlib import Path
from studio_mcp import Studio
from studio_windows import ForegroundWatch, check_window

# Share the automation fixture, bundled ffmpeg and audio continuity checks.
exec(Path(__file__).with_name('mixer-automation-e2e.py').read_text(encoding='utf-8').split('\ntry:\n    target=')[0])


def state():
    return studio.call('status')


def launch(project):
    studio.show = project
    pids.add(studio.launch('tray')['pid'])
    check_window(studio, 'tray')


def wait(condition):
    return studio.call('wait_for', condition=condition, timeoutMs=20000)['recording']


def playing():
    return next(s for s in state()['sources'] if s['id'] == sid)['frames'] > 20


def pending(expected):
    recording = state()['recording']
    resource = studio.rpc('resources/read', uri='studio://recording')
    for status in [recording, json.loads(resource['contents'][0]['text'])]:
        assert [Path(p) for p in status['recovery_pending']] == expected, status
    return recording


def export(source, destination, expected):
    studio.call('record.export', input=str(source), path=str(destination))
    rec = wait('export.idle')
    assert rec['export_state'] == expected and Path(rec['export_path']) == destination, rec


def alternate_case(path):
    other = path.with_name(path.name.swapcase())
    return other if other.exists() and other.samefile(path) else path


def digest(path):
    return hashlib.sha256(path.read_bytes()).digest()


results = {}
pids = set()
try:
    active = report / 'Caf\u00e9-\u732b.mixer.json'
    show.replace(active)
    clip = report / 'M\u00e9dia \u732b.mp4'
    made = run([ffmpeg, '-v', 'error', '-y', '-f', 'lavfi', '-i', 'testsrc2=s=640x360:r=30',
                '-f', 'lavfi', '-i', 'sine=frequency=731:sample_rate=48000',
                '-t', '8', '-c:v', 'libopenh264', '-c:a', 'aac', clip], timeout=30)
    assert made.returncode == 0, made.stderr
    with ForegroundWatch() as focus, Studio(package, report / 'private') as studio:
        pids.add(studio.server.pid)
        launch(active)
        command = studio.call
        sid = command('source.add', kind='media', name='Recovery motion', locator=str(clip))['id']
        command('scene.rename', id=red, name='Saved before crash \u732b')
        until(lambda: 'Saved before crash' in active.read_text(encoding='utf-8'), 'Autosave committed')
        until(playing, 'Media playback')
        interrupted = report / 'interrupted.mkv'
        command('record.start', path=str(interrupted), audioSources=[sid], isoSources=[sid])
        assert not wait('recording.started')['program_failed'] and interrupted.stat().st_size > 0
        until(lambda: state()['recording']['duration_ms'] >= 6500, 'Program and source recording')
        rec = pending([])
        iso = Path(rec['separate_videos'][0]['path'])
        assert Path(rec['last_path']) == interrupted
        for live in (interrupted, iso):
            assert live.stat().st_size > 100000
            dest = live.with_suffix('.mp4')
            rejected = studio.tool('record.export', input=str(alternate_case(live)), path=str(dest))
            assert rejected.get('isError') and not dest.exists(), live

        with Studio(package, report / 'second') as second:
            pids.update([second.server.pid, second.launch('tray')['pid']])
            check_window(second, 'tray')
            assert second.tool('show.open', path=str(active), activate=True).get('isError')
            assert second.tool('show.saveAs', path=str(active)).get('isError')
            for live in (interrupted, iso):
                dest = second.report / (live.stem + '.mp4')
                result = second.tool('record.export', input=str(live), path=str(dest))
                assert result.get('isError') and not dest.exists(), live
            assert Path(second.call('status')['project_path']) == second.show

        # Interrupt only the child we launched, while both files are still open.
        saved_show = active.read_bytes()
        root = studio.process
        assert root.pid == studio.session['pid'] and Path(root.exe()).samefile(studio.exe)
        assert Path(state()['project_path']).samefile(active)
        children = root.children(recursive=True)
        root.kill()
        root.wait(timeout=10)
        studio.session = None
        _, alive = psutil.wait_procs(children, timeout=15)
        assert not alive, 'Worker survived abrupt parent exit'
        assert active.read_bytes() == saved_show
        originals = {path: digest(path) for path in (interrupted, iso)}

        launch(active)
        assert any(s['name'] == 'Saved before crash \u732b' for s in state()['scenes'])
        until(playing, 'Reopened media')
        assert not state()['recording']['active'] and not state()['output']['active']
        assert Path(pending([interrupted, iso])['last_path']) == interrupted
        studio.screenshot('window', 1280).save(report / 'recovery.png')

        # An export worker failure must leave both originals available for retry.
        export(interrupted, report / 'missing-directory' / 'copy.mp4', 'failed')
        pending([interrupted, iso])
        evidence = []
        for original, remaining in [(interrupted, [iso]), (iso, [])]:
            exported = original.with_name(original.stem + '-recovered.mp4')
            export(alternate_case(original), exported, 'succeeded')
            pending(remaining)
            assert digest(original) == originals[original]
            evidence.append(decode(exported))
            assert studio.tool('record.export', input=str(original), path=str(exported)).get('isError')
            if original == interrupted:
                # In addition to the Program mix, the isolated audio must survive remux.
                track = run([ffmpeg, '-v', 'error', '-i', exported, '-map', '0:a:1',
                             '-f', 'f32le', '-ac', '1', '-ar', '48000', 'pipe:1'], timeout=30)
                samples = np.frombuffer(track.stdout, dtype=np.float32)[48000:96000]
                assert track.returncode == 0 and len(samples) == 48000, track.stderr
                assert abs(np.fft.rfft(samples)[731]) * 2 / len(samples) > .015

        resumed = report / 'after-relaunch.mkv'
        command('record.start', path=str(resumed), audioSources=[sid], isoSources=[sid])
        wait('recording.started')
        until(lambda: state()['recording']['duration_ms'] >= 3200, 'Record after relaunch')
        command('record.stop')
        assert not wait('recording.idle')['program_failed']
        command('show.saveAs', path=str(report / 'another.mixer.json'))
        rec = pending([])
        assert not any(rec[k] for k in ('last_path', 'status', 'encoder', 'duration_ms', 'audio_sources',
                                        'separate_videos', 'export_path', 'export_status')), rec
        assert rec['export_state'] == 'idle'
        command('show.open', path=str(active), activate=True)
        assert Path(pending([])['last_path']) == resumed
        decode(resumed)

        # Cover rejection before startup and an asynchronous Windows writer
        # error. Neither should replace the last take or offer a missing file.
        invalid = report / 'missing-directory' / 'rejected.mkv'
        assert studio.tool('record.start', path=str(invalid)).get('isError')
        assert Path(pending([])['last_path']) == resumed
        illegal = report / 'invalid?name.mkv'
        if not studio.tool('record.start', path=str(illegal)).get('isError'):
            started = studio.tool('wait_for', condition='recording.started', timeoutMs=10000)
            assert started.get('isError'), 'MCP reported success before the writer opened its file'
            stopped = wait('recording.idle')
            assert stopped['program_failed'] and stopped['status'] in started['content'][0]['text']
            until(lambda: Path(state()['recording']['last_path']) == resumed, 'Failed writer settled')
        assert not illegal.exists()
        assert Path(pending([])['last_path']) == resumed
        check_window(studio, 'tray')
        command('quit')
        studio.process.wait(timeout=25)
        studio.session = None

        # A malformed active project is preserved before the app creates a default.
        damaged = report / 'damaged.mixer.json'
        original = b'{"version":1,"scenes": [ BROKEN'
        damaged.write_bytes(original)
        launch(damaged)
        preserved = list(report.glob('damaged.mixer.json.recovery-*'))
        assert len(preserved) == 1 and preserved[0].read_bytes() == original
        assert len(state()['scenes']) >= 3
        command('show.open', path=str(active), activate=True)
        assert Path(pending([])['last_path']) == resumed
        backup = Path(str(active) + '.backup.mixer.json')
        assert backup.is_file()
        command('show.open', path=str(backup), activate=True)
        assert Path(state()['project_path']) == backup and state()['scenes']
        check_window(studio, 'tray')
    assert pids.isdisjoint(focus.pids), 'Studio took focus during recovery'
    results = dict(passed=True, deadOwnerLockRecovered=True, autosavePreserved=True,
                   unicodePathAndMediaReopened=True, allCrashDescendantsExited=True,
                   outputsStayedOffAfterRestart=True, interruptedRecordingsExportedAndDecoded=evidence,
                   recordingAfterRestart=True, malformedProjectPreserved=True, backupOpenedAsActive=True,
                   activeExportRejected=True, recoveryResourceVerified=True, failedExportRetried=True,
                   separateAudioRecovered=True, switchedShows=True, failedStartsPreserveHistory=True,
                   secondSessionIsolated=True, foregroundEvents=0)
finally:
    winreg.CloseKey(settings)
    assert (hashlib.sha256(user_show.read_bytes()).hexdigest() if user_show.exists() else None) == original_hash
    (report / 'crash-project-recovery.json').write_text(json.dumps(results, indent=2))
    print(json.dumps(results, indent=2))
