from playwright.sync_api import sync_playwright
import json
from pathlib import Path
def jsonl(arr):return ('\n'.join(json.dumps(e) for e in arr)+'\n').encode()
def file(name,arr):return {'name':name+'.jsonl','mimeType':'application/json','buffer':jsonl(arr)}
with sync_playwright() as p:
 b=p.chromium.launch(executable_path='/usr/bin/chromium',args=['--no-sandbox'])
 page=b.new_page(viewport={'width':1080,'height':720})
 page.set_default_timeout(3000)
 errors=[]
 page.on('pageerror',lambda e:errors.append(str(e)))
 page.route('http://localhost/desk',lambda r:r.fulfill(path='bridge/Orbit.html',content_type='text/html'))
 page.goto('http://localhost/desk')
 C=page.click;E=page.evaluate;L=page.locator
 def hit(k):C('[data-do="'+k+'"]')
 def tab(k):C('#dock [data-do="'+k+'"]')
 assert E("count('run')==2&&count('wait')==1&&count('done')==6")
 C('.stats .wait')
 assert L('.compact').count()==1
 C('.compact');hit('short');assert E("count('wait')==0&&count('run')==3")
 tab('home');C('.mini');C('[data-do^="pin:"]');assert E("focusID!=0")
 hit('compact');assert not L('#side').is_visible();hit('compact')
 tab('settings');hit('pause')
 assert E('!simOn')
 hit('reset');E('for(let i=0;i<62;i++)tick()');assert E("count('done')==8")
 tab('voice');C('#view .orb');assert L('#sheet').is_visible();hit('close')
 start={'type':'turn.started'}
 plan={'type':'item.updated','item':{'type':'todo_list','items':[{'text':'check','completed':True},{'text':'fix','completed':False}]}}
 cmd={'type':'item.started','item':{'type':'command_execution','id':'1','command':'do not show'}}
 end={'type':'turn.completed','usage':{'input_tokens':220,'output_tokens':31}}
 text={'type':'item.completed','item':{'type':'agent_message','text':'<img src=x onerror=alert(1)>'}}
 page.set_input_files('#file',file('设备状态',[start,plan,cmd,dict(cmd,type='item.completed'),text]))
 page.wait_for_function("!demo&&jobs[0].calls===1")
 assert E("percentage(focus())==50 && jobs.length===1")
 L('#device').screenshot(path='evidence/browser-one.png')
 C('.hero');assert L('#sheet img').count()==0;hit('close')
 page.set_input_files('#file',[file('控制器',[start,plan,cmd]),file('修复缓存',[start,end]),file('网络排查',[start,{'type':'turn.failed'}])])
 page.wait_for_function("jobs.length===3 && count('fail')===1")
 tab('chart');assert '220' in L('#view').inner_text()
 tab('home');C('.stats .fail');assert L('.compact').count()==1
 E("""async()=>{let arr=['{"type":"turn.started"}'];window.append=()=>arr.push('{"type":"turn.completed"}');await follow([{getFile:async()=>new File([arr.join('\\n')],'live.jsonl')}])}""")
 assert E("jobs[0].s==='run'&&percentage(jobs[0])===null")
 E('append()')
 page.wait_for_function("jobs[0].s==='done'")
 for w in [320,390,600,950,1200]:
  page.set_viewport_size({'width':w,'height':720})
  page.wait_for_timeout(150)
  print(w,E("document.documentElement.scrollWidth"),E("document.querySelector('#frame').offsetWidth"))
  for tabname in ['home','tasks','chart','settings','voice']:
   E("nav('"+tabname+"')")
   assert E('document.documentElement.scrollWidth <= innerWidth'),(w,tabname)
   assert E('document.querySelector("#view").scrollWidth<=480'),(w,tabname)
 print('OK — dashboard, queue, detail, simulated confirmation, voice dialog, multi-JSONL, usage, escaping, file append, five viewport widths.', errors)
 assert not errors
 b.close()
