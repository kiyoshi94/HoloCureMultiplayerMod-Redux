"""Drive two actual isolated clients into a stage through ordinary game menus."""
import argparse
import base64
import importlib.util
import json
import math
from pathlib import Path
import shutil
import uuid

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('lan', ROOT / 'tools/run-lan-baseline.py')
lan = importlib.util.module_from_spec(spec)
spec.loader.exec_module(lan)
bridge, require = lan.bridge, lan.require


def players(state, ids):
    stage = state.get('stage', {})
    if stage.get('status') != 'observed' or stage.get('player_map_count') != 2:
        return None
    rows = stage.get('players', [])
    if len(rows) != 2 or {p.get('player_id') for p in rows} != ids:
        return None
    engine_ids = set()
    for row in rows:
        if not row.get('live'):
            return None
        values = row.get('values', {})
        for name in ('id', 'x', 'y', 'currentHP', 'HP', 'SPD'):
            value = values.get(name)
            if type(value) not in (int, float) or not math.isfinite(value):
                return None
        if values['currentHP'] <= 0 or values['HP'] <= 0:
            return None
        engine_ids.add(values['id'])
    return rows if len(engine_ids) == 2 else None


def stage_pair(host, guest, ids, room):
    if not (host.get('hasConnected') and guest.get('hasConnected') and host.get('isHost') and
            not guest.get('isHost') and host.get('room') == guest.get('room') == room and
            host.get('room') != host.get('title_room')):
        return None
    for state in (host, guest):
        if not players(state, ids) or state.get('menu_kind') != 'none':
            return None
    return {'host': host, 'guest': guest}


def verify_duet(host, guest):
    guest_id = guest.sample()['clientID']
    data = {'duet_fixture': host.send('duet_prepare')}
    data['guest_special'] = guest.send('duo_fire')
    data['host_special'] = host.send('duo_fire')

    def duet_received():
        pair = {seat.name: seat.sample() for seat in (host, guest)}
        return pair if all(st['duets'].get('duets') == 1 and st['duets'].get('accepted_specials') == 2 and
            set((st['duets'].get('latest') or {}).get('players', [])) == {0, guest_id} and
            (st['duets'].get('latest') or {}).get('damage_multiplier') == 1.5 for st in pair.values()) else None

    data['duet_result'] = bridge.poll(duet_received, 15)
    return data


def verify_guest_dash(host, guest, sample_pair=None):
    guest_id = guest.sample()['clientID']

    def position(state):
        values = next(row['values'] for row in state['stage']['players'] if row['player_id'] == guest_id)
        point = values['x'], values['y']
        return point if all(type(value) in (int, float) for value in point) else None

    before = position(host.sample())
    guest.send('support_use_fixture')

    def moved_on_both():
        pair = sample_pair() if sample_pair else {'host': host.sample(), 'guest': guest.sample()}
        remote, local = pair['host'], pair['guest']
        host_position, guest_position = position(remote), position(local)
        if host_position is None or guest_position is None:
            return None
        cooldown = next((row['remaining'] for row in remote['support']['party']
                         if row['player_id'] == guest_id), 0)
        if cooldown <= 0 or math.dist(before, host_position) < 30 or math.dist(host_position, guest_position) > 5:
            return None
        return {'before': before, 'host_position': host_position, 'guest_position': guest_position,
                'displacement': math.dist(before, host_position), 'remaining_cooldown': cooldown}

    return bridge.poll(moved_on_both, 12)


def profile_balances(seats):
    coins = {seat.name: seat.sample().get('profile_coins') for seat in seats}
    require(all(type(value) in (int, float) and math.isfinite(value) for value in coins.values()),
            'Native profile coin balance unavailable')
    return coins


def saved_profile_balances(seats):
    balances = {}
    for seat in seats:
        path = seat.root / 'profile/AppData/Local/HoloCure/save_n.dat'
        saved = json.loads(base64.b64decode(path.read_bytes()))
        balances[seat.name] = saved['holoCoins'] + saved['randomMoneyKey']
    return balances


def equal_balances(first, second):
    return all(math.isclose(first[name], second[name], rel_tol=0, abs_tol=1e-5) for name in first)


def verify_final_coins(seats, before):
    def paid():
        after = profile_balances(seats)
        delta = {name: after[name] - before[name] for name in before}
        return after if delta['host'] > 0 and math.isclose(delta['host'], delta['guest'], rel_tol=0, abs_tol=1e-5) else None

    after = bridge.poll(paid, 20)
    def saved():
        try:
            balances = saved_profile_balances(seats)
            return balances if equal_balances(balances, after) else None
        except (OSError, ValueError):
            return None

    on_disk = bridge.poll(saved, 10)
    return {'before': before, 'after': after, 'on_disk': on_disk, 'coins_each': after['host'] - before['host']}


