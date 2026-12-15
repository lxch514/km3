"""Pure offline fixture contract checks; no device, bus or external network access."""
import base64
import io
import json
import socket
import struct
import sys
import unittest
from unittest.mock import patch
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/testing"))
import fake_cloud
import fake_g30 as g30


class DeviceFrameworkClientsTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.vectors = json.loads((ROOT / "common/test_vectors/security-v1.json").read_text())

    def test_original_three_golden_frames(self):
        for kind, seq, payload, expected in (
            (1, 1, b"", "0000000a00010001a3d1"),
            (0x103, 2, b"", "0000000a010300028b66"),
            (0x100, 3, b"\xde\xad\xbe", "0000000d0100000381d1deadbe"),
        ):
            raw = g30.encode_frame(kind, seq, payload)
            self.assertEqual(raw.hex(), expected)
            self.assertEqual(g30.decode_frame(raw), (kind, seq, payload))

    def test_invalid_frame_crc_length_truncation(self):
        raw = g30.encode_frame(0x100, 3, b"payload")
        for invalid in (raw[:9], raw[:-1], raw + b"x", raw[:8] + b"\x00\x00" + raw[10:], struct.pack("!I", 9) + raw[4:]):
            with self.subTest(frame=invalid.hex()), self.assertRaises(ValueError):
                g30.decode_frame(invalid)

    def test_shared_canonical_vectors_and_p256_signatures(self):
        from cryptography.hazmat.primitives import hashes, serialization
        from cryptography.hazmat.primitives.asymmetric import ec
        public = serialization.load_der_public_key(base64.b64decode(self.vectors["p256"]["spki_der_base64"]))
        for vector in self.vectors["commands"]:
            with self.subTest(name=vector["name"]):
                encoded = g30.canonical(g30.strict_json(vector["input"]))
                self.assertEqual(encoded.decode(), vector["canonical"])
                public.verify(base64.b64decode(vector["signature_base64"]), encoded, ec.ECDSA(hashes.SHA256()))

    def test_all_shared_invalid_schema_vectors_rejected(self):
        for vector in self.vectors["invalid_commands"]:
            with self.subTest(name=vector["name"]), self.assertRaises((ValueError, TypeError, OverflowError, UnicodeError)):
                g30.canonical(g30.strict_json(vector["input"]))

    def test_f4_known_answer(self):
        from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey
        auth = self.vectors["auth"]
        value = fake_cloud.auth_input(auth["device_id"], bytes.fromhex(auth["nonce_hex"]), auth["ts"])
        self.assertEqual(value.hex(), auth["input_hex"])
        Ed25519PublicKey.from_public_bytes(bytes.fromhex(auth["public_key_hex"])).verify(bytes.fromhex(auth["signature_hex"]), value)
        with self.assertRaises(ValueError):
            fake_cloud.auth_input("bad\0id", b"x" * 32, auth["ts"])

    def test_fresh_signer_and_uint64_proto(self):
        from cryptography.hazmat.primitives import hashes
        from cryptography.hazmat.primitives.asymmetric import ec
        signer = g30.FixtureSigner()
        command = signer.command("local-only-fixture", (1 << 64) - 1)
        self.assertEqual(command["command_seq"], "18446744073709551615")
        signer.private.public_key().verify(base64.b64decode(command["sig"]), g30.canonical({k: command[k] for k in g30.SIGNING_FIELDS}), ec.ECDSA(hashes.SHA256()))
        message = g30.command_message(command)
        self.assertEqual(message.command.command_seq, (1 << 64) - 1)
        self.assertEqual(message.command.signature, command["sig"])
        self.assertEqual(message.WhichOneof("payload"), "command")
        self.assertEqual(len(g30.envelope(command)), 4)
        self.assertEqual(__import__('uuid').UUID(command["command_id"]).version, 7)

    def test_dynamic_ipc_descriptor_round_trip(self):
        ipc = g30.load_proto("km3_ipc.proto")
        request = ipc.Request(request_id="fixture", query_state=True,
                              acknowledged_safety_event_seq=42,
                              acknowledged_safety_boot_id="boot")
        decoded = ipc.Request.FromString(request.SerializeToString())
        self.assertEqual(decoded.request_id, "fixture")
        self.assertEqual(decoded.WhichOneof("body"), "query_state")
        self.assertTrue(decoded.query_state)
        self.assertEqual(decoded.acknowledged_safety_event_seq, 42)
        self.assertEqual(decoded.acknowledged_safety_boot_id, "boot")

    def test_signed_estop_full_independent_envelope(self):
        command = g30.FixtureSigner().command("fixture", 1, "estop", params={})
        message = g30.command_message(command)
        self.assertEqual(message.type, 0x103)
        self.assertEqual(message.WhichOneof("payload"), "estop")
        self.assertEqual(message.estop.command.type, 9)
        self.assertEqual(message.estop.command.priority, 1)
        self.assertTrue(message.estop.command.signature)
        self.assertEqual(g30.envelope(command)["type"], "estop")

    def test_only_literal_loopback_allowed(self):
        g30.assert_localhost("127.0.0.1")
        for host in ("localhost", "0.0.0.0", "192.168.0.246", "::1", "127.1"):
            with self.assertRaises(ValueError):
                g30.assert_localhost(host)

    def test_ack_result_sequence_pairing_and_inner_outer_consistency(self):
        pb = g30.load_proto()
        for mode in ("correct", "wrong-request-sequence", "inner-outer-mismatch"):
            left, right = socket.socketpair()
            with patch.object(g30.socket, "create_connection", return_value=left):
                client = g30.FakeG30(1)
            try:
                client.sent_sequences["fixture-id"] = 42
                seq = 41 if mode == "wrong-request-sequence" else 42
                ack = pb.Message(type=pb.COMMAND_ACK, id="fixture-message", seq_num=seq)
                ack.command_ack.command_id = "fixture-id"
                ack.command_ack.accepted = True
                outer = 43 if mode == "inner-outer-mismatch" else seq
                result = pb.Message(type=pb.COMMAND_RESULT, id="fixture-result", seq_num=42)
                result.command_result.command_id = "fixture-id"
                result.command_result.data["execution_state"] = "unknown"
                right.sendall(g30.encode_frame(ack.type, outer, ack.SerializeToString()) +
                              g30.encode_frame(result.type, 42, result.SerializeToString()))
                if mode == "correct":
                    replies = client.outcome("fixture-id")
                    self.assertEqual([message.seq_num for message in replies], [42, 42])
                    self.assertEqual(client.audit[-1]["protobuf_json"]["command_result"]["data"]["execution_state"], "unknown")
                else:
                    with self.assertRaises(ValueError):
                        client.outcome("fixture-id")
            finally:
                client.close()
                right.close()

    def test_heartbeat_is_complete_message_with_header_sequence(self):
        left, right = socket.socketpair()
        with patch.object(g30.socket, "create_connection", return_value=left):
            client = g30.FakeG30(1)
        try:
            client.heartbeat()
            data = right.recv(4096)
            kind, seq, payload = g30.decode_frame(data)
            message = g30.load_proto().Message.FromString(payload)
            self.assertEqual(kind, 1)
            self.assertEqual(message.seq_num, seq)
            self.assertEqual(message.WhichOneof("payload"), "heartbeat")
            self.assertGreater(message.ts_us, 0)
            self.assertEqual(__import__('uuid').UUID(message.id).version, 4)
        finally:
            client.close()
            right.close()

    def test_websocket_client_mask_required_and_payload_bound(self):
        class Reader:
            def __init__(self, data): self.io = io.BytesIO(data)
            def recv(self, count): return self.io.read(count)
        raw = b"hello"
        mask = b"1234"
        data = b"\x81\x85" + mask + bytes(v ^ mask[i % 4] for i, v in enumerate(raw))
        self.assertEqual(fake_cloud.ws_read(Reader(data)), (1, raw))
        for invalid in (b"\x81\x05hello", b"\x01\x80" + mask,
                        b"\x81\xff" + struct.pack("!Q", 8 * 1024 * 1024 + 1)):
            with self.assertRaises(ValueError): fake_cloud.ws_read(Reader(invalid))
        self.assertEqual(fake_cloud.ws_encode(b"hello"), b"\x81\x05hello")


if __name__ == "__main__":
    unittest.main()
