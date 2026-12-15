"""Verify editable selection handles, real pointer drags and shared render state on Windows."""
from pathlib import Path
from pywinauto import mouse

exec(Path(__file__).with_name('mixer-import-layouts-e2e.py').read_text(encoding='utf-8').split('\ntry:\n    start()')[0])


def check_handles(name, expected):
    time.sleep(.35)
    picture = control('previewCanvas').capture_as_image().convert('RGB')
    picture.save(report / (name + '.png'))
    # Neither solid source nor either backdrop contains the blue selection color.
    count = np.all(np.array(picture) == (124, 168, 255), axis=2).sum()
    assert (count > 20 if expected else count == 0), (name, count)


def drag(fraction, should_move):
    window.set_focus()
    box = control('previewCanvas').rectangle()
    width = min(box.width(), box.height() * 16 / 9)
    x = round((box.left + box.right) / 2 + (fraction - .5) * width)
    y = round((box.top + box.bottom) / 2 + (fraction - .5) * width * 9 / 16)
    before = state()['scenes'][0]['layers'][0]
    mouse.move(coords=(x, y))
    time.sleep(.1)
    assert ctypes.windll.user32.GetForegroundWindow() == window.handle, 'Studio lost focus before drag'
    mouse.press(coords=(x, y))
    time.sleep(.08)
    try:
        for step in range(1, 9):
            mouse.move(coords=(x + step * 6, y + step * 3))
            time.sleep(.03)
    finally:
        mouse.release(coords=(x + 48, y + 24))
    time.sleep(.25)
    after = state()['scenes'][0]['layers'][0]
    assert (before != after) == should_move, (before, after)


try:
    start()
    window.maximize()
    command('workspace.set', mode='studio')
    source = command('source.add', kind='color', name='Presenter', locator='#22c855')['id']
    command('layer.set', source=source, x=.2, y=.2, w=.45, h=.45)
    check_handles('shown', True)
    command('layer.set', source=source, visible=False)
    check_handles('hidden', False)
    command('layer.set', source=source, visible=True, opacity=0)
    check_handles('transparent', False)
    drag(.2, False)
    command('layer.set', source=source, opacity=1, locked=True)
    check_handles('locked', False)
    drag(.4, False)
    command('layer.set', source=source, locked=False)
    command('scene.take')
    for backend in ('gpu', 'cpu', 'gpu', 'cpu'):
        command('canvas.set', format=0, renderer=backend)
        program = image('program', f'{backend}-{time.monotonic_ns()}.png')
        assert program.getpixel((240, 128))[1] > 160
        canvas = state()['canvas']
        if backend == 'gpu' and canvas['active_renderer'] == 'cpu':
            assert canvas['renderer_error'], canvas
        else:
            assert canvas['active_renderer'] == backend, canvas

    command('workspace.set', mode='single')
    command('production.set', privateBreak=True)
    check_handles('slate', False)
    slate = image('program', 'private.png')
    drag(.4, False)
    command('workspace.set', mode='studio')
    check_handles('studio-on-break', True)
    drag(.4, True)
    assert np.array_equal(slate, image('program', 'still-private.png'))
    command('production.set', privateBreak=False)
    assert np.array_equal(program, image('program', 'resumed.png'))
    command('scene.take')
    assert not np.array_equal(program, image('program', 'moved.png'))
    print('PASS canvas selection, drag, renderer changes, private break and Take')

finally:
    if target:stop()
    winreg.CloseKey(settings)
    assert (hashlib.sha256(user_show.read_bytes()).hexdigest() if user_show.exists() else None)==original_hash
