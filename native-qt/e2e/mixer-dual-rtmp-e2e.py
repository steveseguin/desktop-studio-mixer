"""Two independent loopback RTMP servers, one shared H.264 encode and a local MKV."""
from contextlib import ExitStack
import os
import shutil
import tempfile
from pathlib import Path

from studio_mcp import Studio
from studio_windows import ForegroundWatch, check_window

gui = os.environ.get('STUDIO_PAIR_GUI') == '1'
native = not gui and os.environ.get('STUDIO_PAIR_HTTP') != '1'
if gui:
    exec(Path(__file__).with_name('mixer-import-layouts-e2e.py').read_text(encoding='utf-8').split('\ntry:\n    start()')[0])
else:
    exec(Path(__file__).with_name('mixer-automation-e2e.py').read_text(encoding='utf-8').split('\ntry:\n    target=')[0])
assert args.mediamtx
session = ExitStack()
writer_failure = native and os.environ.get('STUDIO_PAIR_WRITER_FAILURE') == '1'


def reject(operation, **fields):
    if native:
        assert studio.tool(operation, **fields).get('isError'), operation
    else:
        api('/studio/command', {'command': operation, **fields}, 400)


servers=[]
readers=[]
ports=set()
while len(ports)<4:
    with socket.socket() as s:
        s.bind(('127.0.0.1',0))
        ports.add(s.getsockname()[1])
rtmp,rtsp=list(ports)[:2],list(ports)[2:]
def server(n):
    cfg=report/f'private-{n}.yml'
    cfg.write_text(f'''rtspAddress: 127.0.0.1:{rtsp[n]}
rtspTransports: [tcp]
rtmpAddress: 127.0.0.1:{rtmp[n]}
webrtc: false
srt: false
hls: false
moq: false
paths:
  all_others:
''')
    with (report/f'server-{n}.log').open('ab') as log:
        p=subprocess.Popen([args.mediamtx,str(cfg)],stdout=log,stderr=log,creationflags=subprocess.CREATE_NO_WINDOW)
    servers.append(p)
    time.sleep(.5)
    assert p.poll() is None
    return p
def record(n,name,duration):
    # Wait for the receiver's published tracks, independently of sender progress.
    until(lambda:f'studio/fixture{n}' in (report/f'server-{n}.log').read_text(errors='replace'), 'RTMP tracks',15)
    time.sleep(.8)
    path=report/(name+'.mkv')
    # Check the published RTMP timestamps directly. An optional RTSP reader
    # exercises the additional RTMP-to-RTP clock conversion in the relay.
    relay=os.environ.get('STUDIO_PAIR_RELAY')=='1'
    source=(['-rtsp_transport','tcp','-i',f'rtsp://127.0.0.1:{rtsp[n]}/studio/fixture{n}'] if relay
            else ['-i',f'rtmp://127.0.0.1:{rtmp[n]}/studio/fixture{n}'])
    with (report/(name+'.log')).open('wb') as log:
        p=subprocess.Popen([str(ffmpeg),'-y','-hide_banner',*source,
            '-map','0','-t',str(duration),'-c','copy',str(path)],
            stdout=log,stderr=log,creationflags=subprocess.CREATE_NO_WINDOW)
    readers.append(p)
    return p,path
def verify(entry):
    p,path=entry
    assert p.wait(timeout=35)==0,path
    assert 'Non-monotonic DTS' not in path.with_suffix('.log').read_text(errors='replace'),path
    print(decode(path))
    decoded=run([ffmpeg,'-v','error','-i',path,'-an','-vf','scale=48:27','-fps_mode','passthrough','-enc_time_base','1:1000000','-f','framemd5','-'],text=True,timeout=30)
    assert not decoded.returncode and not decoded.stderr,decoded.stderr
    rows=[line.split(',') for line in decoded.stdout.splitlines() if line.startswith('0,')]
    assert len(set(row[-1] for row in rows))>70
    stamps=np.array([int(row[2]) for row in rows])
    assert min(np.diff(stamps))>0 and max(np.diff(stamps))<250000
def destinations():
    return state()['output']['destinations']
