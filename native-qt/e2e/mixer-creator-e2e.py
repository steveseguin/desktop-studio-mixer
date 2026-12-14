"""Drive the Windows package using actual pointer, keyboard, and private media."""
from pathlib import Path
exec(Path(__file__).with_name('mixer-setup-e2e.py').read_text(encoding='utf-8').split('\ntry:\n    start()')[0])
from pywinauto import Desktop, mouse
import sys

def drag(row,canvas):
    src=row.rectangle()
    dst=canvas.rectangle()
    x,y=(src.left+src.right)//2,src.top+18
    a,b=(dst.left+dst.right)//2+36,(dst.top+dst.bottom)//2-18
    mouse.move(coords=(x,y))
    time.sleep(.15)
    mouse.press(coords=(x,y))
    time.sleep(.15)
    try:
        for f in np.linspace(.02,1.,22):
            mouse.move(coords=(int(x+(a-x)*f),int(y+(b-y)*f)))
            time.sleep(.03)
    finally:mouse.release(coords=(a,b))
    time.sleep(.6)

def capture(name):
    cli_call('screenshot','window','--out',str(report/(name+'.png')),'--width','1140')

def open_hotkeys():
    control("studioTools").click_input()
    time.sleep(.3)
    # Native popup menus live outside the window's accessibility tree.
    popup=Desktop(backend='uia').window(title='desktop-studio',process=target['pid'])
    popup.child_window(title='Hotkeys...',control_type='MenuItem').click_input()
    time.sleep(.35)

def shortcut(keys):
    other.set_focus()
    send_keys(keys)
    time.sleep(.45)
    assert ctypes.windll.user32.GetForegroundWindow()==other.handle

foreground=None
try:
    start()
    command('workspace.set',mode='studio',layout='advanced')
    ctypes.windll.user32.MoveWindow(window.handle,15,15,2300,1450,True)
    time.sleep(.8)
    clip=report/'moving.mp4'
    made=run([ffmpeg,'-v','error','-y','-f','lavfi','-i','testsrc2=s=640x360:r=30','-f','lavfi','-i','sine=frequency=731:sample_rate=48000','-t','12','-c:v','libopenh264','-pix_fmt','yuv420p','-c:a','aac',clip],timeout=30)
    assert made.returncode==0
    source=command('source.add',kind='media',name='Motion',locator=str(clip))['id']
    until(lambda:state()['sources'][0]['frames']>20,'motion')
    time.sleep(.65)
    window.set_focus()
    capture('before-drop')
    scene_list=control('sceneList')
    before=np.array(scene_list.capture_as_image())
    for _ in range(6):
        time.sleep(.55)
        after=np.array(scene_list.capture_as_image())
        if before.shape==after.shape and np.count_nonzero(before!=after)>80:break
    else:
        scene_list.capture_as_image().save(report/'thumbnail.png')
        raise AssertionError('No motion in thumbnail')
    for _ in range(2):
        window.set_focus()
        row=control('mixerSources') # First row, away from its visibility checkbox
        drag(row,control('previewCanvas'))
        if state()['scenes'][0]['layers'][0]['w']!=1:break
    capture('placed')
    box=state()['scenes'][0]['layers'][0]
    assert abs(box['w']-.4)<.01 and .25<box['x']<.65 and not state()['program_layers'],box
    click('undoEdit')
    assert state()['scenes'][0]['layers'][0]['w']==1
    click('redoEdit')
    click('takeScene')
    assert abs(state()['program_layers'][0]['w']-.4)<.01
    print('PASS live thumbnail, drop, private edit, undo/redo and Take')
    click('studioReplay')
    d=modal('Instant replay')
    choose('replayLength',d,'{HOME}')
    click('clipFolder',d)
    folder=d.child_window(title='Clip folder',control_type='Window')
    folder.wait('ready',timeout=8)
    control('fileNameEdit',folder).set_edit_text(str(report))
    send_keys('{ENTER}')
    time.sleep(.55)
    shot(d,'replay')
    click('armReplay',d)
    until(lambda:state()['replay']['seconds']>=2,'replay')
    open_hotkeys()
    hot=modal('Global hotkeys')
    control('globalHotkeysEnabled',hot).toggle()
    shot(hot,'shortcuts')
    hot.child_window(title='Save',control_type='Button').invoke()
    time.sleep(.7)
    assert not hot.exists()
    command('chat.practice.set',enabled=True,acknowledgeOutput=True)
    until(lambda:command('chat.status')['ready'],'practice')
    command('chat.inject',message={'chatname':'Audience','chatmessage':'A support message','hasDonation':'$10.00'})
    until(lambda:any(x['chatname']=='Audience' for x in command('chat.messages')['messages']),'support')
    capture('support-alert')
    click('supportAlert')
    assert command('chat.status')['filter']=='thanks' and not command('chat.status')['on_screen']
    ident=next(x['id'] for x in command('chat.messages')['messages'] if x['chatname']=='Audience')
    command('chat.select',id=ident)
    click('saveComment')
    click('chatFilterAll')
    foreground=subprocess.Popen([sys._base_executable,'-c',"import tkinter as t;w=t.Tk();w.title('Studio foreground fixture');w.geometry('260x115+80+80');w.mainloop()"],creationflags=subprocess.CREATE_NO_WINDOW)
    other=Application(backend='uia').connect(process=foreground.pid,timeout=10).window(title='Studio foreground fixture')
    other.wait('visible',timeout=10)
    shortcut('^%n')
    assert command('chat.status')['selected']==ident and not command('chat.status')['on_screen']
    shortcut('^%s')
    until(lambda:command('chat.status')['on_screen'],'shortcut approval')
    shortcut('^%h')
    assert not command('chat.status')['on_screen']
    until(lambda:state()['replay']['seconds']>=15,'full buffer')
    shortcut('^%r')
    until(lambda:bool(list(report.glob('Studio clip*.mkv'))),'clip')
    saved=next(report.glob('Studio clip*.mkv'))
    print(decode(saved))
    info=run([ffmpeg,'-v','error','-i',saved,'-an','-vf','scale=48:28','-fps_mode','passthrough','-enc_time_base','1:1000000','-f','framemd5','-'],text=True,timeout=30)
    rows=[ln for ln in info.stdout.splitlines() if ln.startswith('0,')]
    assert not info.stderr and 430<len(rows)<530 and len(set(r.split(',')[-1] for r in rows))>200,len(rows)
    foreground.terminate();foreground.wait();foreground=None
    window.set_focus()
    command('replay.set',enabled=False)
    command('workspace.set',layout='simple')
    time.sleep(.7)
    capture('simple')
    assert control('inspectorTabs').is_visible()
    command('workspace.set',layout='advanced')
    time.sleep(.7)
    capture('advanced')
    print('PASS private alert, global preview/show/hide and replay keys, 15-second clip and workspaces')
finally:
    if foreground:foreground.terminate();foreground.wait()
    if target:stop()
    winreg.CloseKey(settings)
    assert (hashlib.sha256(user_show.read_bytes()).hexdigest() if user_show.exists() else None)==original_hash