def select_default(seat, kind, evidence, guest_dash=False):
    history = []
    path = evidence / f'{seat.name}-{kind}-selection.json'
    for _ in range(12):
        def controllable():
            state = seat.sample()
            if state.get('menu_kind') == 'lobby':
                return state
            if kind == 'character' and state.get('menu_kind') == 'support':
                return state
            require(state.get('menu_kind') == kind, f'{seat.name}: unexpected selector menu')
            return state if (state.get('selector') or {}).get('canControl') in (True, 1) else None

        before = bridge.poll(controllable, 15)
        if before['menu_kind'] == 'lobby':
            path.write_text(json.dumps(history, indent=2))
            return before
        history.append({'before': before})
        path.write_text(json.dumps(history, indent=2))
        if before['menu_kind'] == 'support':
            seat.send('screenshot')
            screenshot = seat.root / 'startup.png'
            shutil.copy2(screenshot, evidence / f'{seat.name}-support-picker.png')
            screenshot.unlink()
            after = seat.send('support_select_dash' if guest_dash and seat.name == 'guest' else 'support_select')
        else:
            after = seat.send('selector_select')
        history[-1]['acknowledged'] = after
        path.write_text(json.dumps(history, indent=2))
        print(f'{seat.name}: normal {kind} Select accepted; menu={after.get("menu_kind")}', flush=True)
    raise RuntimeError(f'{seat.name}: {kind} selector exhausted finite action budget')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--gameplay', action='store_true', help='Exercise native upgrade/special/death fixtures and actual revive/duet behavior')
    parser.add_argument('--probe', action='store_true', help='Save bounded native gameplay state around an actual special activation')
    parser.add_argument('--revives-only', action='store_true', help='Focused remaining spectator/return checks; skips already checked duet and boxes')
    parser.add_argument('--defeat-only', action='store_true', help='Focused full-party defeat and normal exit check')
    parser.add_argument('--host-first-defeat', action='store_true', help='Check host spectates first, then native defeat when the guest dies')
    parser.add_argument('--hotfix', action='store_true', help='Verify duet, box waiting and shared upgrades, then quit normally')
    parser.add_argument('--hotfix-finish', action='store_true', help='Verify remaining stamp, upgrade and host-special checks')
    parser.add_argument('--reward-fixes', action='store_true', help='Verify native level-ups, guest Hold, and a normal guest anvil')
    parser.add_argument('--reward-crash-probe', action='store_true', help='Replay repeated rewards with Sana, Flare, and a guest Piggy Bank')
    parser.add_argument('--reward-polish', action='store_true', help='Verify host and guest multi-use anvils before a party defeat')
    parser.add_argument('--run-finish-fixes', action='store_true', help='Check caution replication and guest Dash before native defeat')
    parser.add_argument('--stage-clear-payout', action='store_true', help='Check payout through the native stage clear path')
    parser.add_argument('--teammate-hud', action='store_true', help='Check teammate portraits, acquired icons and the final report')
    parser.add_argument('--loot-handoff', action='store_true', help='Check in-menu box, anvil, golden anvil and stamp handoffs')
    parser.add_argument('--loot-handoff-reward', choices=('box', 'anvil', 'golden_anvil', 'stamp'))
    parser.add_argument('--loot-hotfix', action='store_true', help='Check startup, personal collab eligibility and idol-weapon box restrictions')
    parser.add_argument('--guest-hotfix', choices=('night', 'pekora'), help='Check guest pickups and combat feedback on reported stages')
    parser.add_argument('--movement-hotfix', action='store_true', help='Check guest prediction with simulated 160 ms RTT and jitter')
    parser.add_argument('--ollie-merch-hotfix', action='store_true', help='Check two Ollies collecting merch with different skill levels')
    args = parser.parse_args()
    if args.stage_clear_payout:
        args.run_finish_fixes = True
    if args.reward_polish or args.host_first_defeat or args.run_finish_fixes or args.teammate_hud:
        args.defeat_only = True
    if args.reward_fixes or args.reward_crash_probe:
        args.hotfix = True
        args.revives_only = True
    if args.hotfix_finish:
        args.hotfix = True
        args.revives_only = True
    args.loot_handoff = args.loot_handoff or bool(args.loot_handoff_reward)
    if args.hotfix or args.defeat_only or args.loot_handoff or args.loot_hotfix or args.guest_hotfix or args.movement_hotfix or args.ollie_merch_hotfix:
        args.gameplay = True
        # The owner has installed/played the preview since the old manifest.
        # Keep the private runtime pinned; compare the original files against
        # their current contents for this run, without writing either directory.
        game = bridge.read(lan.LOCAL/'game-identity.json')
        saves = bridge.read(lan.LOCAL/'original-save-hashes.json')
        paths = [Path(game['game_directory']), Path(saves['directory'])]
        before = [lan.inventory(path) for path in paths]
        def verify_current_originals():
            require([lan.inventory(path) for path in paths] == before, 'Original install or saves changed during hotfix check')
        lan.originals_unchanged = verify_current_originals
    if args.defeat_only:
        args.revives_only = True
    if args.revives_only:
        args.gameplay = True
    lan.originals_unchanged()
    evidence = lan.LOCAL / 'stage-runs' / uuid.uuid4().hex
    evidence.mkdir(parents=True)
    seats = [lan.Seat('host', evidence), lan.Seat('guest', evidence)]
    scope = 'Real two-client movement with 80 ms delay per direction and jitter on movement messages' if args.movement_hotfix else (
        'Real two-client stage entry and idle synchronization; no movement injection')
    result = {'scope': scope, 'result': 'FAIL'}
    try:
        for seat in seats:
            seat.launch()
        host, guest = seats
        host.send('host_lan')
        guest.send('join_loopback')
        connected = bridge.poll(lambda: lan.connected_pair(host.sample(), guest.sample()), 35)
        result['connected'] = connected
        ids = {0, connected['assigned_guest_id']}
        for seat in seats:
            if args.reward_polish or args.run_finish_fixes or args.movement_hotfix:
                seat.send('support_unlock_fixture')
            seat.send('open_character')
            if args.gameplay and not args.reward_crash_probe:
                for _ in range(2):
                    bridge.poll(lambda: seat.sample() if (seat.sample().get('selector') or {}).get('canControl') else None, 10)
                    seat.send('selector_right')
            chosen = select_default(seat, 'character', evidence, guest_dash=args.run_finish_fixes or args.movement_hotfix)
            own = [p for p in chosen['lan']['lobby_players'] if p['player_id'] == chosen['clientID']]
            require(len(own) == 1 and own[0]['character'], f'{seat.name}: actual character was not selected')
            if args.reward_polish or args.run_finish_fixes or args.movement_hotfix:
                support = 3 if seat is host else 2 if args.run_finish_fixes or args.movement_hotfix else 1
                require(own[0].get('support') == support,
                        f'{seat.name}: character selection did not retain its support')
            if args.reward_crash_probe or args.loot_hotfix or args.guest_hotfix:
                verb = ('guest_' + args.guest_hotfix + '_lobby') if args.guest_hotfix else (
                    'startup_repro_lobby' if args.loot_hotfix else 'reward_repro_lobby')
                result[seat.name + '_repro_lobby'] = seat.send(verb)['result']
            if args.ollie_merch_hotfix:
                result[seat.name + '_ollie'] = seat.send('ollie_merch_lobby')['result']
        host.send('open_stage')
        selected = select_default(host, 'stage', evidence)
        if args.reward_crash_probe or args.loot_hotfix or args.guest_hotfix:
            result['repro_stage'] = host.send(verb)['result']
            selected = host.sample()
        selection = selected.get('selection') or {}
        require(selection.get('has_selected_map') is True, 'Normal selector did not select a stage')
        room = selection.get('selected_map')
        require(type(room) is int and room >= 0, 'Missing actual selected stage room')
        for seat in seats:
            seat.send('ready')
        def ready_to_start():
            state = host.sample()
            return state if state.get('selection', {}).get('start_button_visible') else None

        ready = bridge.poll(ready_to_start, 15)
        result['ready'] = ready
        result['start_ack'] = host.send('start_stage')
        entered = bridge.poll(lambda: stage_pair(host.sample(), guest.sample(), ids, room), 45)
        result['entered'] = entered
        print('Both actual clients entered the selected stage with two distinct live player instances.', flush=True)
        if args.guest_hotfix or args.movement_hotfix or args.ollie_merch_hotfix:
            bridge.poll(lambda: host.sample() if (host.sample().get('stage_menu') or {}).get('canControl') else None, 8)
            result['fixture_protection'] = host.send('guest_hotfix_protect')['result']

        def advancing():
            now = stage_pair(host.sample(), guest.sample(), ids, room)
            if not now:
                return None
            if not all(now[name]['stage']['time_num'] > entered[name]['stage']['time_num'] + 120 and
                       now[name]['heartbeat_ms'] > entered[name]['heartbeat_ms'] + 2000 for name in ('host', 'guest')):
                return None
            if not ((now['host']['stage'].get('enemy_count') or 0) > 0 and
                    now['guest']['stage']['tracked_entities']['count'] > 0):
                return None
            for name in ('PLAYERLEVEL', 'goldenHammer', 'goldenHammerPieces'):
                left = now['host']['stage']['synchronized_globals']['values'].get(name)
                right = now['guest']['stage']['synchronized_globals']['values'].get(name)
                if left is None or left != right:
                    return None
            for player_id in ids:
                left = next(p['values'] for p in now['host']['stage']['players'] if p['player_id'] == player_id)
                right = next(p['values'] for p in now['guest']['stage']['players'] if p['player_id'] == player_id)
                if math.hypot(left['x'] - right['x'], left['y'] - right['y']) > 32:
                    return None
            return now

        result['advancing'] = bridge.poll(advancing, 25)
        print('Stage clocks advanced, enemies replicated, and both player positions converged.', flush=True)
        if args.probe:
            for label in ('before-special', 'after-special', 'later-special', 'native-miniboss'):
                if label == 'after-special':
                    result['probe_fixture'] = host.send('duet_prepare')
                    result['probe_special'] = host.send('duo_fire')
                elif label == 'later-special':
                    first = host.sample()['frame']
                    bridge.poll(lambda: host.sample() if host.sample()['frame'] >= first + 60 else None, 10)
                elif label == 'native-miniboss':
                    result['probe_encounter_fixture'] = host.send('advance_miniboss_fixture')
                    bridge.poll(lambda: host.sample() if host.sample()['stage']['time_num'] >= 120 * 60 + 12 else None, 10)
                state = host.send('probe_gameplay')
                (evidence / (label + '.json')).write_text(json.dumps(state['result']['probe'], indent=2), encoding='utf-8')
                print('Saved native gameplay probe:', label, flush=True)
        def observed_combat():
            states = {seat.name: seat.sample() for seat in seats}
            report = states['host'].get('team_report') or {}
            rows = report.get('rows', [])
            if len(rows) == 2 and any(row.get('damage', 0) > 0 for row in rows):
                return states
            return None

        if not args.probe:
            result['observed_combat'] = bridge.poll(observed_combat, 20)
            print('The host recorded effective damage from actual stage combat.', flush=True)
        if args.teammate_hud:
            host.send('hud_items_fixture')
        for seat in seats:
            seat.send('show_team')

        def matching_builds():
            states = {seat.name: seat.sample() for seat in seats}
            views = {name: state.get('team_overview') or {} for name, state in states.items()}
            if not all(view.get('visible') and len(view.get('rows', [])) == 2 for view in views.values()):
                return None
            if args.teammate_hud:
                for view in views.values():
                    for row in view['rows']:
                        if ('portrait' not in row or not (row.get('specCD') or 0) > 0 or
                                not any('icon' in entry for entry in row['weapons'].get('entries', [])) or
                                not any(entry.get('id') == 'PiggyBank' and 'icon' in entry
                                        for entry in row['items'].get('entries', []))):
                            return None
            builds = {}
            for name, view in views.items():
                builds[name] = {row['player_id']: {key: row.get(key) for key in ('weapons', 'items', 'skills')}
                                for row in view['rows']}
                if set(builds[name]) != ids or not all(build['weapons'].get('available') and
                        build['weapons'].get('entries') for build in builds[name].values()):
                    return None
            return states if builds['host'] == builds['guest'] else None

        result['synchronized_team_builds'] = bridge.poll(matching_builds, 20)
        for seat in seats:
            seat.send('screenshot')
            shutil.copy2(seat.root / 'startup.png', evidence / f'{seat.name}-team-overview.png')
            (seat.root / 'startup.png').unlink()
            if not args.teammate_hud:
                seat.send('hide_panels')
        print('Host and guest team panels show matching acquired builds.', flush=True)
        if args.ollie_merch_hotfix:
            result['merch'] = {}
            verify_ollie_merch(host, guest, result['merch'])
            end_stage(host, guest, result)
        elif args.movement_hotfix:
            result['movement'] = {}
            verify_movement_prediction(host, guest, evidence, result['movement'])
            end_stage(host, guest, result)
        elif args.guest_hotfix:
            result['guest_fixes'] = {}
            verify_guest_fixes(host, guest, evidence, args.guest_hotfix, result['guest_fixes'])
            end_stage(host, guest, result)
        elif args.loot_hotfix:
            result['box_handoff'] = {}
            for opener, recipient in ((host, guest), (guest, host)):
                verify_loot_handoff(host, guest, opener, recipient, 'box', result['box_handoff'].setdefault(opener.name, {}), evidence)
            result['golden_anvil_eligibility'] = verify_golden_anvil_eligibility(host, guest)
            end_stage(host, guest, result)
        elif args.loot_handoff:
            result['loot_handoffs'] = {}
            rewards = (args.loot_handoff_reward,) if args.loot_handoff_reward else ('box', 'anvil', 'golden_anvil', 'stamp')
            for reward in rewards:
                for opener, recipient in ((host, guest), (guest, host)):
                    key = f'{opener.name}_passes_{reward}'
                    record = result['loot_handoffs'][key] = {}
                    verify_loot_handoff(host, guest, opener, recipient, reward, record, evidence)
            end_stage(host, guest, result)
        elif args.gameplay:
            if args.run_finish_fixes:
                if not args.stage_clear_payout:
                    result['caution_without_direction'] = host.send('caution_without_direction_fixture')['result']
                    print('Caution replication guard rejected an undefined direction.', flush=True)
                    result['guest_dash'] = verify_guest_dash(host, guest)
                    print('Guest Dash moved the host-side player and the guest saw the new position.', flush=True)
                    result['paired_specials'] = verify_duet(host, guest)
                    print('Two native specials still formed a synchronized duet.', flush=True)
                initial_coins = profile_balances(seats)
                require(equal_balances(initial_coins, saved_profile_balances(seats)), 'Initial private saves do not match loaded coin balances')
                result['run_coins_fixture'] = host.send('run_coins_fixture')['result']
                require(profile_balances(seats) == initial_coins, 'Run coins were paid before the finish')
            if args.reward_polish:
                result['guest_support'] = verify_guest_support(host, guest)
                result['multi_use_anvils'] = {}
                verify_multi_use_anvils(host, guest, result['multi_use_anvils'])
            if args.defeat_only:
                if args.stage_clear_payout:
                    result['gameplay'] = {'native_clear': host.send('stage_clear_fixture')['result']}
                else:
                    spectator_defeat(host, guest, result, host_first=args.host_first_defeat,
                                     unpaid=initial_coins if args.run_finish_fixes else None,
                                     evidence=evidence if args.teammate_hud else None)
                if args.run_finish_fixes:
                    result['final_coins'] = verify_final_coins(seats, initial_coins)
                    finish = 'stage clear' if args.stage_clear_payout else 'defeat'
                    print(f"Native {finish} credited {result['final_coins']['coins_each']:g} coins to each private save.", flush=True)
                end_finished(host, guest, result, cleared=args.stage_clear_payout)
                if args.run_finish_fixes:
                    require(profile_balances(seats) == result['final_coins']['after'], 'Leaving the results paid coins again')
            else:
                gameplay_features(host, guest, result, evidence, args.revives_only, args.defeat_only,
                                  args.hotfix, args.hotfix_finish, args.reward_fixes, args.reward_crash_probe)
            if not args.defeat_only and args.hotfix:
                end_stage(host, guest, result)
            elif not args.defeat_only:
                end_finished(host, guest, result)
        else:
            end_stage(host, guest, result)
        def matching_reports():
            states = {seat.name: seat.sample() for seat in seats}
            reports = [states[name].get('team_report') or {} for name in ('host', 'guest')]
            return states if reports[0].get('active') is False and reports[0].get('run', 0) > 0 and reports[0] == reports[1] else None

        result['matching_final_reports'] = bridge.poll(matching_reports, 10)
        for seat in seats:
            seat.send('show_report')
            seat.send('screenshot')
            shutil.copy2(seat.root / 'startup.png', evidence / f'{seat.name}-run-report.png')
        result['host_quit_state'] = host.quit()
        result['guest_quit_state'] = guest.quit()
        if args.run_finish_fixes:
            require(equal_balances(saved_profile_balances(seats), result['final_coins']['after']),
                    'Private saves changed payout after leaving the results')
        result['result'] = 'PASS'
    except Exception as error:
        result['error'] = str(error)
        print(f'RESULT: FAIL: {error}', flush=True)
        for seat in seats:
            if seat.pid:
                try:
                    result[f'{seat.name}_failure_state'] = seat.sample()
                except Exception as sample_error:
                    result[f'{seat.name}_failure_sample_error'] = str(sample_error)
    finally:
        for seat in seats:
            seat.cleanup()
        try:
            lan.originals_unchanged()
            result['original_install_and_saves_unchanged'] = True
        except Exception as error:
            result.update(result='FAIL', original_integrity_error=str(error))
        (evidence / 'result.json').write_text(json.dumps(result, indent=2), encoding='utf-8')
    print('Private evidence:', evidence, flush=True)
    require(result['result'] == 'PASS', 'Stage baseline did not pass; inspect private evidence')
    print('RESULT: PASS: two actual clients, ordinary stage entry, live players, advancing world, clean exit.', flush=True)


