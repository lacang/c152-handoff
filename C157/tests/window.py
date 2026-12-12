"""Automate a real X11 SDL window using XTEST, including its own touch mapping."""
import time
from Xlib import X,display,protocol,error
from Xlib.ext import xtest
from PIL import Image
d=display.Display()
root=d.screen().root
def find():
 for i in range(90):
  for w in root.query_tree().children:
   # SDL_CreateRenderer can replace the initial native handle on GL startup.
   try:
    if 'M5CoreP4X | Orbit' in str(w.get_wm_name()):
     time.sleep(.4)
     if w.get_attributes().map_state!=X.IsViewable:continue
     geo=w.get_geometry()
     assert (geo.width,geo.height)==(480,480)
     return w
   except (error.BadWindow,error.BadDrawable):
    continue
  time.sleep(.06)
 raise RuntimeError('SDL window missing')
w=find()
def snap(name):
 time.sleep(.13)
 data=w.get_image(0,0,480,480,X.ZPixmap,0xffffffff)
 im=Image.frombytes('RGB',(480,480),data.data,'raw','BGRX')
 im.save(str(name)+'.png')
 assert len(im.getcolors(240000))>100
def move(x,y):
 o=root.translate_coords(w,0,0)
 d.xtest_fake_input(X.MotionNotify,x=o.x+x,y=o.y+y)
 d.sync()
 time.sleep(.045)
def touch(x,y,hold=.09,to=None):
 move(x,y);d.xtest_fake_input(X.ButtonPress,1);d.sync()
 time.sleep(hold)
 if to:move(*to)
 d.xtest_fake_input(X.ButtonRelease,1);d.sync()
 time.sleep(.14)
def close():
 w.send_event(protocol.event.ClientMessage(window=w,client_type=d.intern_atom('WM_PROTOCOLS'),data=(32,[d.intern_atom('WM_DELETE_WINDOW'),0,0,0,0])))
 d.sync()