def both():
    ds=destinations()
    return len(ds)==2 and all(d['state']=='live' for d in ds)
try:
    server(0)
    b=server(1)
    clip=report/'motion.mp4'
    made=run([ffmpeg,'-v','error','-y','-f','lavfi','-i','testsrc2=s=1280x720:r=30','-f','lavfi','-i','sine=frequency=731:sample_rate=48000','-t','8','-c:v','libopenh264','-b:v','5000k','-pix_fmt','yuv420p','-c:a','aac',clip],timeout=50)
    assert made.returncode==0,made.stderr
    if gui:
        start()
        window.maximize()
    elif native:
        window_state = os.environ.get('STUDIO_PAIR_WINDOW', 'headless')
        focus = session.enter_context(ForegroundWatch())
        studio_package = package
        if writer_failure:
            # Keep the exclusive-open fault local to our own disposable writer.
            import win32con
            import win32file
            folder = session.enter_context(tempfile.TemporaryDirectory(dir=report))
            studio_package = Path(folder) / 'studio'
            shutil.copytree(package, studio_package)
            writer = studio_package / ffmpeg.relative_to(package)
            assert not writer.samefile(ffmpeg)
        studio = session.enter_context(Studio(studio_package, report / 'mcp'))
        studio.show.write_bytes(show.read_bytes())
        show = studio.show
        target = studio.launch(window_state)
        command = studio.call

        def state():
            return command('status')
    else:
        target=cli_call('launch','--headless','--show',str(show))
    root=psutil.Process(target['pid'])
    media = command('source.add',kind='media',name='Moving pattern',locator=str(clip))['id']
    if native:
        command('wait_for', condition='source.frame', source=media)
    else:
        until(lambda:state()['sources'][0]['frames']>25,'Media')
    url=lambda i:f'rtmp://127.0.0.1:{rtmp[i]}/studio'
    for fields in [dict(second_url=url(0)),dict(second_url='https://example.invalid'),dict(second_credential='fixture')]:
        reject('output.configure', protocol='rtmp', url=url(0), **fields)
    if os.environ.get('STUDIO_PAIR_CANVAS'):
        command('canvas.set', format=int(os.environ['STUDIO_PAIR_CANVAS']))
    if os.environ.get('STUDIO_PAIR_RECORD_ENCODER'):
        command('record.encoder', mode=os.environ['STUDIO_PAIR_RECORD_ENCODER'])
    local=report/'local.mkv'
    command('record.start',path=str(local))
    until(lambda:state()['recording']['program_active'],'Recording')
    second={} if gui else dict(second_url=url(1),second_credential='fixture1')
    command('output.configure',protocol='rtmp',url=url(0),credential='fixture0',**second,
            encoder=os.environ.get('STUDIO_PAIR_ENCODER','auto'),bitrate_kbps=4500)
    if gui:
        click('mixerOutput')
        control('secondOutput').toggle()
        time.sleep(.5)
        control('secondOutputUrl').set_edit_text(url(1))
        control('secondOutputKey').set_edit_text('fixture1')
        control('outputPanel').capture_as_image().save(report/'settings.png')
        window.child_window(title='Studio',control_type='TabItem').select()
        time.sleep(.5)
    command('output.start')
    until(both,'Both publishers',30)
    assert 'fixture1' not in json.dumps(state()) + show.read_text(encoding='utf-8')
    if native:
        check_window(studio, window_state)
    else:
        assert 'fixture1' not in json.dumps(api('/diagnostics'))
    if native:
        assert state()['health']['live_destinations'] == 2
        print('Streaming and recording', state()['output']['encoder'], state()['recording']['encoder'])
        studio.screenshot('health', 900).save(report / 'pair-live.png')
        reject('encoder.compare')
    print('both live',destinations())
    a=record(0,'primary',14)
    verify(record(1,'secondary',4))
    b.terminate(); b.wait(10)
    until(lambda:destinations()[1]['state']=='reconnecting','Secondary retry',20)
    assert destinations()[0]['state']=='live' and state()['recording']['program_active']
    if native:
        entry, = studio.rpc('resources/read', uri='studio://health')['contents']
        health = json.loads(entry['text'])
        assert health['fps'] > 0 and health['video_kbps'] > 0, health
        assert health['enabled_destinations'] == 2 and health['live_destinations'] == 1, health
        assert any(a['code'] == 'reconnecting' and a['index'] == 2 for a in health['alerts']), health
        studio.screenshot('health', 900).save(report / 'reconnecting.png')
    server(1)
    until(both,'Secondary recovery',30)
    if native:
        assert not any(a['code'] == 'reconnecting' for a in state()['health']['alerts'])
    assert destinations()[0]['reconnects']==0
    verify(a)
    if gui:
        click('studioHealth')
        health=window.child_window(title='Stream health',control_type='Window')
        health.wait('ready',timeout=8)
        health.capture_as_image().save(report/'health.png')
        health.set_focus()
        send_keys('{ESC}')
    b_reader=record(1,'recovered',9)
    time.sleep(2)
    command('output.destination',index=1,enabled=False)
    until(lambda:destinations()[0]['state']=='stopped','Primary stop')
    if native:
        health = state()['health']
        assert health['enabled_destinations'] == health['live_destinations'] == 1, health
        assert not any(a.get('index') == 1 for a in health['alerts'])
    reject('output.destination', index=2, enabled=False)
    assert destinations()[1]['state']=='live' and state()['output']['live']
    command('output.destination',index=1,enabled=True)
    until(both,'Primary restart')
    verify(b_reader)
    verify(record(0,'restarted',4))
    if gui:
        click('studioDestinations')
        dialog=window.child_window(title='Destinations',control_type='Window')
        dialog.wait('ready',timeout=8)
        click('toggleDestination2',dialog)
    else:
        command('output.destination',index=2,enabled=False)
    until(lambda:destinations()[1]['state']=='stopped','Secondary stop')
    if gui:
        time.sleep(.55)
        assert not control('toggleDestination1',dialog).is_enabled()
        dialog.capture_as_image().save(report/'destinations.png')
        dialog.set_focus()
        send_keys('{ESC}')
    assert destinations()[0]['state']=='live'
    if writer_failure:
        handle = win32file.CreateFile(str(writer), win32con.GENERIC_READ, 0, None,
                                      win32con.OPEN_EXISTING, 0, None)
        try:
            command('output.destination', index=2, enabled=True)
            until(lambda: destinations()[1]['state'] == 'error', 'Failed writer')
            before = destinations()[0]
            assert before['state'] == 'live'
            reject('output.destination', index=1, enabled=False)
            alerts = state()['health']['alerts']
            assert any(a['code'] == 'failed' and a['index'] == 2 and 'FFmpeg' in a['message']
                       for a in alerts), alerts
            studio.screenshot('health', 900).save(report / 'retry.png')
        finally:
            handle.Close()
        command('output.destination', index=2, enabled=True)
        until(both, 'Secondary retry')
        until(lambda: destinations()[0]['video_packets'] > before['video_packets'], 'Primary progress')
        assert destinations()[0]['reconnects'] == before['reconnects']
        assert not any(a['code'] == 'failed' for a in state()['health']['alerts'])
        studio.screenshot('health', 900).save(report / 'retried.png')
        print('PASS independent writer failure and manual retry')
    command('output.stop')
    until(lambda:not state()['output']['active'] and not state()['output']['stopping'],'Stop output')
    assert state()['recording']['program_active']
    if native:
        health = state()['health']
        assert health['fps'] == 0 and health['video_kbps'] == 0, health
    command('record.stop')
    until(lambda:not state()['recording']['busy'],'Recording finalized')
    print(decode(local))
    if native:
        check_window(studio, window_state)
finally:
    try:
        if native:
            session.close()
        elif target:
            cli_call('quit')
            root.wait(30)
    finally:
        for process in readers+servers:
            if process.poll() is None:
                process.terminate()
                process.wait(10)
        winreg.CloseKey(settings)
    assert (hashlib.sha256(user_show.read_bytes()).hexdigest() if user_show.exists() else None)==original_hash
if native:
    assert not {target['pid'], studio.server.pid}.intersection(focus.pids)
print('PASS receiver loss, independent stop, restart and clean decoded recordings')