def verify_movement_prediction(host, guest, evidence, data):
    guest_id = guest.sample()['clientID']

    def prediction(state):
        view = state.get('movement_prediction') or {}
        for field in ('local_x', 'local_y', 'last_sent', 'last_ack'):
            value = view.get(field)
            require(type(value) in (int, float) and math.isfinite(value),
                    f'Missing movement diagnostic {field}')
        return view

    def position(state, player_id, required=True):
        rows = (state.get('stage') or {}).get('players', [])
        row = next((row for row in rows if row.get('player_id') == player_id), None)
        if row is None and not required:
            return None
        require(row is not None, 'Movement test lost a player')
        values = row.get('values') or {}
        point = (values.get('x'), values.get('y'))
        valid = all(type(value) in (int, float) and math.isfinite(value) for value in point)
        if not valid and not required:
            return None
        require(valid,
                'Movement test needs live player coordinates')
        return point

    def sample_pair():
        pair = {seat.name: seat.sample() for seat in (host, guest)}
        # Moving and dashing collects real XP. Complete incidental native
        # choices so an ordinary level-up cannot stall the movement check.
        if (pair['host'].get('stage_menu') or {}).get('leveled') and all(
                (peer.get('upgrade') or {}).get('leveled') and
                (peer.get('upgrade') or {}).get('controlsFree') for peer in pair.values()):
            choices = {seat.name: seat.send('upgrade_select')['result'] for seat in (guest, host)}
            data.setdefault('intervening_levelups', []).append(choices)
        return pair

    def wait_frames(seat, count):
        first = seat.sample()['frame']
        return bridge.poll(lambda: seat.sample() if seat.sample()['frame'] >= first + count else None, 8)

    def settle(required_ack):
        settled = []
        required_epoch = prediction(guest.sample()).get('epoch')

        def converged():
            pair = sample_pair()
            view = prediction(pair['guest'])
            server = position(pair['host'], guest_id, required=False)
            if server is None:
                return None
            local = (view['local_x'], view['local_y'])
            error = math.dist(local, server)
            if (view.get('epoch') == required_epoch and view['last_ack'] < required_ack) or error > 2.0:
                settled.clear()
                return None
            stamp = pair['guest']['frame']
            if not settled or settled[-1]['frame'] != stamp:
                settled.append({'frame': stamp, 'local': local, 'host': server, 'error': error})
            if len(settled) < 2:
                return None
            require(math.dist(settled[-1]['host'], settled[-2]['host']) <= 0.5,
                    'Host kept moving after the guest released input')
            if 'camera_x' in view and 'camera_y' in view:
                require(math.dist(local, (view['camera_x'], view['camera_y'])) <= 2.0,
                        'Guest camera did not follow its predicted position')
            return {'samples': settled, 'prediction': view}

        return bridge.poll(converged, 12)

    host.send('move_stop')
    guest.send('move_stop')
    data['latency'] = guest.send('movement_delay_160')['result']
    configured = prediction(guest.sample())
    require(configured.get('test_one_way_ms') == 80 and configured.get('test_jitter_ms') == 15,
            'Movement latency simulation was not configured for 80 ms each way with 15 ms jitter')
    data['initial'] = settle(prediction(guest.sample())['last_sent'])
    data['phases'] = []

    for verb, axis in (('move_right', (1, 0)), ('move_left', (-1, 0)), ('move_diag', (1, 1))):
        before = prediction(guest.sample())
        phase = {'command': verb, 'before': before}
        data['phases'].append(phase)
        guest.send(verb)
        moved = wait_frames(guest, 24)
        after = prediction(moved)
        delta = (after['local_x'] - before['local_x'], after['local_y'] - before['local_y'])
        require(math.dist((0, 0), delta) > 8, 'Guest input did not move the predicted character')
        require(all(component * direction > 0 for component, direction in zip(delta, axis) if direction),
                'Guest prediction moved in the wrong direction')
        phase['moving'] = after
        response = after.get('last_input_response') or {}
        require(response.get('before_ack') and response.get('distance', 0) > 0 and response.get('frames', 99) <= 2,
                'Guest input did not change the native character position within two frames before acknowledgement')
        stopped = guest.send('move_stop')
        phase['settled'] = settle(prediction(stopped)['last_sent'])
        require(phase['settled']['prediction'].get('predicted_before_ack', 0) > 0,
                'Guest movement was never predicted before host acknowledgement')

    guest.send('move_right')
    wait_frames(guest, 12)
    data['pause_request'] = host.send('pause_stage')['result']

    def both_paused():
        pair = sample_pair()
        return pair if (pair['host'].get('stage_menu') or {}).get('paused') and (
            pair['guest'].get('hasHostPaused') or pair['guest'].get('waiting_for_party') or
            prediction(pair['guest']).get('blocked')) else None

    data['paused'] = bridge.poll(both_paused, 10)
    paused_position = prediction(wait_frames(guest, 12))
    later_position = prediction(wait_frames(guest, 12))
    require(math.dist((paused_position['local_x'], paused_position['local_y']),
                      (later_position['local_x'], later_position['local_y'])) <= 0.5,
            'Guest prediction kept moving while the host paused')
    guest.send('move_stop')
    data['resume_request'] = host.send('pause_back')['result']
    bridge.poll(lambda: True if not (host.sample().get('stage_menu') or {}).get('paused') and
                not prediction(guest.sample()).get('blocked') else None, 10)
    data['after_pause'] = settle(prediction(guest.sample())['last_sent'])
    print('Delayed guest inputs predicted locally and converged after release, reversal, diagonal movement and pause.', flush=True)

    # The diagonal phase ends beside the right-hand spawn pillar. Return to
    # the open spawn row before measuring the native Dash distance.
    guest.send('move_up')
    wait_frames(guest, 24)
    stopped = guest.send('move_stop')
    data['dash_open_row'] = settle(prediction(stopped)['last_sent'])
    guest.send('move_right')
    wait_frames(guest, 12)
    stopped = guest.send('move_stop')
    data['dash_start'] = settle(prediction(stopped)['last_sent'])
    data['dash'] = verify_guest_dash(host, guest, sample_pair)
    data['after_dash'] = settle(prediction(guest.sample())['last_sent'])

    remote_before = prediction(guest.sample()).get('remote_interpolations', 0)
    data['remote_start'] = position(host.sample(), 0)
    host.send('move_right')
    wait_frames(host, 24)
    host.send('move_stop')

    def remote_converged():
        pair = sample_pair()
        view = prediction(pair['guest'])
        server = position(pair['host'], 0, required=False)
        rendered = position(pair['guest'], 0, required=False)
        if server is None or rendered is None:
            return None
        if math.dist(server, data['remote_start']) <= 8 or math.dist(server, rendered) > 2:
            return None
        return {'host': server, 'guest': rendered, 'prediction': view} if view.get(
            'remote_interpolations', 0) > remote_before else None

    data['remote_finished'] = bridge.poll(remote_converged, 12)
    require(data['remote_finished']['prediction'].get('delayed_command_count', 0) > 0 and
            data['remote_finished']['prediction'].get('delayed_snapshot_count', 0) > 0,
            'Movement messages did not pass through both simulated delay queues')
    data['latency_off'] = guest.send('movement_delay_off')['result']
    data['final'] = settle(prediction(guest.sample())['last_sent'])
    guest.send('screenshot')
    shutil.copy2(guest.root / 'startup.png', evidence / 'guest-predicted-movement.png')
    (guest.root / 'startup.png').unlink()
    print('Guest Dash reconciled, and the host character used remote interpolation.', flush=True)


