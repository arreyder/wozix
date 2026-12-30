#!/usr/bin/env python3
"""HOST unit tests for tools/a2rp2350_stream.py (A2-2317).

Deterministic protocol, CRC/ACK framing, mock/USB-CDC byte-stream and
loopback Wi-Fi TCP streams: 0 hardware, 0 MAME, 0 Docker, no serial device.
"""
import ast
import json
import os
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import unittest
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import a2rp2350_stream as rp  # noqa: E402

TOOL = os.path.join(ROOT, 'tools', 'a2rp2350_stream.py')
DOC = os.path.join(ROOT, 'docs', 'architecture', 'rp2350-image-streaming.md')


def sample_image(size, seed=0):
    return bytes((i * 37 + (i >> 8) * 11 + seed) & 0xFF for i in range(size))


def start_body(total, crc, chunk):
    return struct.pack('<IIH', total, crc, chunk)


def reply_next(raw):
    frame = rp.decode_frame(raw)
    return frame, struct.unpack('<I', frame.payload)[0]


class FrameTests(unittest.TestCase):
    def test_crc16_vector_and_image_crc32(self):
        self.assertEqual(rp.crc16(b'123456789'), 0x29B1)
        self.assertEqual(rp.crc16(b''), 0xFFFF)
        self.assertEqual(rp.image_crc32(b'123456789'),
                         zlib.crc32(b'123456789') & 0xFFFFFFFF)

    def test_frame_roundtrip_types_offsets_and_bounds(self):
        for kind in (rp.T_START, rp.T_DATA, rp.T_END, rp.T_ABORT,
                     rp.T_ACK, rp.T_NACK, rp.T_FAULT):
            for seq in (0, 1, 254, 255):
                raw = rp.encode_frame(kind, seq, rp.ST_OK, 0xFFFFFFFF,
                                      bytes(range(240)))
                self.assertEqual(len(raw), rp.MAX_FRAME)
                self.assertEqual(rp.decode_frame(raw),
                                 rp.Frame(kind, seq, 0, 0xFFFFFFFF,
                                          bytes(range(240))))
        raw = rp.encode_frame(rp.T_ACK, 7, rp.ST_BAD_CRC, 12, b'\x0c\x00\x00\x00')
        self.assertEqual(rp.decode_frame(raw).status, rp.ST_BAD_CRC)
        for kwargs in (
                {'kind': 256}, {'kind': -1}, {'seq': 256}, {'seq': -1},
                {'status': 256}, {'offset': -1}, {'offset': 1 << 32},
                {'payload': b'x' * (rp.MAX_PAYLOAD + 1)},
                {'payload': 'text'}):
            args = {'kind': rp.T_DATA, 'seq': 1, 'status': 0, 'offset': 0,
                    'payload': b''}
            args.update(kwargs)
            with self.assertRaises((ValueError, TypeError)):
                rp.encode_frame(**args)

    def test_decode_rejects_malformed_frames(self):
        good = rp.encode_frame(rp.T_DATA, 5, rp.ST_OK, 3, b'abc')
        cases = {
            'empty': b'',
            'short': good[:-1],
            'trailing': good + b'x',
            'magic': b'WP' + good[2:],
            'version': good[:2] + b'\x02' + good[3:],
            'crc': good[:-1] + bytes([good[-1] ^ 1]),
        }
        # Length field larger than MAX_PAYLOAD.
        big_len = bytearray(good)
        big_len[6:8] = struct.pack('<H', rp.MAX_PAYLOAD + 1)
        cases['length'] = bytes(big_len)
        for name, raw in cases.items():
            with self.assertRaises(rp.FrameError, msg=name) as ctx:
                rp.decode_frame(raw)
            if name == 'crc':
                self.assertEqual(ctx.exception.code, rp.ST_BAD_CRC)
            if name == 'version':
                self.assertEqual(ctx.exception.code, rp.ST_BAD_VERSION)
            if name in ('length', 'short', 'trailing'):
                self.assertEqual(ctx.exception.code, rp.ST_BAD_LEN)
        with self.assertRaises(TypeError):
            rp.decode_frame('not-bytes')

    def test_frame_stream_handles_fragmentation_garbage_and_corruption(self):
        f0 = rp.encode_frame(rp.T_START, 0, rp.ST_OK, 0, b'start')
        f1 = rp.encode_frame(rp.T_ACK, 1, rp.ST_OK, 4, struct.pack('<I', 4))
        f2 = rp.encode_frame(rp.T_DATA, 2, rp.ST_OK, 0, bytes(range(80)))
        corrupt = bytearray(rp.encode_frame(rp.T_DATA, 3, rp.ST_OK, 9, b'bad'))
        corrupt[-1] ^= 0xFF
        bad_header = rp.MAGIC + bytes((rp.VERSION, rp.T_DATA, 0, 0)) + \
            struct.pack('<HI', rp.MAX_PAYLOAD + 1, 0)
        blob = (b'junk' + f0 + bytes(corrupt) + b'xx' + f1 + bad_header +
                b'yy' + f2 + b'tailR')
        stream = rp.FrameStream()
        frames = []
        for byte in blob:
            frames.extend(stream.feed(bytes([byte])))
        self.assertEqual(frames, [rp.decode_frame(f0), rp.decode_frame(f1),
                                  rp.decode_frame(f2)])
        self.assertGreaterEqual(stream.bad_frames, 2)
        self.assertGreater(stream.garbage_bytes, 0)
        # Coalesced delivery yields all frames in order.
        self.assertEqual(len(rp.FrameStream().feed(f0 + f1 + f2)), 3)
        # Garbage without any magic is discarded and bounded.
        clean = rp.FrameStream()
        self.assertEqual(clean.feed(b'no frames here'), [])
        self.assertEqual(len(clean.buf), 0)
        self.assertGreater(clean.garbage_bytes, 0)


