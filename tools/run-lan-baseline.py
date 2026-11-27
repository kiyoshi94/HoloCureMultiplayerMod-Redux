"""Drive two real, protected HoloCure processes through a LAN lobby and clean exit.

This is a lobby/network baseline, not stage gameplay or expansion-feature QA.
Requires pre-staged fresh test roots and the opt-in LAN bridge build.
"""
import importlib.util
import json
from pathlib import Path
import re
import subprocess
import time
import uuid

from baseline import inventory

ROOT = Path(__file__).resolve().parents[1]
LOCAL = ROOT / 'local'
spec = importlib.util.spec_from_file_location('bridge', ROOT / 'tools/check-test-bridge.py')
bridge = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bridge)
require = bridge.require


def originals_unchanged():
    identity = bridge.read(LOCAL / 'game-identity.json')
    saves = bridge.read(LOCAL / 'original-save-hashes.json')
    require(inventory(Path(identity['game_directory'])) == identity['original_files'], 'Original install changed')
    require(inventory(Path(saves['directory'])) == saves['files'], 'Original save/settings changed')


def connected_pair(host, guest):
    if not (host.get('hasConnected') and host.get('isHost') and guest.get('hasConnected') and
            not guest.get('isHost') and guest.get('hasObtainedClientID')):
        return None
    peers = host.get('lan', {}).get('host_client_sockets', [])
    client = guest.get('clientID', 0)
    if not (len(peers) == 1 and client > 0 and peers[0].get('player_id') == client):
        return None
    host_lan, guest_lan = host['lan'], guest.get('lan', {})
    if not (host_lan.get('in_lobby_menu') and guest_lan.get('in_lobby_menu') and
            host_lan.get('listener') == {'address': '127.0.0.1', 'port': 27016} and
            guest_lan.get('server_peer') == {'address': '127.0.0.1', 'port': 27016} and
            (peers[0].get('peer') or {}).get('address') == '127.0.0.1'):
        return None
    expected = {0: '0', client: str(client)}
    for state in (host, guest):
        rows = state.get('lan', {}).get('lobby_players', [])
        if len(rows) != 2 or {row.get('player_id'): row.get('name') for row in rows} != expected:
            return None
        if state.get('player_count') != 0 or state.get('room') != state.get('title_room'):
            return None
    return {'assigned_guest_id': client, 'host': host, 'guest': guest}