def verify_ollie_merch(host, guest, data):
    guest_id = guest.sample()['clientID']
    data['owner_skill'] = host.send('merch_owner_skill')['result']

    def skills(owner, visitor):
        state = host.sample()
        rows = {row['player_id']: row for row in (state.get('merch_fixture') or {}).get('players', [])}
        return state if rows.get(0, {}).get('has_merch_skill') == owner and rows.get(guest_id, {}).get('has_merch_skill') == visitor else None

    data['different_skills'] = bridge.poll(lambda: skills(True, False), 10)
    data['spawn'] = host.send('merch_at_guest')['result']
    data['ineligible_collision'] = host.send('merch_collision_guest')['result']
    start = host.sample()['frame']

    def remained():
        state = host.sample()
        fixture = state.get('merch_fixture') or {}
        merch = fixture.get('merch', {})
        blocked = fixture.get('collision', {}).get('blocked', 0)
        return state if state['frame'] >= start + 30 and blocked > 0 and merch.get('exists') and not merch.get('picked') else None

    data['ineligible_preserved'] = bridge.poll(remained, 10)
    baseline = data['ineligible_preserved']['merch_fixture']['collision']['eligible']
    data['guest_skill'] = host.send('merch_guest_skill')['result']
    data['both_skilled'] = bridge.poll(lambda: skills(True, True), 10)
    data['pickup_levelups'] = []
    collision_sent = False

    for _ in range(16):
        def next_event():
            nonlocal collision_sent
            pair = {seat.name: seat.sample() for seat in (host, guest)}
            state = pair['host']
            menu = state.get('stage_menu') or {}
            if menu.get('leveled') and all((peer.get('upgrade') or {}).get('leveled') and
                                          (peer.get('upgrade') or {}).get('controlsFree') for peer in pair.values()):
                return 'levelup', pair
            fixture = state.get('merch_fixture') or {}
            merch = fixture.get('merch', {})
            collision = fixture.get('collision', {})
            if menu.get('paused'):
                return None
            if collision.get('eligible', 0) > baseline and collision.get('last_collector') == guest_id and (
                    not merch.get('exists') or merch.get('picked')):
                return 'collected', pair
            if not collision_sent and merch.get('exists'):
                data['eligible_collision'] = host.send('merch_collision_guest')['result']
                collision_sent = True
            return None

        event, pair = bridge.poll(next_event, 12)
        if event == 'collected':
            data['eligible_collected'] = pair['host']
            break
        data['pickup_levelups'].append({seat.name: seat.send('upgrade_select')['result'] for seat in (guest, host)})
        frame = host.sample()['frame']
        bridge.poll(lambda: host.sample() if host.sample()['frame'] >= frame + 30 else None, 5)
    require('eligible_collected' in data, 'Eligible Ollie did not complete the native merch collision')
    require(data['eligible_collected']['merch_fixture']['active_player_context'] == 0,
            'Merch collection left the wrong player context active')
    print('An Ollie without the skill left the merch available; after learning it, the same guest collected it safely.', flush=True)


