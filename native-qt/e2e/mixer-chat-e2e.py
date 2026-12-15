"""Verify private Social Stream dock -> featured overlay -> native Program rendering.

Injects a synthetic incoming chat event into the real dock. Does not authenticate
to a social platform or send a chat message to anyone else.
"""
from pathlib import Path
exec(Path(__file__).with_name('mixer-desktop-e2e.py').read_text().split('class Fixture')[0])
import hashlib,os,sys,uuid
sys.path.insert(0,str(Path('.cache/mixer-qa').resolve()))
from playwright.sync_api import sync_playwright
profile=Path(os.environ.get('VIDEO_MIXER_DATA_DIR') or Path(os.environ['LOCALAPPDATA'])/'VideoMixer')/'browser'
show=show_path
session='mixerqa'+uuid.uuid4().hex[:20]
window.child_window(title='Studio',control_type='TabItem').click_input()
window.maximize()
studio_mode()
scene('Break');press('takeScene')
remove_sources(('Chat overlay',))
scene('Opening'); press('takeScene')
connect_social_stream(session)
time.sleep(3); press('interactSource'); time.sleep(3)
data=json.loads(show.read_text()); source=next(s for s in data['sources'] if s['kind']=='chat')
layers=[l for scene_data in data['scenes'] for l in scene_data['layers'] if l['source']==source['id']]
assert len(layers)==1 and not layers[0]['visible'], 'New chat overlay must start unchecked'
def page_for(pw,id,part):
    try: safe_id=str(uuid.UUID(id))
    except ValueError: safe_id=hashlib.sha256(id.encode()).hexdigest()
    port=int((profile/safe_id/'EBWebView/DevToolsActivePort').read_text().splitlines()[0])
    browser=pw.chromium.connect_over_cdp(f'http://127.0.0.1:{port}')
    return next(p for c in browser.contexts for p in c.pages if part in p.url)
results={}
try:
    with sync_playwright() as pw:
        dock=page_for(pw,'chat-dock','dock.html'); overlay=page_for(pw,source['id'],'featured.html')
        # The dock intentionally replaces window.eval. Use the debugger's native
        # expression evaluator to supply the incoming fixture without altering it.
        cdp=dock.context.new_cdp_session(dock)
        deadline=time.time()+30
        while time.time()<deadline:
            ready=cdp.send('Runtime.evaluate',{'expression':'typeof processInput','returnByValue':True})
            if ready.get('result',{}).get('value')=='function':break
            time.sleep(.25)
        time.sleep(8)
        event={'id':424242,'platform':'youtube','type':'youtube','chatname':'Mixer QA','chatmessage':'Private mixer integration check','textonly':True}
        cdp.send('Runtime.evaluate',{'expression':'processInput('+json.dumps({'action':'content','value':json.dumps(event)})+')','returnByValue':True})
        message=dock.locator('[data-mid="424242"]'); message.wait_for(state='visible'); message.click()
        overlay.get_by_text('Private mixer integration check').wait_for(state='visible',timeout=30000)
        colors=overlay.evaluate('''() => [document.documentElement, document.body].map(e => getComputedStyle(e).backgroundColor)''')
        assert colors==['rgba(0, 0, 0, 0)']*2,colors
        assert source['transparent'], 'Social chat must use overlay capture by default'
        results['overlay_backgrounds']=colors
        # Park the dock, then take the actual featured browser source into Program.
        dock.keyboard.press('Escape')
        window.set_focus(); before=control('programCanvas').capture_as_image()
        row=next(x for x in control('mixerSources').descendants(control_type='ListItem') if 'Chat overlay' in x.window_text())
        row.select()
        row.set_focus()
        row.click_input(coords=(11,row.rectangle().height()//2))
        time.sleep(.5)
        assert before.tobytes()==control('programCanvas').capture_as_image().tobytes(), 'Checking Preview changed Program'
        press('takeScene'); time.sleep(2); after=control('programCanvas').capture_as_image()
        import numpy as np
        baseline=np.asarray(before.convert('RGB'),dtype=np.int16)
        featured=np.asarray(after.convert('RGB'),dtype=np.int16)
        message_pixels=np.abs(featured-baseline).max(axis=2)>30
        assert message_pixels.sum()>50,'Overlay did not reach Program'
        window.capture_as_image().save(str(report/'social-chat-studio.png'))
        results['social_stream_dock_to_program']='passed'
        dock.locator('#clear_overlay').click()
        # SSN retains the text and fades/translates its output container.
        overlay.wait_for_function("getComputedStyle(document.getElementById('output')).opacity === '0'",timeout=15000)
        # The transparent WebView capture and native presentation run asynchronously.
        # Require two clean samples, including the actual area occupied by the card.
        window.set_focus()
        canvas=control('programCanvas')
        start=time.monotonic()
        clean=0
        while time.monotonic()-start<5:
            cleared=canvas.capture_as_image()
            difference=np.abs(np.asarray(cleared.convert('RGB'),dtype=np.int16)-baseline)
            clean=clean+1 if difference.mean()<1 and difference[message_pixels].mean()<1 else 0
            if clean==2:break
            time.sleep(.15)
        results['clear_observed_ms']=round((time.monotonic()-start)*1000)
        if clean<2:
            before.save(report/'program-before.png')
            after.save(report/'program-featured.png')
            cleared.save(report/'program-after-clear.png')
            raise AssertionError('Cleared message remained in Program')
        window.capture_as_image().save(str(report/'social-chat-cleared.png'))
        results['clear_featured_message']='removed from actual Program canvas'
finally:
    (report/'chat-workflow.json').write_text(json.dumps(results,indent=2),encoding='utf-8')
    print(json.dumps(results,indent=2))
