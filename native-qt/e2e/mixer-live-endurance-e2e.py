"""Run a private desktop session through MCP. Use a fresh folder outside the repo.
STUDIO_SOAK_SECONDS defaults to two hours. Set STUDIO_PAIR_HTTP=1 for the legacy CLI path.
Uses two Edge WebRTC peers with generated cameras and audio, two loopback-only
MediaMTX receivers and the packaged practice chat. Never print an invite.
"""
from pathlib import Path
exec(Path(__file__).with_name('mixer-dual-rtmp-e2e.py').read_text(encoding='utf-8').split('\ntry:\n    server(0)')[0])
from playwright.sync_api import sync_playwright
import shutil
import ctypes
import win32pdh as pdh

# Keep the private session running without keeping anyone's display on.
ctypes.windll.kernel32.SetThreadExecutionState(0x80000001)
query = pdh.OpenQuery()
try:
    engine = pdh.AddCounter(query, r'\GPU Engine(*)\Utilization Percentage')
except Exception:
    engine = None


def monitor(snapshot, elapsed, previous):
    cpu, memory = {}, 0
    for process in [root, *root.children(recursive=True)]:
        try:
            cpu[process.pid] = sum(process.cpu_times()[:2])
            memory += process.memory_info().rss
        except psutil.NoSuchProcess:
            continue
    engines = {}
    if engine is not None:
        try:
            pdh.CollectQueryData(query)
            usage = pdh.GetFormattedCounterArray(engine, pdh.PDH_FMT_DOUBLE)
        except Exception:
            usage = {}  # The first sample has no prior timestamp.
        for key, percent in usage.items():
            parts = key.split('_')
            if len(parts) >= 11 and parts[1].isdigit() and int(parts[1]) in cpu and percent > 0:
                name = parts[4] + '/' + parts[-1]
                engines[name] = round(engines.get(name, 0) + percent, 3)
    stamp = time.monotonic()
    prior, last = previous
    used = sum(max(0, t - prior.get(pid, t)) for pid, t in cpu.items())
    sample = dict(seconds=elapsed, workingMiB=memory // 2**20, gpu=engines,
                  freeMiB=shutil.disk_usage(report).free // 2**20,
                  hostCpu=snapshot['system']['cpu_percent'],
                  cpuPercent=round(100 * used / max(.01, stamp - last) / (os.cpu_count() or 1), 2),
                  health=snapshot['health'],
                  guestVideo=[v.get('guest_video') for v in snapshot['sources'] if v['id'] in guests],
                  recording={k:snapshot['recording'].get(k) for k in
                             ('duration_ms','dropped_frames','repeated_frames','startup_replaced_frames')})
    with (report / 'load.jsonl').open('a', encoding='utf-8') as log:
        print(json.dumps(sample), file=log)
    return cpu, stamp


duration=int(os.environ.get('STUDIO_SOAK_SECONDS','7200'))
assert duration>=60
guests=[]
local=report/'program.mkv'
summary={'duration':duration,'samples':[],'clips':[],'recoveries':0}
def wait_for(test,label,seconds=40):
    end=time.monotonic()+seconds
    while time.monotonic()<end:
        if test():return
        time.sleep(.25)
    raise AssertionError(label)
def join(browser,n):
    invitation=command('guest.invite',kind='guest',name='Remote '+str(n+1),returnMode='none')
    guest=invitation['id']
    page=browser.new_page()
    # Inject a different moving picture and tone on each generated peer.
    page.add_init_script("""navigator.mediaDevices.getUserMedia=async c=>{
      const s=new MediaStream();
      if(c.audio){
        const a=new AudioContext({sampleRate:48000}),o=a.createOscillator(),g=a.createGain(),d=a.createMediaStreamDestination();
        o.frequency.value=HZ;g.gain.value=.06;o.connect(g);g.connect(d);o.start();await a.resume();
        window.qaTone={a,o,g};s.addTrack(d.stream.getAudioTracks()[0]);
      }
      if(c.video){
        const canvas=document.createElement('canvas');canvas.width=480;canvas.height=270;
        const ctx=canvas.getContext('2d');let tick=0;
        function draw(){ctx.fillStyle=COLOR;ctx.fillRect(0,0,480,270);ctx.fillStyle='white';ctx.fillRect((tick++*6)%450,180,30,30);}
        draw();setInterval(draw,65);s.addTrack(canvas.captureStream(15).getVideoTracks()[0]);
      }
      return s;
    }""".replace('HZ',str([440,1180][n])).replace('COLOR',json.dumps(['#cc4433','#228866'][n])))
    try:
        page.goto(invitation['invite']+'&aec=0&agc=0&denoise=0&stereo',wait_until='domcontentloaded',timeout=45000)
        page.wait_for_timeout(1300)
        if not page.locator('#gowebcam').is_visible():page.locator('#container-3').click()
        if page.locator('#getPermissions').is_visible():page.locator('#getPermissions').click()
        page.locator('#gowebcam').wait_for(state='visible',timeout=30000)
        page.wait_for_function("!document.getElementById('gowebcam').disabled",timeout=45000)
        page.locator('#gowebcam').click(force=True)
    except Exception:
        raise AssertionError('WebRTC sender page unavailable') from None
    command('guest.set',id=guest,admitted=True)
    command('layer.set',source=guest,x=.05+.46*n,y=.1,w=.44,h=.44,fit='fill')
    def receiving():
        src=next(s for s in state()['sources'] if s['id']==guest)
        return src['peak']>.01 and src['frames']>10
    wait_for(receiving,'Guest camera and tone',50)
    guests.append(guest)
    print('guest media connected',n+1,flush=True)