def verify_guest_fixes(host, guest, evidence, mode, data):
    guest_id = guest.sample()['clientID']
    data['pickup_without_metadata'] = guest.send('guest_pickup_without_metadata')['result']
    require(data['pickup_without_metadata']['createdTime'] is None and
            data['pickup_without_metadata']['spritePlaybackSpeed'] is None,
            'The pickup fixture unexpectedly had replica animation metadata')
    frame = guest.sample()['frame']
    bridge.poll(lambda: guest.sample() if guest.sample()['frame'] >= frame + 12 else None, 5)

    def live_pickups():
        state = guest.sample()
        rows = state.get('pickup_view', {}).get('entries', [])
        visible = [row for row in rows if row.get('isInView') in (True, 1) and
                   row.get('visible') in (True, 1) and
                   isinstance(row.get('image_alpha'), (int, float)) and row['image_alpha'] > 0 and
                   isinstance(row.get('sprite_index'), (int, float)) and row['sprite_index'] >= 0]
        return state if visible else None

    data['visible_pickups_before_menu'] = bridge.poll(live_pickups, 20)
    guest.send('screenshot')
    shutil.copy2(guest.root / 'startup.png', evidence / 'guest-pickups-before-menu.png')
    (guest.root / 'startup.png').unlink()
    print('Guest has visible pickups before opening any reward menu.', flush=True)
    def feedback_played():
        state = guest.sample()
        feedback = state.get('combat_feedback') or {}
        return state if feedback.get('played_sounds', 0) > 0 and feedback.get('active_audio_observations', 0) > 0 and feedback.get('displayed_damage', 0) > 0 else None
    data['combat_feedback'] = bridge.poll(feedback_played, 20)
    print('Guest played replicated sounds and displayed native damage text from real combat.', flush=True)

    def rocket_level():
        rows = host.sample().get('team_overview', {}).get('rows', [])
        return next((entry['level'] for row in rows if row['player_id'] == guest_id
                     for entry in row.get('weapons', {}).get('entries', [])
                     if entry['id'] == 'RocketLauncher'), 0)

    data['starting_rocket_level'] = rocket_level()
    data['levelups'] = []
    picked_gambler = False
    for cycle in range(16):
        already_open = (host.sample().get('upgrade') or {}).get('leveled')
        goal_done = rocket_level() >= 4 and picked_gambler if mode == 'pekora' else cycle >= 2
        if goal_done and not already_open:
            break
        fixture = None if already_open else host.send('upgrade_repeat_fixture')
        level_before = host.sample()['stage']['synchronized_globals']['values']['PLAYERLEVEL']
        choices = {}
        for seat in (guest, host):
            def ready():
                state = seat.sample()
                menu = state.get('upgrade') or {}
                return state if menu.get('leveled') and menu.get('canControl') and menu.get('controlsFree') else None
            state = bridge.poll(ready, 15)
            menu = state['upgrade']
            if seat is guest and mode == 'pekora':
                preferred = ('RocketLauncher',) if picked_gambler else ('Gambler', 'RocketLauncher')
                target = next((index for name in preferred for index, option in enumerate(menu.get('options', []))
                               if option.get('optionID') == name), None)
                if target is not None:
                    offset = target - int(menu['levelOptionSelect'])
                    for _ in range(abs(offset)):
                        guest.send('upgrade_down' if offset > 0 else 'upgrade_up')
            choices[seat.name] = seat.send('upgrade_select')['result']
            if seat is guest:
                choice = choices[seat.name]['before']
                picked_gambler = picked_gambler or choice['options'][int(choice['levelOptionSelect'])]['optionID'] == 'Gambler'
        def resumed():
            pair = {seat.name: seat.sample() for seat in (host, guest)}
            unpaused = all(not (state.get('stage_menu') or {}).get('paused') and
                           not (state.get('upgrade') or {}).get('leveled') and
                           not state.get('waiting_for_party') for state in pair.values())
            next_level = pair['host']['stage']['synchronized_globals']['values']['PLAYERLEVEL'] > level_before
            next_menu = all((state.get('upgrade') or {}).get('leveled') and
                            (state.get('upgrade') or {}).get('controlsFree') for state in pair.values())
            return pair if unpaused or (next_level and next_menu) else None
        bridge.poll(resumed, 15)
        data['levelups'].append({'fixture': fixture, 'choices': choices, 'rocket_level': rocket_level()})
        frame = host.sample()['frame']
        bridge.poll(lambda: host.sample() if host.sample()['frame'] >= frame + 30 else None, 6)
    require(not (host.sample().get('stage_menu') or {}).get('paused'), 'Native queued level-ups did not finish')
    if mode == 'pekora':
        require(rocket_level() >= 4, 'Pekora did not reach Rocket Launcher level 4 through native reward choices')
        require(picked_gambler, 'The guest did not take Gambler through a native reward menu')
        data['buff_pickup'] = guest.send('guest_buff_pickup_fixture')['result']
        require(data['buff_pickup']['pickup_buff_calls_skipped'] > 0 and
                data['buff_pickup']['display_replica_unchanged'],
                'The native Gambler pickup callback did not exercise the guest buff guard')
    data['visible_pickups_after_menus'] = bridge.poll(live_pickups, 15)
    return data


def end_stage(host, guest, result):
    def controllable_pause():
        state = host.sample()
        menu = state.get('stage_menu') or {}
        return state if menu.get('canControl') and menu.get('paused') else None

    def controllable_stage():
        state = host.sample()
        menu = state.get('stage_menu') or {}
        return state if menu.get('canControl') and not menu.get('paused') else None

    bridge.poll(controllable_stage, 10)
    host.send('pause_stage')
    menu_history = []
    for _ in range(7):
        state = bridge.poll(controllable_pause, 10)
        menu_history.append(state['stage_menu'])
        if state['stage_menu'].get('pauseOption') == 5:
            break
        host.send('pause_down')
    else:
        raise RuntimeError('Normal pause navigation did not reach Quit')
    host.send('pause_confirm')
    def quit_confirmation():
        state = controllable_pause()
        return state if state and state['stage_menu'].get('quitConfirm') and state['stage_menu'].get('quitOption') == 0 else None

    bridge.poll(quit_confirmation, 10)
    result['normal_quit_confirmation'] = host.send('pause_confirm')
    result['pause_navigation'] = menu_history
    for seat in (host, guest):
        def title():
            now = seat.sample()
            return now if (now.get('room') == now.get('title_room') or now.get('room_name') == 'rm_UnlockRoom') and not now.get('hasConnected') else None
        bridge.poll(title, 25)


def verify_golden_anvil_eligibility(host, guest):
    guest_id = guest.sample()['clientID']

    def levels(player):
        rows = host.sample()['team_overview']['rows']
        return {weapon['id']: weapon['level'] for row in rows if row['player_id'] == player
                for weapon in row['weapons']['entries']}

    def eligible():
        return host.send('golden_anvil_eligibility')['result']['eligible']

    require(not eligible(), 'Starter weapons opened the golden anvil drop gate')
    host.send('golden_anvil_split_fixture')
    bridge.poll(lambda: levels(0).get('BLBook') == 7 and levels(guest_id).get('PsychoAxe') == 7, 12)
    split = eligible()
    require(not split, 'Weapons split between two teammates opened the golden anvil drop gate')
    host.send('golden_anvil_guest_pair_fixture')
    bridge.poll(lambda: levels(guest_id).get('BLBook') == 7, 12)
    own_pair = eligible()
    require(own_pair, 'A valid pair owned only by the guest did not open the golden anvil drop gate')
    print('Golden anvil eligibility stayed closed for split weapons and opened for a guest-owned pair.', flush=True)
    return {'split': split, 'guest_pair': own_pair, 'host_weapons': levels(0), 'guest_weapons': levels(guest_id)}


