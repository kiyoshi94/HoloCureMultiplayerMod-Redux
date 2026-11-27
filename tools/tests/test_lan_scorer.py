"""Reject hollow lobby passes; these are scorer controls, not co-op simulation QA."""
import copy
import importlib.util
from pathlib import Path
import sys
import unittest

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
spec = importlib.util.spec_from_file_location('lan_scorer', TOOLS / 'run-lan-baseline.py')
scorer = importlib.util.module_from_spec(spec)
spec.loader.exec_module(scorer)


class LanScorerTests(unittest.TestCase):
    def setUp(self):
        rows = [{'player_id': 0, 'name': '0'}, {'player_id': 1, 'name': '1'}]
        base = {'hasConnected': True, 'player_count': 0, 'room': 0, 'title_room': 0,
                'lan': {'in_lobby_menu': True, 'lobby_players': rows}}
        self.host = copy.deepcopy(base)
        self.host.update(isHost=True, clientID=0)
        self.host['lan'].update(listener={'address': '127.0.0.1', 'port': 27016},
                                host_client_sockets=[{'player_id': 1, 'peer': {'address': '127.0.0.1', 'port': 50001}}])
        self.guest = copy.deepcopy(base)
        self.guest.update(isHost=False, clientID=1, hasObtainedClientID=True)
        self.guest['lan']['server_peer'] = {'address': '127.0.0.1', 'port': 27016}

    def test_complete_evidence(self):
        self.assertEqual(scorer.connected_pair(self.host, self.guest)['assigned_guest_id'], 1)

    def test_disconnected_or_unassigned_is_not_coop(self):
        for field, value in [('hasConnected', False), ('clientID', 0), ('hasObtainedClientID', False)]:
            guest = copy.deepcopy(self.guest)
            guest[field] = value
            self.assertIsNone(scorer.connected_pair(self.host, guest))

    def test_fake_or_wrong_socket_is_not_coop(self):
        host = copy.deepcopy(self.host)
        host['lan']['host_client_sockets'] = []
        self.assertIsNone(scorer.connected_pair(host, self.guest))
        host = copy.deepcopy(self.host)
        host['lan']['host_client_sockets'][0]['player_id'] = 2
        self.assertIsNone(scorer.connected_pair(host, self.guest))

    def test_peer_or_lobby_mismatch_fails(self):
        guest = copy.deepcopy(self.guest)
        guest['lan']['server_peer']['address'] = '192.0.2.1'
        self.assertIsNone(scorer.connected_pair(self.host, guest))
        guest = copy.deepcopy(self.guest)
        guest['lan']['lobby_players'][1]['name'] = 'stale-player'
        self.assertIsNone(scorer.connected_pair(self.host, guest))

    def test_room_mismatch_fails(self):
        guest = copy.deepcopy(self.guest)
        guest['room'] = 1
        self.assertIsNone(scorer.connected_pair(self.host, guest))


if __name__ == '__main__':
    unittest.main()
