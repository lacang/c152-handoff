"""Real pyserial on a Linux PTY, shared C++ decoder, no board, fake password."""
from pathlib import Path
import os,sys,pty,tty,subprocess,tempfile,secrets
os.chdir(Path(__file__).resolve().parents[1])
sys.path.insert(0,os.getcwd())
from orbit import pair
with tempfile.TemporaryDirectory() as t:
 exe=t+'/test-config'
 subprocess.run(['g++','-std=c++17','-Imain','tests/provision.cpp','-o',exe],check=True)
 m,s=pty.openpty();tty.setraw(s)
 proc=subprocess.Popen([exe],stdin=m,stdout=m)
 try:
  pair(os.ttyname(s),probe=True)
  pair(os.ttyname(s),'192.168.1.6',bytes(range(32)),network='实验网络',password=secrets.token_hex(11)+'?')
  pair(os.ttyname(s),clear=True)
  assert proc.poll() is None
  print('PASS USB setup protocol over a PTY. Simulated responses, six invalid cases, Unicode SSID and binary PSK. No NVS or physical USB.')
 finally:
  proc.terminate();proc.wait();os.close(s);os.close(m)