def verify_loot_handoff(host, guest, opener, recipient, reward, record, evidence):
    flag = {'box': 'gotBox', 'anvil': 'gotAnvil', 'golden_anvil': 'gotGoldenAnvil', 'stamp': 'gotSticker'}[reward]
    old_owner = opener.sample()['clientID']
    new_owner = recipient.sample()['clientID']

    def states():
        return {seat.name: seat.sample() for seat in (host, guest)}

    def menu_ready(seat):
        state = seat.sample()
        menu = state.get('stage_menu') or {}
        return state if menu.get(flag) and menu.get('canControl') and not state.get('waiting_for_party') else None

    def ticket_matches(state, owner, revision, ticket=None):
        active = state.get('loot', {}).get('interaction') or {}
        return (active.get('opener') == old_owner and active.get('recipient') == owner and
                active.get('preference_revision') == revision and active.get('phase') == 'offered' and
                (ticket is None or active.get('ticket') == ticket))

    def box_reveal(seat, confirms):
        for _ in range(6):
            state = bridge.poll(lambda: menu_ready(seat), 10)
            menu = state['stage_menu']
            if menu.get('boxOpenned'):
                return state
            confirms.append(seat.send('loot_confirm')['result'])
            before_frame = state['frame']
            bridge.poll(lambda: seat.sample() if seat.sample()['frame'] >= before_frame + 40 else None, 6)
        raise RuntimeError(f'{seat.name}: native box reveal did not complete')

    def money(state):
        return state['stage']['synchronized_globals']['values'].get('currentRunMoneyGained')

    def weapon_levels(state, player):
        rows = state.get('team_overview', {}).get('rows', [])
        return {entry['id']: entry['level'] for row in rows if row['player_id'] == player
                for entry in row.get('weapons', {}).get('entries', [])}

    def capture(seat, label):
        seat.send('screenshot')
        screenshot = seat.root / 'startup.png'
        shutil.copy2(screenshot, evidence / f'{opener.name}-passes-{reward}-{label}.png')
        screenshot.unlink()

    record['spawn'] = host.send(f'{reward}_{opener.name}_fixture')['result']
    require(record['spawn']['opener'] == old_owner, 'The fixture targeted a different opener')

    def original_menu():
        pair = states()
        selected = pair[opener.name]
        menu = selected.get('stage_menu') or {}
        return pair if (menu.get(flag) and menu.get('canControl') and not selected.get('waiting_for_party') and
                        pair[recipient.name].get('waiting_for_party') and
                        all(ticket_matches(state, old_owner, 0) for state in pair.values())) else None

    record['opened'] = bridge.poll(original_menu, 15)
    if reward == 'box':
        record['revealed'] = box_reveal(opener, record.setdefault('opener_confirms', []))['stage_menu']
        require(record['revealed'].get('box_offers') and record['revealed'].get('currentBoxItem') == 0,
                'The opener did not stop after revealing the original, unclaimed offers')
        capture(opener, 'pass-button')
        owner = next(row for row in record['opened']['host']['team_overview']['rows'] if row['player_id'] == old_owner)
        starter = owner['weapons']['entries'][0]['id']
        contains_idol_weapon = any(offer['optionID'] == starter and offer['optionType'] == 'Weapon'
                                   for offer in record['revealed']['box_offers'])
        require(opener.send('loot_pass_state')['result']['can_pass'] != contains_idol_weapon,
                'Box pass availability did not match its main-weapon offer')
        if contains_idol_weapon:
            record['idol_weapon_kept'] = True
            for _ in range(16):
                if not (opener.sample().get('stage_menu') or {}).get(flag):
                    break
                bridge.poll(lambda: menu_ready(opener), 10)
                opener.send('loot_confirm')
                frame = opener.sample()['frame']
                bridge.poll(lambda: opener.sample() if opener.sample()['frame'] >= frame + 20 else None, 6)
            bridge.poll(lambda: not (host.sample().get('stage_menu') or {}).get('paused') and
                        not guest.sample().get('waiting_for_party'), 12)
            print(f'{opener.name} kept a box with a main-weapon upgrade.', flush=True)
            return
    old_ticket = record['opened']['host']['loot']['interaction']['ticket']
    frozen = host.sample()
    clock = frozen['stage']['time_num']
    coins_before = money(frozen)
    levels_before = weapon_levels(frozen, new_owner)
    record['request'] = opener.send('loot_pass')['result']
    require(record['request']['recipient'] == new_owner, 'Pass request selected a different player')

    def transferred():
        pair = states()
        old_state, new_state = pair[opener.name], pair[recipient.name]
        old_menu, new_menu = old_state.get('stage_menu') or {}, new_state.get('stage_menu') or {}
        if not (old_state.get('waiting_for_party') and not old_menu.get(flag) and
                not new_state.get('waiting_for_party') and new_menu.get(flag) and new_menu.get('canControl') and
                all(ticket_matches(state, new_owner, 1, old_ticket) for state in pair.values())):
            return None
        require(new_menu.get('paused') and pair['host']['stage_menu'].get('paused') and
                pair['host']['stage']['time_num'] == clock, 'The host stage resumed during a loot transfer')
        require(money(pair['host']) == coins_before, 'The transfer credited or spent shared coins before a choice')
        return pair

    record['transferred'] = bridge.poll(transferred, 15)
    if reward == 'box':
        record['recipient_revealed'] = box_reveal(recipient, record.setdefault('recipient_reveal_confirms', []))['stage_menu']
        capture(recipient, 'recipient')
        capture(opener, 'waiting')
        for key in ('boxItemAmount', 'superBox', 'box_offers', 'boxCoinRate', 'boxCoinGain'):
            require(record['revealed'].get(key) == record['recipient_revealed'].get(key),
                    f'The box changed after handoff: {key}')
        hold = transferred()
        require(hold is not None, 'The stage did not remain paused through the transferred box reveal')

    confirms = record['confirms'] = []
    for _ in range(16):
        if not (recipient.sample().get('stage_menu') or {}).get(flag):
            break
        bridge.poll(lambda: menu_ready(recipient), 10)
        verb = {'stamp': 'stamp_close' if confirms else 'stamp_take_fixture',
                'golden_anvil': 'golden_anvil_close'}.get(reward, 'loot_confirm')
        confirms.append(recipient.send(verb)['result'])
        frame = recipient.sample()['frame']
        bridge.poll(lambda: recipient.sample() if recipient.sample()['frame'] >= frame + 20 else None, 6)

    def resumed():
        pair = states()
        return pair if all(not (st.get('stage_menu') or {}).get('paused') and not st.get('waiting_for_party') and
                           not (st.get('stage_menu') or {}).get(flag) for st in pair.values()) else None

    record['resumed'] = bridge.poll(resumed, 15)
    if reward == 'golden_anvil':
        record['left_unused_anvil'] = host.send('golden_anvil_depart_fixture')['result']
    if reward == 'anvil':
        def applied():
            state = host.sample()
            levels = weapon_levels(state, new_owner)
            return levels if sum(levels.values()) == sum(levels_before.values()) + 1 else None
        record['upgraded_weapons'] = bridge.poll(applied, 8)
    if reward == 'stamp':
        stamp = record['spawn']['fixture_mutations']['stamp_id']
        def equipped():
            return next((row for row in host.sample().get('stamp_slots', [])
                         if row['player_id'] == new_owner and stamp in row['slots']), None)
        record['equipped_stamp'] = bridge.poll(equipped, 8)
    print(f'{opener.name} passed the open {reward} to {recipient.name}; the run stayed paused.', flush=True)


