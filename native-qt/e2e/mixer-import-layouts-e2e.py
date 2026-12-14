"""Drive the portable GUI through layout import, editing, Take, recording and reload."""
from pathlib import Path
exec(Path(__file__).with_name('mixer-automation-e2e.py').read_text(encoding='utf-8').split('\ntry:\n    target=')[0])
import base64
from urllib.parse import quote
from pywinauto import Application
from pywinauto.keyboard import send_keys

os.environ['VIDEO_MIXER_DATA_DIR'] = str(report/'profile')
title = 'Import VDO.Ninja layouts'

def start():
    global target, window
    target = cli_call('launch', '--gui', '--show', str(show))
    owned.append(psutil.Process(target['pid']))
    app = Application(backend='uia').connect(process=target['pid'])
    window = app.window(title='Desktop Studio - Powered by VDO.Ninja')
    window.wait('ready',timeout=15)

def stop():
    global target
    cli_call('quit')
    owned[-1].wait(25)
    target = None

def control(name, root=None):
    return next(c for c in (window if root is None else root).descendants()
                if c.element_info.automation_id.split('.')[-1] == name)

def click(name, root=None):
    control(name,root).invoke()
    time.sleep(.3)

def choose(name, dialog, keys):
    combo = control(name,dialog)
    assert combo.is_enabled()
    combo.click_input()
    time.sleep(.2)
    send_keys(keys+'{ENTER}',pause=.10)
    time.sleep(.25)

def preview(text):
    click('importLayouts')
    dialog = window.child_window(title=title,control_type='Window')
    dialog.wait('ready',timeout=6)
    control('layoutInput',dialog).set_edit_text(text)
    click('previewLayouts',dialog)
    return dialog

def check_picture(picture):
    assert picture.getpixel((80,70))[2] > 185, 'Expected blue background'
    assert picture.getpixel((550,300))[0] > 185, 'Expected red inset on top'

try:
    start()
    command('workspace.set',mode='single')
    before = state()
    dialog = preview('[{"x":0,"w":0,"h":100}]')
    assert control('layoutInput',dialog).is_visible()
    dialog.child_window(title='Cancel',control_type='Button').invoke()
    time.sleep(.3)
    assert state()['scenes'] == before['scenes']
    # Mixer Combined exports group unassigned boxes under the empty key.
    combined = {'example-stream':{'w':100,'h':100,'slot':0,'cropLeft':128,'z':0},
                '':[{'x':50,'w':50,'h':50,'slot':0,'z':1}]}
    dialog = preview(quote(json.dumps(combined)))
    click('applyLayouts',dialog)
    imported = state()
    main,inset = imported['scenes'][-1]['layers']
    assert len(imported['sources'])==2 and main['source']!=inset['source']
    assert abs(main['x']-.1)<.001 and abs(main['w']-.9)<.001 and abs(main['cropX']-.1)<.001
    assert imported['program']==before['program'] and 'example-stream' not in json.dumps(imported)
    click('undoEdit')
    assert state()['scenes']==before['scenes'] and not state()['sources']
    session = {'settings':{'pixelDensity':720,'aspectRatio':16/9},'obsScenes':['Guest','Two up'],
               'layouts':[[None,{'wp':1280,'hp':720,'iframeSrc':'https://invalid.example/ignored'}],
                          [{'x':0,'w':50,'h':100,'c':False},{'x':50,'w':50,'h':100,'cover':True}]]}
    dialog = preview(json.dumps(session))
    dialog.capture_as_image().save(report/'import.png')
    click('applyLayouts',dialog)
    current = state()
    assert current['program']==before['program'] and current['program_layers']==before['program_layers']
    assert len(current['sources'])==2 and len(current['scenes'])==4
    guest, pair = current['scenes'][-2:]
    assert guest['name']=='Guest' and guest['layers'][0]['source']==pair['layers'][1]['source']
    assert [l['fit'] for l in pair['layers']]==['fit','fill']
    click('undoEdit')
    assert state()['scenes']==before['scenes'] and not state()['sources']
    click('redoEdit')
    assert state()['scenes']==current['scenes']
    stop()
    assert 'invalid.example' not in show.read_text(encoding='utf-8')
    start()
    command('workspace.set',mode='studio')
    command('scene.select',id=pair['id'])
    time.sleep(.5)
    row = next(c for c in window.descendants(control_type='ListItem') if 'Slot 1 ' in c.window_text())
    row.select()
    click('editSource')
    editor = window.child_window(title='Edit source',control_type='Window')
    editor.wait('ready',timeout=5)
    choose('sourceKind',editor,'{END}') # Color
    control('sourceValue',editor).set_edit_text('#ee1020')
    editor.child_window(title='OK',control_type='Button').invoke()
    time.sleep(.4)
    assert state()['sources'][0]['kind']=='color'
    blue = report/'background.png'
    Image.new('RGB',(320,180),(9,30,215)).save(blue)
    command('source.add',kind='image',name='Background',locator=str(blue))
    boxes = [{'x':70,'y':70,'w':30,'h':30,'zIndex':2,'slot':0},
             {'x':0,'y':0,'w':100,'h':100,'z':1,'slot':1}]
    link = 'https://vdo.ninja/?layout='+base64.b64encode(json.dumps(boxes).encode()).decode()+'&scene&room=unused'
    dialog = preview(link)
    choose('layoutSlot_1',dialog,'{HOME}{DOWN}')
    choose('layoutSlot_2',dialog,'{HOME}{DOWN}')
    dialog.capture_as_image().save(report/'duplicate.png')
    assert not control('applyLayouts',dialog).is_enabled()
    choose('layoutSlot_2',dialog,'{END}')
    click('applyLayouts',dialog)
    pip = state()['scenes'][-1]
    assert len(state()['sources'])==3 and len(pip['layers'])==2
    command('scene.select',id=pip['id'])
    check_picture(image('preview','preview.png'))
    assert state()['program']==before['program']
    click('takeScene')
    check_picture(image('program','program.png'))
    recording=report/'pip.mkv'
    command('record.start',path=str(recording))
    until(lambda:state()['recording']['active'],'Recording')
    time.sleep(3)
    command('record.stop')
    until(lambda:not state()['recording']['busy'],'Finalization')
    decoded=run([ffmpeg,'-v','error','-ss','1','-i',recording,'-frames:v','1','-vf','scale=640:360',
                 '-pix_fmt','rgb24','-f','rawvideo','-'],timeout=30)
    assert decoded.returncode==0 and not decoded.stderr
    check_picture(Image.frombytes('RGB',(640,360),decoded.stdout))
    template={'app':'vdo.ninja.studio','version':1,'scenes':[{'auto':True,'layout':boxes},{'auto':False,'layout':[]},
               {'name':'Podcast','layout':[{'x':0,'y':0,'w':100,'h':100,'cover':False}]}]}
    dialog=preview(json.dumps(template))
    click('applyLayouts',dialog)
    assert state()['scenes'][-1]['name']=='Podcast' and state()['program']==pip['id']
    cli_call('screenshot','window','--out',str(report/'workspace.png'),'--width','1260')
    stop()
    start()
    assert len(state()['scenes'])==6
    command('workspace.set',mode='single')
    command('scene.select',id=pip['id'])
    time.sleep(1)
    check_picture(image('program','reloaded.png'))
    print('PASS: invalid export, Combined, crop, sparse slots, geometry, undo, redo, edit, mapping, Take, MKV pixels and reload')
finally:
    if target: stop()
    winreg.CloseKey(settings)
    assert (hashlib.sha256(user_show.read_bytes()).hexdigest() if user_show.exists() else None)==original_hash
