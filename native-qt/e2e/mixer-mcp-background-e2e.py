"""Exercise the real Windows desktop via MCP without mouse, keyboard or screen capture."""
import argparse
import json
from pathlib import Path
import uuid

import numpy as np

from studio_mcp import Studio
from studio_windows import ForegroundWatch, check_window


def exercise(package, report, initial, moves):
    red, green = str(uuid.uuid4()), str(uuid.uuid4())
    with ForegroundWatch() as focus, Studio(package, report / initial) as studio:
        studio.show.write_text(json.dumps(dict(version=1, sources=[], canvasFormat=0, renderer=1, scenes=[
            dict(id=red, name='Red', background='#aa1122', layers=[]),
            dict(id=green, name='Green', background='#11aa22', layers=[])])))
        assert studio.tool('launch', windowState='tray', headless=True, show=str(studio.show))['isError']
        session = studio.launch(initial)
        pids = {session['pid'], studio.server.pid}
        call = studio.call
        check_window(studio, initial)
        assert studio.tool('window.set', state='invalid')['isError']
        if initial == 'headless':
            assert studio.tool('window.set', state='background')['isError']
        call('workspace.set', mode='studio')
        colors = {red: (170, 17, 34), green: (17, 170, 34)}
        current, other = red, green
        for n, state in enumerate([initial, *moves]):
            if n:
                assert call('window.set', state=state)['ok']
                check_window(studio, state)
            call('scene.select', id=other)
            assert studio.screenshot('preview', 640).getpixel((320, 180)) == colors[other]
            assert studio.screenshot('program', 640).getpixel((320, 180)) == colors[current]
            frame = studio.screenshot('window', 1280)
            frame.save(studio.report / f'{n}-{state}.png')
            rgb = np.asarray(frame)
            centers = []
            for scene in (other, current):
                x = np.nonzero(np.all(rgb == colors[scene], axis=2))[1]
                assert x.size > 2500, (state, frame.size, colors[scene])
                centers.append(x.mean())
            assert centers[0] < centers[1], 'Window should show Preview left of Program'
            call('scene.take')
            assert studio.screenshot('program', 640).getpixel((320, 180)) == colors[other]
            current, other = other, current
            check_window(studio, state)
            assert not pids.intersection(focus.pids), f'Studio took focus in {state}'
    assert not pids.intersection(focus.pids), 'Studio took focus on exit'
    print('PASS', initial, 'launch, transitions, live screenshots, Take, quit and zero foreground events')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--package', type=Path, required=True)
    parser.add_argument('--report', type=Path, required=True)
    args = parser.parse_args()
    for initial, moves in [('tray', ['minimized', 'background', 'tray']),
                           ('minimized', ['tray', 'background', 'minimized']),
                           ('background', []), ('headless', [])]:
        exercise(args.package, args.report, initial, moves)
