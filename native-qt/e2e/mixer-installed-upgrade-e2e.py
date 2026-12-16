"""Exercise an actual per-user upgrade in a private directory, then uninstall."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time
import winreg

import psutil

from studio_mcp import Studio
from studio_windows import ForegroundWatch, check_window


def run(*argv, **kwargs):
    return subprocess.run(argv, capture_output=True, check=True, timeout=150,
                          creationflags=subprocess.CREATE_NO_WINDOW, **kwargs)


def registered(key, value):
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, key) as handle:
            return winreg.QueryValueEx(handle, value)[0] if value else True
    except FileNotFoundError:
        return None


def sha(path):
    return hashlib.sha256(path.read_bytes()).digest()


def old_show():
    # 0.9.4 predates direct native MCP. Its bundled CLI supports headless shows.
    env = dict(os.environ, VIDEO_MIXER_DATA_DIR=str(report / 'profile'),
               LOCALAPPDATA=str(report / 'local'))
    cli = dest / 'tools/mcp/studio-cli.mjs'
    result = run('node', cli, 'launch', '--headless', '--show', show, env=env)
    target = json.loads(result.stdout)
    process = psutil.Process(target['pid'])
    assert Path(process.exe()).samefile(dest / 'desktop-studio.exe')

    def invoke(*args):
        return run('node', cli, '--discovery', target['discovery'], *args, env=env).stdout

    try:
        def command(op, **fields):
            return json.loads(invoke('command', json.dumps(dict(command=op, **fields))))
        command('workspace.set', mode='single')
        command('canvas.set', format=5)
        source = command('source.add', kind='color', name='Upgrade check', locator='#1234d0')
        command('layer.set', source=source['id'], x=0, y=0, w=1, h=1)
        return source['id']
    finally:
        invoke('quit')
        process.wait(30)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--previous-setup', type=Path, required=True)
    parser.add_argument('--package', type=Path, required=True)
    parser.add_argument('--setup', type=Path, required=True)
    parser.add_argument('--version', default='0.10.1')
    args = parser.parse_args()
    key = r'Software\VideoMixer'
    uninstall = r'Software\Microsoft\Windows\CurrentVersion\Uninstall\VideoMixer'
    start = Path(os.environ['APPDATA']) / 'Microsoft/Windows/Start Menu/Programs'
    assert not registered(key, None) and not registered(uninstall, None), 'Existing installation'
    assert not any((start / n).exists() for n in ('Video Mixer', 'Desktop Studio'))
    assert not any(p.name().lower() == 'desktop-studio.exe' for p in psutil.process_iter())
    report = Path(tempfile.mkdtemp(prefix='studio-upgrade-')).resolve()
    print('Evidence', report.name, flush=True)
    dest = report / 'app'
    show = report / 'Program.mixer.json'
    recording = report / 'installed.mkv'
    try:
        run(args.previous_setup.resolve(), '/S', '/D=' + str(dest))
        assert Path(registered(key, 'InstallDir')).resolve() == dest
        prior = registered(uninstall, 'DisplayVersion')
        sid = old_show()
        before = sha(show)
        print('Created portrait show in', prior, flush=True)
        run(args.setup.resolve(), '/S', '/D=' + str(dest))
        assert registered(uninstall, 'DisplayVersion') == args.version
        assert sha(show) == before
        package = args.package.resolve()
        for entry in package.rglob('*'):
            if entry.is_file():
                assert sha(entry) == sha(dest / entry.relative_to(package)), entry
        print('PASS all installed package files match the portable build', flush=True)
        with ForegroundWatch() as focus, Studio(dest, report / 'client') as studio:
            studio.show = show
            pid = studio.launch('tray')['pid']
            call = studio.call
            assert call('capabilities')['appVersion'] == args.version
            status = call('status')
            assert status['canvas']['height'] > status['canvas']['width']
            assert any(s['id'] == sid for s in status['sources'])
            picture = studio.screenshot('program', 640)
            assert picture.height > picture.width
            assert picture.getpixel((picture.width // 2, picture.height // 2)) == (18, 52, 208)
            picture.save(report / 'portrait.png')
            clip = report / 'motion.mp4'
            ffmpeg = dest / 'ffmpeg/bin/ffmpeg.exe'
            run(ffmpeg, '-v', 'error', '-f', 'lavfi', '-i', 'testsrc2=s=360x640:r=30:d=8',
                '-c:v', 'libopenh264', clip)
            source = call('source.add', kind='media', name='Motion', locator=str(clip))
            call('wait_for', condition='source.frame', source=source['id'])
            call('record.start', path=str(recording))
            call('wait_for', condition='recording.started', timeoutMs=20000)
            pictures = {studio.screenshot('program', 320).tobytes() for _ in range(12)}
            assert len(pictures) >= 8
            call('record.stop')
            call('wait_for', condition='recording.idle', timeoutMs=20000)
            check_window(studio, 'tray')
            run(ffmpeg, '-xerror', '-v', 'error', '-i', recording, '-map', '0', '-f', 'null', '-')
        assert not {pid, studio.server.pid}.intersection(focus.pids)
        hashes = sha(show), sha(recording)
        print('PASS upgraded portrait show, source identity, motion, MKV and background MCP', flush=True)
    finally:
        if (dest / 'uninstall.exe').exists():
            assert dest.resolve().parent == report and Path(registered(key, 'InstallDir')).resolve() == dest
            run(dest / 'uninstall.exe', '/S')
            deadline = time.monotonic() + 40
            while registered(key, None) or (dest / 'desktop-studio.exe').exists() or (start / 'Desktop Studio').exists():
                assert time.monotonic() < deadline
                time.sleep(.3)
    assert hashes == (sha(show), sha(recording))
    print('PASS uninstall preserved user files')