class Seat:
    def __init__(self, name, evidence):
        self.name = name
        self.root = LOCAL / 'instances' / name
        self.log_path = evidence / (name + '-launcher.log')
        self.sequence = 0
        self.pid = None
        self.process = None
        self.log = None

    def launch(self):
        for name in ('guard-ready.json', 'bridge-ready.json', 'state.json', 'command.json', 'protected-result.txt'):
            require(not (self.root / name).exists(), f'{self.name}: stale {name}; archive prior run first')
        self.log = self.log_path.open('x', encoding='utf-8')
        self.process = subprocess.Popen(
            [str(LOCAL / 'isolation-build/restricted_launcher.exe'), '--game', str(self.root), '300'],
            stdin=subprocess.DEVNULL, stdout=self.log, stderr=subprocess.STDOUT,
            cwd=ROOT, creationflags=subprocess.CREATE_NO_WINDOW)

        def child_pid():
            text = self.log_path.read_text(encoding='utf-8', errors='replace')
            match = re.search(r'Owned private game PID: (\d+);', text)
            if match:
                return int(match.group(1))
            require(self.process.poll() is None, f'{self.name}: launcher failed before game startup; inspect private log')
            return None

        self.pid = bridge.poll(child_pid, 30)
        print(f'{self.name}: owned private process {self.pid} started', flush=True)
        first = bridge.poll(self.sample, 45)

        def advanced():
            state = self.sample()
            return state if state['frame'] > first['frame'] and state['heartbeat_ms'] > first['heartbeat_ms'] else None

        bridge.poll(advanced, 15)
        self.finish_startup()

        def title():
            state = self.sample()
            return state if state.get('room') == state.get('title_room') and state.get('room_status') == 'observed' else None

        bridge.poll(title, 90)
        settings = bridge.read(self.root / 'profile/AppData/Local/HoloCure/settings.json')
        require(settings.get('readyToStart') is True and settings.get('username') == 'Player',
                f'{self.name}: normal disposable-profile setup did not persist')
        require(settings.get('hiscoreName') is False and settings.get('hiscorenames') is False,
                f'{self.name}: test profile opt-outs did not persist')
        print(f'{self.name}: live bridge and title room verified', flush=True)

    def finish_startup(self):
        # Follow measured wizard stages through normal game handlers, never room_goto.
        # Disposable profiles use English/default Player and opt out of name display/submission.
        settings_path = self.root / 'profile/AppData/Local/HoloCure/settings.json'
        configured = settings_path.exists() and bridge.read(settings_path).get('readyToStart') is True
        for _ in range(10):
            state = self.sample()
            if configured and state.get('room_name') == 'rm_InitRoom':
                def initialized():
                    now = self.sample()
                    return now if now.get('room_name') != 'rm_InitRoom' else None

                bridge.poll(initialized, 20)
                continue
            if state.get('room_name') in ('rm_Intro', 'rm_Pre_Intro'):
                previous_room = state['room']
                before = state.get('confirm_override_count', 0)
                self.send('confirm')
                sequence = self.sequence

                def intro_skipped():
                    now = self.sample()
                    confirm = now.get('last_confirm', {})
                    require(confirm.get('status') not in ('not_consumed', 'cancelled_by_state_change'),
                            f'{self.name}: normal intro Enter query was not observed')
                    return now if (now.get('room') != previous_room and
                                   now.get('confirm_override_count', 0) == before + 1 and
                                   confirm.get('sequence') == sequence and confirm.get('status') == 'injected') else None

                bridge.poll(intro_skipped, 20)
                print(f'{self.name}: normal intro Enter skip changed room', flush=True)
                continue
            if state.get('room_name') != 'rm_InitRoom':
                return
            startup = state.get('startup') or {}
            stage = startup.get('init_step')
            if stage not in (0, 1, 2, 3, 4):
                self.send('inspect')
                self.send('screenshot')
                raise RuntimeError(f'{self.name}: unhandled startup stage {stage}; screenshot retained')
            if stage == 0:
                require(startup.get('lang_option') == 0, 'English must be the observed default test choice')
            choice = 'hnShow' if stage == 2 else 'useName' if stage == 3 else None
            if choice:
                require(startup.get('current_option') in (0, 1), 'Unknown pending startup choice')
                if startup['current_option'] == 0:
                    self.send('startup_next')

                    def selected():
                        now = self.sample()
                        return now if (now.get('startup') or {}).get('current_option') == 1 else None

                    bridge.poll(selected, 10)
            if stage == 4:
                require(startup.get('current_option') == 0, 'Final review must select normal completion')
                require(startup.get('hnShow') == 1 and startup.get('useName') == 1,
                        'Final review does not contain both selected opt-outs')
                self.send('screenshot')  # Retain actual game-rendered final review evidence.
            before = self.sample().get('confirm_override_count', 0)
            self.send('confirm')
            confirmation_sequence = self.sequence

            def consumed():
                now = self.sample()
                confirm = now.get('last_confirm', {})
                if confirm.get('status') in ('not_consumed', 'cancelled_by_state_change'):
                    raise RuntimeError(f'{self.name}: startup confirm was not consumed')
                return now if (confirm.get('status') == 'injected' and
                               confirm.get('sequence') == confirmation_sequence and
                               confirm.get('override_calls') == 1 and
                               now.get('confirm_override_count', 0) == before + 1) else None

            bridge.poll(consumed, 15)

            def progressed():
                now = self.sample()
                return now if (now.get('room_name') != 'rm_InitRoom' or
                               (now.get('startup') or {}).get('init_step') != stage) else None

            advanced_state = bridge.poll(progressed, 15)
            if choice:
                require((advanced_state.get('startup') or {}).get(choice) == 1,
                        f'{self.name}: normal confirmation did not commit the selected opt-out')
            print(f'{self.name}: normal startup stage {stage} advanced', flush=True)
        raise RuntimeError(f'{self.name}: startup did not finish within its finite step budget')

    def sample(self, require_alive=True):
        if require_alive:
            require(self.process.poll() is None and bridge.process_matches(self.pid, self.root),
                    f'{self.name}: owned game stopped unexpectedly')
        state, guard, ready = (bridge.read(self.root / item) for item in
                               ('state.json', 'guard-ready.json', 'bridge-ready.json'))
        bridge.validate(state, guard, ready, self.pid)
        return state

    def send(self, verb):
        self.sequence += 1
        bridge.command(self.root, self.sequence, verb)

        def ack():
            state = self.sample(require_alive=verb != 'quit')
            if state.get('last_sequence') != self.sequence:
                return None
            result = state.get('result', {})
            require(result.get('status') == 'accepted' and result.get('verb') == verb,
                    f'{self.name}: command {verb} rejected: {result}')
            return state

        return bridge.poll(ack, 25)

    def quit(self):
        state = self.send('quit')
        require(self.process.wait(timeout=30) == 0, f'{self.name}: launcher/game did not exit normally')
        print(f'{self.name}: quit acknowledged and clean exit verified', flush=True)
        return state

    def cleanup(self):
        # Popen owns this process handle. Closing its native job also ends its children.
        if self.process and self.process.poll() is None:
            self.process.terminate()
            self.process.wait(timeout=10)
        if self.log:
            self.log.close()


