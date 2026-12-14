"""Save rolling clips before, during and after recording, then decode all outputs."""
from pathlib import Path
exec(Path(__file__).with_name('mixer-import-layouts-e2e.py').read_text(encoding='utf-8').split('\ntry:\n    start()')[0])

def verify(file):
    print(decode(file))
    result=run([ffmpeg,'-v','error','-i',file,'-an','-vf','scale=48:28','-fps_mode','passthrough',
                '-enc_time_base','1:1000000','-f','framemd5','-'],text=True,timeout=30)
    stamps=[int(line.split(',')[2]) for line in result.stdout.splitlines() if line.startswith('0,')]
    assert result.returncode==0 and not result.stderr and len(stamps)>120
    gaps=np.diff(stamps)
    print(file.name,'largest frame gap in ms',max(gaps)/1000)
    assert 0<min(gaps) and max(gaps)<50000, file

try:
    start()
    window.maximize()
    clip=report/'motion.mp4'
    made=run([ffmpeg,'-v','error','-y','-f','lavfi','-i','testsrc2=s=640x360:r=30','-f','lavfi','-i','sine=frequency=731:sample_rate=48000','-t','8','-c:v','libopenh264','-pix_fmt','yuv420p','-c:a','aac',clip],timeout=30)
    assert made.returncode==0
    command('source.add',kind='media',name='Demo',locator=str(clip))
    time.sleep(1.5)
    command('record.encoder',mode='qsv')
    command('replay.set',enabled=True,seconds=15)
    def buffered(n,shared):
        until(lambda:(snapshot:=state()['replay'])['shared']==shared and snapshot['seconds']>=n,'buffer',25)
        print(state()['replay'])
    def save(name):
        path=report/name
        command('replay.save',path=str(path))
        until(lambda:not state()['replay']['saving'],'save')
        time.sleep(.4)
        print(state()['replay']['status'])
        verify(path)
        api('/studio/command',{'command':'replay.save','path':str(path)},400)
    buffered(5,False)
    save('first.mkv')
    command('record.start',path=str(report/'full.mkv'))
    buffered(6,True)
    save('second.mkv')
    click('studioHealth')
    d=window.child_window(title='Stream health',control_type='Window')
    d.capture_as_image().save(report/'health.png')
    d.set_focus();send_keys('{ESC}')
    command('record.stop')
    buffered(3,False)
    click('studioReplay')
    d=window.child_window(title='Instant replay',control_type='Window')
    d.capture_as_image().save(report/'replay.png')
    d.set_focus();send_keys('{ESC}')
    command('replay.set',enabled=False)
    verify(report/'full.mkv')
    print('PASS')
finally:
    if target:stop()
    winreg.CloseKey(settings)
    assert (hashlib.sha256(user_show.read_bytes()).hexdigest() if user_show.exists() else None)==original_hash
