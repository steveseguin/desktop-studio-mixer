"""Operate packaged chat and guest controls using an isolated show and local practice messages."""
from pathlib import Path
exec(Path(__file__).with_name('mixer-import-layouts-e2e.py').read_text(encoding='utf-8').split('\ntry:\n    start()')[0])

def chat():
    return command('chat.status')

def find(name):
    return next((m for m in command('chat.messages')['messages'] if m.get('chatname')==name),None)

def guest():
    return next(s for s in state()['sources'] if s['id']==gid)

try:
    start()
    window.maximize()
    command('workspace.set',mode='single')
    command('chat.practice.set',enabled=True)
    until(lambda:chat()['ready'],'practice ready')
    command('chat.inject',message={'chatname':'Operator','chatmessage':'Question from a moderator','mod':True})
    command('chat.inject',message={'chatname':'Audience','chatmessage':'A tip for the team','hasDonation':'$10.00'})
    a=until(lambda:find('Operator'),'moderator')
    b=until(lambda:find('Audience'),'tip')
    assert a.get('mod') and not b.get('mod'),(list(a),list(b))
    click('chatFilterMods')
    assert chat()['filter']=='mods' and chat()['visible_comments']>=1
    click('chatLarger')
    assert chat()['text_scale']==115
    control('chatPanel').capture_as_image().save(report/'mods.png')
    command('chat.select',id=a['id'])
    click('saveComment')
    click('chatFilterThanks')
    assert chat()['filter']=='thanks' and chat()['visible_comments']>=1
    command('chat.select',id=b['id'])
    click('saveComment')
    click('chatFilterSaved')
    assert chat()['visible_comments']==2
    click('chatNextSaved')
    assert chat()['selected']==a['id'] and not chat()['on_screen']
    click('chatNextSaved')
    assert chat()['selected']==b['id'] and not chat()['on_screen']
    control('chatPanel').capture_as_image().save(report/'queue.png')
    before=np.asarray(image('program','before.png'))
    click('showComment')
    until(lambda:chat()['on_screen'],'on screen')
    card=np.asarray(image('program','tip.png'))
    assert chat()['on_air']['id']==b['id'] and np.count_nonzero(card!=before)>4000
    command('chat.keep',enabled=True)
    command('scene.select',id=green)
    switched=np.asarray(image('program','tip-green.png'))
    assert switched[80,80,1]>150 and np.count_nonzero(switched[280:,:,0]>150)>100
    command('scene.select',id=red)
    assert np.array_equal(card,np.asarray(image('program','tip-return.png')))
    command('canvas.set',format=2,renderer='cpu')
    resized=np.asarray(image('program','tip-1080.png'))
    assert np.abs(card.astype(np.int16)-resized).mean()<2
    command('canvas.set',format=0,renderer='cpu')
    command('production.set',privateBreak=True)
    until(lambda:chat()['hidden_by_private_break'] and not chat()['on_screen'],'private break')
    slate=np.asarray(image('program','slate.png'))
    assert np.count_nonzero(card!=slate)>40000
    command('production.set',privateBreak=False)
    assert np.array_equal(card,np.asarray(image('program','tip-resume.png')))
    command('production.set',privateBreak=True)
    command('chat.hide')
    command('production.set',privateBreak=False)
    assert np.array_equal(np.asarray(image('program','clear.png')),before)
    click('chatSmaller')
    assert chat()['text_scale']==100
    command('chat.practice.set',enabled=False)
    print('PASS: moderator, support, text size, saved previews, live card, private slate and clean Program')
    command('workspace.set',mode='studio')
    gid=command('guest.invite',kind='guest',name='Studio guest',returnMode='none',programAudio=False)['id']
    assert not guest()['admitted'] and not guest()['programAudio']
    click('quickSlots')
    dialog=window.child_window(title='Guests and slots',control_type='Window')
    dialog.wait('ready',timeout=6)
    click('access_'+gid,dialog)
    assert guest()['admitted'] and not guest()['on_program'] and not guest()['programAudio']
    was_muted=guest()['muted']
    click('muteGuest_'+gid,dialog)
    assert guest()['muted']!=was_muted
    click('guestAudio_'+gid,dialog)
    assert guest()['programAudio']
    click('guestAudio_'+gid,dialog)
    click('access_'+gid,dialog)
    assert not guest()['admitted'] and not guest()['programAudio'] and not guest()['on_program']
    dialog.capture_as_image().save(report/'guests.png')
    dialog.set_focus()
    send_keys('{ESC}')
    print('PASS: guest admission, independent mute and Program audio, send backstage')
finally:
    if target:stop()
    winreg.CloseKey(settings)
    assert (hashlib.sha256(user_show.read_bytes()).hexdigest() if user_show.exists() else None)==original_hash
