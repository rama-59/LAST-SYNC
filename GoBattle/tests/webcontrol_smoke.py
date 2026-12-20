"""Isolated real GoLobby -> GoBattle -> Web -> scoped bots test; never remote.

python GoBattle/tests/webcontrol_smoke.py --go /path/to/go
Add --browser /usr/bin/chromium for desktop/mobile UI and real PTY browser QA.
All generated executables, logs, journals and screenshots stay in Artifacts/.
"""
import argparse
import contextlib
import http.cookiejar
import json
import os
from pathlib import Path
import secrets
import signal
import socket
import subprocess
import time
import urllib.error
import urllib.request
import uuid

ROOT = Path(__file__).resolve().parents[2]


def port(kind=socket.SOCK_STREAM):
    with socket.socket(socket.AF_INET, kind) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def until(fn, seconds=12):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        value = fn()
        if value:
            return value
        time.sleep(0.15)
    raise AssertionError("isolated test deadline exceeded")


def verify_server_overview(browser, origin):
    """Exercise the VM/slot hierarchy without launching eight workers."""
    slots = []
    servers = []
    for index in range(8):
        role = 'tdm' if index < 5 else 'br'
        slot_id = f'{index + 1:016x}'
        slots.append(dict(vm='battle-' + role, role=role, slot=slot_id))
        servers.append(dict(vm_id=slot_id, public_port=55002 + index, power_state='unknown',
                            match_id='match-one' if index == 0 else '', match_phase='waiting', players=1, capacity=4))
    page = browser.new_page(viewport={'width': 390, 'height': 844})
    try:
        page.route('**/api/session', lambda r: r.fulfill(json={'role': 'viewer', 'label': 'Test'}))
        page.route('**/api/overview', lambda r: r.fulfill(json={'lobby_clients': 1, 'active_matches': 1}))
        page.route('**/api/roster', lambda r: r.fulfill(json={'lobby_instance_id': 'test-lobby'}))
        page.route('**/api/servers', lambda r: r.fulfill(json={'servers': servers}))
        page.route('**/api/fleet', lambda r: r.fulfill(json={'slots': slots}))
        page.route('**/api/clients', lambda r: r.fulfill(json={'match_id': 'match-one', 'match': {'phase': 'waiting'}, 'clients': []}))
        page.route('**/api/bots', lambda r: r.fulfill(json={'runs': []}))
        page.route('**/api/captures', lambda r: r.fulfill(json={'captures': []}))
        page.goto(origin)
        groups = page.locator('#servers details')
        groups.first.wait_for()
        assert '対戦用VM 2台 · 対戦サーバー 計8枠' in page.locator('#server-summary').inner_text()
        assert groups.count() == 2
        for group, name, count, used in zip(groups.all(), ('battle-tdm', 'battle-br'), (5, 3), (1, 0)):
            summary = group.locator('summary')
            assert name in summary.inner_text() and f'{count}枠 · 使用中 {used}枠' in summary.inner_text()
            summary.click()
            assert group.locator('tbody tr:visible').count() == count
        choice = page.locator('#target option').nth(1)
        assert 'battle-tdm / UDP 55002' in choice.inner_text()
        assert page.evaluate('document.documentElement.scrollWidth <= innerWidth')
        page.wait_for_function('!state.refreshing')
        with page.expect_request('**/api/clients') as selected:
            page.locator('#target').select_option(choice.get_attribute('value'))
        assert selected.value.headers['x-hk-vm'] == servers[0]['vm_id']
        assert selected.value.headers['x-hk-match'] == 'match-one'
        assert page.locator('#servers details[open]').count() == 2
        page.unroute('**/api/fleet')
        page.route('**/api/fleet', lambda r: r.fulfill(status=503, json={'error': 'unavailable'}))
        page.reload()
        page.get_by_text('所属VM未取得', exact=True).wait_for()
        assert '台数未取得' in page.locator('#server-summary').inner_text()
        assert page.locator('#servers tbody tr').count() == 8
    finally:
        page.close()


