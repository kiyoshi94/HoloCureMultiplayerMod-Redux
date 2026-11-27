"""Negative controls for world evidence; these do not exercise game simulation."""
import copy
import importlib.util
from pathlib import Path
import sys
import unittest

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
spec = importlib.util.spec_from_file_location('stage_scorer', TOOLS / 'run-stage-baseline.py')
scorer = importlib.util.module_from_spec(spec)
spec.loader.exec_module(scorer)


class StageEvidenceTests(unittest.TestCase):
    def setUp(self):
        self.host = {'hasConnected': True, 'isHost': True, 'room': 17, 'title_room': 3,
                     'menu_kind': 'none', 'stage': {'status': 'observed', 'player_map_count': 2,
                     'players': [{'player_id': pid, 'live': True, 'values': {'id': 1000 + pid,
                                  'x': 10, 'y': 20, 'currentHP': 50, 'HP': 50, 'SPD': 3}}
                                 for pid in (0, 1)]}}
        self.guest = copy.deepcopy(self.host)
        self.guest['isHost'] = False
        # Engine instance IDs belong to each process, not to the network identity.
        for row in self.guest['stage']['players']:
            row['values']['id'] += 2000

    def pair(self):
        return scorer.stage_pair(self.host, self.guest, {0, 1}, 17)

    def test_distinct_process_engine_ids_are_valid(self):
        self.assertIsNotNone(self.pair())

    def test_count_without_live_instances_is_rejected(self):
        self.guest['stage']['players'][1]['live'] = False
        self.assertIsNone(self.pair())

    def test_alias_or_wrong_network_identity_is_rejected(self):
        self.guest['stage']['players'][1]['values']['id'] = 3000
        self.assertIsNone(self.pair())
        self.setUp()
        self.guest['stage']['players'][1]['player_id'] = 9
        self.assertIsNone(self.pair())

    def test_missing_nonfinite_or_dead_player_is_rejected(self):
        for field, value in (('x', None), ('y', float('nan')), ('currentHP', 0)):
            self.setUp()
            self.guest['stage']['players'][1]['values'][field] = value
            self.assertIsNone(self.pair())

    def test_lobby_partial_telemetry_or_wrong_room_is_rejected(self):
        for key, value in (('menu_kind', 'lobby'), ('room', 18)):
            self.setUp()
            self.guest[key] = value
            self.assertIsNone(self.pair())
        self.setUp()
        self.guest['stage']['status'] = 'partial'
        self.assertIsNone(self.pair())


if __name__ == '__main__':
    unittest.main()