def gameplay_features(host, guest, result, evidence, revives_only=False, defeat_only=False, hotfix=False,
                      hotfix_finish=False, reward_fixes=False, reward_crash_probe=False):
    data = result['gameplay'] = {'scope': 'Native gameplay handlers; disposable-profile fixture mutations explicitly recorded'}
    seats = (host, guest)
    guest_id = guest.sample()['clientID']
    def states():
        return {seat.name: seat.sample() for seat in seats}
    def wait_frames(count, timeout=15):
        first = host.sample()['stage']['time_num']
        return bridge.poll(lambda: host.sample() if host.sample()['stage']['time_num'] >= first + count else None, timeout)
    def upgrade(hold=False, expected_held=None, repeat=False):
        already_open = (host.sample().get('upgrade') or {}).get('leveled')
        verb = 'upgrade_repeat_fixture' if repeat else 'upgrade_next_fixture' if expected_held else 'upgrade_fixture'
        invocation = None if already_open else host.send(verb)
        choices = {}
        held = None
        for seat in (guest, host):
            def ready():
                st = seat.sample(); u = st.get('upgrade') or {}
                return st if u.get('leveled') and u.get('canControl') and u.get('controlsFree') else None
            menu = bridge.poll(ready, 15)['upgrade']
            if reward_crash_probe and seat is guest:
                # The game runs the requested collection at the end of the
                # current frame, while the native menu is still open.
                for peer in (host, guest):
                    peer.send('reward_gc_frame')
            if seat is guest and expected_held:
                require(any(option['optionID'] == expected_held for option in menu['options']),
                        'The next native menu omitted the held option')
            if seat is guest and hold:
                held = guest.send('upgrade_hold_fixture')['result'].get('held_id')
                require(held and held == menu['options'][int(menu['levelOptionSelect'])]['optionID'],
                        'Native Hold did not record the chosen option')
                guest.send('upgrade_down')
            choices[seat.name] = seat.send('upgrade_select')
        def resumed():
            pair = states()
            return pair if all(not (st.get('stage_menu') or {}).get('paused') and not (st.get('upgrade') or {}).get('leveled') and not st.get('waiting_for_party') for st in pair.values()) else None
        return {'fixture': invocation, 'choices': choices, 'held_id': held, 'resumed': bridge.poll(resumed, 20)}
    if reward_crash_probe:
        wait_frames(60)
        data['repeated_upgrades'] = []
        held = None
        for index in range(8):
            if index == 1:
                data['collection'] = host.send('reward_repro_gc')['result']
                wait_frames(60)
                data['piggy_bank'] = host.send('reward_repro_apply')['result']
                wait_frames(30)
            cycle = upgrade(repeat=True, hold=index == 0, expected_held=held if index == 1 else None)
            if index == 0:
                held = cycle['held_id']
                data['held_reward'] = held
            host.send('reward_gc_frame')
            data['repeated_upgrades'].append({
                'chosen': {seat: value['result']['before']['options'][int(value['result']['before']['levelOptionSelect'])]['optionID']
                           for seat, value in cycle['choices'].items()},
                'level': cycle['resumed']['host']['stage']['synchronized_globals']['values']['PLAYERLEVEL'],
            })
            print(f'Native reward cycle {index + 1} completed.', flush=True)
        return
    if not revives_only:
        data['upgrade_validation'] = 'Native experience pickup opens both players\' menus'
        data.update(verify_duet(host, guest))
        for seat in seats:
            seat.send('screenshot'); shutil.copy2(seat.root/'startup.png', evidence/f'{seat.name}-duet.png'); (seat.root/'startup.png').unlink()
        wait_frames(660, 20)
        data['duet_after_effect'] = states()
        require(not data['duet_after_effect']['host']['duets']['active'], 'Duet remained active after native effects ended')
        print('Two normal specials formed one synchronized duet; effect expiry ended the bonus.', flush=True)
        for opener, recipient in ((host,guest),(guest,host)):
            label = opener.name + '_passes_box'
            verify_loot_handoff(host, guest, opener, recipient, 'box', data.setdefault(label, {}), evidence)
    if hotfix:
        if reward_fixes:
            rewards = (('anvil', 'gotAnvil'),)
        elif hotfix_finish:
            rewards = (('stamp', 'gotSticker'),)
        else:
            rewards = (('anvil', 'gotAnvil'), ('stamp', 'gotSticker'))
        for reward, flag in rewards:
            record=data['guest_'+reward]={'spawn':host.send(reward+'_guest_fixture')}
            def chooser_ready():
                st=guest.sample(); menu=st.get('stage_menu') or {}
                return st if menu.get(flag) and menu.get('canControl') and not st.get('waiting_for_party') else None
            record['menu']=bridge.poll(chooser_ready,15)
            record['waiter']=bridge.poll(lambda: host.sample() if host.sample().get('waiting_for_party') else None,10)
            for _ in range(12):
                if not (guest.sample().get('stage_menu') or {}).get(flag): break
                bridge.poll(chooser_ready,10)
                record.setdefault('confirms',[]).append(guest.send('stamp_take_fixture' if reward=='stamp' else 'loot_confirm'))
                before=guest.sample()['frame']
                bridge.poll(lambda: guest.sample() if guest.sample()['frame']>=before+30 else None,5)
            def reward_closed():
                pair=states()
                return pair if all(not (st.get('stage_menu') or {}).get('paused') and not (st.get('stage_menu') or {}).get(flag) and not st.get('waiting_for_party') for st in pair.values()) else None
            record['resumed']=bridge.poll(reward_closed,15)
            if reward=='stamp':
                stamp=record['spawn']['result']['fixture_mutations']['stamp_id']
                require(any(r['player_id']==guest_id and stamp in r['slots'] for r in record['resumed']['host']['stamp_slots']), 'Guest stamp was not equipped on the host')
            print('Guest completed native '+reward+' menu; host wait cleared.',flush=True)
        data['upgrades'] = upgrade(hold=reward_fixes)
        print('Both native upgrade choices completed; waiting lock cleared.', flush=True)
        if reward_fixes:
            wait_frames(90)
            data['following_upgrades'] = upgrade(expected_held=data['upgrades']['held_id'])
            print('The held guest reward returned in the following native menu.', flush=True)
            return
        prior_specials=host.sample()['duets'].get('accepted_specials',0)
        data['after_menu_charge']=host.send('duet_prepare')
        data['after_menu_host_special']=host.send('duo_fire')
        def host_fired():
            st=host.sample(); special=st['duets'].get('last_attempt') or {}
            return st if st['duets'].get('accepted_specials',0)==prior_specials+1 and special.get('player_id')==0 and special.get('accepted') else None
        data['host_special_after_menus']=bridge.poll(host_fired,12)
        print('Host native special consumed its meter after the reward and upgrade menus.',flush=True)
        return
    data['enable_revives']=host.send('revive_enable')
    data['down_guest']=host.send('fatal_guest_fixture')
    def downed():
        pair=states()
        return pair if all(any(r['player_id']==guest_id for r in st['revives']['rows']) for st in pair.values()) else None
    data['spectating']=bridge.poll(downed,10)
    if not defeat_only:
        data['spectator_upgrade']=upgrade()
        wait_frames(120,10)
        require(any(r['player_id']==guest_id for r in host.sample()['revives']['rows']), 'Elapsed time revived spectator')
        data['clock_fixture']=host.send('advance_miniboss_fixture')
        def encounter():
            st=host.sample()
            return st if st['revives']['registered_encounters']>0 else None
        try:
            data['native_encounter']=bridge.poll(encounter,15)
        finally:
            probe=host.send('probe_gameplay'); (evidence/'boss-state.json').write_text(json.dumps(probe['result']['probe'],indent=2))
        data['native_boss_death']=host.send('kill_boss_fixture')
        def returned():
            pair=states()
            return pair if all(not any(r['player_id']==guest_id for r in st['revives']['rows']) and
                any(r['player_id']==guest_id for r in st['revives']['grace']) for st in pair.values()) else None
        data['boss_return']=bridge.poll(returned,15)
        hp=next(p['values'] for p in data['boss_return']['host']['stage']['players'] if p['player_id']==guest_id)
        require(abs(hp['currentHP']-hp['HP']*.5)<1.1, 'Return HP was not half maximum')
        wait_frames(305,15)
        require(not any(r['player_id']==guest_id for r in host.sample()['revives']['grace']), 'Return grace did not expire')
        print('Spectator waited until native boss clear, returned at half HP, and five-second grace expired.',flush=True)
        data['defeat_down_guest']=host.send('fatal_guest_fixture')
    data['defeat_fatal_collision']=host.send('fatal_host_fixture')
    def defeat():
        st=host.sample()
        return st if (st.get('stage_menu') or {}).get('gameOvered') and not st['team_report']['active'] else None
    data['native_defeat']=bridge.poll(defeat,20)


