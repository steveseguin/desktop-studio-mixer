// Real SDK client -> packaged desktop-studio.exe --studio-mcp -> isolated show.
// Usage: node studio-native-e2e.mjs <portable directory> <new report directory> [--tray]
import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdir, readFile, writeFile} from 'node:fs/promises';
import path from 'node:path';
import {setTimeout as delay} from 'node:timers/promises';
import {Client} from '@modelcontextprotocol/sdk/client/index.js';
import {StdioClientTransport} from '@modelcontextprotocol/sdk/client/stdio.js';

const [pkg, report] = process.argv.slice(2, 4).map(arg => path.resolve(arg));
const tray = process.argv[4] === '--tray';
assert(process.argv.length === 4 || (tray && process.argv.length === 5), 'Expected optional --tray');
assert(pkg && report, 'Supply the portable directory and a new report directory.');
await mkdir(report);
const file = name => path.join(report, name);
const executable = path.join(pkg, 'desktop-studio.exe');
const show = file('Private rehearsal – 測試.mixer.json');
const environment = {...process.env, VIDEO_MIXER_DATA_DIR: file('profile'), LOCALAPPDATA: file('local'),
  DESKTOP_STUDIO_DISCOVERY: file('offline.json'), DESKTOP_STUDIO_EXECUTABLE: executable};

// The SDK below negotiates via initialize. Exercise per-request negotiation
// on a fresh process as well, including a version mismatch and recovery.
function modernRequests(discovery) {
  const version = '2026-07-28';
  const request = (id, method, params = {}, protocol = version) => JSON.stringify({
    jsonrpc: '2.0', id, method, params: {...params, _meta: {
      'io.modelcontextprotocol/protocolVersion': protocol,
      'io.modelcontextprotocol/clientInfo': {name: 'studio-e2e', version: '1'},
      'io.modelcontextprotocol/clientCapabilities': {}
    }}
  });
  const input = [
    request(1, 'server/discover', {}, '2099-01-01'),
    request(2, 'server/discover'),
    request(3, 'tools/call', {name: 'desktop_studio_status', arguments: {}}),
    request(4, 'resources/read', {uri: 'studio://state'})
  ].join('\n') + '\n';
  const result = spawnSync(executable, ['--studio-mcp','--discovery',discovery],
    {input, env: environment, encoding: 'utf8', windowsHide: true, timeout: 15000});
  assert.equal(result.status, 0);
  const responses = result.stdout.trim().split('\n').map(line => JSON.parse(line));
  assert.deepEqual(responses.map(r => r.id), [1, 2, 3, 4]);
  const [unsupported, info, status, state] = responses;
  assert.equal(unsupported.error.code, -32022);
  assert(info.result.supportedVersions.includes(version));
  assert.equal(status.result.resultType, 'complete');
  assert.equal(state.result.ttlMs, 0);
  assert.equal(JSON.parse(state.result.contents[0].text).program, status.result.structuredContent.program);
}

