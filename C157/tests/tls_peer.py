"""TLS loopback. Device network interface is replaced with a Python TLS client.
Desktop endpoint and the SDL application protocol are unmodified."""
import os,sys,secrets,socket,ssl,subprocess,threading,time,queue,contextlib
from pathlib import Path
root=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(root))
import orbit
os.chdir(root)
key=secrets.token_bytes(32)
link=orbit.Link()
srv=orbit.BoardServer('127.0.0.1',key,link,port=0)
http=orbit.dashboard(link,port=0)
url='http://'+http.host+'/'
for s in (srv,http):threading.Thread(target=s.serve_forever,daemon=True).start()
def client(k):
    return orbit.context(k,server=False).wrap_socket(socket.create_connection(srv.server_address,3))
with contextlib.redirect_stdout(sys.stderr):
    try:
        bad=client(secrets.token_bytes(32));bad.close()
        raise AssertionError('wrong PSK accepted')
    except (ssl.SSLError,ConnectionError):print('PASS 错误配对密钥被拒绝')
env={**os.environ,'ORBIT_WIFI':'1'}
app=subprocess.Popen(['sim/orbit-sim'],env=env,stdin=subprocess.PIPE,stdout=subprocess.PIPE)
q=queue.Queue()
def read():
    with open('evidence/wifi-native.log','wb') as f:
        for line in app.stdout:
            f.write(line);f.flush()
            if line.startswith(b'ORBIT '):q.put(line)
threading.Thread(target=read,daemon=True).start()
stop=threading.Event()
def tunnel():
    with client(key) as conn:
        print('PASS',conn.version(),conn.cipher()[0],flush=True)
        conn.settimeout(.025)
        while app.poll() is None and not stop.is_set():
            while not q.empty():conn.sendall(q.get_nowait())
            try:data=conn.recv(512)
            except socket.timeout:continue
            if not data:return
            app.stdin.write(data);app.stdin.flush()
print('URL',url,flush=True)
t=None
try:
    for cmd in sys.stdin:
        if cmd.strip()=='on':
            stop.clear();t=threading.Thread(target=tunnel,daemon=True);t.start()
        elif cmd.strip()=='off':
            stop.set();t.join(2)
        elif cmd.strip()=='quit':break
finally:
    stop.set()
    if app.poll() is None:
        try:app.wait(timeout=2)
        except subprocess.TimeoutExpired:app.terminate();app.wait(timeout=3)
    srv.shutdown();http.shutdown()
