"""Run the M5GFX SDL example entry with a real SDL window and XTEST events."""
from pathlib import Path
from subprocess import Popen, PIPE, STDOUT
from time import sleep
import os
from PIL import Image
os.chdir(Path(__file__).resolve().parents[1])
ev=Path('evidence')
ev.mkdir(exist_ok=True)
out=ev/'native.log'
report=(ev/'sdl-results.txt').open('w',encoding='utf-8')
log=out.open('w')
p=Popen(['sim/orbit-sim'],stdin=PIPE,stdout=log,stderr=STDOUT)
n=0
def passed(label):
 global n
 n+=1
 line=f'PASS {n:02}  {label}'
 print(line,flush=True);print(line,file=report,flush=True)
def lines():
 return out.read_text().splitlines()
def check(label,**want):
 for _ in range(18):
  raw=next((r for r in reversed(lines()) if r.startswith('page=')), '')
  state=dict(x.split('=',1) for x in raw.split())
  if all(state.get(k)==str(v) for k,v in want.items()):
   passed(label+'   '+' '.join(f'{k}={v}' for k,v in want.items()))
   return state
  sleep(.055)
 raise AssertionError((label,want,raw))
def send(msg):
 p.stdin.write((msg+'\n').encode());p.stdin.flush();sleep(.15)
def expect(msg):
 assert msg in lines(),msg
 passed('返回 '+msg)
def capture(name):
 w.snap(ev/name)
 im=Image.open(ev/(name+'.png'))
 assert im.size==(480,480)
 # Tiny increments at the upper left must not cause RGB565 channel bleed.
 for x in range(30):
  r,g,b=im.getpixel((x,0))
  assert 7<=r<=18 and 30<=g<=41 and 72<=b<=84,(r,g,b)
try:
 import window as w
 t=w.touch
 sleep(.35)
 assert 'Panel_sdl | driver=x11 | 480x480' in lines()[0]
 check('模拟器启动',page='工作台',step=3,total=7,running=2,waiting=1,failed=1)
 capture('01-home');passed('480x480 窗口及左上角色值')
 t(110,270,.60);check('长按副卡置顶',pin=1,page='工作台')
 t(200,145);check('打开主任务',page='任务详情',selected=1,status='待确认')
 capture('02-decision')
 t(342,364);check('选择长时间聆听',status='执行中',step=2,waiting=0,running=3)
 t(117,364);check('暂停单项',status='已暂停',running=2)
 t(117,364);check('继续单项',status='执行中',running=3)
 t(352,364);check('取消前二次确认',page='确认取消')
 capture('03-confirm')
 t(126,331);check('保留任务',page='任务详情',status='执行中')
 t(352,364);t(344,335);check('停止单项',page='任务详情',status='已取消',running=2)
 t(238,365);check('从头重启',step=0,running=3)
 t(35,35);t(154,435);check('进入任务队列',page='任务队列',offset=0)
 capture('04-queue')
 t(250,321,to=(250,148));check('向上翻页',offset=4)
 t(250,148,to=(250,321));check('向下翻页',offset=0)
 t(421,86);check('异常筛选',filter=3,failed=1)
 t(204,145);check('打开异常任务',selected=3,status='异常')
 capture('05-fail')
 t(148,363);check('从失败处重试',failed=0,running=4)
 t(343,430);check('筛选结果清空',page='任务队列',filter=3)
 t(64,84);t(188,144,.57);check('长按队列置顶',pin=0,page='工作台')
 t(119,361);check('首页筛选',page='任务队列',filter=0)
 t(397,234,to=(100,230));check('左滑切换',page='语音助手')
 t(240,146);check('短按不开麦',mic=0)
 t(240,191,.54,to=(240,82));check('上滑撤回',mic=0,running=4)
 w.move(239,147);w.d.xtest_fake_input(w.X.ButtonPress,1);w.d.sync();sleep(.6)
 check('长按声球',mic=1)
 w.d.xtest_fake_input(w.X.ButtonRelease,1);w.d.sync()
 check('松开查询',mic=2)
 check('演示回复',mic=3)
 capture('06-voice')
 t(100,352);check('打断不终止任务',mic=0,running=4)
 t(355,355);check('查看待确认事项',page='任务队列',filter=1)
 t(325,435);check('分析页面',page='运行分析',range=15)
 capture('07-analytics')
 for v in [30,60,15]:
  t(202,138);check('切换统计周期',range=v)
 t(347,277);check('打开动态记录',page='动态记录',history=0)
 capture('08-history')
 t(345,448);check('翻页查看历史',history=5)
 t(126,104);check('事件定位任务',page='任务详情')
 t(61,168,to=(245,175));check('右滑返回保留页码',page='动态记录',history=5)
 t(44,34);t(416,435);check('控制中心',page='控制中心')
 t(111,145);t(102,222);check('静音并暂停演示时钟',muted=1,frozen=1)
 capture('09-control')
 t(192,357);check('重置演示',page='工作台',step=3,frozen=0,waiting=1,failed=1)
 t(113,271);t(116,363);check('选择短句分支',status='执行中',waiting=0)
 t(44,33);t(114,271,.54);check('等待计划自动推进',pin=1,step=2)
 send('O1 1 0,7,4,0,0\nO1 1 0,1,1,1,2 junk\nO1 1 0,1,1,1,2'+'x'*512)
 check('拒绝越界、尾随数据和超长帧',live=0,step=2)
 for i in range(17):
  if 'step=3' in lines()[-1]:break
  sleep(1)
 check('内部时钟推进并完成任务',pin=1,step=3)
 live='O1 2 0,2,5,8,2 2,3,3,5,8'
 send(live);check('从标准输入注入同步协议帧',page='工作台',live=1,lost=0,total=2,step=2,events=2)
 capture('10-sync')
 send(live);check('相同心跳去重',events=2)
 t(180,144);check('电脑任务只读详情',page='任务详情',selected=0)
 t(110,363);check('只读任务不触发暂停',page='运行分析',running=1)
 t(241,435);t(240,145,.57);check('静音查询电脑',mic=2);expect('ORBIT 3 0')
 send('V1 FAIL');check('识别异常查询',mic=3,answer=3)
 t(355,353);check('查询结果定位异常列表',filter=3,page='任务队列')
 send(live)
 t(418,431);t(231,155);check('打开电脑播报',muted=0)
 t(240,428);t(240,151,.56);expect('ORBIT 0 0')
 send('V1 OK');check('电脑返回进度',mic=3)
 t(103,355);expect('ORBIT 2 0')
 t(103,355);expect('ORBIT 1 0')
 t(103,355);t(240,151,.56);send('V1 NO');check('识别失败恢复',mic=0)
 t(65,432);send(live);sleep(5.8)
 check('心跳超时保留最后状态',step=2,lost=1,live=1,total=2)
 sleep(1.6);capture('11-offline')
 send(live.replace('0,2,5,8','0,4,5,11'));check('恢复并刷新计划',lost=0,step=4)
 send('O1 RESET\nS1 1 0,0,0,8,2');check('快照模式和无进度任务',total=1,snap=1,step=0,events=1)
 capture('12-snapshot')
 send('O1 OFF');check('主动停止同步',lost=1)
 t(413,434);t(222,356);check('回到演示',live=0,lost=0,total=7,page='工作台')
 w.close();assert p.wait(timeout=5)==0
 passed('SDL 窗口正常退出')
 print(f'{n} checks passed / 12 captured SDL frames',file=report)
finally:
 if p.poll() is None:
  p.terminate();p.wait(timeout=4)
 report.close();log.close()
