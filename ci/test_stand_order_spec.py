"""Unit tests for the pieces of ci/stand_order.py that need neither a broker nor edge: the scenario's frames, the
orders that must be dropped, and the log check. The cipher is the emulator's own (python `cryptography`, in the
ubuntu image of `make docker-check`); without it the module is skipped.
"""

import importlib.util
import secrets
import sys
import unittest
from pathlib import Path

CI_DIR = Path(__file__).resolve().parent
REPO = CI_DIR.parent
HAVE_CRYPTO = importlib.util.find_spec("cryptography") is not None

if HAVE_CRYPTO:
    sys.path.insert(0, str(CI_DIR))
    import stand_order as so
    from envelope_v1 import EnvelopeError, open_envelope, topic_tail

ROOT = "mesh-a/7F10/21A0"
SERIAL = "0000000019AA0221"
SENDER = 0x7A831204


@unittest.skipUnless(HAVE_CRYPTO, "python cryptography is not installed")
class OrderScenario(unittest.TestCase):
    def setUp(self):
        self.scenario = so.stand.cli.load_json(str(so.SCENARIO))
        self.order, self.ack = so.scenario_frames(self.scenario)
        self.key = secrets.token_bytes(32)
        self.keys = {so.KEY_ID: (so.PROFILE, self.key)}
        self.negatives = so.negative_orders(ROOT, SERIAL, SENDER, self.keys, self.order)

    def test_scenario_is_valid_and_outside_e2e(self):
        """tests/orders/ORDER-01-ack.json | cli.py validate принимает, файла нет в tests/e2e (make e2e его не берёт) | успешный"""
        so.stand.cli.validate(self.scenario)
        self.assertEqual(so.SCENARIO.parent.name, "orders")
        self.assertFalse((REPO / "tests" / "e2e" / so.SCENARIO.name).exists())

    def test_order_is_a_command_for_the_edge_and_ack_answers_it(self):
        """кадры сценария | приказ: COMMAND для EDGE_SERIAL; ACK: ackedSequence == sequence приказа, результат 0, адресован отправителю приказа | успешный"""
        self.assertEqual((self.order[1], int.from_bytes(self.order[29:37], "little")), (1, int(SERIAL, 16)))
        ack = so.lmash_v1.read_ack(self.ack)
        self.assertEqual(ack, {"ackedSequence": int.from_bytes(self.order[5:9], "little"), "ackResult": 0})
        self.assertEqual(int.from_bytes(self.ack[29:37], "little"), SENDER)

    def test_every_negative_fails_where_edge_says(self):
        """5 отрицательных приказов, открытых ключом edge и хвостом топика, на который опубликованы | unknown key -> UNKNOWN_KEY, чужой ключ и чужой from -> AUTHENTICATION_FAILED, plain 54 байта, чужой destination открывается, но адресован не EDGE_SERIAL | успешный"""
        outcomes = {}
        for label, topic, payload, _reason in self.negatives:
            if len(payload) == 54:
                outcomes[label] = "plain"
                continue
            try:
                plain = open_envelope(self.keys, payload, topic_tail(topic))
                outcomes[label] = int.from_bytes(plain[29:37], "little")
            except EnvelopeError as error:
                outcomes[label] = error.code
        self.assertEqual(outcomes, {
            "unknown keyId": "UNKNOWN_KEY",
            "foreign key bytes": "AUTHENTICATION_FAILED",
            "re-addressed envelope": "AUTHENTICATION_FAILED",
            "plain 54 bytes": "plain",
            "other destination": int(so.OTHER_SERIAL, 16),
        })

    def test_valid_order_opens_only_under_its_own_topic(self):
        """приказ, запечатанный для from/<отправитель> | открывается с хвостом своего топика и тем же ключом, не открывается с хвостом from/<другой> | граничный"""
        topic = so.order_topic(ROOT, SERIAL, so.hex16(SENDER))
        other = so.order_topic(ROOT, SERIAL, so.hex16(SENDER + 1))
        sealed = so.seal(self.keys, so.KEY_ID, topic, self.order)
        self.assertEqual(open_envelope(self.keys, sealed, topic_tail(topic)), self.order)
        with self.assertRaises(EnvelopeError):
            open_envelope(self.keys, sealed, topic_tail(other))

    def test_log_check_wants_every_reason_once_and_one_uart_write(self):
        """лог edge | ровно 5 строк 'dropped command' с нужными причинами и одна 'command to uart' -> тихо; лишняя причина или две записи в UART -> RuntimeError | граничный"""
        good = [so.DROP + reason for *_, reason in self.negatives] + [so.TO_UART]
        so.check_log(good, self.negatives)
        with self.assertRaises(RuntimeError):
            so.check_log(good + [so.DROP + "bad frame"], self.negatives)
        with self.assertRaises(RuntimeError):
            so.check_log(good + [so.TO_UART], self.negatives)
        with self.assertRaises(RuntimeError):
            so.check_log(good[:-2] + [so.TO_UART], self.negatives)

    def test_topics(self):
        """root, serial, отправитель | order_topic/ack_topic дают command/to/<serial>/from/<id> и telemetry/to/<id>/from/<serial> | успешный"""
        self.assertEqual(so.order_topic(ROOT, SERIAL, so.hex16(SENDER)),
                         f"{ROOT}/command/to/{SERIAL}/from/000000007A831204")
        self.assertEqual(so.ack_topic(ROOT, so.hex16(SENDER), SERIAL),
                         f"{ROOT}/telemetry/to/000000007A831204/from/{SERIAL}")


if __name__ == "__main__":
    unittest.main()