def run(args):
    folder = ROOT / "Artifacts/GoBattle/measurements" / ("webcontrol-" + uuid.uuid4().hex)
    folder.mkdir(parents=True)
    binary = Path(args.binary_dir).resolve() if args.binary_dir else ROOT / "Artifacts/GoBattle/bin/webcontrol-smoke"
    if not args.binary_dir:
        binary.mkdir(parents=True, exist_ok=True)
    suffix = ".exe" if os.name == "nt" else ""
    for module, name in [("GoLobby", "hklobby"), ("GoBattle", "gobattle"), ("GoBattle", "lobbybot"), ("GoBattle", "webcontrol")]:
        if args.binary_dir:
            candidate=binary/(name+suffix)
            if not candidate.is_file() or candidate.is_symlink():
                raise ValueError('prebuilt test binary missing or symlink: '+name)
        else:
            subprocess.run([args.go, "build", "-o", str(binary / (name + suffix)), "./cmd/" + name], cwd=ROOT/module, check=True)
    tcp, udp, admin, web = port(), port(socket.SOCK_DGRAM), port(), port()
    origin = f"http://127.0.0.1:{web}"
    admin_key, operator_key, terminal_key, viewer_key = [secrets.token_hex(32) for _ in range(4)]
    processes = []
    with contextlib.ExitStack() as stack:
        def launch(name, command, extra_env=None):
            output = stack.enter_context(open(folder/(name+".log"), "wb"))
            env = os.environ.copy()
            for key in ("HK_LOBBY_ADMIN_TOKEN", "HK_BATTLE_ADMIN_TOKEN", "HK_WEB_OPERATOR_TOKEN", "HK_WEB_VIEWER_TOKEN", "HK_WEB_TERMINAL_TOKEN"):
                env.pop(key, None)
            env.update(extra_env or {})
            process = subprocess.Popen(command, cwd=ROOT, env=env, stdout=output, stderr=output, start_new_session=os.name!="nt")
            processes.append(process)
            return process

        try:
            lobby_command = [str(binary/("hklobby"+suffix)), "-listen=", f"-tcp-listen=127.0.0.1:{tcp}", f"-admin-listen=127.0.0.1:{admin}",
                  f"-worker={binary/('gobattle'+suffix)}", f"-worker-dir={ROOT}", "-workers=1", "-capacity=4", "-threshold=1", "-wait=300s", f"-base-port={udp}",
                  f"-chat-log={folder/'chat.jsonl'}", f"-admin-audit={folder/'audit.jsonl'}", f"-match-policy={folder/'policy.jsonl'}", f"-network-policy={folder/'network.jsonl'}", f"-traffic-dir={folder/'traffic'}",
                  f"-map-catalog={ROOT/'Data/Maps/server-catalog.json'}", f"-map-policy={folder/'maps.jsonl'}",
                  "-worker-arg=--lobby-managed", "-worker-arg=--port={port}", "-worker-arg=-max-players=4"]
            lobby_process=launch("lobby",lobby_command,{"HK_LOBBY_ADMIN_TOKEN":admin_key})
            command = [str(binary/("webcontrol"+suffix)), f"-listen=127.0.0.1:{web}", f"-origin={origin}", f"-admin-endpoint=127.0.0.1:{admin}", f"-admin-http-host=127.0.0.1:{admin}", "-label=ISOLATED smoke test", f"-bot-lobby-url=tcp://127.0.0.1:{tcp}", "-max-bots=4"]
            if os.name != "nt" and os.geteuid() != 0:
                command += ["-enable-terminal", f"-terminal-directory={folder}"]
            launch("web", command, {"HK_LOBBY_ADMIN_TOKEN":admin_key,"HK_WEB_OPERATOR_TOKEN":operator_key,"HK_WEB_TERMINAL_TOKEN":terminal_key,"HK_WEB_VIEWER_TOKEN":viewer_key})
            def ready():
                try:
                    return urllib.request.urlopen(origin, timeout=0.3).status == 200
                except (OSError, urllib.error.URLError):
                    return False
            until(ready)
            jar = http.cookiejar.CookieJar()
            client = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(jar))
            csrf = ""
            last_api_time=0.0
            def api(path, body=None, row=None):
                nonlocal last_api_time
                time.sleep(max(0,0.12-(time.monotonic()-last_api_time)))
                last_api_time=time.monotonic()
                data = None if body is None else json.dumps(body).encode()
                request = urllib.request.Request(origin+path, data=data, headers={"Origin":origin,"Content-Type":"application/json","X-CSRF-Token":csrf})
                if row:
                    request.add_header("X-HK-Match",row["match_id"])
                    request.add_header("X-HK-VM",row["vm_id"])
                with client.open(request, timeout=7) as response:
                    return json.load(response)
            csrf = api("/auth/login",{"token":operator_key})["csrf"]
            stopped=api('/api/network-policy')
            assert not stopped['configured'] and stopped['settings'] is None
            desired=dict(snapshot_interval_ticks=3,remote_interpolation_delay_ms=85,remote_correction_speed=1.25,max_rewind_ms=125,rewind_warning_tolerance_ms=60)
            if args.browser:
                from playwright.sync_api import sync_playwright
                with sync_playwright() as p:
                    browser=p.chromium.launch(executable_path=args.browser,headless=True,args=['--no-sandbox'])
                    page=browser.new_page(viewport={'width':390,'height':844})
                    page.goto(origin);page.locator('#token').fill(operator_key);page.locator('#login-form button').click();page.wait_for_selector('#app',state='visible')
                    page.locator('[data-tab="nextnetwork"]').click();page.locator('#load-nextnetwork').click()
                    until(lambda:page.locator('#nextnetwork-form input').first.is_enabled())
                    for name,value in desired.items():page.locator(f'#nextnetwork-form [name="{name}"]').fill(str(value))
                    page.on('dialog',lambda dialog:dialog.accept());page.locator('#nextnetwork-form button').click()
                    until(lambda:'要求結果を確認' in page.locator('#nextnetwork-meta').inner_text())
                    page.screenshot(path=str(folder/'mobile-stopped-settings.png'),full_page=True);browser.close()
            else:
                api('/api/network-policy',{'request_id':uuid.uuid4().hex,'instance_id':stopped['instance_id'],'expected_revision':stopped['revision'],'settings':desired})
            assert api('/api/network-policy')['settings']==desired
            assert all(not r['match_id'] and r['power_state']=='stopped' for r in api('/api/servers')['servers']), 'save started a worker'
            lobby_process.terminate();lobby_process.wait(timeout=10)
            lobby_process=launch('lobby-restarted',lobby_command,{'HK_LOBBY_ADMIN_TOKEN':admin_key})
            def restored_policy():
                try:
                    result=api('/api/network-policy')
                    return result if result.get('configured') else None
                except (OSError,urllib.error.URLError):return None
            restored=until(restored_policy)
            assert restored['settings']==desired and restored['instance_id']!=stopped['instance_id']
            launch("seed-bot", [str(binary/("lobbybot"+suffix)), f"-lobby-url=tcp://127.0.0.1:{tcp}", "-bots=1", "-lobby-concurrency=1", "-duration=120s", "-preparation-timeout=5s", "-warmup=0", "-ramp=0", f"-output={folder/'seed.json'}"])
            row = until(lambda: next((r for r in api("/api/servers")["servers"] if r["match_phase"]=="waiting" and r["players"]==1), None))
            original = api("/api/state",row=row)
            assert original['settings']==desired, 'stopped save was not applied before first admission'
            api('/api/network-policy',{'request_id':uuid.uuid4().hex,'instance_id':restored['instance_id'],'expected_revision':restored['revision'],'settings':{**desired,'remote_interpolation_delay_ms':95}})
            assert api('/api/state',row=row)['settings']==desired,'next-match save changed current worker'
            settings = {**original["settings"],"remote_interpolation_delay_ms":90}
            change_id = uuid.uuid4().hex
            changed = api("/api/settings",{"request_id":change_id,"instance_id":original["instance_id"],"expected_revision":original["revision"],"settings":settings},row)
            assert changed["status"] == "applied"
            assert api("/api/requests/"+change_id,row=row)["request_id"]==change_id
            maps = api("/api/maps")
            map_id = uuid.uuid4().hex
            result = api("/api/maps",{"request_id":map_id,"instance_id":maps["instance_id"],"expected_revision":maps["revision"],"policy":{"mode":"fixed","maps":[maps["catalog"][-1]["id"]]}})
            assert result["status"]=="applied"
            assert api("/api/map-requests/"+map_id)["request_id"]==map_id
            assert api("/api/state",row=row)["map_fingerprint"]==original["map_fingerprint"]
            policy = api("/api/match-policy")
            policy_id = uuid.uuid4().hex
            api("/api/match-policy",{"request_id":policy_id,"instance_id":policy["instance_id"],"expected_revision":policy["revision"],"policy":{**policy["policy"],"wait_seconds":120}})
            assert api("/api/match-policy-requests/"+policy_id)["request_id"]==policy_id
            capture_id=uuid.uuid4().hex
            capture_body=dict(capture_id=capture_id,vm_id=row['vm_id'],match_id=row['match_id'],duration_seconds=30,max_events=16)
            assert api('/api/captures/start',capture_body)['request']['capture_id']==capture_id
            api('/api/captures/start',capture_body) # Same ID does not restart the worker capture.
            bot_id = uuid.uuid4().hex
            bot_body = {"request_id":bot_id,"match_id":row["match_id"],"vm_id":row["vm_id"],"count":2,"seconds":8}
            api("/api/bots/start",bot_body)
            api("/api/bots/start",bot_body)  # replay must not create another run
            monitor = until(lambda: (m if len(m["clients"])==3 else None) if (m:=api("/api/clients",row=row)) else None)
            assert all("address" not in player for player in monitor["clients"])
            assert len({p["player_id"] for p in monitor["clients"]})==3
            def traffic_flowing():
                record=api('/api/captures/'+capture_id)
                value=record.get('report') or {}
                return record if value.get('rx',{}).get('packets',0)>0 and value.get('tx',{}).get('packets',0)>0 else None
            until(traffic_flowing)
            api('/api/captures/stop',{'capture_id':capture_id})
            captured=until(lambda:(r if r['collection_status']=='saved' else None) if (r:=api('/api/captures/'+capture_id)) else None)
            assert len(captured['report']['events'])<=16 and captured['report']['dropped_events']>0
            assert captured['report']['by_type'] and captured['report']['rx']['udp_bytes']>0 and captured['report']['tx']['udp_bytes']>0
            encoded=json.dumps(captured)
            for secret in [admin_key,operator_key,terminal_key,viewer_key]:assert secret not in encoded
            for field in ['payload','address','ticket','token','name','chat_text']:assert '"'+field+'"' not in encoded
            def download_capture(capture,format):
                with client.open(origin+'/api/captures/'+capture+'/download/'+format,timeout=7) as response:
                    data=response.read(128*1024+1)
                    assert len(data)<=128*1024 and 'traffic-'+capture in response.headers['Content-Disposition']
                    return data
            assert json.loads(download_capture(capture_id,'json'))['request']['capture_id']==capture_id
            assert download_capture(capture_id,'csv').startswith(b'record_kind,capture_id')
            api("/api/bots/stop",{"request_id":bot_id})
            stopped = until(lambda: next((r for r in api("/api/bots")["runs"] if r["request_id"]==bot_id and r["phase"]=="stopped"),None))
            assert stopped["joined"]==2
            until(lambda: len(api("/api/clients",row=row)["clients"])==1)
            if args.browser:
                from playwright.sync_api import sync_playwright
                with sync_playwright() as p:
                    browser = p.chromium.launch(executable_path=args.browser, headless=True, args=["--no-sandbox"])
                    errors=[]
                    for name, viewport in [("desktop",{"width":1365,"height":950}), ("mobile",{"width":390,"height":844})]:
                        page=browser.new_page(viewport=viewport)
                        page.on("pageerror", lambda e:errors.append(str(e)))
                        page.on("dialog",lambda dialog:dialog.accept())
                        page.goto(origin)
                        page.locator("#token").fill(operator_key)
                        page.locator("#login-form button").click()
                        page.wait_for_selector("#app",state="visible")
                        until(lambda:page.locator('#target option').count()>1)
                        page.locator("#target").select_option(row["vm_id"]+"/"+row["match_id"])
                        until(lambda:page.locator('#clients tr').count()>0)
                        assert page.evaluate("document.documentElement.scrollWidth<=innerWidth"), "page horizontally overflows"
                        page.screenshot(path=str(folder/(name+".png")),full_page=True)
                        page.locator('[data-tab="bots"]').click()
                        page.locator('#bot-mode').select_option('5')
                        assert page.locator('#bot-count').input_value() == '4'  # configured cap
                        assert page.locator('#bot-seconds').input_value() == '900'
                        page.locator('#bot-mode').select_option('1')
                        assert page.locator('#bot-count').input_value() == '1'
                        assert page.locator('#bots-form button').is_enabled()
                        assert page.evaluate('document.documentElement.scrollWidth<=innerWidth')
                        page.screenshot(path=str(folder/(name+'-bots.png')),full_page=True)
                        page.locator('[data-tab="network"]').click()
                        page.locator('#load-network').click()
                        until(lambda:bool(page.locator('#network-form input').first.input_value()))
                        page.locator('[data-tab="maps"]').click()
                        page.locator('#load-maps').click()
                        until(lambda:page.locator('#map-options input').count()>0)
                        page.locator('[data-tab="captures"]').click()
                        page.locator('#refresh-captures').click()
                        until(lambda:page.locator('#capture-list .download').count()>0)
                        page.locator('#capture-list button').first.click()
                        until(lambda:page.locator('#capture-packets tr').count()>0)
                        with page.expect_download() as saved_download:
                            page.locator('#capture-list .download').first.click()
                        download=saved_download.value
                        download.save_as(str(folder/(name+'-traffic.json')))
                        assert json.loads((folder/(name+'-traffic.json')).read_bytes())['report']['status']=='completed'
                        assert page.evaluate("document.documentElement.scrollWidth<=innerWidth"), 'capture pane horizontally overflows'
                        page.screenshot(path=str(folder/(name+'-traffic.png')),full_page=True)
                        if name=='mobile':
                            page.locator('#capture-seconds').fill('3');page.locator('#capture-events').fill('8')
                            page.locator('#capture-start').click()
                            until(lambda:len(api('/api/captures')['captures'])==2)
                            until(lambda:any(r['collection_status']=='saved' and r['capture_id']!=capture_id for r in api('/api/captures')['captures']))
                        page.locator('#logout').click()
                        page.wait_for_selector('#login',state='visible')
                        if name=='mobile' and os.name!='nt' and os.geteuid()!=0:
                            page.locator('#token').fill(terminal_key)
                            page.locator('#login-form button').click()
                            page.wait_for_selector('#app',state='visible')
                            page.locator('[data-tab="terminal"]').click()
                            page.locator('#terminal-open').click()
                            until(lambda:page.locator('#terminal-status').inner_text().startswith('接続済み'))
                            page.locator('#terminal-input').fill("printf '\\nBROWSER_PTY:%s\\n' \"$(id -u)\"")
                            page.locator('#terminal-line button').click()
                            until(lambda:f'BROWSER_PTY:{os.geteuid()}' in page.locator('#terminal-screen').inner_text())
                            assert page.evaluate("document.documentElement.scrollWidth<=innerWidth"), "terminal horizontally overflows"
                            page.screenshot(path=str(folder/'mobile-terminal.png'),full_page=True)
                            page.locator('#terminal-close').click()
                        page.close()
                    browser.close()
                    assert not errors, errors
            release_capture=uuid.uuid4().hex
            api('/api/captures/start',{**capture_body,'capture_id':release_capture})
            until(lambda:api('/api/captures/'+release_capture)['collection_status']=='running')
            roster=api('/api/roster')
            cancel_id=uuid.uuid4().hex
            api('/api/match/cancel',dict(request_id=cancel_id,lobby_instance_id=roster['lobby_instance_id'],vm_id=row['vm_id'],match_id=row['match_id'],player_id='',reason='isolated capture cleanup'))
            until(lambda:api('/api/captures/'+release_capture)['collection_status']=='saved')
            assert json.loads(download_capture(release_capture,'json'))['report']['reason']=='stopped'
            lobby_process.terminate();lobby_process.wait(timeout=10)
            lobby_process=launch('lobby-traffic-restarted',lobby_command,{'HK_LOBBY_ADMIN_TOKEN':admin_key})
            def restored_captures():
                try:return api('/api/captures/'+capture_id)
                except (OSError,urllib.error.URLError):return None
            assert until(restored_captures)['collection_status']=='saved'
            assert download_capture(capture_id,'csv').startswith(b'record_kind,capture_id')
            # A mode queue starts without a pre-existing match. Pair one Web bot with
            # an independent client and verify the negotiated player-name stream.
            queue_id = uuid.uuid4().hex
            queue_body = dict(request_id=queue_id, mode=1, count=1, seconds=6)
            api('/api/bots/start', queue_body)
            api('/api/bots/start', queue_body)
            peer_report = folder / 'queued-peer.json'
            peer = launch('queued-peer', [
                str(binary / ('lobbybot' + suffix)), f'-lobby-url=tcp://127.0.0.1:{tcp}',
                '-match-mode=1', '-play-match', '-name-prefix=queue-peer', '-bots=1',
                '-duration=6s', '-warmup=0', '-preparation-timeout=40s', f'-output={peer_report}',
            ])
            assert peer.wait(timeout=55) == 0, 'queued peer could not play the assigned match'
            participant = json.loads(peer_report.read_bytes())['bots'][0]
            assert participant['lobby_transferred'] and participant['snapshots'] > 0
            assert participant['player_names_received'] >= 2 and participant['invalid_packets'] == 0
            queue_run = until(lambda: next((run for run in api('/api/bots')['runs']
                                            if run['request_id'] == queue_id and run['phase'] == 'completed'), None))
            assert queue_run['joined'] == 1 and queue_run['failed'] == 0
            if args.browser:
                with sync_playwright() as p:
                    with p.chromium.launch(executable_path=args.browser, headless=True) as browser:
                        verify_server_overview(browser, origin)
            report = {"result":"PASS","scope":"isolated loopback only","clients":3,"web_bots_joined":stopped["joined"],"settings_and_request_lookup":True,"stopped_save_and_lobby_restart":True,"next_settings_before_admission":True,"next_settings_preserve_active_worker":True,"next_map_preserves_active_match":True,"next_match_policy":True,"bot_stop_and_socket_cleanup":True,"bidirectional_capture_and_caps":True,"capture_json_csv_download":True,"capture_before_reset_and_after_lobby_restart":True,"browser_tested":bool(args.browser),"production_or_100_players_tested":False}
            report.update(queued_web_bots_joined=queue_run['joined'], queued_peer_names=participant['player_names_received'])
            (folder/'report.json').write_text(json.dumps(report,indent=2))
            print(json.dumps({**report,"artifacts":str(folder)},indent=2))
        finally:
            for process in reversed(processes):
                if process.poll() is None:
                    process.terminate()
                    try:
                        process.wait(timeout=10)
                    except subprocess.TimeoutExpired:
                        if os.name!='nt':
                            os.killpg(process.pid,signal.SIGKILL)
                        else:
                            process.kill()
                        process.wait(timeout=3)


if __name__ == '__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--go',default='go')
    parser.add_argument('--browser',help='optional existing Chromium executable')
    parser.add_argument('--binary-dir',help='test these already-built local binaries without rebuilding; requires hklobby/gobattle/webcontrol/lobbybot')
    run(parser.parse_args())
