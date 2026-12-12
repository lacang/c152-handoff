"""Record the unmodified simulator window, plus the desktop mouse pointer."""
import os,time,signal
from pathlib import Path
from subprocess import Popen,DEVNULL
os.chdir(Path(__file__).resolve().parents[1])
p=Popen(['sim/orbit-sim'],stdin=DEVNULL,stdout=DEVNULL)
video=None
try:
 import window as w
 o=w.root.translate_coords(w.w,0,0)
 w.move(318,174);time.sleep(.4)
 video=Popen(['ffmpeg','-loglevel','error','-f','x11grab','-framerate','24','-video_size','480x480','-draw_mouse','1','-i',os.environ['DISPLAY']+f'+{o.x},{o.y}','-c:v','libx264','-preset','veryfast','-pix_fmt','yuv420p','-crf','16','-movflags','+faststart','-y','evidence/Orbit-M5.mp4'])
 def tap(x,y,delay=1,hold=.16,to=None):
  w.move(x,y);time.sleep(.18);w.touch(x,y,hold,to);time.sleep(delay)
 time.sleep(1.75)
 tap(112,277,1.55)
 tap(355,363,1.88)
 tap(117,432,2)
 tap(153,434,1.25)
 tap(418,84,.72);tap(195,147,1.12)
 tap(175,359,1.05);tap(363,432,.42)
 tap(329,433,1.4);tap(259,145,.93)
 tap(339,278,1.44)
 tap(40,33,.25);tap(239,436,1.06)
 tap(239,148,2.2,1.03)
 tap(102,360,.35);tap(64,434,1.8)
 video.send_signal(signal.SIGINT);video.wait(timeout=6)
 w.close();assert p.wait(timeout=5)==0
finally:
 if video and video.poll() is None:video.terminate()
 if p.poll() is None:p.terminate()