class ReceiverTests(unittest.TestCase):
    def test_receiver_happy_path_duplicates_and_idempotent_end(self):
        image = sample_image(300)
        rec = rp.MockReceiver()
        rec.feed(rp.encode_frame(rp.T_START, 0, payload=start_body(
            len(image), rp.image_crc32(image), 200)))
        frame, nxt = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.seq, frame.status, nxt),
                         (rp.T_ACK, 0, rp.ST_OK, 0))
        rec.feed(rp.encode_frame(rp.T_DATA, 1, offset=0, payload=image[:200]))
        frame, nxt = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.status, nxt), (rp.T_ACK, rp.ST_OK, 200))
        # A duplicate (lost ACK) is acknowledged without appending twice.
        rec.feed(rp.encode_frame(rp.T_DATA, 1, offset=0, payload=image[:200]))
        frame, nxt = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.status, nxt), (rp.T_ACK, rp.ST_OK, 200))
        self.assertEqual(len(rec.image()), 200)
        rec.feed(rp.encode_frame(rp.T_DATA, 2, offset=200, payload=image[200:]))
        frame, nxt = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.status, nxt), (rp.T_ACK, rp.ST_OK, 300))
        rec.feed(rp.encode_frame(rp.T_END, 3, offset=len(image)))
        frame, nxt = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.status, nxt), (rp.T_ACK, rp.ST_OK, 300))
        self.assertTrue(rec.done)
        self.assertEqual(rec.image(), image)
        # Duplicate END after a lost ACK is idempotent.
        rec.feed(rp.encode_frame(rp.T_END, 3, offset=len(image)))
        frame, nxt = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.status, nxt), (rp.T_ACK, rp.ST_OK, 300))

    def test_receiver_rejects_malformed_frames_and_bad_start(self):
        rec = rp.MockReceiver()
        bad = bytearray(rp.encode_frame(rp.T_DATA, 7, offset=0, payload=b'x'))
        bad[-1] ^= 1
        rec.feed(b'garbage' + bytes(bad))
        frame, nxt = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.seq, frame.status, nxt),
                         (rp.T_NACK, 7, rp.ST_BAD_CRC, 0))
        rec.feed(rp.encode_frame(0x55, 9, payload=b'x'))
        frame, _ = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.status), (rp.T_NACK, rp.ST_BAD_TYPE))
        # Non-zero request status and malformed START payload.
        rec.feed(rp.encode_frame(rp.T_START, 1, status=1, payload=b'123'))
        frame, _ = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.status), (rp.T_NACK, rp.ST_BAD_LEN))
        rec.feed(rp.encode_frame(rp.T_START, 1, status=1,
                                 payload=start_body(10, 0, 64)))
        frame, _ = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.status), (rp.T_NACK, rp.ST_PROTOCOL))
        # Bounds refused before any DATA.
        cases = [
            (start_body(0, 0, 64), rp.ST_PROTOCOL),
            (start_body(rp.MAX_IMAGE_BYTES + 1, 0, 64), rp.ST_TOO_LARGE),
            (start_body(10, 0, rp.MIN_CHUNK - 1), rp.ST_BAD_LEN),
            (start_body(10, 0, rp.MAX_CHUNK + 1), rp.ST_BAD_LEN),
        ]
        for payload, want in cases:
            rec.feed(rp.encode_frame(rp.T_START, 2, payload=payload))
            frame, _ = reply_next(rec.take_reply())
            self.assertEqual((frame.kind, frame.status), (rp.T_NACK, want), payload)

    def test_receiver_data_offset_bounds_end_and_abort(self):
        image = b'abcd'
        rec = rp.MockReceiver()
        rec.feed(rp.encode_frame(rp.T_START, 0, payload=start_body(
            len(image), rp.image_crc32(image), 16)))
        reply_next(rec.take_reply())
        # DATA before START/out-of-order/too-large/empty/overlap are refused.
        rec.feed(rp.encode_frame(rp.T_DATA, 1, offset=2, payload=b'cd'))
        frame, nxt = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.status, nxt),
                         (rp.T_NACK, rp.ST_BAD_OFFSET, 0))
        rec.feed(rp.encode_frame(rp.T_DATA, 1, offset=0, payload=b''))
        frame, _ = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.status), (rp.T_NACK, rp.ST_BAD_LEN))
        rec.feed(rp.encode_frame(rp.T_DATA, 1, offset=0, payload=b'x' * 17))
        frame, _ = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.status), (rp.T_NACK, rp.ST_BAD_LEN))
        rec.feed(rp.encode_frame(rp.T_DATA, 1, offset=0, payload=b'ab'))
        frame, nxt = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.status, nxt), (rp.T_ACK, rp.ST_OK, 2))
        rec.feed(rp.encode_frame(rp.T_DATA, 2, offset=0, payload=b'ac'))
        frame, nxt = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.status, nxt),
                         (rp.T_NACK, rp.ST_BAD_OFFSET, 2))
        rec.feed(rp.encode_frame(rp.T_DATA, 2, offset=1, payload=b'bc'))
        frame, nxt = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.status, nxt),
                         (rp.T_NACK, rp.ST_BAD_OFFSET, 2))
        rec.feed(rp.encode_frame(rp.T_DATA, 2, offset=2, payload=b'cd'))
        frame, nxt = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.status, nxt), (rp.T_ACK, rp.ST_OK, 4))
        # END validation: payload, wrong offset, then success.
        rec.feed(rp.encode_frame(rp.T_END, 3, offset=4, payload=b'x'))
        frame, _ = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.status), (rp.T_NACK, rp.ST_PROTOCOL))
        rec.feed(rp.encode_frame(rp.T_END, 3, offset=3))
        frame, nxt = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.status, nxt),
                         (rp.T_NACK, rp.ST_BAD_OFFSET, 4))
        rec.feed(rp.encode_frame(rp.T_END, 3, offset=4))
        frame, nxt = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.status, nxt), (rp.T_ACK, rp.ST_OK, 4))
        self.assertEqual(rec.image(), image)
        # ABORT clears a new session and ACKs with ST_ABORTED.
        rec.feed(rp.encode_frame(rp.T_START, 4, payload=start_body(10, 0, 16)))
        reply_next(rec.take_reply())
        rec.feed(rp.encode_frame(rp.T_ABORT, 5))
        frame, nxt = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.status, nxt), (rp.T_ACK, rp.ST_ABORTED, 0))
        self.assertEqual(rec.state, 'idle')
        self.assertEqual(rec.image(), b'')
        rec.feed(rp.encode_frame(rp.T_END, 6, offset=0))
        frame, _ = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.status), (rp.T_NACK, rp.ST_PROTOCOL))

    def test_malformed_abort_does_not_reset_session(self):
        image = sample_image(64)
        rec = rp.MockReceiver()
        rec.feed(rp.encode_frame(rp.T_START, 0, payload=start_body(
            len(image), rp.image_crc32(image), 64)))
        reply_next(rec.take_reply())
        rec.feed(rp.encode_frame(rp.T_DATA, 1, offset=0, payload=image[:32]))
        reply_next(rec.take_reply())
        for seq, kwargs in ((2, {'status': 1}), (3, {'payload': b'x'})):
            rec.feed(rp.encode_frame(rp.T_ABORT, seq, **kwargs))
            frame, nxt = reply_next(rec.take_reply())
            self.assertEqual((frame.kind, frame.seq, frame.status, nxt),
                             (rp.T_NACK, seq, rp.ST_PROTOCOL, 32))
            self.assertEqual((rec.state, rec.received), ('receiving', 32))
            self.assertEqual(rec.image(), image[:32])
        rec.feed(rp.encode_frame(rp.T_ABORT, 4))
        frame, nxt = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.status, nxt),
                         (rp.T_ACK, rp.ST_ABORTED, 0))
        self.assertEqual(rec.state, 'idle')
        self.assertEqual(rec.image(), b'')

    def test_resume_mismatch_returns_busy_and_matching_resume_acks_prefix(self):
        image = sample_image(200)
        other = sample_image(200, seed=1)
        rec = rp.MockReceiver()
        start = rp.START_PAYLOAD.pack(len(image), rp.image_crc32(image), 64,
                                      rp.image_sha256(image))
        rec.feed(rp.encode_frame(rp.T_START, 0, payload=start))
        reply_next(rec.take_reply())
        rec.feed(rp.encode_frame(rp.T_DATA, 1, offset=0, payload=image[:64]))
        reply_next(rec.take_reply())
        mismatches = (
            rp.START_PAYLOAD.pack(len(image) + 1, rp.image_crc32(image), 64,
                                  rp.image_sha256(image)),
            rp.START_PAYLOAD.pack(len(image), rp.image_crc32(image) ^ 1, 64,
                                  rp.image_sha256(image)),
            rp.START_PAYLOAD.pack(len(image), rp.image_crc32(image), 64,
                                  rp.image_sha256(other)),
            rp.LEGACY_START_PAYLOAD.pack(len(image), rp.image_crc32(image), 64),
        )
        for i, payload in enumerate(mismatches):
            rec.feed(rp.encode_frame(rp.T_START, 2 + i, offset=64, payload=payload))
            frame, nxt = reply_next(rec.take_reply())
            self.assertEqual((frame.kind, frame.seq, frame.status, nxt),
                             (rp.T_NACK, 2 + i, rp.ST_BUSY, 64), i)
            self.assertEqual((rec.state, rec.received), ('receiving', 64))
        rec.feed(rp.encode_frame(rp.T_START, 9, offset=64, payload=start))
        frame, nxt = reply_next(rec.take_reply())
        self.assertEqual((frame.kind, frame.status, nxt),
                         (rp.T_ACK, rp.ST_OK, 64))

    def test_receiver_corrupt_image_and_end_faults(self):
        image = sample_image(80)
        for rec in (rp.MockReceiver(corrupt_image=True),
                    rp.MockReceiver(truncate_end=True)):
            rec.feed(rp.encode_frame(rp.T_START, 0, payload=start_body(
                len(image), rp.image_crc32(image), 80)))
            reply_next(rec.take_reply())
            rec.feed(rp.encode_frame(rp.T_DATA, 1, offset=0, payload=image))
            frame, nxt = reply_next(rec.take_reply())
            self.assertEqual((frame.kind, frame.status, nxt), (rp.T_ACK, rp.ST_OK, 80))
            rec.feed(rp.encode_frame(rp.T_END, 2, offset=80))
            frame, nxt = reply_next(rec.take_reply())
            self.assertEqual(frame.kind, rp.T_NACK)
            if rec.corrupt_image:
                self.assertEqual(frame.status, rp.ST_IMAGE_CRC)
                self.assertEqual(nxt, 80)
            else:
                self.assertEqual(frame.status, rp.ST_PROTOCOL)
                self.assertEqual(nxt, 79)
            self.assertFalse(rec.done)


