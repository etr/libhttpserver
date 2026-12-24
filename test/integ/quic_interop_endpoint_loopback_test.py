#!/usr/bin/env python3
"""Loopback regression for the interop endpoint's external poll loop.

The round-23 acceptance full gate (2026-12-17) lost all twelve task173
quic-interop cells identically: the server endpoint answered the
simulator's WAIT probe with a Version Negotiation, received the client's
first Initial, and then spun without IO until the cell timed out. Root
cause (verified locally by replaying the exact retained wire datagrams):
after the first Initial the fixture's earliest connection deadline was
already due, and its wait() handed that past deadline to the shared host
poll helper, which treats a due limit as an exhausted budget and returns
without polling. The raw poll backend only advances through dispatched
IO, so the in-flight ServerHello send and every buffered retransmission
stayed pinned while the loop spun. The repair clamps the park strictly
past now so a due deadline polls immediately.

This lane drives the real endpoint binary on loopback with the round-23
wire datagrams: the WAIT probe reconstructed byte-for-byte, and the
picoquic handshake Initial retained from the failing run's server-side
capture (a self-contained ClientHello, unlike the quic-go Initial whose
ClientHello spans two datagrams). A regression to the skipped-poll spin
fails the third assertion: the endpoint stops reading, so the repeated
WAIT probe never gets its Version Negotiation.
"""
import json
import os
import queue
import signal
import socket
import struct
import subprocess
import tempfile
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CERTIFICATE = ROOT / 'test/cert.pem'
KEY = ROOT / 'test/key.pem'
INITIAL = ROOT / 'test/data/quic/interop-loopback-initial.bin'
# The endpoint builds as a noinst program next to this suite; exec needs an
# absolute path, a bare name would search PATH instead of the build directory.
BINARY = (Path(os.environ.get('PWD', '.')) / 'quic_interop_endpoint').resolve()


class EndpointLoopback(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not BINARY.is_file():
            raise unittest.SkipTest('interop endpoint not built (TLS lanes only)')
        cls.initial = INITIAL.read_bytes()
        cls.probe = b'\xc0WAIT' + b'\x00' * (1207 - 5)

    def launch(self, logs):
        environment = dict(os.environ)
        environment.update({
            'LIBHTTPSERVER_INTEROP_TEST_MODE': '1',
            'LIBHTTPSERVER_INTEROP_CERT': str(CERTIFICATE),
            'LIBHTTPSERVER_INTEROP_KEY': str(KEY),
            'LIBHTTPSERVER_INTEROP_WWW': str(ROOT / 'test/data'),
            'LIBHTTPSERVER_INTEROP_LOGS': str(logs),
            'LIBHTTPSERVER_INTEROP_BIND': '127.0.0.1',
            'LIBHTTPSERVER_INTEROP_PORT': '0',
        })
        process = subprocess.Popen([str(BINARY)], env=environment,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1)
        events = queue.Queue()
        threading.Thread(target=lambda: [events.put(line.strip()) for line in process.stdout], daemon=True).start()
        try:
            ready = events.get(timeout=10)
            self.assertTrue(ready.startswith('READY '), ready)
        except BaseException:
            process.kill()
            process.wait(timeout=5)
            raise
        return process, events, int(ready.split()[1])

    def test_wait_probe_initial_flight_and_continued_reading(self):
        with tempfile.TemporaryDirectory() as temp:
            logs = Path(temp)
            process, events, port = self.launch(logs)
            try:
                harness = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                harness.settimeout(10)
                address = ('127.0.0.1', port)
                harness.sendto(self.probe, address)
                reply, _ = harness.recvfrom(65535)
                self.assertEqual(len(reply), 11)
                self.assertEqual(reply[0] & 0xc0, 0xc0)
                self.assertEqual(reply[1:5], b'\x00\x00\x00\x00', 'probe answer must be a Version Negotiation')

                harness.sendto(self.initial, address)
                flight, _ = harness.recvfrom(65535)
                self.assertGreaterEqual(len(flight), 1200)
                self.assertEqual(flight[0] & 0xc0, 0xc0, 'server Initial must be a long header')
                self.assertEqual(flight[1:5], b'\x00\x00\x00\x01', 'server Initial must negotiate version 1')
                self.assertEqual(flight[5], 8)
                self.assertEqual(flight[6:14], self.initial[15:23],
                                 'server Initial must address the client-chosen source CID')

                harness.sendto(self.probe, address)
                # The flight may still hold amplification-budget datagrams
                # (3x the received Initial); the regression signal is the
                # Version Negotiation for the re-probe arriving at all.
                deadline = time.monotonic() + 10
                again = None
                while time.monotonic() < deadline:
                    try:
                        candidate, _ = harness.recvfrom(65535)
                    except socket.timeout:
                        break
                    if len(candidate) == 11 and candidate[1:5] == b'\x00\x00\x00\x00':
                        again = candidate
                        break
                self.assertIsNotNone(again, 'endpoint stopped reading after the first Initial')

                harness.close()
            finally:
                process.send_signal(signal.SIGTERM)
                process.wait(timeout=10)
            self.assertEqual(process.returncode, 0)
            traffic = json.loads(events.get(timeout=10))
            self.assertEqual(traffic['event'], 'traffic')
            self.assertGreaterEqual(traffic['received_count'], 3)
            self.assertGreaterEqual(traffic['sent_count'], 3)

            capture = (logs / 'packets.pcap').read_bytes()
            records, offset = 0, 24
            while offset + 16 <= len(capture):
                length = struct.unpack('<I', capture[offset + 8:offset + 12])[0]
                self.assertLessEqual(offset + 16 + length, len(capture), 'truncated capture record')
                records += 1
                offset += 16 + length
            self.assertGreaterEqual(records, 4, 'app-level capture must record probe, Initial and flight')


if __name__ == '__main__':
    unittest.main()
