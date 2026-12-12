"""Extract just M5Stack's two matching radio drivers. Run before idf.py build."""
import hashlib,shutil,sys,tarfile,tempfile,urllib.request
from pathlib import Path
repo='M5CoreP4X-UserDemo'
commit='2bd4c4435ccb2d9deebe5783bf3b4fb3aed80923'
url=f'https://codeload.github.com/m5stack/{repo}/tar.gz/{commit}'
expected='6ededb4064dfc16372be851a75e0e8202d387a4c4ca286a5b44240e58fc2ae8f'
target=Path(__file__).resolve().parents[1]/'deps'
target.mkdir(exist_ok=True)
drivers=['esp-hosted-mcu','esp_wifi_remote']
with tempfile.TemporaryDirectory() as temp:
    tgz=Path(temp)/'official.tgz'
    if len(sys.argv)==2:tgz=Path(sys.argv[1])
    else:urllib.request.urlretrieve(url,tgz)
    if hashlib.sha256(tgz.read_bytes()).hexdigest()!=expected:
        sys.exit('Archive digest mismatch. Check the pinned official revision.')
    with tarfile.open(tgz,'r:gz') as archive:
        prefix=f'{repo}-{commit}/components/m5_corep4_component/third_party_component/'
        members=[m for m in archive if m.isfile() and any(m.name.startswith(prefix+d+'/') for d in drivers)]
        archive.extractall(temp,members=members,filter='data')
    for d in drivers:
        folder=Path(temp)/prefix/d
        if not (folder/'CMakeLists.txt').is_file():sys.exit('Driver not found: '+d)
        if not (target/d).exists():shutil.copytree(folder,target/d)
        print('Available:',target/d)
