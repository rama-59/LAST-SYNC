"""Owned loopback integration: real C++ consumers and independent controller HTTP client."""
from pathlib import Path
import argparse,hashlib,json,os,secrets,shutil,socket,subprocess,time,urllib.request,urllib.error,uuid
root=Path(__file__).resolve().parents[2]
protocol_version=json.loads((root/'Protocol/BattleProtocol.json').read_text('utf-8'))['ProtocolVersion']
parser=argparse.ArgumentParser()
parser.add_argument('--gui',action='store_true',help='keep controller GUI open for manual owned test')
parser.add_argument('--operations',action='store_true',help='test host kick/cancel only against owned local processes')
args=parser.parse_args()
server=root/'GoBattle/bin/controller/gobattle.exe'
client=root/'build-lobby/RuntimeTests/GoBattleClient.exe'
controller=root/'GoBattle/bin/controller/GoBattleController.exe'
lobby=root/'GoBattle/bin/local-lobby/hklobby.exe'
work=root/'TestOutput'/('controller-integration-'+uuid.uuid4().hex)
work.mkdir()
shutil.copy2(client,work/client.name)
client=work/client.name
assert shutil.disk_usage(work).free>1_000_000_000
# Profiles/window state from a test must not overwrite the user's Data.
for folder in ['Maps','Models','Shaders','Sounds','UI']:
 shutil.copytree(root/'Data'/folder,work/'Data'/folder)
(work/'Data/Settings').mkdir()
shutil.copy2(root/'Data/Settings/PlayerBody.hksettings',work/'Data/Settings/PlayerBody.hksettings')
(work/'Data/Settings/ClientSettings.hksettings').write_text('HKCLIENT_SETTINGS 2\nselect_profile 2\nprofile 2\nlobby_url "tcp://127.0.0.1:1"\nserver_address "127.0.0.1"\nserver_port 1\nend_profile\n',encoding='utf-8')
(work/'Data/Settings/ClientProfile.hkprofile').write_text(f'HKCLIENT_PROFILE 1\nuser_id "{uuid.uuid4()}"\nuser_name "ControllerTest"\n',encoding='utf-8')
(work/'GoBattle/server/testdata').mkdir(parents=True)
shutil.copy2(root/'GoBattle/server/testdata/Combat.hkmap',work/'GoBattle/server/testdata/Combat.hkmap')
flags=getattr(subprocess,'CREATE_NO_WINDOW',0)
def free(kind):
 with socket.socket(socket.AF_INET,kind) as s:
  s.bind(('127.0.0.1',0));return s.getsockname()[1]
def stop(p):
 if p is not None:
  if p.poll() is None:p.terminate()
  p.wait(timeout=10)
def wait_log(path,text,process,seconds=35):
 deadline=time.monotonic()+seconds
 while time.monotonic()<deadline:
  if text in path.read_text(encoding='utf-8',errors='replace'):return
  assert process.poll() is None,'owned process failed: '+str(path)
  time.sleep(.05)
 raise AssertionError('timeout: '+text+' '+str(path))
def request(endpoint,token,path='/v1/state',body=None):
 data=None if body is None else json.dumps(body,separators=(',',':')).encode()
 req=urllib.request.Request('http://'+endpoint+path,data=data,headers={'Authorization':'Bearer '+token,'Content-Type':'application/json'})
 opener=urllib.request.build_opener(urllib.request.ProxyHandler({}))
 with opener.open(req,timeout=4) as response:return json.load(response)
