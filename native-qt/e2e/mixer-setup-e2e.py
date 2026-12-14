"""Private packaged workflow for Setup, scene slots, rehearsal and encoder comparison."""
from pathlib import Path
import ctypes
exec(Path(__file__).with_name('mixer-import-layouts-e2e.py').read_text(encoding='utf-8').split('\ntry:\n    start()')[0])

def modal(title):
    dialog=window.child_window(title=title,control_type='Window')
    dialog.wait('ready',timeout=10)
    return dialog
def setup():
    click('studioSetup')
    return modal('Studio setup')
def shot(dialog,name):
    dialog.capture_as_image().save(report/(name+'.png'))
def close(dialog):
    dialog.set_focus()
    send_keys('{ESC}')
    time.sleep(.35)
def bench():
    d=setup()
    until(lambda: control('setupRefreshAudio',d).is_enabled(), 'Initial playback scan')
    previous = state()['monitor']
    click('setupRefreshAudio',d)
    until(lambda: not state()['monitor']['refreshing'] and control('setupRefreshAudio',d).is_enabled(), 'Refresh headphones')
    monitor = state()['monitor']
    assert monitor['device'] == previous['device'] and not monitor['enabled']
    if not any(device['available'] for device in monitor['devices']):
        assert 'No playback device' in control('setupChecks',d).window_text()
        error=api('/studio/command',{'command':'monitor.set','enabled':True},400)
        assert 'unavailable' in error['error'] and not state()['monitor']['enabled']
    shot(d,'setup')
    click('setupCompare',d)
    b=modal('Compare encoders')
    click('runEncoderCheck',b)
    for _ in range(180):
        text=control('encoderSummary',b).window_text()
        if 'Recommended' in text or 'No usable' in text:break
        time.sleep(.5)
    shot(b,'encoders')
    print('comparison',text.encode('ascii','replace'))
    assert control('applyEncoderCheck',b).is_enabled()
    click('applyEncoderCheck',b)
    close(d)
def template(key):
    d=setup()
    choose('templateChoice',d,key)
    click('addTemplate',d)
    time.sleep(.6)
    return state()['scenes'][-1]
try:
    start()
    command('workspace.set',mode='single')
    ctypes.windll.user32.MoveWindow(window.handle,10,10,1366,768,True)
    time.sleep(.8)
    image('window','short.png')
    ctypes.windll.user32.MoveWindow(window.handle,10,10,2320,1440,True)
    time.sleep(.7)
    if os.environ.get('STUDIO_CHECK_ENCODERS')=='1':bench()
    scene=template('{HOME}{DOWN}{DOWN}')
    assert scene['name']=='Interview' and len(scene['layers'])==2
    print('interview')
    assert state()['program']==scene['id']
    original=scene['layers']
    click('quickSlots')
    d=modal('Guests and slots')
    choose('slotSource',d,'{END}')
    click('assignSlot',d)
    swapped=state()['scenes'][-1]['layers']
    assert swapped[0]['source']==original[1]['source'] and swapped[0]['x']==0
    click('undoEdit')
    assert state()['scenes'][-1]['layers']==original
    click('redoEdit')
    assert state()['scenes'][-1]['layers']==swapped
    click('quickSpotlight')
    assert abs(state()['program_layers'][0]['w']-.72)<.001
    click('quickGrid')
    assert state()['program_layers'][1]['w']==.5
    click('quickSolo')
    assert sum(l['visible'] for l in state()['program_layers'])==1
    click('undoEdit')
    assert sum(l['visible'] for l in state()['program_layers'])==2
    print('slots and layouts')
    scene=template('{HOME}{DOWN}')
    assert scene['name']=='Game' and scene['layers'][1]['w']<.5
    scene=template('{HOME}')
    assert scene['name']=='Solo'
    image('window','templates.png')
    clip=report/'motion.mp4'
    made=run([ffmpeg,'-v','error','-y','-f','lavfi','-i','testsrc2=s=640x360:r=30','-f','lavfi','-i','sine=frequency=731:sample_rate=48000','-t','6','-c:v','libopenh264','-pix_fmt','yuv420p','-c:a','aac',clip],timeout=30)
    assert made.returncode==0,made.stderr
    motion=command('source.add',kind='media',name='Motion and tone',locator=str(clip))['id']
    until(lambda:any(s['id']==motion and s['frames']>20 for s in state()['sources']),'source')
    d=setup()
    click('setupFolder',d)
    folder=d.child_window(title='Rehearsal folder',control_type='Window')
    folder.wait('ready',timeout=8)
    edit=control('fileNameEdit',folder)
    edit.set_edit_text(str(report))
    send_keys('{ENTER}')
    time.sleep(.6)
    shot(d,'before-rehearsal')
    assert str(report).lower() in ' '.join(e.window_text() for e in d.descendants(control_type='Text')).lower()
    click('setupRehearse',d)
    until(lambda:state()['recording']['program_active'],'rehearsal')
    assert not state()['output']['active']
    time.sleep(3)
    shot(d,'rehearsal')
    until(lambda:not state()['recording']['busy'],'rehearsal finalized',28)
    file=next(report.glob('Studio rehearsal*.mkv'))
    print(decode(file))
    count=run([ffmpeg,'-v','error','-i',file,'-an','-vf','scale=48:27','-fps_mode','passthrough','-enc_time_base','1:1000000','-f','framemd5','-'],text=True,timeout=35)
    rows=[line for line in count.stdout.splitlines() if line.startswith('0,')]
    assert not count.stderr and 275<len(rows)<330 and len({line.split(',')[-1] for line in rows})>140
    click('setupReview',d)
    review=modal('Last recording')
    click('previewRecording',review)
    time.sleep(1)
    before=np.array(control('recordingPreview',review).capture_as_image()).astype(float)
    shot(review,'summary')
    time.sleep(1)
    after=np.array(control('recordingPreview',review).capture_as_image()).astype(float)
    assert np.mean(np.abs(before-after))>1 and np.std(before)>25
    click('summaryExport',review)
    until(lambda:file.with_suffix('.mp4').exists() and not state()['recording']['exporting'],'MP4')
    print(decode(file.with_suffix('.mp4')))
    close(d)
    scene=template('{END}')
    assert scene['name']=='Vertical' and state()['canvas']['height']>state()['canvas']['width']
    stop()
    start()
    assert state()['scenes'][-1]['name']=='Vertical' and len(state()['scenes'])==6
    print('PASS: four templates, assignments, layout controls, rehearsal, video playback, MP4 export and reopen')
finally:
    if target:stop()
    winreg.CloseKey(settings)
    assert (hashlib.sha256(user_show.read_bytes()).hexdigest() if user_show.exists() else None)==original_hash
