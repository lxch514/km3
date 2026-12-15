import socket
import struct
import unittest
from collections import deque
from unittest.mock import Mock

from lift_bench.ts_discovery import discover_ts5009, discover_ts5009_details


def frame(can_id, data=bytes.fromhex('9a 56 3b 09 cd 00 30 80'), *, dlc=8, raw_dlc=0):
    return struct.pack('=IBBBB8s', can_id, dlc, 0, 0, raw_dlc, data)


class FakeBus:
    def __init__(self, exchange):
        self.exchange = exchange
        self.sent = []
        self.options = []
        self.bound = None
        self.closed = False
        self.now = 0
        self.pending = deque()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.closed = True

    def setsockopt(self, *args):
        self.options.append(args)

    def bind(self, addr):
        self.bound = addr

    def settimeout(self, seconds):
        self.timeout = seconds

    def send(self, packet):
        self.sent.append(packet)
        self.pending.extend(self.exchange(len(self.sent), packet))
        return len(packet)

    def recvmsg(self, length):
        if not self.pending:
            self.now += self.timeout
            raise TimeoutError
        self.now += .001
        item = self.pending.popleft()
        if isinstance(item, Exception):
            raise item
        packet, flags, *source = item
        return packet, [], flags, source[0] if source else self.bound


def confirmed(request):
    return request, socket.MSG_CONFIRM | socket.MSG_DONTROUTE


class DiscoveryTests(unittest.TestCase):
    def run_scan(self, bus, scan=discover_ts5009, **kwargs):
        factory = Mock(return_value=bus)
        result = scan(socket_factory=factory, monotonic=lambda: bus.now,
                      link_flags=lambda _: 0x40001, **kwargs)
        factory.assert_called_once_with(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW)
        self.assertTrue(bus.closed)
        return result

    def test_scans_manual_range_once_and_matches_both_echo_orders(self):
        def exchange(node, request):
            reply = frame(0x140 + node), 0
            if node == 1:
                return [reply, confirmed(request)]
            if node == 32:
                return [confirmed(request), reply]
            return [confirmed(request)]

        bus = FakeBus(exchange)
        self.assertEqual(self.run_scan(bus), [1, 32])
        self.assertEqual(bus.bound, ('can1',))
        self.assertEqual(bus.sent, [
            struct.pack('=IB3x8s', can_id, 8, bytes.fromhex('9a 00 00 00 00 00 00 00'))
            for can_id in range(0x141, 0x161)
        ])
        self.assertEqual(bus.options[:3], [
            (socket.SOL_CAN_RAW, socket.CAN_RAW_LOOPBACK, 1),
            (socket.SOL_CAN_RAW, socket.CAN_RAW_RECV_OWN_MSGS, 1),
            (socket.SOL_CAN_RAW, socket.CAN_RAW_FILTER, b''),
        ])
        self.assertLess(bus.now, 2.401)

    def test_exact_details_of_new_ids_ignore_local_frames_in_both_echo_orders(self):
        payloads = {2: bytes.fromhex('9a 29 60 09 00 00 10 00'),
                    4: bytes.fromhex('9a 29 60 09 00 00 30 00')}

        def exchange(node, request):
            if node not in payloads:
                return [confirmed(request)]
            reply = frame(0x140 + node, payloads[node]), 0
            spoof = frame(0x140 + node), socket.MSG_DONTROUTE
            if node == 2:
                return [spoof, reply, confirmed(request)]
            return [confirmed(request), spoof, reply]

        bus = FakeBus(exchange)
        self.assertEqual(self.run_scan(bus, scan=discover_ts5009_details), payloads)
        self.assertEqual(len(bus.sent), 32)

    def test_ignores_echoes_foreign_and_malformed_replies(self):
        def exchange(node, request):
            reply = frame(0x141)
            if node != 1:
                return [confirmed(request)]
            return [
                (frame(0x142), 0),                 # different node
                (frame(0x241), 0),                 # unsupported reply address
                (frame(0x141 | 0x80000000), 0),     # extended
                (frame(0x141 | 0x40000000), 0),     # RTR
                (frame(0x141 | 0x20000000), 0),     # error
                (reply[:-1], 0),                    # short SocketCAN struct
                (reply + bytes(56), 0),             # CAN FD struct
                (frame(0x141, dlc=7), 0),
                (frame(0x141, raw_dlc=9), 0),
                (frame(0x141, bytes.fromhex('9b 56 3b 09 cd 00 30 80')), 0),
                (reply, socket.MSG_TRUNC),
                (reply, socket.MSG_CTRUNC),
                (reply, socket.MSG_DONTROUTE),     # from another local socket
                (reply, socket.MSG_CONFIRM),       # own, different data
                (reply, 0, ('can0',)),             # different interface
                (request, 0),                      # request-shaped wire frame
                confirmed(request),
            ]

        self.assertEqual(self.run_scan(FakeBus(exchange)), [])

    def test_no_own_confirmation_on_first_or_later_probe_aborts_even_with_reply(self):
        for missing_node in (1, 3):
            with self.subTest(missing_node=missing_node):
                def exchange(node, request):
                    reply = frame(0x140 + node)
                    if node == missing_node:
                        return [(reply, 0), (request, socket.MSG_DONTROUTE),
                                (reply, socket.MSG_CONFIRM),
                                (request, socket.MSG_CONFIRM | socket.MSG_TRUNC)]
                    return [(reply, 0), confirmed(request)]

                bus = FakeBus(exchange)
                with self.assertRaisesRegex(RuntimeError,
                                            f'can1 0x{0x140 + missing_node:03X}.*MSG_CONFIRM'):
                    self.run_scan(bus)
                self.assertEqual(len(bus.sent), missing_node)
                self.assertTrue(bus.closed)

    def test_unrelated_traffic_cannot_extend_probe_deadline(self):
        bus = FakeBus(lambda _, request: [(frame(0x142), 0)] * 20 + [confirmed(request)])
        with self.assertRaisesRegex(RuntimeError, 'MSG_CONFIRM'):
            self.run_scan(bus, probe_timeout_s=.005)
        self.assertEqual(len(bus.sent), 1)
        self.assertGreater(len(bus.pending), 0)
        self.assertLessEqual(bus.now, .006)
        self.assertTrue(bus.closed)

    def test_requires_an_up_interface_with_driver_echo_before_opening_socket(self):
        factory = Mock()
        for flags, message in ((0x40000, 'UP'), (1, 'IFF_ECHO')):
            with self.subTest(flags=flags):
                with self.assertRaisesRegex(RuntimeError, message):
                    discover_ts5009(socket_factory=factory, link_flags=lambda _: flags)
        factory.assert_not_called()

    def test_reports_bus_error_and_closes_socket(self):
        bus = FakeBus(lambda *_: [OSError('bus-off')])
        with self.assertRaisesRegex(RuntimeError, 'can1 0x141.*bus-off'):
            self.run_scan(bus)
        self.assertEqual(len(bus.sent), 1)
        self.assertTrue(bus.closed)


if __name__ == '__main__':
    unittest.main()
