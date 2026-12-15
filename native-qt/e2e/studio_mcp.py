"""Isolated, sequential native MCP client for packaged Desktop Studio workflows."""
import base64
import io
import json
import os
from pathlib import Path
import queue
import subprocess
import threading
import time

from PIL import Image
import psutil


class Studio:
    def __init__(self, package, report):
        self.exe = Path(package).resolve() / 'desktop-studio.exe'
        self.report = Path(report).resolve()
        self.report.mkdir(parents=True, exist_ok=False)
        self.show = self.report / 'private.mixer.json'
        self.session = None
        self.sequence = 0
        self.replies = queue.Queue()

    def __enter__(self):
        env = dict(os.environ, VIDEO_MIXER_DATA_DIR=str(self.report / 'profile'),
                   LOCALAPPDATA=str(self.report / 'local'), DESKTOP_STUDIO_EXECUTABLE=str(self.exe),
                   DESKTOP_STUDIO_DISCOVERY=str(self.report / 'offline.json'))
        self.server = subprocess.Popen([self.exe, '--studio-mcp'], env=env,
                                       stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                       stderr=subprocess.DEVNULL, creationflags=subprocess.CREATE_NO_WINDOW)

        def read():
            for line in self.server.stdout:
                self.replies.put(line)
            self.replies.put(None)

        threading.Thread(target=read, daemon=True).start()
        try:
            self.rpc('initialize', protocolVersion='2025-11-25', capabilities={},
                     clientInfo={'name': 'Desktop Studio QA', 'version': '1'})
            self.rpc('notifications/initialized')
            return self
        except BaseException:
            self.close()
            raise

    def rpc(self, method, **params):
        self.sequence += 1
        message = dict(jsonrpc='2.0', method=method, params=params)
        if not method.startswith('notifications/'):
            message['id'] = self.sequence
        self.server.stdin.write((json.dumps(message) + '\n').encode())
        self.server.stdin.flush()
        if 'id' not in message:
            return
        line = self.replies.get(timeout=45)
        assert line, f'MCP process exited during {method}'
        response = json.loads(line)
        assert response.get('id') == self.sequence and 'result' in response, method
        return response['result']

    def tool(self, operation, **fields):
        name = 'desktop_studio_' + operation.replace('.', '_')
        return self.rpc('tools/call', name=name, arguments=fields)

    def call(self, operation, **fields):
        response = self.tool(operation, **fields)
        assert not response.get('isError'), (operation, response['content'][0]['text'])
        return response['structuredContent']

    def launch(self, state='headless'):
        assert not self.session
        options = {} if state == 'headless' else {'windowState': state}
        self.session = self.call('launch', show=str(self.show), **options)
        self.process = psutil.Process(self.session['pid'])
        assert self.session['headless'] == (state == 'headless')
        return self.session

    def screenshot(self, target, width, **options):
        time.sleep(.24)  # The app limits snapshots to one per 200 ms.
        result = self.tool('screenshot', target=target, max_width=width, **options)
        assert not result.get('isError'), result['content'][0].get('text')
        image, = result['content']
        assert image['type'] == 'image' and image['mimeType'] == 'image/png'
        with Image.open(io.BytesIO(base64.b64decode(image['data'], validate=True))) as picture:
            assert picture.format == 'PNG' and picture.width <= width
            return picture.convert('RGB')

    def close(self):
        try:
            if self.session:
                self.call('quit')
                self.process.wait(25)
                self.session = None
        finally:
            self.server.stdin.close()
            self.server.wait(10)
            self.server.stdout.close()

    def __exit__(self, *exc):
        self.close()
