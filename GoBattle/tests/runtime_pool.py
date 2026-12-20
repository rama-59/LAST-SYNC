"""Owned loopback only: three Go workers and three processes / nine real C++ runtimes."""
from pathlib import Path
import hashlib,json,os,secrets,shutil,socket,subprocess,time,urllib.request,uuid

root=Path(__file__).resolve().parents[2]
work=root/'TestOutput'/('pool-integration-'+uuid.uuid4().hex)
work.mkdir()
flags=getattr(subprocess,'CREATE_NO_WINDOW',0)
for folder in ['Maps','Models','Shaders','Sounds','UI']:
 shutil.copytree(root/'Data'/folder,work/'Data'/folder)
(work/'Data/Settings').mkdir()
shutil.copy2(root/'Data/Settings/PlayerBody.hksettings',work/'Data/Settings/PlayerBody.hksettings')
(work/'Data/Settings/ClientSettings.hksettings').write_text('HKCLIENT_SETTINGS 2\nselect_profile 2\nprofile 2\nlobby_url "tcp://127.0.0.1:1"\nserver_address "127.0.0.1"\nserver_port 1\nend_profile\n',encoding='utf-8')
(work/'Data/Settings/ClientProfile.hkprofile').write_text(f'HKCLIENT_PROFILE 1\nuser_id "{uuid.uuid4()}"\nuser_name "Synthetic"\n',encoding='utf-8')
(work/'GoBattle/server/testdata').mkdir(parents=True)
shutil.copy2(root/'GoBattle/server/testdata/Combat.hkmap',work/'GoBattle/server/testdata/Combat.hkmap')
shutil.copy2(root/'build-lobby/RuntimeTests/GoBattleClient.exe',work)

def free(kind):
 with socket.socket(socket.AF_INET,kind) as sock:
  sock.bind(('127.0.0.1',0));return sock.getsockname()[1]

# Reserve-check three adjacent ports; only newly spawned workers will use them.
while True:
 udp=free(socket.SOCK_DGRAM);reserved=[]
 if udp>65533:continue
 try:
  for port in range(udp,udp+3):
   sock=socket.socket(socket.AF_INET,socket.SOCK_DGRAM);reserved.append(sock);sock.bind(('127.0.0.1',port))
  break
 except OSError:pass
 finally:
  for sock in reserved:sock.close()
tcp=free(socket.SOCK_STREAM);admin=free(socket.SOCK_STREAM)
token=secrets.token_hex(32)
env=os.environ.copy();env['HK_LOBBY_ADMIN_TOKEN']=token
client_env=os.environ.copy();client_env.pop('HK_LOBBY_ADMIN_TOKEN',None)
opener=urllib.request.build_opener(urllib.request.ProxyHandler({}))

def request(path,body=None,target=None):
 headers={'Authorization':'Bearer '+token,'Content-Type':'application/json'}
 if target:headers.update({'X-HK-VM':target['vm_id'],'X-HK-Match':target['match_id']})
 data=None if body is None else json.dumps(body,separators=(',',':')).encode()
 with opener.open(urllib.request.Request(f'http://127.0.0.1:{admin}'+path,data=data,headers=headers),timeout=5) as response:return json.load(response)

owner=None;clients=[];logs=[]
try:
 output=(work/'lobby.log').open('wb');logs.append(output)
 command=[str(root/'GoBattle/bin/local-lobby/hklobby.exe'),'-listen=',f'-tcp-listen=127.0.0.1:{tcp}',f'-admin-listen=127.0.0.1:{admin}',f'-chat-log={work/"chat.jsonl"}',f'-admin-audit={work/"audit.jsonl"}',f'-worker={root/"GoBattle/bin/controller/gobattle.exe"}',f'-worker-dir={work}',f'-base-port={udp}','-workers=3','-threshold=3','-capacity=3','-load=10ms','-worker-arg=--lobby-managed','-worker-arg=--port={port}','-worker-arg=-map=GoBattle/server/testdata/Combat.hkmap']
 owner=subprocess.Popen(command,cwd=work,env=env,stdout=output,stderr=subprocess.STDOUT,creationflags=flags)
 time.sleep(.5)
 for index in range(3):
  output=(work/f'clients-{index}.log').open('wb');logs.append(output)
  clients.append(subprocess.Popen([str(work/'GoBattleClient.exe'),'--live-settings',f'tcp://127.0.0.1:{tcp}'],cwd=work,env=client_env,stdout=output,stderr=subprocess.STDOUT,creationflags=flags))
 deadline=time.monotonic()+45
 while time.monotonic()<deadline:
  assert owner.poll() is None and all(client.poll() is None for client in clients),'owned process exited early'
  if all('LIVE_READY' in (work/f'clients-{i}.log').read_text(encoding='utf-8',errors='replace') for i in range(3)):break
  time.sleep(.05)
 else:raise AssertionError('three matches did not become ready')
 servers=request('/v1/servers')['servers'];assert len(servers)==3
 assert all(row['players']==3 and row['match_phase']=='running' for row in servers)
 states={row['vm_id']:request('/v1/state',target=row) for row in servers}
 for row in servers:
  monitor=request('/v1/clients',target=row)
  assert len(monitor['clients'])==3 and all(client['vm_id']==row['vm_id'] for client in monitor['clients'])
 target=servers[0];state=states[target['vm_id']];settings=state['settings'].copy();settings['max_rewind_ms']=125
 applied=request('/v1/settings',{'request_id':uuid.uuid4().hex,'instance_id':state['instance_id'],'expected_revision':state['revision'],'settings':settings},target)
 assert applied['status']=='applied'
 for row in servers[1:]:assert request('/v1/state',target=row)['revision']==states[row['vm_id']]['revision']
 roster=request('/v1/roster');body={'request_id':uuid.uuid4().hex,'lobby_instance_id':roster['lobby_instance_id'],'vm_id':target['vm_id'],'match_id':target['match_id'],'player_id':'','reason':'Synthetic pool isolation test'}
 result=request('/v1/match/cancel',body)
 deadline=time.monotonic()+8
 while result['status']=='pending' and time.monotonic()<deadline:
  time.sleep(.05);result=request('/v1/operations/'+body['request_id'])
 assert result['status']=='applied'
 assert request('/v1/overview')['active_matches']==2
 for row in servers[1:]:
  assert request('/v1/state',target=row)['revision']==states[row['vm_id']]['revision']
  assert len(request('/v1/clients',target=row)['clients'])==3
 map_bytes=(work/'GoBattle/server/testdata/Combat.hkmap').read_bytes()
 cached=work/'Data/Maps/Downloaded'/(hashlib.sha256(map_bytes).hexdigest()+'.hkmap')
 assert cached.read_bytes()==map_bytes
 result={'matches':3,'cpp_processes':3,'cpp_runtimes':9,'cross_process_map_cache':True,'scoped_settings':True,'cancel_isolation':True}
 (work/'result.json').write_text(json.dumps(result,indent=2),encoding='utf-8')
 print('PASS three workers / nine C++ runtimes, shared map cache, VM-scoped settings and cancel isolation',flush=True)
 print('RESULT '+str(work/'result.json'),flush=True)
finally:
 for process in clients+[owner]:
  if process is not None:
   if process.poll() is None:process.terminate()
   process.wait(timeout=10)
 for output in logs:output.close()
