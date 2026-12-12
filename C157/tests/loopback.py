"""Headless Chromium Web Serial adapter -> pyserial -> Linux PTY -> M5GFX SDL.
Speech results are synthetic. No physical USB or microphone is involved.
"""
from pathlib import Path
from subprocess import Popen,PIPE,STDOUT
from time import sleep
import os,json,serial,pty,threading
from playwright.sync_api import sync_playwright
os.chdir(Path(__file__).resolve().parents[1])
ev=Path('evidence')
log=ev/'loopback-native.log'
master,slave=pty.openpty()
uart=serial.Serial(os.ttyname(slave),115200,timeout=.15,write_timeout=1)
p=Popen(['sim/orbit-sim'],stdin=master,stdout=master,stderr=STDOUT)
os.close(master);os.close(slave)
packets=[]
def write_serial(line):
 assert all(s not in line for s in ['secret','检查音频','jsonl','核对设备','speech','正常'])
 packets.append(line.strip())
 uart.write(line.encode())
def read_uart():
 with log.open('wb') as file:
  while uart.is_open and p.poll() is None:
   try:row=uart.readline()
   except serial.SerialException:
    if closing.is_set():return
    raise
   if row:file.write(row);file.flush()
closing=threading.Event()
threading.Thread(target=read_uart,daemon=True).start()
previous=0
def pending():
 global previous
 if not log.exists():return ''
 cmds=[x for x in log.read_text().splitlines() if x.startswith('ORBIT ')]
 data=''.join(x+'\n' for x in cmds[previous:])
 previous=len(cmds)
 return data
def sent():
 return [s for s in packets if s.startswith('O2 ')][-1].split(' ',2)[2]
def report(label):
 print('PASS',label,flush=True)
def state(*keys):
 for i in range(40):
  page.wait_for_timeout(70)
  last=[x for x in log.read_text().splitlines() if x.startswith('page=')][-1]
  if all(k in last.split() for k in keys):
   report(' '.join(keys));return
 raise AssertionError((last,keys,packets[-3:]))
def transfer(expected):
 for _ in range(30):
  page.wait_for_timeout(60)
  if expected in log.read_text().splitlines():
   report('SDL -> browser   '+expected);return
 raise AssertionError(expected)
try:
 import window as w
 with sync_playwright() as pw:
  b=pw.chromium.launch(executable_path='/usr/bin/chromium',args=['--no-sandbox'])
  page=b.new_page(viewport={'width':1140,'height':830})
  page.set_default_timeout(3500)
  errors=[]
  page.on('pageerror',lambda e:errors.append(str(e)))
  page.expose_function('toNative',write_serial)
  page.expose_function('fromNative',pending)
  page.add_init_script("""
   let input;
   let mock={readable:new ReadableStream({start(controller){input=controller}}),
      writable:new WritableStream({write(buf){return toNative(new TextDecoder().decode(buf))}}),
      open:async()=>{},close:async()=>{}};
   Object.defineProperty(navigator,'serial',{value:{requestPort:async()=>mock}});
   setInterval(async()=>{const msg=await fromNative();if(msg&&input.desiredSize!==null)input.enqueue(new TextEncoder().encode(msg))},40);
   window.listenCount=0;window.spoken=[];
   Object.defineProperty(window,'speechSynthesis',{value:{cancel(){},speak(u){spoken.push(u.text)}}});
   window.SpeechRecognition=class{start(){listenCount++;this.onresult({results:[[{transcript:'有哪些异常'}]]});this.onend()}abort(){}};
  """)
  page.route('http://localhost/orbit',lambda r:r.fulfill(path='bridge/Orbit.html',content_type='text/html'))
  page.goto('http://localhost/orbit')
  E=page.evaluate
  def hit(a):page.locator('[data-do="'+a+'"]').first.click()
  page.click('.hero');hit('change');assert E("jobs[0].s==='paused'")
  hit('change');hit('confirmStop');hit('stopTask');assert E("jobs[0].s==='stopped'")
  hit('retryTask');assert E("jobs[0].s==='run'&&done(jobs[0])===0")
  hit('close');report('浏览器暂停、继续、确认取消、重新启动')
  bb=page.locator('.mini').first.bounding_box()
  page.mouse.move(bb['x']+48,bb['y']+44);page.mouse.down();page.wait_for_timeout(565);page.mouse.up()
  assert E('focusID===1')
  report('浏览器长按置顶')
  hit('usb');hit('usbOn');page.wait_for_function("!!cable")
  page.wait_for_function("cable?.ready");assert packets and all(m.startswith("H1 ") for m in packets)
  report('演示数据不会覆盖设备')
  hit('close')
  start={'type':'turn.started'}
  plan={'type':'item.updated','item':{'type':'todo_list','items':[{'text':'核对设备心跳','completed':True},{'text':'检查音频上行队列','completed':False}]}}
  command={'type':'item.started','item':{'type':'command_execution','id':'1','command':'secret'}}
  arr=['\n'.join(map(json.dumps,[start,plan,command])),'\n'.join(map(json.dumps,[start,{'type':'turn.failed'}]))]
  E("""async inputs=>{
     window.files=inputs;
     await follow(inputs.map((data,i)=>({getFile:async()=>new File([files[i]],['排查音频重连','同步运行记录'][i]+'.jsonl',{lastModified:1})})))
   }""",arr)
  state('live=1','snap=0','lost=0','total=2','step=1','failed=1')
  page.wait_for_function('cable.acked');assert sent()=='2 0,1,2,1,2 3,0,0,0,9',packets
  report('串口任务只发送数字摘要   '+sent())
  w.snap(ev/'13-loopback')
  page.screenshot(path=str(ev/'browser.png'))
  w.touch(118,266);w.touch(356,357);transfer('ORBIT 4 1')
  page.wait_for_function("modal==='task'&&detailID===1")
  page.wait_for_function("cable!==null");page.wait_for_timeout(170)
  assert 'D1 OK' in packets
  assert '设备 02' in page.locator('#sheet').inner_text()
  report('从设备第二张卡片打开电脑上对应的任务详情')
  page.screenshot(path=str(ev/'inspect.png'));w.snap(ev/'14-inspect')
  hit('close');w.touch(33,36)
  w.touch(242,433);w.touch(240,150,.56)
  transfer('ORBIT 0 0')
  state('mic=0')
  assert E('listenCount===0')
  report('未授权时不启动麦克风')
  hit('usb');hit('usbMic');hit('close')
  w.touch(240,150,.56);transfer('ORBIT 0 0')
  state('mic=3','answer=3')
  assert E('listenCount===1&&spoken.length===1&&spoken[0].includes("1 项任务异常")')
  report('使用模拟识别结果筛选异常，检查朗读内容')
  w.touch(351,360);transfer('ORBIT 2 0');state('page=任务队列','filter=3')
  plan['item']['items'][1]['completed']=True
  E("chunk=>{files[0]+=chunk}",'\n'+json.dumps(plan)+'\n'+json.dumps({'type':'turn.completed'}))
  state('step=2','running=0','failed=1')
  assert sent()=='2 2,2,2,1,8 3,0,0,0,9'
  report('轮询文件追加事件，设备显示完成')
  hit('usb');hit('usbOff');state('lost=1')
  assert not errors,errors
  assert E('!cable&&!remoteMic')
  report('断开串口、撤销会话')
  b.close()
 closing.set();w.close()
 assert p.wait(timeout=5)==0
finally:
 closing.set()
 if p.poll() is None:p.terminate();p.wait(timeout=5)
 uart.close()
