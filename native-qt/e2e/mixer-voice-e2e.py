"""Verify gain riding, ducking, privacy and isolated track levels in the portable app."""
from pathlib import Path
exec(Path(__file__).with_name('mixer-setup-e2e.py').read_text(encoding='utf-8').split('\ntry:\n    start()')[0])

def track(name,hz,gain):
    clip=report/(name+'.mp4')
    made=run([ffmpeg,'-v','error','-y','-f','lavfi','-i','testsrc=s=320x180:r=30','-f','lavfi','-i',f'sine=frequency={hz}:sample_rate=48000','-af',f'volume={gain}','-t','15','-c:v','libopenh264','-pix_fmt','yuv420p','-c:a','aac',clip],timeout=40)
    assert made.returncode==0
    return command('source.add',kind='media',name=name,locator=str(clip))['id']

def tone(file,channel,start,hz):
    result=run([ffmpeg,'-v','error','-ss',start,'-i',file,'-map',f'0:a:{channel}','-vn','-t','1','-f','f32le','-ac','1','-ar','48000','-'],timeout=30)
    sig=np.frombuffer(result.stdout,dtype='<f4')
    assert not result.stderr and 47000<=len(sig)<=48001
    return float(abs(np.sum(sig*np.exp(-2j*np.pi*hz*np.arange(len(sig))/48000)))*2/len(sig))

try:
    start()
    window.maximize()
    command('workspace.set',mode='single')
    music=track('Background',731,1)
    voice=track('Presenter',1180,.2)
    until(lambda:all(v['peak']>.005 for v in state()['sources']),'Both tones')
    click('voiceTools')
    d=modal('Voice and music')
    choose('voiceRole_'+voice,d,'{HOME}{DOWN}')
    control('levelVoices',d).toggle()
    control('duckMusic',d).toggle()
    shot(d,'voice')
    d.child_window(title='Apply',control_type='Button').invoke()
    until(lambda:state()['voice']['bed_gain']<.30,'Ducking')
    path=report/'voice.mkv'
    command('record.start',path=str(path),audioSources=[music,voice])
    until(lambda:state()['recording']['program_active'],'Recording')
    time.sleep(3)
    command('audio.set',source=voice,programAudio=False)
    until(lambda:state()['voice']['bed_gain']>.98,'Release')
    time.sleep(3)
    command('audio.set',source=voice,programAudio=True)
    until(lambda:state()['voice']['bed_gain']<.30,'Ducking resumed')
    time.sleep(3)
    command('record.stop')
    until(lambda:not state()['recording']['busy'],'Finalized')
    info=run([ffmpeg,'-v','error','-i',path,'-map','0','-fps_mode','passthrough','-enc_time_base','1:1000000','-f','null','-'],timeout=40)
    assert not info.stderr and info.returncode==0,info.stderr
    bed=tone(path,0,1,731);raw=tone(path,1,1,731)
    present=tone(path,0,1,1180);original=tone(path,2,1,1180)
    restored=tone(path,0,5,731);hidden=tone(path,0,5,1180)
    print('bed, isolated bed, voice, isolated voice, restored bed, hidden voice',bed,raw,present,original,restored,hidden)
    assert raw>.05 and .22<bed/raw<.28
    assert original>.01 and 1.7<present/original<2.15
    assert .92<restored/raw<1.05 and hidden<.001
    stop();start()
    assert state()['voice']['level'] and state()['voice']['duck']
    until(lambda:state()['voice']['bed_gain']<.3,'Role restored')
    print('PASS automatic voice gain, ducking, private audio, independent stems and reopen')
finally:
    if target:stop()
    winreg.CloseKey(settings)
    assert (hashlib.sha256(user_show.read_bytes()).hexdigest() if user_show.exists() else None)==original_hash
