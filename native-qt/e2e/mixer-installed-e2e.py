"""Install into a new private QA directory, exercise CLI/MCP/recording, uninstall.

Refuses to replace an existing installation or Start menu shortcuts. The report
must be inside native-qt/e2e/reports; no user shows or recordings are removed.
"""
from pathlib import Path
import os,json,subprocess,time,hashlib,zipfile,winreg,urllib.request,psutil,argparse,re
parser=argparse.ArgumentParser();parser.add_argument('--report',required=True);parser.add_argument('--package',default='dist/desktop-studio-portable');parser.add_argument('--archive');parser.add_argument('--setup');parser.add_argument('--chat',action='store_true');args=parser.parse_args()
base=Path(args.report).resolve();base.mkdir(parents=True,exist_ok=True)
version=re.search(r'project\(video-mixer-native-qt VERSION ([0-9.]+)',Path('CMakeLists.txt').read_text()).group(1)
dest=base/'app';workspace=Path.cwd().resolve()
assert dest.is_relative_to(workspace/'e2e/reports') and not dest.exists()
try:
 with winreg.OpenKey(winreg.HKEY_CURRENT_USER,r'Software\VideoMixer') as k:raise RuntimeError('An existing installation must not be replaced by this test')
except FileNotFoundError:pass
shortcuts=Path(os.environ['APPDATA'])/'Microsoft/Windows/Start Menu/Programs/Desktop Studio';assert not shortcuts.exists()
assert not (shortcuts.parent/'Video Mixer').exists()
setup=Path(args.setup or f'dist/desktop-studio-{version}-setup.exe').resolve();package=Path(args.package).resolve()
os.environ['VIDEO_MIXER_DATA_DIR']=str(base/'profile')
def run(argv,**opts):return subprocess.run([str(a) for a in argv],capture_output=True,creationflags=subprocess.CREATE_NO_WINDOW,**opts)
def wait(fn):
 for _ in range(100):
  if fn():return
  time.sleep(.2)
 raise AssertionError('Timed out')

def installer_registered():
 try:
  with winreg.OpenKey(winreg.HKEY_CURRENT_USER,r'Software\VideoMixer'):return True
 except FileNotFoundError:return False
