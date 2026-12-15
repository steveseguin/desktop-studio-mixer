"""Check Studio against Windows while driving it through MCP."""
import ctypes
from ctypes import wintypes as wt
import threading
import time

import win32gui
import win32process


def owner(hwnd):
    try:
        return win32process.GetWindowThreadProcessId(hwnd)[1] if hwnd else None
    except win32gui.error:
        return None  # A transient window can disappear before the callback.


class ForegroundWatch:
    """Collect foreground transitions, including while launch is still returning the PID."""
    def __enter__(self):
        self.pids = set()
        self.stop = threading.Event()
        self.ready = threading.Event()
        self.thread = threading.Thread(target=self.watch, daemon=True)
        self.thread.start()
        assert self.ready.wait(5), 'Could not register foreground event hook'
        return self

    def watch(self):
        user = ctypes.WinDLL('user32')
        hook_proc = ctypes.WINFUNCTYPE(None, wt.HANDLE, wt.DWORD, wt.HWND, wt.LONG, wt.LONG, wt.DWORD, wt.DWORD)

        @hook_proc
        def changed(hook, event, hwnd, obj, child, thread, tick):
            self.pids.add(owner(hwnd))

        user.SetWinEventHook.restype = wt.HANDLE
        hook = user.SetWinEventHook(3, 3, None, changed, 0, 0, 0)  # EVENT_SYSTEM_FOREGROUND
        if not hook:
            return
        try:
            self.ready.set()
            while not self.stop.wait(.01):
                win32gui.PumpWaitingMessages()
                self.pids.add(owner(win32gui.GetForegroundWindow()))
            win32gui.PumpWaitingMessages()
        finally:
            user.UnhookWinEvent(wt.HANDLE(hook))

    def __exit__(self, *exc):
        assert self.thread.is_alive()
        self.stop.set()
        self.thread.join(5)
        assert not self.thread.is_alive()


def check_window(studio, expected):
    time.sleep(.12)
    window = studio.call('status')['window']
    assert window['state'] == expected and not window['active'], window
    assert window['tray_icon'] == (expected != 'headless'), window
    pid = studio.session['pid']
    visible = []

    def visit(hwnd, param):
        if owner(hwnd) == pid and win32gui.IsWindowVisible(hwnd):
            visible.append(hwnd)

    win32gui.EnumWindows(visit, None)
    assert owner(win32gui.GetForegroundWindow()) != pid
    if expected in ('headless', 'tray'):
        assert not window['visible'] and not visible, (window, visible)
    else:
        assert window['visible'] and len(visible) == 1, (window, visible)
        assert bool(win32gui.IsIconic(visible[0])) == window['minimized'] == (expected == 'minimized'), window
    print('Verified Windows state', expected, flush=True)
