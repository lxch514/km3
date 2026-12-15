import unittest
from copy import deepcopy

from lift_bench.ts_onboarding import plan_ts_onboarding


def status(raw):
    return bytes((0x9A, 0x2B, 0x60, 0x09, 0, 0, raw, 0))


SETUP = dict(reduction_ratio=36, travel_mm_per_output_rev=113.04, direction=-1,
             minimum=-20, maximum=80, speed_mm_s=0.3)


class OnboardingTests(unittest.TestCase):
    def test_new_id2_and_id4_activate_from_saved_settings_and_exact_response(self):
        for raw, wanted in ((0x00, 'pdf_00_10'), (0x10, 'pdf_00_10'),
                            (0x20, 'firmware_20_30'), (0x30, 'firmware_20_30')):
            with self.subTest(raw=raw):
                found = {4: status(raw), 2: status(raw)}
                rows, pending = plan_ts_onboarding(None, found, {2: SETUP, 4: SETUP})
                self.assertEqual(pending, {})
                self.assertEqual([r['node_id'] for r in rows], [2, 4])
                for row in rows:
                    self.assertEqual(row['motor_state_profile'], wanted)
                    self.assertEqual(row['response_policy'], 'verified_same_id')
                    self.assertEqual(row['bench_min_mm'], -20)
                    self.assertEqual(row['bench_max_mm'], 80)
                    self.assertEqual(row['direction'], -1)
                    self.assertEqual(row['reduction_ratio'], 36)
                    self.assertEqual(row['travel_mm_per_output_rev'], 113.04)
                    self.assertEqual(row['jog_speed_dps'], 19440)
                    self.assertNotIn('speed_mm_s', row)
                    self.assertNotIn('field_verified', row)
                    self.assertTrue(row['allow_identical_read_responses'])
                    for key in ('response_evidence', 'state_profile_evidence', 'rx_origin_evidence'):
                        self.assertIn(status(raw).hex(' ').upper(), row[key])
                        self.assertIn(f'0x{0x140 + row["node_id"]:03X}', row[key])
                    self.assertTrue(row['brake_ack_contract_verified'])
                    self.assertIn('p8/p9', row['brake_ack_evidence'])
                    self.assertIn('8C10', row['brake_ack_evidence'])

    def test_pending_requires_geometry_and_range_and_keeps_unknown_observation(self):
        found = {2: status(0x10), 4: status(0x31)}
        rows, pending = plan_ts_onboarding({}, found, {4: SETUP, 2: dict(minimum=-1, maximum=1)})
        self.assertEqual(rows, [])
        self.assertEqual(pending[2], {
            'node_id': 2, 'can_id': 0x142, 'raw_status': 0x10, 'reply_hex': '9A 2B 60 09 00 00 10 00',
            'status_profile': 'pdf_00_10', 'reason': 'needs_setup', 'configurable': True,
            'reduction_ratio': 36, 'travel_mm_per_output_rev': 113.04, 'direction': 1,
            'minimum': -1, 'maximum': 1, 'speed_mm_s': None,
        })
        self.assertEqual(pending[4]['reason'], 'unsupported_status')
        self.assertEqual(pending[4]['raw_status'], 0x31)
        self.assertIsNone(pending[4]['status_profile'])
        self.assertFalse(pending[4]['configurable'])

    def test_explicit_config_wins_and_absent_rows_do_not_consume_slots(self):
        manual = {'node_id': 4, 'direction': 1, 'motor_state_profile': 'pdf_00_10',
                  'field_verified': {'direction': False}}
        config = {'nodes': [dict(node_id=1), manual]}
        original = deepcopy(config)
        rows, pending = plan_ts_onboarding(config, {2: status(0x30), 4: status(0x30)},
                                           {2: SETUP, 4: SETUP})
        self.assertEqual(pending, {})
        self.assertEqual([r['node_id'] for r in rows], [4, 2])
        self.assertEqual(rows[0], manual)
        rows[0]['field_verified']['direction'] = True
        self.assertEqual(config, original)

    def test_legacy_ids_and_bad_bytes_do_not_create_automated_authority(self):
        for found in ([2, 4], {2: bytes.fromhex('9A 00 00 00 00 00 00 00'), 4: status(0)[:7]}):
            with self.subTest(found=found):
                rows, pending = plan_ts_onboarding({'nodes': [{'node_id': 4}]}, found, {2: SETUP})
                self.assertEqual(rows, [{'node_id': 4}])
                self.assertEqual(pending[2]['reason'], 'missing_status')
                self.assertIsNone(pending[2]['raw_status'])

    def test_capacity_is_deterministic_and_full_even_for_lower_id_without_setup(self):
        found = {node: status(0x30) for node in range(1, 7)}
        saved = {node: SETUP for node in range(2, 7)}
        rows, pending = plan_ts_onboarding({}, found, saved)
        self.assertEqual([r['node_id'] for r in rows], [2, 3, 4, 5])
        self.assertEqual({n: d['reason'] for n, d in pending.items()}, {1: 'capacity', 6: 'capacity'})
        self.assertFalse(pending[1]['configurable'])

    def test_invalid_setup_stays_pending_and_other_ratio_keeps_conservative_cap(self):
        for changed in (dict(direction=True), dict(minimum=1000), dict(maximum=1e20),
                        dict(reduction_ratio=float('nan')), dict(travel_mm_per_output_rev=0),
                        dict(minimum=0, maximum=1e-10)):
            with self.subTest(changed=changed):
                rows, pending = plan_ts_onboarding({}, {2: status(0x10)}, {2: dict(SETUP, **changed)})
                self.assertEqual(rows, [])
                self.assertEqual(pending[2]['reason'], 'needs_setup')
        rows, pending = plan_ts_onboarding({}, {2: status(0x10)}, {2: dict(SETUP, reduction_ratio=24)})
        self.assertEqual(pending, {})
        self.assertEqual(rows[0]['jog_speed_dps'], 3600)