def verify_piece(file,offset):
    r=run([ffmpeg,'-v','error','-ss',offset,'-i',file,'-t','2','-vn','-ac',1,'-ar',8000,'-f','f32le','-'],timeout=30)
    samples=np.frombuffer(r.stdout,dtype='<f4')
    assert not r.stderr and len(samples)>12000
    spectrum=np.abs(np.fft.rfft(samples))*2/len(samples)
    hz=np.fft.rfftfreq(len(samples),1/8000)
    strengths=[float(spectrum[np.abs(hz-f)<6].max()) for f in (440,731,1180)]
    print('audio',file.name,offset,strengths,flush=True)
    assert min(strengths)>.002
    v=run([ffmpeg,'-v','error','-ss',offset,'-i',file,'-frames:v','1','-vf','scale=128:72','-pix_fmt','rgb24','-f','rawvideo','-'],timeout=30)
    rgb=np.frombuffer(v.stdout,dtype=np.uint8).reshape((72,128,3))
    assert rgb[18,32,0]>130 and rgb[18,32,1]<115 and rgb[18,88,1]>105 and rgb[18,88,0]<95
def play():
    server(0)
    second=server(1)
    with sync_playwright() as pw:
        browser=pw.chromium.launch(channel='msedge',headless=True,args=['--use-fake-ui-for-media-stream','--use-fake-device-for-media-stream','--autoplay-policy=no-user-gesture-required','--mute-audio'])
        for n in range(2):join(browser,n)
        command('chat.practice.set',enabled=True)
        wait_for(lambda:command('chat.status')['ready'],'Practice')
        command('output.configure',protocol='rtmp',url=f'rtmp://127.0.0.1:{rtmp[0]}/studio',credential='fixture0',
            second_url=f'rtmp://127.0.0.1:{rtmp[1]}/studio',second_credential='fixture1',encoder='nvenc',bitrate_kbps=3500)
        command('record.encoder',mode='qsv')
        command('record.start',path=str(local),acknowledgePractice=True)
        command('replay.set',enabled=True,seconds=30,acknowledgePractice=True)
        command('output.start',acknowledgePractice=True)
        wait_for(both,'Publish')
        wait_for(lambda:state()['replay']['seconds']>2,'Replay')
        start_time=time.monotonic()
        next_checkpoint=0
        next_sample=0
        previous=({}, start_time)
        next_loss=min(40,duration//3)
        lastcount=None
        while True:
            elapsed=int(time.monotonic()-start_time)
            if elapsed>=duration:break
            s=state()
            assert s['recording']['program_active'] and s['replay']['shared'] and both()
            current=[v['frames'] for v in s['sources'] if v['id'] in guests]
            assert len(current)==2
            if lastcount is not None and any(v<=p for v,p in zip(current,lastcount)):
                wait_for(lambda:all(v['frames']>lastcount[guests.index(v['id'])] for v in state()['sources'] if v['id'] in guests),'Stalled guest video',45)
            lastcount=current
            assert shutil.disk_usage(report).free>2*1024**3,'Low disk space'
            if elapsed>=next_sample:
                previous=monitor(s,elapsed,previous)
                next_sample=elapsed+30
            if elapsed>=next_checkpoint:
                print('elapsed',elapsed,'seconds,',current,'frames,',local.stat().st_size,'bytes',flush=True)
                sample={'seconds':elapsed,'guestFrames':current,'bytes':local.stat().st_size,'destinations':destinations(),
                    'recording':{k:s['recording'].get(k) for k in ('encoder','dropped_frames','repeated_frames')},
                    'replaySeconds':s['replay']['seconds'],
                    'workingMiB':sum(p.memory_info().rss for p in [root,*root.children(recursive=True)] if p.is_running())//2**20}
                summary['samples'].append(sample)
                label='Show question '+str(elapsed)
                command('chat.inject',message={'chatname':'Remote audience','chatmessage':label,'mod':True})
                def find():
                    return next((x['id'] for x in command('chat.messages')['messages'] if x.get('chatmessage')==label),None)
                wait_for(find,'Captured chat')
                command('chat.show',id=find())
                wait_for(lambda:command('chat.status')['on_screen'],'Comment')
                image('program',f'program-{elapsed}.png')
                if native:
                    image('guests', f'guests-{elapsed}.png')
                    image('health', f'health-{elapsed}.png')
                if elapsed==0 or elapsed>=duration-620:
                    verify(record(0,'primary-'+str(elapsed),4))
                    verify(record(1,'secondary-'+str(elapsed),4))
                path=report/f'highlight-{elapsed}.mkv'
                command('replay.save',path=str(path))
                wait_for(lambda:path.exists() and not state()['replay']['saving'],'Saved clip')
                verify_piece(path,1)
                summary['clips'].append(path.name)
                next_checkpoint+=600
                (report/'summary.json').write_text(json.dumps(summary,indent=2))
            if elapsed>=next_loss:
                second.terminate();second.wait(10)
                wait_for(lambda:destinations()[1]['state']=='reconnecting','Secondary offline',25)
                assert destinations()[0]['state']=='live' and state()['recording']['program_active']
                second=server(1)
                wait_for(both,'Secondary recovered')
                assert destinations()[0]['reconnects']==0
                summary['recoveries']+=1
                next_loss+=1800
                print('recovery',summary['recoveries'],flush=True)
            browser.contexts[0].pages[0].wait_for_timeout(5000)
        monitor(state(),elapsed,previous)
        summary['elapsed']=time.monotonic()-start_time
        summary['finalDestinations']=destinations()
        command('output.stop')
        wait_for(lambda:not state()['output']['active'],'Stop outputs')
        command('replay.set',enabled=False)
        command('record.stop')
        wait_for(lambda:not state()['recording']['busy'],'Stop recording')
        browser.close()
try:
    clip=report/'base.mp4'
    made=run([ffmpeg,'-v','error','-y','-f','lavfi','-i','testsrc=s=640x360:r=30','-f','lavfi','-i','sine=frequency=731:sample_rate=48000','-t','12','-c:v','libopenh264','-pix_fmt','yuv420p','-c:a','aac',clip],timeout=40)
    assert made.returncode==0
    if native:
        window_state = os.environ.get('STUDIO_PAIR_WINDOW', 'tray')
        focus = session.enter_context(ForegroundWatch())
        studio = session.enter_context(Studio(package, report / 'mcp'))
        studio.show.write_bytes(show.read_bytes())
        target = studio.launch(window_state)
        command = studio.call

        def state():
            return command('status')

        def image(kind, name):
            studio.screenshot(kind, 640).save(report / name)
    else:
        target=cli_call('launch','--headless','--show',str(show))
    root=psutil.Process(target['pid'])
    command('workspace.set',mode='single')
    command('source.add',kind='media',name='Clock',locator=str(clip))
    play()
    if native:
        check_window(studio, window_state)
    for t in (2,duration//2,duration-6):verify_piece(local,t)
    summary['complete']=True
    print('PASS',summary['elapsed'],summary['recoveries'])
finally:
    try:
        if native:
            session.close()
        elif target:
            cli_call('quit')
            root.wait(30)
    finally:
        for process in readers+servers:
            if process.poll() is None:process.terminate();process.wait(10)
        winreg.CloseKey(settings)
        pdh.CloseQuery(query)
        ctypes.windll.kernel32.SetThreadExecutionState(0x80000000)
    (report/'summary.json').write_text(json.dumps(summary,indent=2))
    assert (hashlib.sha256(user_show.read_bytes()).hexdigest() if user_show.exists() else None)==original_hash
if native:
    assert not {target['pid'], studio.server.pid}.intersection(focus.pids)
    print('PASS private guest workflow with zero foreground events')