def main():
    originals_unchanged()
    evidence = LOCAL / 'lan-runs' / uuid.uuid4().hex
    evidence.mkdir(parents=True)
    seats = [Seat('host', evidence), Seat('guest', evidence)]
    result = {'scope': 'Two real clients, LAN lobby only; no stage played', 'result': 'FAIL'}
    try:
        for seat in seats:
            seat.launch()
        host, guest = seats
        require(host.pid != guest.pid, 'The test requires two distinct game processes')
        host_lobby = host.send('host_lan')
        require(host_lobby.get('lan', {}).get('in_lobby_menu') is True,
                'Host did not enter the real lobby menu')
        guest_lobby = guest.send('join_loopback')
        require(guest_lobby.get('lan', {}).get('in_lobby_menu') is True,
                'Guest did not enter the real lobby menu')

        def pair():
            return connected_pair(host.sample(), guest.sample())

        first = bridge.poll(pair, 35)
        # Observe persistent connection and liveness, not a single cached snapshot.
        def live_pair():
            current = pair()
            if current and all(current[name]['frame'] > first[name]['frame'] and
                               current[name]['heartbeat_ms'] > first[name]['heartbeat_ms']
                               for name in ('host', 'guest')):
                return current
            return None

        connected = bridge.poll(live_pair, 15)
        (evidence / 'connected-snapshots.json').write_text(json.dumps(connected, indent=2), encoding='utf-8')
        print(f"LAN lobby verified: two live processes, real loopback sockets, assigned guest {connected['assigned_guest_id']}", flush=True)
        result['connected'] = connected
        # Controlled teardown: host stops first while guest is live, then guest handles disconnect.
        result['host_quit_state'] = host.quit()
        result['guest_quit_state'] = guest.quit()
        originals_unchanged()
        result.update(result='PASS', original_install_and_saves_unchanged=True)
    except Exception as error:
        result['error'] = str(error)
        print(f'RESULT: FAIL: {error}', flush=True)
    finally:
        for seat in seats:
            seat.cleanup()
        try:
            originals_unchanged()
            result['original_install_and_saves_unchanged'] = True
        except Exception as error:
            result.update(result='FAIL', original_integrity_error=str(error))
        (evidence / 'result.json').write_text(json.dumps(result, indent=2), encoding='utf-8')
    print('Private evidence:', evidence, flush=True)
    if result['result'] != 'PASS':
        raise SystemExit(1)
    print('RESULT: PASS: two-client LAN lobby, independent identities, liveness and clean exit. No stage played.', flush=True)


if __name__ == '__main__':
    try:
        main()
    except Exception as error:
        print(f'RESULT: FAIL: startup/runner error: {error}', flush=True)
        raise SystemExit(1)