results=[]
for managed in ([True] if args.operations else [False] if args.gui else [False,True]):
 udp=free(socket.SOCK_DGRAM); admin=free(socket.SOCK_STREAM);tcp=free(socket.SOCK_STREAM)
 while len({udp,admin,tcp})!=3:admin=free(socket.SOCK_STREAM);tcp=free(socket.SOCK_STREAM)
 env=os.environ.copy();env['HK_BATTLE_ADMIN_TOKEN']=secrets.token_hex(32);env['HK_BATTLE_ADMIN_ENDPOINT']=f'127.0.0.1:{admin}'
 if managed:env['HK_LOBBY_ADMIN_TOKEN']=env['HK_BATTLE_ADMIN_TOKEN']
 child_env=os.environ.copy();child_env.pop('HK_BATTLE_ADMIN_TOKEN',None);child_env.pop('HK_BATTLE_ADMIN_ENDPOINT',None)
 if args.gui:child_env['HK_BATTLE_GUI_TEST']='1'
 name='managed' if managed else 'standalone'
 ownerlog=work/(name+'-owner.log');clientlog=work/(name+'-clients.log')
 worker=[f'-admin-listen=127.0.0.1:{admin}','-map=GoBattle/server/testdata/Combat.hkmap',f'-log-file={work/(name+"-worker.log")}']
 if managed:
  worker=[item for item in worker if not item.startswith('-admin-listen=')]
  command=[str(lobby),'-listen=',f'-tcp-listen=127.0.0.1:{tcp}',f'-chat-log={work/"chat.jsonl"}',f'-worker={server}',f'-worker-dir={work}','-advertise-host=127.0.0.1',f'-base-port={udp}','-workers=1','-capacity=3','-threshold=3','-load=10ms','-worker-arg=--lobby-managed','-worker-arg=--port={port}']
  command += [f'-admin-listen=127.0.0.1:{admin}']
  command += ['-worker-arg='+item for item in worker]
  endpoint=f'tcp://127.0.0.1:{tcp}'
 else:
  command=[str(server),f'-listen=127.0.0.1:{udp}','-max-players=3','-auto-start=3','-duration=240s']+worker
  endpoint=str(udp)
 owner=clients=gui=None
 with ownerlog.open('wb') as output,clientlog.open('wb') as consumer:
  try:
   owner=subprocess.Popen(command,cwd=work,env=env,stdout=output,stderr=subprocess.STDOUT,creationflags=flags)
   time.sleep(.5)
   clients=subprocess.Popen([str(client),'--live-settings',endpoint],cwd=work,env=child_env,stdout=consumer,stderr=subprocess.STDOUT,creationflags=flags)
   wait_log(clientlog,'LIVE_READY',clients)
   current=request(env['HK_BATTLE_ADMIN_ENDPOINT'],env['HK_BATTLE_ADMIN_TOKEN'])
   assert current['connected_clients']==3
   monitor=request(env['HK_BATTLE_ADMIN_ENDPOINT'],env['HK_BATTLE_ADMIN_TOKEN'],'/v1/clients')
   assert len(monitor['clients'])==3 and monitor['protocol_version']==protocol_version
   assert monitor['instance_id']==current['instance_id']
   assert len({item['client_id'] for item in monitor['clients']})==3
   assert all(item['name'] and item['connected_ms']>=0 for item in monitor['clients'])
   assert any(item['rtt_ms'] is not None and 0<=item['rtt_ms']<=5000 for item in monitor['clients'])
   assert all(item['address_source']==('tcp-peer' if managed else 'udp-peer') for item in monitor['clients'])
   if managed:
    map_hash=hashlib.sha256((work/'GoBattle/server/testdata/Combat.hkmap').read_bytes()).hexdigest()
    cached=work/'Data/Maps/Downloaded'/f'{map_hash}.hkmap'
    assert cached.read_bytes()==(work/'GoBattle/server/testdata/Combat.hkmap').read_bytes()
    assert all(item['player_id'] for item in monitor['clients'])
    overview=request(env['HK_BATTLE_ADMIN_ENDPOINT'],env['HK_BATTLE_ADMIN_TOKEN'],'/v1/overview')
    assert overview['active_matches']==1
   check=subprocess.run([str(controller),'--check-api'],cwd=work,env=env,capture_output=True,timeout=15,creationflags=flags)
   assert check.returncode==0,check.stdout.decode(errors='replace')+check.stderr.decode(errors='replace')
   if args.operations:
    roster=request(env['HK_BATTLE_ADMIN_ENDPOINT'],env['HK_BATTLE_ADMIN_TOKEN'],'/v1/roster')
    target=roster['players'][0]
    change={'request_id':uuid.uuid4().hex,'lobby_instance_id':roster['lobby_instance_id'],'vm_id':target['vm_id'],'match_id':target['match_id'],'player_id':target['player_id'],'reason':'Synthetic local test'}
    def operate(path,body):
     response=request(env['HK_BATTLE_ADMIN_ENDPOINT'],env['HK_BATTLE_ADMIN_TOKEN'],path,body)
     deadline=time.monotonic()+8
     while response['status']=='pending' and time.monotonic()<deadline:
      time.sleep(.05)
      response=request(env['HK_BATTLE_ADMIN_ENDPOINT'],env['HK_BATTLE_ADMIN_TOKEN'],'/v1/operations/'+body['request_id'])
     assert response['status']=='applied',response['status']
     assert request(env['HK_BATTLE_ADMIN_ENDPOINT'],env['HK_BATTLE_ADMIN_TOKEN'],path,body)==response
    operate('/v1/kick',change)
    assert len(request(env['HK_BATTLE_ADMIN_ENDPOINT'],env['HK_BATTLE_ADMIN_TOKEN'],'/v1/clients')['clients'])==2
    change['request_id']=uuid.uuid4().hex;change['player_id']=''
    operate('/v1/match/cancel',change)
    assert request(env['HK_BATTLE_ADMIN_ENDPOINT'],env['HK_BATTLE_ADMIN_TOKEN'],'/v1/overview')['active_matches']==0
    assert owner.poll() is None
    print('PASS owned host kick/revoke, duplicate lookup, cancel/reset and owner survives',flush=True)
    results.append({'mode':'operations','cpp_clients':3,'kick':True,'cancel':True})
    continue
   if args.gui:
    gui=subprocess.Popen([str(controller)],cwd=work,env=env,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    # No token is written. The supervising Python retains it for final readback only.
    (work/'gui-session.json').write_text(json.dumps({'gui_pid':gui.pid,'owner_pid':owner.pid,'client_pid':clients.pid,'work':str(work),'admin':admin,'udp':udp}),encoding='utf-8')
    print('GUI_READY '+str(work),flush=True)
    wait_log(clientlog,'LIVE_APPLIED revision=3',clients,180)
   else:
    for stage in [2,3]:
     values=current['settings'].copy()
     values.update(snapshot_interval_ticks=6,remote_interpolation_delay_ms=49,remote_correction_speed=1.25 if stage==2 else 4.0,max_rewind_ms=125,rewind_warning_tolerance_ms=60)
     change={'request_id':uuid.uuid4().hex,'instance_id':current['instance_id'],'expected_revision':current['revision'],'settings':values}
     applied=request(env['HK_BATTLE_ADMIN_ENDPOINT'],env['HK_BATTLE_ADMIN_TOKEN'],'/v1/settings',change)
     assert applied['status']=='applied'
     current=applied['state']
     wait_log(clientlog,'LIVE_APPLIED revision='+str(stage),clients)
   clients.wait(timeout=10)
   assert clients.returncode==0,clientlog.read_text(encoding='utf-8',errors='replace')
   # Closing controller must leave the owner and admin endpoint alive.
   if gui is not None:
    print('GUI_CLOSE_TEST_READY '+str(work),flush=True)
    gui.wait(timeout=120)
   current=request(env['HK_BATTLE_ADMIN_ENDPOINT'],env['HK_BATTLE_ADMIN_TOKEN'])
   assert owner.poll() is None
   assert current['settings']['remote_correction_speed']==4
   results.append({'mode':name,'clients':3,'network_revision':current['network_revision'],'revision':current['revision'],'settings':current['settings'],'cpp_pass':True,'gui':args.gui})
   print('PASS '+name+' 3 C++ consumers, dynamic notifications, controller API, owner survives',flush=True)
  finally:
   stop(gui);stop(clients)
   if managed:
    # Capture only our newly spawned worker PID before stopping its owning lobby.
    # stdin EOF cleanup belongs to GoBattle; no arbitrary process-name termination.
    stop(owner)
   else:stop(owner)
   deadline=time.monotonic()+5
   while time.monotonic()<deadline:
    try:
     with socket.create_connection(('127.0.0.1',admin),timeout=.2):pass
    except OSError:break
    time.sleep(.1)
   else:raise AssertionError('owned worker did not exit')
(work/'result.json').write_text(json.dumps(results,indent=2),encoding='utf-8')
print('RESULT '+str(work/'result.json'),flush=True)