async function connect(discovery) {
  const client = new Client({name: 'studio-native-e2e', version: '1.0'});
  const args = ['--studio-mcp'];
  if (discovery) args.push('--discovery', discovery);
  await client.connect(new StdioClientTransport({command: executable, args, env: environment, stderr: 'pipe'}));
  return client;
}
let client = await connect();
const raw = (name, args = {}) => client.callTool({name: 'desktop_studio_' + name, arguments: args});
async function call(name, args) {
  const r = await raw(name, args);
  assert(!r.isError, name + ': ' + r.content[0]?.text);
  return r.structuredContent;
}
const wait = condition => call('wait_for', {condition, timeoutMs: 20000});
async function resource(name) {
  const {contents} = await client.readResource({uri: 'studio://' + name});
  return JSON.parse(contents[0].text);
}
async function screenshot(target, name) {
  const result = await raw('screenshot', {target});
  assert(!result.isError && result.content[0].mimeType === 'image/png');
  await writeFile(file(name), Buffer.from(result.content[0].data, 'base64'));
}
function ffmpeg(...args) {
  const result = spawnSync(path.join(pkg, 'ffmpeg/bin/ffmpeg.exe'), ['-v','error','-xerror',...args],
    {windowsHide: true, timeout: 30000, maxBuffer: 8 * 1024 * 1024});
  assert.equal(result.status, 0, result.stderr?.toString() || result.error?.message);
  return result.stdout;
}
function checkSplit(filename, seek = []) {
  const pixels = ffmpeg(...seek, '-i', file(filename), '-frames:v','1','-vf','scale=16:8','-pix_fmt','rgb24','-f','rawvideo','-');
  const left = (4 * 16 + 4) * 3, right = left + 8 * 3;
  assert(pixels[left] > 155 && pixels[left + 2] < 90, filename + ' should have red on the left');
  assert(pixels[right + 2] > 155 && pixels[right] < 90, filename + ' should have blue on the right');
}
let session;
try {
  const offline = await call('capabilities');
  assert.equal(offline.connected, false);
  const {tools} = await client.listTools();
  const {commands} = await resource('schema');
  assert.deepEqual(Object.keys(commands).sort(), offline.commands.sort());
  for (const [command, schema] of Object.entries(commands)) {
    const tool = tools.find(t => t.name === 'desktop_studio_' + command.replaceAll('.', '_'));
    assert(tool, command);
    const {command: ignored, ...properties} = schema.properties;
    assert.deepEqual(tool.inputSchema.properties, properties);
    assert.deepEqual(tool.inputSchema.required, schema.required.filter(s => s !== 'command'));
    assert.equal(tool.inputSchema.additionalProperties, false);
  }
  const {prompts} = await client.listPrompts();
  assert(prompts.length >= 3);
  for (const {name} of prompts) assert((await client.getPrompt({name})).messages[0].content.text);
  const {resources} = await client.listResources();
  assert(resources.length >= 8);
  console.log('Offline tools, command schemas, prompts and resources verified', tools.length);
  const launch = tools.find(t => t.name === 'desktop_studio_launch');
  assert.deepEqual(launch.inputSchema.properties.windowState.enum, commands['window.set'].properties.state.enum);
  session = await call('launch', tray ? {show, windowState: 'tray'} : {show});
  assert.equal(session.headless, !tray);
  assert((await call('capabilities')).pid === session.pid);
  modernRequests(session.discovery);
  await call('workspace_set', {mode: 'studio'});
  const initial = await call('status');
  assert.equal(initial.window.state, tray ? 'tray' : 'headless');
  assert(!initial.window.active);
  const red = await call('source_add', {kind: 'color', name: 'Red', locator: '#d02020'});
  const blue = await call('source_add', {kind: 'color', name: 'Blue', locator: '#1122ee'});
  const data = JSON.stringify({obsScenes: ['MCP split'], layouts: [[
    {x: 0, y: 0, w: 50, h: 100}, {x: 50, y: 0, w: 50, h: 100}
  ]]});
  await writeFile(file('layout.json'), data);
  const preview = await call('layout_import', {data, previewOnly: true});
  assert.deepEqual(preview.slots, [1, 2]);
  assert(!preview.imported && preview.fits && preview.placeholders === 2);
  assert((await raw('layout_import', {data, sourceIds: [red.id, red.id]})).isError);
  assert.equal((await resource('scenes')).scenes.length, initial.scenes.length);
  const imported = await call('layout_import', {path: file('layout.json'), sourceIds: [red.id, blue.id]});
  assert(imported.imported && imported.placeholders === 0);
  const id = imported.scenes[0].id;
  await call('scene_select', {id});
  assert.equal((await resource('scenes')).program, initial.program);
  await screenshot('preview', 'staged.png');
  checkSplit('staged.png');
  await call('scene_take', {transition: 'cut'});
  assert.equal((await wait('transition.idle')).program, id);
  console.log('Preview validation, source mapping and take verified');
  await call('chat_practice_set', {enabled: true});
  await wait('chat.ready');
  const message = {chatname: 'Practice guest', chatmessage: 'Studio rehearsal ✓'};
  assert((await raw('chat_inject', {message: {chatname: 'Missing text'}})).isError);
  assert((await raw('chat_inject', {message: {...message, unknown: true}})).isError);
  await call('chat_inject', {message});
  let comment;
  for (let i = 0; i < 80 && !comment; ++i) {
    await delay(100);
    comment = (await call('chat_messages')).messages.find(m => m.chatmessage === message.chatmessage);
  }
  assert(comment?.id, 'The injected comment should arrive in the chat queue');
  await call('chat_show', {id: comment.id, style: 'bar'});
  await wait('chat.shown');
  await screenshot('program', 'comment.png');
  await call('chat_hide');
  await wait('chat.hidden');
  await call('chat_practice_set', {enabled: false});
  console.log('Practice chat injection, rendering and hide verified');

  const locator = file('tone.wav');
  ffmpeg('-f','lavfi','-i','sine=frequency=731:sample_rate=48000','-t','16',locator);
  const audio = await call('source_add', {name: 'Test music', kind: 'media', locator});
  await call('audio_set', {source: audio.id, followsScene: false});
  await call('voice_set', {source: audio.id, role: 'background', level: true, duck: true});
  const state = await call('status');
  assert(state.voice.duck && state.voice.level);
  assert.equal(state.sources.find(s => s.id === audio.id).voiceRole, 'background');
  for (const {uri} of resources) {
    const data = await resource(uri.slice('studio://'.length));
    assert(Object.keys(data).length, uri);
  }
  const recording = file('mix.mkv'), movie = file('mix.mp4');
  await call('record_start', {path: recording});
  await wait('recording.started');
  if (tray) await call('window_set', {state: 'minimized'});
  await client.close();
  await delay(2000);
  client = await connect(session.discovery);
  assert.equal((await call('capabilities')).pid, session.pid);
  assert((await resource('recording')).duration_ms > 1000);
  if (tray) {
    const {window} = await resource('state');
    assert.equal(window.state, 'minimized');
    assert(!window.active);
    await screenshot('program', 'minimized.png');
    checkSplit('minimized.png');
    await call('window_set', {state: 'tray'});
  }
  await call('record_stop');
  await wait('recording.idle');
  await call('record_export', {input: recording, path: movie});
  await wait('export.idle');
  for (const filename of ['mix.mkv', 'mix.mp4']) {
    ffmpeg('-i',file(filename),'-map','0','-fps_mode:v','passthrough','-enc_time_base:v','1:1000000','-f','null','-');
    checkSplit(filename, ['-ss','1']);
    const bytes = ffmpeg('-i',file(filename),'-map','0:a:0','-ar','48000','-ac','1','-f','f32le','-');
    const audio = new Float32Array(bytes.buffer, bytes.byteOffset, bytes.length / 4);
    assert(audio.length >= 48000);
    let crossings = 0, peak = 0;
    for (let i = 1; i < audio.length; ++i) {
      if (audio[i] > 0 && audio[i - 1] <= 0) ++crossings;
      peak = Math.max(peak, Math.abs(audio[i]));
    }
    const hz = crossings * 48000 / audio.length;
    assert(peak > 0.01 && Math.abs(hz - 731) < 75, filename + ' audio peak ' + peak + ' Hz ' + hz);
  }
  console.log('Reconnect while recording, MKV and MP4 video and tone verified');
  await call('output_configure', {protocol: 'file', url: file('program.mkv'), encoder: 'auto'});
  await call('output_start');
  await wait('output.live');
  await delay(2000);
  await call('output_stop');
  await wait('output.idle');
  checkSplit('program.mkv', ['-ss','1']);
  const final = await call('status');
  assert.equal(final.window.state, initial.window.state);
  assert(!final.window.active);
  console.log('Local Program output started, stopped and decoded');
} finally {
  if (session) {
    // Reconnect explicitly even if a prior client failed mid-recording.
    await client.close();
    client = await connect(session.discovery);
    if ((await call('capabilities')).pid === session.pid) await call('quit');
  }
  await client.close();
}