target=None;results={}
try:
 installed=run([setup,'/S','/D='+str(dest)],timeout=120);assert installed.returncode==0,installed.stderr
 probe=json.dumps({'jsonrpc':'2.0','id':1,'method':'server/discover','params':{'_meta':{'io.modelcontextprotocol/protocolVersion':'2026-07-28'}}})
 reply=run([dest/'desktop-studio.exe','--studio-mcp'],input=(probe+'\n').encode(),timeout=10)
 assert reply.returncode==0 and 'tools' in json.loads(reply.stdout)['result']['capabilities'],reply.stderr
 assert (dest/'tools/mcp/studio-mcp.mjs').is_file()
 executable_hash=hashlib.sha256((dest/'desktop-studio.exe').read_bytes()).hexdigest()
 assert executable_hash==hashlib.sha256((package/'desktop-studio.exe').read_bytes()).hexdigest()
 with zipfile.ZipFile(args.archive or f'dist/desktop-studio-{version}-windows-x64.zip') as z:
  assert hashlib.sha256(z.read(package.name+'/desktop-studio.exe')).hexdigest()==executable_hash
 if args.chat:
  stale=dest/'ssn/obsolete-qa-file.js';stale.write_text('// obsolete asset')
  upgraded=run([setup,'/S','/D='+str(dest)],timeout=120);assert upgraded.returncode==0,upgraded.stderr
  assert not stale.exists(),'Upgrade retained a stale chat asset'
  integrity=run(['node','tools/chat-pack-integrity-e2e.mjs',dest/'desktop-studio.exe',base/'integrity'],text=True,encoding='utf-8',timeout=100)
  (base/'integrity.log').write_text(integrity.stdout+integrity.stderr,encoding='utf-8')
  assert integrity.returncode==0,integrity.stdout+integrity.stderr
  chat_run=run(['node','tools/chat-review-e2e.mjs','--exe',dest/'desktop-studio.exe','--out',base/'chat'],text=True,encoding='utf-8',timeout=180)
  (base/'chat-workflow.log').write_text(chat_run.stdout+chat_run.stderr,encoding='utf-8')
  assert chat_run.returncode==0,chat_run.stdout+chat_run.stderr
 cli=dest/'tools/mcp/studio-cli.mjs'
 result=run(['node',cli,'launch','--headless','--show',base/'installed.mixer.json'],text=True,encoding='utf-8',timeout=50);assert result.returncode==0,result.stderr;target=json.loads(result.stdout)
 proc=psutil.Process(target['pid'])
 d=json.loads(Path(target['discovery']).read_text())
 def api(route,body=None):
  request=urllib.request.Request(d['base_url']+route,data=json.dumps(body).encode() if body is not None else None,headers={'Authorization':'Bearer '+d['token'],'Content-Type':'application/json'})
  with urllib.request.urlopen(request,timeout=15) as response:return json.load(response)
 state=api('/studio/state')
 assert state['headless']
 playback=any(d['id']=='default' and d['available'] for d in state['monitor']['devices'])
 mcp=run(['node','tools/mcp/studio-packaged-e2e.mjs',dest,target['discovery'],base,int(playback)],text=True,encoding='utf-8',timeout=60);assert mcp.returncode==0,mcp.stderr
 from PIL import Image
 with Image.open(base/'mcp-program.png') as picture:
  assert picture.height>picture.width and picture.convert('RGB').getpixel((picture.width//2,picture.height//2))==(18,52,208)
 clip=base/'motion.mp4';generated=run([package/'ffmpeg/bin/ffmpeg.exe','-v','error','-y','-f','lavfi','-i','testsrc2=size=640x360:rate=30','-t','8','-c:v','libopenh264',clip],timeout=30);assert generated.returncode==0,generated.stderr
 api('/studio/command',{'command':'source.add','kind':'media','name':'Installed motion','locator':str(clip)});time.sleep(2)
 rec=base/'installed.mkv';api('/studio/command',{'command':'record.start','path':str(rec)});wait(lambda:api('/studio/state')['recording']['status'].startswith('Recording:'))
 snapshots=[]
 for _ in range(12):
  picture=api('/studio/screenshot',{'target':'program','max_width':160});assert picture['height']>picture['width'];snapshots.append(picture['data']);time.sleep(.25)
 assert len(set(snapshots))>=8,'Live screenshots did not follow the moving input'
 descendants=proc.children(recursive=True)
 api('/commands',{'command':'quit'});proc.wait(timeout=25);target=None
 wait(lambda:all(not p.is_running() for p in descendants))
 decoded=run([package/'ffmpeg/bin/ffmpeg.exe','-v','error','-i',rec,'-fps_mode','passthrough','-enc_time_base','1:1000000','-f','null','-'],timeout=30)
 assert decoded.returncode==0 and not decoded.stderr,decoded.stderr
 cadence=run([package/'ffmpeg/bin/ffmpeg.exe','-v','info','-copyts','-i',rec,'-an','-vf','showinfo','-f','null','-'],text=True,encoding='utf-8',timeout=30);assert cadence.returncode==0,cadence.stderr
 pts=[float(x) for x in re.findall(r'\bn:\s*\d+\s+pts:\s*\S+\s+pts_time:([-\d.e+]+)',cadence.stderr)];gaps=[b-a for a,b in zip(pts,pts[1:])]
 assert len(pts)>75 and max(gaps)<.07,(len(pts),max(gaps))
 results={'installedCliAndMcp':True,'portraitLiveScreenshots':len(set(snapshots)),'recordingDecoded':True,'maxFrameGapMsDuringScreenshots':max(gaps)*1000,'noOwnedDescendants':True,'portableZipInstalledExeMatch':True,'executableSha256':executable_hash}
finally:
 if target:
  try:
   d=json.loads(Path(target['discovery']).read_text());request=urllib.request.Request(d['base_url']+'/commands',data=b'{"command":"quit"}',headers={'Authorization':'Bearer '+d['token'],'Content-Type':'application/json'});urllib.request.urlopen(request,timeout=10).close();psutil.Process(target['pid']).wait(timeout=25)
  except Exception:pass
 # Delete only through the owned uninstaller, after checking the resolved target.
 assert dest.resolve().is_relative_to(workspace/'e2e/reports')
 if (dest/'uninstall.exe').exists():
  uninstall=run([dest/'uninstall.exe','/S'],timeout=90);assert uninstall.returncode==0
  # NSIS relaunches a temporary uninstaller. Its parent can return while the
  # final shortcuts and registry entries are still being removed.
  wait(lambda:not (dest/'desktop-studio.exe').exists() and not (dest/'tools/mcp').exists()
       and not shortcuts.exists() and not installer_registered())
  results['uninstallRemovedAutomation']=True
  assert not shortcuts.exists()
  try:
   with winreg.OpenKey(winreg.HKEY_CURRENT_USER,r'Software\VideoMixer') as k:raise AssertionError('Installer registration remains')
  except FileNotFoundError:pass
 (base/'installed-results.json').write_text(json.dumps(results,indent=2))
print(json.dumps(results,indent=2))
