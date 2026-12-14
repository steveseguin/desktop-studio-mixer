"""Exercise the hosted Lite dock and Program with a fresh private session.

Use a fresh, private report folder outside the repository. The show and test
browser profiles contain the generated session. No social account is needed.
"""
from pathlib import Path
exec(Path(__file__).with_name('mixer-automation-e2e.py').read_text(encoding='utf-8').split('\ntry:\n    target=')[0])
from playwright.sync_api import sync_playwright
from pywinauto import Application
from PIL import ImageChops

profile = report/('profile-'+uuid.uuid4().hex)
os.environ['VIDEO_MIXER_DATA_DIR'] = str(profile)
os.environ['WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS'] = '--remote-debugging-port=0'

def control(name, root):
    return next(c for c in root.descendants() if c.element_info.automation_id.split('.')[-1]==name)

def page(pw, key, path):
    port_file=profile/'browser'/key/'EBWebView/DevToolsActivePort'
    until(lambda:port_file.exists() and port_file.stat().st_size, 'WebView startup')
    port=int(port_file.read_text().splitlines()[0])
    browser=pw.chromium.connect_over_cdp(f'http://127.0.0.1:{port}')
    context = browser.contexts[0]
    tab = context.pages[0] if context.pages else context.wait_for_event('page')
    tab.wait_for_url(lambda url: path in url, wait_until='domcontentloaded')
    return tab

try:
    target=cli_call('launch','--gui','--show',str(show))
    owned.append(psutil.Process(target['pid']))
    window=Application(backend='uia').connect(process=target['pid']).window(title='Desktop Studio - Powered by VDO.Ninja')
    window.wait('ready',timeout=15)
    control('socialStreamLite',window).invoke()
    dialog=window.child_window(title='Social Stream Lite',control_type='Window')
    dialog.wait('ready',timeout=6)
    link=control('liteOverlayLink',dialog)
    link.set_edit_text('https://socialstream.ninja/lite/')
    control('addLiteOverlay',dialog).invoke()
    time.sleep(.3)
    assert dialog.is_visible() and not state()['sources']
    control('openLite',dialog).invoke()
    with sync_playwright() as pw:
        lite=page(pw,hashlib.sha256(b'social-stream-lite').hexdigest(),'/lite/')
        lite.locator('#session-copy').wait_for(state='visible',timeout=25000)
        lite.wait_for_function("document.querySelector('#session-url').value.includes('session=')")
        # Use the user-facing Copy link field without changing the system clipboard.
        overlay=lite.locator('#session-url').input_value()
        link.set_edit_text(overlay)
        control('addLiteOverlay',dialog).invoke()
        until(lambda:len(state()['sources'])==1,'Overlay added')
        source=state()['sources'][0]
        assert source['kind']=='chat' and source['transparent'] and not source['on_program']
        dock=page(pw,str(uuid.UUID(source['id'])),'dock.html')
        dock.wait_for_load_state('domcontentloaded')
        hidden=image('program','hidden.png')
        window.set_focus()
        row=next(x for x in window.descendants(control_type='ListItem') if 'Lite chat' in x.window_text())
        row.click_input(coords=(11,row.rectangle().height()//2))
        until(lambda:state()['sources'][0]['on_program'],'Overlay on Program')
        time.sleep(5)
        empty=image('program','empty.png')
        assert ImageChops.difference(hidden,empty).getbbox() is None
        assert dock.locator('[data-mid]').count()==0
        lite.locator('#session-test').click()
        dock.locator('[data-mid]').first.wait_for(state='visible',timeout=30000)
        time.sleep(2)
        after=image('program','message.png')
        assert dock.locator('[data-mid]').count()==1
        assert ImageChops.difference(empty,after).getbbox()
        assert json.loads(show.read_text(encoding='utf-8'))['sources'][0]['locator']==overlay
        print('PASS: private setup, preserved link, hidden source, transparent empty overlay, one test row and Program pixels')
finally:
    if target:
        cli_call('quit')
        owned[-1].wait(25)
    winreg.CloseKey(settings)
    assert (hashlib.sha256(user_show.read_bytes()).hexdigest() if user_show.exists() else None)==original_hash
