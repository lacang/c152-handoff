"""Linux test. Set ORBIT_PYTHON to Python >=3.13 with ssl.HAS_PSK."""
import json,os,subprocess,time,urllib.request,urllib.error,signal
from pathlib import Path
from playwright.sync_api import sync_playwright
os.chdir(Path(__file__).resolve().parents[1])
ev=Path('evidence')
log=ev/'wifi-native.log'
testlog=(ev/'tls.log').open('w')
peer=subprocess.Popen([os.getenv('ORBIT_PYTHON','/usr/bin/python3'),'-u','tests/tls_peer.py'],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=testlog,text=True)
video=None
def command(s):
 peer.stdin.write(s+'\n');peer.stdin.flush()
def report(msg):print('PASS',msg,flush=True)
def check(**want):
 for i in range(65):
  page.wait_for_timeout(90)
  lines=[l for l in log.read_text().splitlines() if l.startswith('page=')]
  if not lines:continue
  last=dict(p.split('=') for p in lines[-1].split())
  if all(last.get(k)==str(v) for k,v in want.items()):
   report(str(want));return
 raise AssertionError((want,last,E('deviceText()'),errors))
try:
 for line in peer.stdout:
  if line.startswith('URL '):
   url=line.split()[1];break
 else:raise AssertionError('TLS server failed')
 def bad(path,data=None):
  try:
   urllib.request.urlopen(url+path,data,timeout=2)
   raise AssertionError('Expected access denied')
  except urllib.error.HTTPError as e:assert e.code in (403,404)
 bad('exchange',b'{}');bad('orbit.py')
 report('浏览器本地服务拒绝无授权写入与目录读取')
 import window as w
 with sync_playwright() as pw:
  b=pw.chromium.launch(executable_path='/usr/bin/chromium',args=['--no-sandbox'])
  page=b.new_page(viewport={'width':1130,'height':820})
  page.set_default_timeout(6000)
  errors=[];page.on('pageerror',lambda e:errors.append(str(e)))
  page.goto(url)
  E=page.evaluate;W=page.wait_for_function
  W("!!localToken&&!cable")
  if os.getenv('ORBIT_RECORD'):
   w.move(440,437)
   pos=w.root.translate_coords(w.w,0,0)
   video=subprocess.Popen(['ffmpeg','-loglevel','error','-f','x11grab','-framerate','20','-video_size','480x480','-draw_mouse','1','-i',os.environ['DISPLAY']+f'+{pos.x},{pos.y}','-c:v','libx264','-preset','veryfast','-pix_fmt','yuv420p','-crf','16','-movflags','+faststart','-y','evidence/WiFi.mp4'])
   page.wait_for_timeout(1300)
  w.snap(ev/'15-waiting')
  command('on')
  W("cable?.ready===true")
  assert E("deviceText()==='Wi-Fi 在线'&&!cable.acked")
  report('TLS 成功且固件握手通过，未导入时只显示在线')
  w.snap(ev/'15-network')
  if video:page.wait_for_timeout(1650)
  a=['{"type":"turn.started"}',json.dumps({'type':'item.updated','item':{'type':'todo_list','items':[{'text':'核对心跳','completed':True},{'text':'检查语音','completed':False}]}})]
  E("""async lines=>{window.sample=lines;
   await follow([{getFile:async()=>new File([sample.join('\\n')],'语音进度.jsonl',{lastModified:1})}])}""",a)
  W("cable?.acked===true")
  check(live=1,step=1,total=1,running=1)
  w.snap(ev/'16-wireless')
  page.screenshot(path=str(ev/'wifi-browser.png'))
  if video:page.wait_for_timeout(1600)
  w.touch(200,135)
  if video:page.wait_for_timeout(1250)
  w.touch(338,364)
  W("modal==='task'&&detailID===0")
  report('无线反向请求定位桌面详情')
  if video:page.wait_for_timeout(1500)
  E('closeSheet()');w.touch(40,34)
  E('jobs[0].observed=Date.now()-61000;tick()')
  check(status='待更新',running=0,lost=0)
  report('模拟文件静默超过 60 秒后，网络在线且任务状态待更新')
  if video:page.wait_for_timeout(1400)
  E("sample.push(JSON.stringify({type:'item.started',item:{type:'command_execution',id:'4'}}))")
  check(status='执行中',running=1)
  command('off');W("!cable")
  page.wait_for_timeout(5700);check(lost=1,step=1)
  report('断开 TLS 保留最后收到的任务')
  if video:page.wait_for_timeout(1900)
  command('on');W('cable?.ready&&cable?.acked')
  check(lost=0,step=1)
  report('自动重连、重新握手和刷新')
  if video:page.wait_for_timeout(1000)
  E("sample.push(JSON.stringify({type:'item.updated',item:{type:'todo_list',items:[{text:'核对心跳',completed:true},{text:'检查语音',completed:true}]}}), JSON.stringify({type:'turn.completed'}))")
  check(status='已完成',running=0)
  if video:
   page.wait_for_timeout(1650)
   video.send_signal(signal.SIGINT);video.wait(timeout=5)
  E("disconnect()");check(lost=1)
  assert not errors,errors
  report('暂停同步且浏览器无异常')
  b.close()
 w.close();command('quit');assert peer.wait(timeout=6)==0
 print(peer.stdout.read().strip())
finally:
 if video and video.poll() is None:video.terminate();video.wait(timeout=4)
 if peer.poll() is None:
  command('quit')
  try:peer.wait(timeout=6)
  except subprocess.TimeoutExpired:peer.terminate()
 testlog.close()