class StreamerTests(unittest.TestCase):
    def run_stream(self, image, receiver=None, chunk_size=64,
                   timeout=0.015, retries=3,
                   request_fragment=3, reply_fragment=2):
        rec = receiver if receiver is not None else rp.MockReceiver()
        tr = rp.MockTransport(rec, request_fragment=request_fragment,
                              reply_fragment=reply_fragment)
        streamer = rp.ImageStreamer(tr, chunk_size=chunk_size,
                                    timeout=timeout, retries=retries,
                                    transport_name='mock')
        try:
            result = streamer.run(image)
        finally:
            tr.close()
        return result, rec, streamer

    def test_mock_fragmented_stream_roundtrip_and_stats(self):
        image = sample_image(1000)
        result, rec, _ = self.run_stream(image, chunk_size=64)
        self.assertTrue(result['ok'])
        self.assertEqual(result['status'], 'streamed')
        self.assertEqual(result['schema'], rp.RESULT_SCHEMA)
        self.assertFalse(result['dry_run'])
        self.assertEqual(result['image_bytes'], 1000)
        self.assertEqual(result['image_crc32'], rp.image_crc32(image))
        self.assertEqual(result['chunks'], 16)
        self.assertEqual(result['frames_sent'], 18)
        self.assertEqual(result['data_frames'], 16)
        self.assertEqual(result['acks'], 18)
        self.assertEqual(result['retransmits'], 0)
        self.assertEqual(result['nacks'], 0)
        self.assertEqual(result['timeouts'], 0)
        self.assertEqual(result['aborts_sent'], 0)
        self.assertEqual(result['received_bytes'], 1000)
        self.assertTrue(rec.done)
        self.assertEqual(rec.image(), image)
        self.assertEqual(result['timeout'], 0.015)
        self.assertEqual(result['retries'], 3)

    def test_sha256_reported_and_corrupt_sha_refused_at_end(self):
        import hashlib
        image = sample_image(500)
        result, rec, _ = self.run_stream(image)
        self.assertEqual(result['image_sha256'],
                         hashlib.sha256(image).hexdigest())
        self.assertEqual(result['resumed_from'], 0)
        rec = rp.make_mock_receiver('corrupt-sha')
        tr = rp.MockTransport(rec)
        streamer = rp.ImageStreamer(tr, chunk_size=64, timeout=0.05,
                                    retries=2, transport_name='mock')
        try:
            with self.assertRaises(rp.Refused) as ctx:
                streamer.run(image)
        finally:
            tr.close()
        self.assertIn('SHA-256', str(ctx.exception))
        self.assertEqual(ctx.exception.status, rp.ST_IMAGE_SHA256)

    def test_resume_from_receiver_held_prefix(self):
        image = sample_image(1000)
        rec = rp.MockReceiver()
        chunk = 64
        start = rp.START_PAYLOAD.pack(len(image), rp.image_crc32(image),
                                      chunk, rp.image_sha256(image))
        rec.feed(rp.encode_frame(rp.T_START, 0, rp.ST_OK, 0, start))
        rec.feed(rp.encode_frame(rp.T_DATA, 1, rp.ST_OK, 0, image[:chunk]))
        rec.feed(rp.encode_frame(rp.T_DATA, 2, rp.ST_OK, chunk,
                                 image[chunk:2 * chunk]))
        rec.take_reply()
        self.assertEqual(rec.received, 2 * chunk)
        tr = rp.MockTransport(rec)
        streamer = rp.ImageStreamer(tr, chunk_size=chunk, timeout=0.05,
                                    retries=2, transport_name='mock')
        try:
            result = streamer.run(image, resume_offset=2 * chunk)
        finally:
            tr.close()
        self.assertEqual(result['resumed_from'], 2 * chunk)
        self.assertEqual(result['data_frames'],
                         (len(image) + chunk - 1) // chunk - 2)
        self.assertEqual(rec.image(), image)
        self.assertTrue(rec.done)

    def test_resume_refused_when_idle_or_out_of_range(self):
        image = sample_image(200)
        tr = rp.MockTransport(rp.MockReceiver())
        streamer = rp.ImageStreamer(tr, chunk_size=64, timeout=0.02,
                                    retries=1, transport_name='mock')
        try:
            with self.assertRaises(rp.Refused):
                streamer.run(image, resume_offset=64)
            with self.assertRaises(rp.Refused):
                streamer.run(image, resume_offset=len(image) + 1)
        finally:
            tr.close()

    def test_fault_injection_retries_converge(self):
        image = sample_image(333)
        chunks = (len(image) + 63) // 64
        cases = {
            'drop-data-once': {'retransmits': 1, 'timeouts': 1, 'nacks': 0},
            'nack-data-once': {'retransmits': 1, 'timeouts': 0, 'nacks': 1},
            'corrupt-ack-once': {'retransmits': 1, 'timeouts': 1, 'nacks': 0},
            'drop-end-once': {'retransmits': 1, 'timeouts': 1, 'nacks': 0},
        }
        for fault, want in cases.items():
            rec = rp.make_mock_receiver(fault)
            result, rec, streamer = self.run_stream(image, receiver=rec,
                                                    chunk_size=64, timeout=0.015,
                                                    retries=3)
            self.assertTrue(result['ok'], fault)
            self.assertEqual(result['received_bytes'], len(image), fault)
            self.assertEqual(rec.image(), image, fault)
            for key, value in want.items():
                self.assertEqual(result[key], value, (fault, key))
            self.assertEqual(result['frames_sent'],
                             chunks + 2 + result['retransmits'], fault)
            if fault == 'corrupt-ack-once':
                self.assertEqual(result['data_frames'], chunks + 1)
            self.assertEqual(result['aborts_sent'], 0, fault)

    def test_progress_percentages_are_monotonic_and_bounded(self):
        image = sample_image(333)
        rec = rp.MockReceiver()
        tr = rp.MockTransport(rec)
        msgs = []
        streamer = rp.ImageStreamer(tr, chunk_size=64, timeout=0.015,
                                    retries=3, transport_name='mock',
                                    say=msgs.append)
        try:
            result = streamer.run(image)
        finally:
            tr.close()
        self.assertTrue(result['ok'])
        percentages = [int(m[:-1]) for m in msgs if m.endswith('%')]
        self.assertTrue(percentages, msgs)
        self.assertEqual(percentages, sorted(percentages))
        self.assertTrue(all(0 <= p <= 100 for p in percentages), percentages)
        self.assertEqual(rec.image(), image)

    def test_request_rejects_fault_malformed_and_wrong_ack(self):
        image = sample_image(64)

        class OneReply:
            def __init__(self, reply):
                self.reply = reply
                self.sent = []

            def send(self, data):
                self.sent.append(bytes(data))

            def recv(self, timeout):
                reply, self.reply = self.reply, None
                return reply if reply is not None else b''

            def close(self):
                pass

        cases = (
            (rp.encode_frame(rp.T_FAULT, 0, rp.ST_PROTOCOL, 0,
                             struct.pack('<I', 0)), 'receiver fault'),
            (rp.encode_frame(rp.T_ACK, 0, rp.ST_OK, 0, b'\x00\x00'),
             'malformed ACK response'),
            (rp.encode_frame(rp.T_ACK, 0, rp.ST_OK, 4,
                             struct.pack('<I', 4)),
             'fresh START acknowledged offset 4'),
        )
        for reply, needle in cases:
            tr = OneReply(reply)
            streamer = rp.ImageStreamer(tr, chunk_size=64, timeout=0.05,
                                        retries=1, transport_name='mock')
            try:
                with self.assertRaises(rp.Refused, msg=needle) as ctx:
                    streamer.run(image)
            finally:
                tr.close()
            self.assertIn(needle, str(ctx.exception))
            self.assertEqual(streamer.aborts_sent, 1)
            self.assertEqual(len(tr.sent), 2)       # request + ABORT

    def test_boundary_chunk_sizes_and_tiny_image(self):
        for image in (b'x', sample_image(17), sample_image(240), sample_image(241)):
            for chunk_size in (rp.MIN_CHUNK, rp.MAX_CHUNK):
                result, rec, _ = self.run_stream(image, chunk_size=chunk_size)
                self.assertTrue(result['ok'], (len(image), chunk_size))
                self.assertEqual(result['chunks'],
                                 (len(image) + chunk_size - 1) // chunk_size)
                self.assertEqual(result['received_bytes'], len(image))
                self.assertEqual(rec.image(), image)

    def test_bounded_failure_modes_and_abort(self):
        image = sample_image(160)
        cases = (
            ('corrupt-image', rp.ST_IMAGE_CRC),
            ('truncate-end', rp.ST_PROTOCOL),
            ('refuse-start', rp.ST_PROTOCOL),
        )
        for fault, status in cases:
            rec = rp.make_mock_receiver(fault)
            tr = rp.MockTransport(rec, request_fragment=5, reply_fragment=3)
            streamer = rp.ImageStreamer(tr, chunk_size=64, timeout=0.02,
                                        retries=3, transport_name='mock')
            with self.assertRaises(rp.Refused, msg=fault) as ctx:
                streamer.run(image)
            tr.close()
            self.assertEqual(ctx.exception.status, status, fault)
            self.assertEqual(streamer.aborts_sent, 1, fault)
            self.assertEqual(rec.state, 'idle', fault)
            self.assertTrue(rec.aborted, fault)
            minimum = 1 if fault == 'refuse-start' else (len(image) + 63) // 64 + 2
            self.assertGreaterEqual(streamer.frames_sent, minimum, fault)
        # A silent receiver exhausts bounded retries and fails closed.
        rec = rp.MockReceiver(silent=True)
        tr = rp.MockTransport(rec)
        streamer = rp.ImageStreamer(tr, chunk_size=64, timeout=0.008,
                                    retries=3, transport_name='mock')
        with self.assertRaises(rp.NoAnswer):
            streamer.run(image)
        tr.close()
        self.assertEqual(streamer.timeouts, 3)
        self.assertEqual(streamer.frames_sent, 3)
        self.assertEqual(streamer.retransmits, 2)
        self.assertEqual(streamer.aborts_sent, 1)
        self.assertEqual(len(rec.frames_in), 4)  # 3 START attempts + ABORT


class CliTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()

    def tearDown(self):
        self.tmp.cleanup()

    def write_file(self, name, data):
        path = os.path.join(self.tmp.name, name)
        with open(path, 'wb') as stream:
            stream.write(data)
        return path

    def run_cli(self, args, timeout=20):
        return subprocess.run([sys.executable, '-I', '-B', TOOL, *args],
                              capture_output=True, text=True, timeout=timeout)

    def one_json(self, out):
        lines = out.strip().splitlines()
        self.assertEqual(len(lines), 1, out)
        doc = json.loads(lines[0])
        self.assertIsInstance(doc, dict)
        return doc

    def assert_no_elapsed_fields(self, doc):
        for key in doc:
            self.assertNotIn('elapsed', key)
            self.assertNotIn('duration', key)
            self.assertNotEqual(key, 'timestamp')

    def test_cli_mock_dry_run_and_stream_json_deterministic(self):
        image = sample_image(333)
        path = self.write_file('image.bin', image)
        args = [path, '--dry-run', '--json', '--transport', 'mock',
                '--chunk-size', '64', '--timeout', '0.05', '--retries', '3']
        first = self.run_cli(args)
        second = self.run_cli(args)
        self.assertEqual(first.returncode, 0, first.stderr)
        self.assertEqual(first.stdout, second.stdout)
        doc = self.one_json(first.stdout)
        self.assertTrue(doc['ok'])
        self.assertEqual(doc['status'], 'dry_run')
        self.assertTrue(doc['dry_run'])
        self.assertEqual(doc['image_bytes'], 333)
        self.assertEqual(doc['image_crc32'], rp.image_crc32(image))
        self.assertEqual(doc['chunks'], 6)
        self.assertEqual(doc['frames_planned'], 8)
        self.assertEqual(doc['frames_sent'], 0)
        self.assertEqual(doc['received_bytes'], 0)
        self.assert_no_elapsed_fields(doc)
        # Dry-run with an unreachable TCP endpoint proves no transport is opened.
        dry_tcp = self.run_cli([path, '--dry-run', '--json', '--transport', 'tcp',
                                '--host', '127.0.0.1', '--port', '1',
                                '--timeout', '0.01', '--retries', '1'])
        self.assertEqual(dry_tcp.returncode, 0, dry_tcp.stderr)
        self.assertEqual(self.one_json(dry_tcp.stdout)['transport'], 'tcp')
        # Real mock stream is deterministic and byte-complete.
        stream_args = [path, '--json', '--transport', 'mock',
                       '--chunk-size', '64', '--timeout', '0.05',
                       '--retries', '3']
        first = self.run_cli(stream_args)
        second = self.run_cli(stream_args)
        self.assertEqual(first.returncode, 0, first.stderr)
        self.assertEqual(first.stdout, second.stdout)
        doc = self.one_json(first.stdout)
        self.assertTrue(doc['ok'])
        self.assertEqual(doc['status'], 'streamed')
        self.assertFalse(doc['dry_run'])
        self.assertEqual(doc['frames_sent'], 8)
        self.assertEqual(doc['data_frames'], 6)
        self.assertEqual(doc['acks'], 8)
        self.assertEqual(doc['received_bytes'], 333)
        self.assertGreaterEqual(doc['frames_sent'], doc['chunks'] + 2)
        self.assert_no_elapsed_fields(doc)
        self.assertIn('streamed', first.stderr)

    def test_cli_mock_fault_retry_and_refusal_json(self):
        image = sample_image(200)
        path = self.write_file('image.bin', image)
        base = [path, '--json', '--transport', 'mock', '--chunk-size', '64',
                '--timeout', '0.02', '--retries', '3']
        retry = self.run_cli(base + ['--mock-fault', 'drop-data-once'])
        self.assertEqual(retry.returncode, 0, retry.stderr)
        doc = self.one_json(retry.stdout)
        self.assertEqual((doc['status'], doc['retransmits'], doc['timeouts']),
                         ('streamed', 1, 1))
        corrupt_ack = self.run_cli(base + ['--mock-fault', 'corrupt-ack-once'])
        self.assertEqual(corrupt_ack.returncode, 0, corrupt_ack.stderr)
        doc = self.one_json(corrupt_ack.stdout)
        self.assertEqual((doc['status'], doc['retransmits'], doc['timeouts']),
                         ('streamed', 1, 1))
        nack = self.run_cli(base + ['--mock-fault', 'nack-data-once'])
        self.assertEqual(nack.returncode, 0, nack.stderr)
        doc = self.one_json(nack.stdout)
        self.assertEqual((doc['status'], doc['retransmits'], doc['nacks']),
                         ('streamed', 1, 1))
        end = self.run_cli(base + ['--mock-fault', 'drop-end-once'])
        self.assertEqual(end.returncode, 0, end.stderr)
        doc = self.one_json(end.stdout)
        self.assertEqual((doc['status'], doc['retransmits'], doc['timeouts']),
                         ('streamed', 1, 1))
        for fault in ('corrupt-image', 'corrupt-sha', 'truncate-end',
                      'refuse-start'):
            res = self.run_cli(base + ['--mock-fault', fault])
            self.assertEqual(res.returncode, 1, (fault, res.stderr))
            doc = self.one_json(res.stdout)
            self.assertFalse(doc['ok'], fault)
            self.assertEqual(doc['status'], 'refused', fault)
            self.assertEqual(doc['aborts_sent'], 1, fault)
            self.assertIn('error', doc, fault)
            self.assert_no_elapsed_fields(doc)

    def test_cli_tcp_loopback_streams_byte_identically(self):
        image = sample_image(700, seed=9)
        path = self.write_file('image.bin', image)
        ready = threading.Event()
        state = {'port': None, 'image': None, 'error': None}
        received = rp.MockReceiver()

        def serve():
            listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            try:
                listener.bind(('127.0.0.1', 0))
                listener.listen(1)
                state['port'] = listener.getsockname()[1]
                ready.set()
                listener.settimeout(5)
                conn, _ = listener.accept()
                conn.settimeout(5)
                with conn:
                    while True:
                        try:
                            data = conn.recv(4096)
                        except socket.timeout:
                            break
                        if not data:
                            break
                        received.feed(data)
                        reply = received.take_reply()
                        if reply:
                            # Lead with garbage and split TCP writes to exercise
                            # host resynchronisation and byte-stream framing.
                            blob = b'\x00garbage' + reply
                            for i in range(0, len(blob), 4):
                                conn.sendall(blob[i:i + 4])
            except Exception as exc:  # pragma: no cover - surfaced below
                state['error'] = exc
                ready.set()
            finally:
                listener.close()
                state['image'] = received.image()

        thread = threading.Thread(target=serve, daemon=True)
        thread.start()
        self.assertTrue(ready.wait(5))
        self.assertIsNone(state['error'])
        res = self.run_cli([path, '--json', '--transport', 'tcp', '--host',
                            '127.0.0.1', '--port', str(state['port']),
                            '--chunk-size', '80', '--timeout', '1',
                            '--retries', '3'])
        thread.join(5)
        self.assertEqual(res.returncode, 0, res.stderr)
        doc = self.one_json(res.stdout)
        self.assertEqual(doc['status'], 'streamed', doc)
        self.assertEqual(doc['transport'], 'tcp')
        self.assertEqual(doc['image_bytes'], 700)
        self.assertEqual(doc['chunks'], 9)
        self.assertEqual(doc['frames_sent'], 11)
        self.assertEqual(doc['received_bytes'], 700)
        self.assertEqual(doc['retransmits'], 0)
        self.assertEqual(state['image'], image)
        self.assert_no_elapsed_fields(doc)
        # Connection refused fails closed with exit 3 and one JSON object.
        probe = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        probe.bind(('127.0.0.1', 0))
        closed_port = probe.getsockname()[1]
        probe.close()
        refused = self.run_cli([path, '--json', '--transport', 'tcp', '--host',
                                '127.0.0.1', '--port', str(closed_port),
                                '--timeout', '0.05', '--retries', '1'])
        self.assertEqual(refused.returncode, 3, refused.stderr)
        doc = self.one_json(refused.stdout)
        self.assertFalse(doc['ok'])
        self.assertEqual(doc['status'], 'no_answer')
        self.assertIn('cannot connect', doc['error'])

    def test_cli_validation_errors_are_single_json_exit_2(self):
        image = sample_image(32)
        path = self.write_file('image.bin', image)
        empty = self.write_file('empty.bin', b'')
        big = os.path.join(self.tmp.name, 'big.bin')
        with open(big, 'wb') as stream:
            stream.truncate(rp.MAX_IMAGE_BYTES + 1)
        missing = os.path.join(self.tmp.name, 'missing.bin')
        cases = [
            [path, '--json', '--chunk-size', str(rp.MIN_CHUNK - 1)],
            [path, '--json', '--chunk-size', str(rp.MAX_CHUNK + 1)],
            [path, '--json', '--timeout', 'nan'],
            [path, '--json', '--timeout', 'inf'],
            [path, '--json', '--timeout', str(rp.MAX_TIMEOUT + 1)],
            [path, '--json', '--retries', '0'],
            [path, '--json', '--retries', str(rp.MAX_RETRIES + 1)],
            [path, '--json', '--port', '0'],
            [path, '--json', '--transport', 'tcp', '--mock-fault',
             'drop-data-once'],
            [path, '--json', '--transport', 'udp'],
            [missing, '--json'],
            [empty, '--json'],
            [big, '--json'],
            [self.tmp.name, '--json'],
        ]
        for args in cases:
            res = self.run_cli(args)
            self.assertEqual(res.returncode, 2, (args, res.stderr))
            doc = self.one_json(res.stdout)
            self.assertFalse(doc['ok'], args)
            self.assertEqual(doc['status'], 'invalid', args)
            self.assertTrue(doc['error'], args)
            self.assertTrue(res.stderr.strip(), args)

    def test_cli_sha256_dry_run_and_resume_offset_validation(self):
        import hashlib
        image = sample_image(120)
        path = self.write_file('image.bin', image)
        dry = self.run_cli([path, '--dry-run', '--json'])
        self.assertEqual(dry.returncode, 0, dry.stderr)
        doc = self.one_json(dry.stdout)
        self.assertEqual(doc['image_sha256'],
                         hashlib.sha256(image).hexdigest())
        self.assertEqual(doc['resumed_from'], 0)
        bad = self.run_cli([path, '--resume-offset', '121', '--json'])
        self.assertEqual(bad.returncode, 2, bad.stderr)
        self.assertEqual(self.one_json(bad.stdout)['status'], 'invalid')
        neg = self.run_cli([path, '--resume-offset', '-1', '--json'])
        self.assertEqual(neg.returncode, 2, neg.stderr)

    def test_reference_doc_and_bounded_host_source(self):
        with open(TOOL, encoding='utf-8') as stream:
            source = stream.read()
        tree = ast.parse(source)
        imports = set()
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                imports.update(alias.name.split('.')[0] for alias in node.names)
            elif isinstance(node, ast.ImportFrom) and node.module:
                imports.add(node.module.split('.')[0])
        allowed = {'argparse', 'binascii', 'dataclasses', 'hashlib', 'json',
                   'math', 'os', 'select', 'socket', 'stat', 'struct', 'sys',
                   'time', 'zlib'}
        self.assertLessEqual(imports, allowed, imports - allowed)
        for forbidden in ('subprocess', 'os.system', 'pyserial',
                          'serial.Serial', '/dev/tty', 'open(\'/dev',
                          'picotool', 'open(\'/tmp'):
            self.assertNotIn(forbidden, source, forbidden)
        self.assertIn("MAGIC = b'RS'", source)
        with open(DOC, encoding='utf-8') as stream:
            doc = stream.read()
        for needle in ('RP2350', "'RS'", 'CRC-16', 'mock', 'dry-run',
                       '0 firmware bytes', 'No real USB'):
            self.assertIn(needle, doc)


if __name__ == '__main__':
    unittest.main()