def verify_guest_support(host, guest):
    def equipped():
        pair = {seat.name: seat.sample() for seat in (host, guest)}
        for name, item in (('host', 'Shield'), ('guest', 'Potion')):
            support = pair[name].get('support', {})
            if support.get('id') != item or (support.get('cooldown') or 0) <= 0:
                return None
        return pair

    initial = bridge.poll(equipped, 12)
    guest_id = initial['guest']['clientID']
    def guest_hp(state):
        return next(row['values']['currentHP'] for row in state['stage']['players'] if row['player_id'] == guest_id)
    damaged = host.send('support_damage_fixture')
    hp_before = guest_hp(damaged)
    guest.send('support_use_fixture')

    def accepted():
        left, right = host.sample(), guest.sample()
        entry = next((row for row in left.get('support', {}).get('party', []) if row['player_id'] == guest_id), {})
        hp_after = guest_hp(left)
        if entry.get('remaining', 0) <= 0 or (right.get('support', {}).get('remaining') or 0) <= 0 or hp_after <= hp_before:
            return None
        return {'host_guest_support': entry, 'guest_support': right['support'], 'hp_before': hp_before, 'hp_after': hp_after}

    used = bridge.poll(accepted, 10)
    print('Host and guest selected distinct support items; the guest used Health Potion and healed on the host.', flush=True)
    return used


def verify_multi_use_anvils(host, guest, records):
    def sample_pair():
        return {seat.name: seat.sample() for seat in (host, guest)}

    def upgrade_total(state, player_id):
        for row in state.get('team_overview', {}).get('rows', []):
            if row['player_id'] == player_id:
                return sum(entry['level'] for kind in ('weapons', 'items') for entry in row[kind]['entries'])
        return 0

    for chooser in (host, guest):
        player_id = chooser.sample()['clientID']
        base_level = upgrade_total(host.sample(), player_id)
        require(base_level > 0, 'Anvil recipient has no native weapon level to upgrade')
        fixture = host.send(f'anvil_{chooser.name}_multi_fixture')['result']
        anvil_id = fixture['anvil_id']
        records[chooser.name] = {'fixture': fixture, 'uses': []}

        def ready():
            state = chooser.sample()
            menu = state.get('stage_menu') or {}
            return state if menu.get('gotAnvil') and menu.get('canControl') else None

        for remaining in (2, 1, 0):
            bridge.poll(ready, 15)
            for _ in range(12):
                state = chooser.sample()
                if not (state.get('stage_menu') or {}).get('gotAnvil'):
                    break
                bridge.poll(ready, 10)
                confirm = chooser.send('loot_confirm')
                records[chooser.name].setdefault('confirmations', []).append(confirm['result'])
                frame = chooser.sample()['frame']
                bridge.poll(lambda: chooser.sample() if chooser.sample()['frame'] >= frame + 20 else None, 8)

            def resumed():
                pair = sample_pair()
                if any((state.get('stage_menu') or {}).get('paused') or state.get('waiting_for_party')
                       for state in pair.values()):
                    return None
                return pair

            if remaining:
                bridge.poll(resumed, 10)
                host.send(f'anvil_{chooser.name}_away')

            def resolved():
                pair = resumed()
                if not pair:
                    return None
                if any(upgrade_total(state, player_id) != base_level + 3 - remaining for state in pair.values()):
                    return None
                anvils = {seat: next((row for row in state.get('anvils', []) if row['network_id'] == anvil_id), None)
                          for seat, state in pair.items()}
                if remaining:
                    row = anvils['host']
                    return anvils if row and row.get('remaining_uses') == remaining and anvils['guest'] else None
                return anvils if all(row is None for row in anvils.values()) else None

            records[chooser.name]['uses'].append({'remaining': remaining, 'observed': bridge.poll(resolved, 15)})
            if remaining and not (chooser.sample().get('stage_menu') or {}).get('gotAnvil'):
                host.send(f'anvil_{chooser.name}_again')
        print(f'{chooser.name}: native anvil offered three uses and disappeared for both players.', flush=True)
    return records


def spectator_defeat(host, guest, result, host_first=False, unpaid=None, evidence=None):
    data = result.setdefault('gameplay', {})
    first, survivor = (host, guest) if host_first else (guest, host)
    downed_id, survivor_id = first.sample()['clientID'], survivor.sample()['clientID']
    data['enable_revives'] = host.send('revive_enable')
    data['first_fatal_collision'] = host.send(f'fatal_{first.name}_fixture')
    earlier = host.sample()['stage']['time_num']

    def spectating():
        pair = {seat.name: seat.sample() for seat in (host, guest)}
        if not all(any(row['player_id'] == downed_id for row in state['revives']['rows']) and
                   not (state.get('stage_menu') or {}).get('gameOvered') for state in pair.values()):
            return None
        if pair[first.name]['revives'].get('spectator_target') != survivor_id:
            return None
        return pair if pair['host']['stage']['time_num'] >= earlier + 30 else None

    data['first_spectating'] = bridge.poll(spectating, 20)
    if evidence:
        survivor.send('screenshot')
        screenshot = survivor.root / 'startup.png'
        shutil.copy2(screenshot, evidence / f'{survivor.name}-teammate-spectating.png')
        screenshot.unlink()
    if unpaid is not None:
        require(profile_balances((host, guest)) == unpaid, 'First death paid coins before the party was defeated')
    print(f'{first.name} watched the living {survivor.name} while the stage advanced.', flush=True)
    data['last_fatal_collision'] = host.send(f'fatal_{survivor.name}_fixture')

    def defeated():
        state = host.sample()
        return state if (state.get('stage_menu') or {}).get('gameOvered') and not state['team_report']['active'] else None

    data['native_defeat'] = bridge.poll(defeated, 20)


def end_finished(host, guest, result, cleared=False):
    def final_on_both():
        pair = {seat.name: seat.sample() for seat in (host, guest)}
        report = pair['host'].get('team_report') or {}
        return pair if report.get('run', 0) and report.get('active') is False and all(
            state.get('team_report_visible') and state.get('team_report') == report for state in pair.values()) else None

    result['gameplay']['visible_final_report'] = bridge.poll(final_on_both, 15)
    history = result['gameplay']['gameover_navigation'] = []
    finish_flag, menu_delay = ('gameWon', 120) if cleared else ('gameOvered', 330)
    for _ in range(4):
        def ready():
            state = host.sample()
            menu = state.get('stage_menu') or {}
            return state if menu.get('canControl') and menu.get(finish_flag) and menu.get('gameOverTime', 0) >= menu_delay else None
        state = bridge.poll(ready, 20)
        if not history:
            for seat in (host, guest):
                seat.send('screenshot')
                screenshot = seat.root / 'startup.png'
                shutil.copy2(screenshot, seat.log_path.parent / f'{seat.name}-game-over.png')
                screenshot.unlink()
        history.append(state['stage_menu'])
        if state['stage_menu'].get('pauseOption') == 2:
            host.send('gameover_select')
            break
        host.send('gameover_down')
    else:
        raise RuntimeError('Normal game-over menu did not reach Quit')
    for seat in (host, guest):
        def title():
            now = seat.sample()
            in_title = now.get('room') == now.get('title_room')
            in_unlocks = cleared and now.get('room_name') == 'rm_UnlockRoom'
            return now if (in_title or in_unlocks) and not now.get('hasConnected') else None
        bridge.poll(title, 25)


if __name__ == '__main__':
    try:
        main()
    except Exception as error:
        print(f'RESULT: FAIL: {error}', flush=True)
        raise SystemExit(1)
