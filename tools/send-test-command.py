"""Send one bounded command to an identified, already-running private test build."""
import argparse
import importlib.util
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('bridge', ROOT / 'tools/check-test-bridge.py')
bridge = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bridge)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('seat', choices=('host', 'guest'))
    parser.add_argument('verb', choices=('snapshot', 'inspect', 'screenshot', 'confirm', 'startup_next',
        'host_lan', 'join_loopback', 'quit', 'open_character', 'selector_select', 'selector_left',
        'selector_right', 'selector_up', 'selector_down', 'ready', 'open_stage', 'start_stage',
        'pause_stage', 'pause_down', 'pause_confirm', 'pause_back', 'show_team', 'show_report', 'hide_panels'))
    parser.add_argument('--pid', required=True, type=int)
    args = parser.parse_args()
    root = ROOT / 'local/instances' / args.seat

    def sample(alive=True):
        if alive:
            bridge.require(bridge.process_matches(args.pid, root), 'Identified private test process is not alive')
        state, guard, ready = (bridge.read(root / name) for name in
                               ('state.json', 'guard-ready.json', 'bridge-ready.json'))
        bridge.validate(state, guard, ready, args.pid)
        return state

    current = bridge.poll(sample, 40)
    sequence = current['last_sequence'] + 1
    bridge.command(root, sequence, args.verb)

    def acknowledged():
        state = sample(alive=args.verb != 'quit')
        if state.get('last_sequence') != sequence:
            return None
        result = state.get('result', {})
        bridge.require(result.get('sequence') == sequence and result.get('verb') == args.verb,
                       'Command acknowledgment differs')
        bridge.require(result.get('status') == 'accepted', f'Command rejected: {result}')
        return result

    result = bridge.poll(acknowledged, 25)
    print(json.dumps(result, indent=2))
    if args.verb == 'quit':
        print('Quit acknowledged; owning launcher must verify normal exit separately.')


if __name__ == '__main__':
    try:
        main()
    except Exception as error:
        print(f'RESULT: FAIL: {error}')
        raise SystemExit(1)
