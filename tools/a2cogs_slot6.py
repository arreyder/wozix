#!/usr/bin/env python3
"""A2CoGS Slot-6 host reference for the A2BENCH/a2flash transport design.

The card's Technical Reference (lab root docs/hardware/a2cogs/techref.md,
firmware 1.51+) is the authority.  Two facts drive this module:

* The card is a bridge: the //e sees sixteen I/O registers and a frame FIFO,
  not the W5500's SPI register file.  There is no UDP command, no receive
  opcode, and no listen/accept; sockets 0..3 are outbound TCP only
  (CONNECT $10, SEND $11, DATA $91, CLOSE $12).
* The A2BENCH/a2flash frames (A2 ... and AF ...) already carry a length and
  CRC-16, so they are self-delimiting on a CoGS TCP byte stream.  Slot-6
  fast-flash is therefore AF-over-CoGS-TCP, not a UDP port 6504 shim.

This file is pure stdlib host code: a wire codec, card probe, command
encoders/decoders, and a deterministic card model used by
tools/test-a2cogs_slot6.py.  It never opens /dev/ttyUSB0, MAME or Docker.
"""
import struct

# I/O register offsets from docs/hardware/a2cogs/techref.md Chapter 2.
REG_DATA = 0
REG_STATUS = 1
REG_RXLO = 2
REG_RXHI = 3
REG_CONTROL = 4
REG_ID = 5
REG_VERSION = 6
REG_BULK = 7
REG_CDA = 8
REG_VOLIO = 9
REG_SYNC = 10
REG_DATAW_L = 11
REG_DATAW_H = 12
REG_USTAT_H = 13
REG_USTAT_M = 14
REG_USTAT_F = 15

CARD_ID = 0xA2
REG_VERSION_4 = 0x04
STATUS_RX_AVAIL = 0x80
STATUS_TX_READY = 0x40
STATUS_LINK_UP = 0x10
STATUS_ERROR = 0x08
CTRL_SOFT_RESET = 0x01
CTRL_FLUSH_C2H = 0x04
CTRL_FLUSH_H2C = 0x08

CAP_NET = 0x01
CAP_TLS = 0x02
CAP_HTTP = 0x04
CAP_HASH = 0x08
CAP_RANDOM = 0x10
CAP_JSON = 0x20
CAP_NONCE = 0x40
CAP_NETTOOLS = 0x80

OP_PING = 0x00
OP_STATUS = 0x01
OP_TIME = 0x05
OP_NETINFO = 0x08
OP_CONNECT = 0x10
OP_SEND = 0x11
OP_CLOSE = 0x12
OP_HTTP = 0x20
OP_HASH = 0x30
OP_LINK_OPEN = 0x40
OP_LINK_FRAME = 0x41
OP_LINK_CLOSE = 0x42
OP_LINK_POLL = 0x44

EV_CONNECTED = 0x90
EV_DATA = 0x91
EV_CLOSED = 0x92
EV_ERROR = 0x93
EV_WIFI_STATE = 0x94
EV_HTTP_DONE = 0x95
EV_LINK_FRAME = 0x96
EV_NONCE_PROGRESS = 0x97
EV_SEND_ACK = 0x9A

ERR_SOCKET_STATE = 8
ERR_BAD_FRAME = 10
ERR_UNSUPPORTED = 11
ERR_CONN_REFUSED = 4
ERR_DNS_FAIL = 2

MAX_HOST_PAYLOAD = 2048
MAX_DATA_EVENT = 1024
MAX_SEND_DATA = 2047
MAX_CARD_PAYLOAD = 16384
SOCKET_COUNT = 4
SLOT6_BR_INFO_BIT = 5              # proposed A2BENCH BR_INFO capability bit


def reply_op(op):
    """Card-to-host reply opcode: command | 0x80 (techref Chapter 3)."""
    return (op | 0x80) & 0xFF


def frame(op, payload=b''):
    """Encode one CoGS frame [OP][LEN_LO][LEN_HI][PAYLOAD]."""
    if isinstance(payload, str):
        payload = payload.encode('ascii')
    payload = bytes(payload)
    if not 0 <= op <= 0xFF:
        raise ValueError('opcode out of range')
    if len(payload) > MAX_HOST_PAYLOAD:
        raise ValueError('host payload %d exceeds %d' % (len(payload), MAX_HOST_PAYLOAD))
    return bytes((op, len(payload) & 0xFF, (len(payload) >> 8) & 0xFF)) + payload


class FrameStream:
    """Incremental card-to-host frame decoder (FIFO reads may be byte-at-a-time)."""

    def __init__(self, limit=MAX_CARD_PAYLOAD):
        self.limit = limit
        self.buf = bytearray()

    def feed(self, data):
        self.buf.extend(data)
        out = []
        while len(self.buf) >= 3:
            length = self.buf[1] | (self.buf[2] << 8)
            if length > self.limit:
                raise ValueError('card frame length %d exceeds cap %d' % (length, self.limit))
            if len(self.buf) < 3 + length:
                break
            op = self.buf[0]
            payload = bytes(self.buf[3:3 + length])
            del self.buf[:3 + length]
            out.append((op, payload))
        return out


def probe_registers(read, samples=8):
    """Presence probe from cogs-abi.md: ID/STATUS/VERSION read eight times.

    `read(offset)` reads one I/O register.  Returns (ok, reason, version).
    An empty slot floats to $FF, a W5100's +5 is an address byte (not $A2),
    and a changing or reserved VERSION is rejected before any PING write.
    """
    statuses = [read(REG_STATUS) & 0xFF for _ in range(samples)]
    ids = [read(REG_ID) & 0xFF for _ in range(samples)]
    versions = [read(REG_VERSION) & 0xFF for _ in range(samples)]
    if any(v != CARD_ID for v in ids):
        return False, 'ID is not $A2 (empty slot or W5100)', None
    if any(v == 0xFF for v in statuses):
        return False, 'STATUS reads $FF (floating bus)', None
    if len(set(versions)) != 1:
        return False, 'VERSION is not steady', None
    v = versions[0]
    if v in (0x00, 0xFF, CARD_ID):
        return False, 'VERSION %02X is reserved' % v, None
    return True, 'ok', v


def parse_ping(payload):
    """PING reply $80 payload: fw_major, fw_minor, proto_ver, caps."""
    if len(payload) != 4:
        raise ValueError('PING reply must be 4 bytes')
    major, minor, proto, caps = payload
    return {'fw_major': major, 'fw_minor': minor, 'proto': proto, 'caps': caps}


def ping_caps_net(payload):
    return bool(parse_ping(payload)['caps'] & CAP_NET)


def connect_payload(sock, port, host, flags=0):
    """CONNECT ($10) payload: sock, flags, port u16, host_len, host."""
    if not 0 <= sock < SOCKET_COUNT:
        raise ValueError('sock must be 0..3')
    host = host.encode('ascii') if isinstance(host, str) else bytes(host)
    if not 1 <= len(host) <= 255:
        raise ValueError('host length must be 1..255')
    if not 1 <= port <= 65535:
        raise ValueError('port must be 1..65535')
    body = bytes((sock, flags & 0xFF)) + struct.pack('<H', port) + bytes((len(host),)) + host
    if len(body) > MAX_HOST_PAYLOAD:
        raise ValueError('CONNECT payload too long')
    return body


def connect_frame(sock, port, host, flags=0):
    return frame(OP_CONNECT, connect_payload(sock, port, host, flags))


def send_payload(sock, data):
    """SEND ($11) payload: sock, then 1..2047 bytes of data."""
    if not 0 <= sock < SOCKET_COUNT:
        raise ValueError('sock must be 0..3')
    data = bytes(data)
    if not 1 <= len(data) <= MAX_SEND_DATA:
        raise ValueError('SEND data must be 1..%d bytes' % MAX_SEND_DATA)
    return bytes((sock,)) + data


def send_frame(sock, data):
    return frame(OP_SEND, send_payload(sock, data))


def close_frame(sock):
    if not 0 <= sock < SOCKET_COUNT:
        raise ValueError('sock must be 0..3')
    return frame(OP_CLOSE, bytes((sock,)))


def parse_connected(payload):
    if len(payload) != 2:
        raise ValueError('CONNECTED must be sock, result')
    return {'sock': payload[0], 'result': payload[1]}


def parse_send_ack(payload):
    if len(payload) != 2:
        raise ValueError('SEND_ACK must be sock, result')
    return {'sock': payload[0], 'result': payload[1]}


def parse_data(payload):
    if not 1 <= len(payload) <= 1 + MAX_DATA_EVENT:
        raise ValueError('DATA payload is sock + 1..1024 bytes')
    return {'sock': payload[0], 'data': payload[1:]}


def parse_closed(payload):
    if len(payload) != 2:
        raise ValueError('CLOSED must be sock, reason')
    return {'sock': payload[0], 'reason': payload[1]}


def parse_error(payload):
    if len(payload) < 3:
        raise ValueError('ERROR needs sock, code, msg_len')
    sock, code, n = payload[0], payload[1], payload[2]
    if len(payload) != 3 + n:
        raise ValueError('ERROR message length mismatch')
    return {'sock': sock, 'code': code, 'message': payload[3:].decode('ascii', 'replace')}


def select_transport(slot6_ok, w5100_ok, ssc_ok):
    """A2BENCH capability order: Slot-6 CoGS, else Slot-3 W5100, else SSC."""
    if slot6_ok:
        return 'cogs'
    if w5100_ok:
        return 'w5100'
    if ssc_ok:
        return 'ssc'
    return None


class CogsCard:
    """Deterministic A2CoGS card model for the Slot-6 AF-over-TCP design.

    It implements only the host-visible commands the transport needs:
    PING, CONNECT, SEND, CLOSE, and inbound DATA/SEND_ACK/CONNECTED/CLOSED/
    ERROR events.  `peer_send` injects bytes arriving from the Linux host TCP
    peer; the model splits them into <=1024-byte DATA events exactly as the
    firmware does.  `sent_data` returns the bytes delivered from SEND frames.
    """

    def __init__(self, host_ip='192.0.2.1', host_port=6504, caps=0xFF,
                 fw_major=1, fw_minor=51, proto=4):
        self.host_ip = host_ip
        self.host_port = host_port
        self.caps = caps
        self.fw_major = fw_major
        self.fw_minor = fw_minor
        self.proto = proto
        self.parser = bytearray()
        self.outgoing = []              # raw card-to-host bytes (frame FIFO)
        self.decoder = FrameStream()
        self.frames = []                # decoded card frames not yet drained
        self.sockets = {n: {'connected': False, 'host': None, 'port': None,
                            'to_host': bytearray()} for n in range(SOCKET_COUNT)}
        self.resets = 0
        self.sync = 0
        self.timer_probe_bytes = 0

    # -- card-to-host FIFO -------------------------------------------------
    def _emit(self, op, payload):
        raw = frame(op, payload)
        self.outgoing.append(raw)
        self.frames.extend(self.decoder.feed(raw))

    def _emit_error(self, sock, code, text=''):
        msg = text.encode('ascii')[:255]
        self._emit(EV_ERROR, bytes((sock, code, len(msg))) + msg)

    def drain_frames(self):
        out, self.frames = self.frames, []
        return out

    def drain_raw(self):
        out = b''.join(self.outgoing)
        self.outgoing = []
        return out

    # -- host-to-card FIFO / parser ---------------------------------------
    def write(self, data):
        """Push bytes into the host-to-card FIFO and parse complete frames."""
        self.parser.extend(data)
        while len(self.parser) >= 3:
            op = self.parser[0]
            length = self.parser[1] | (self.parser[2] << 8)
            if length > MAX_HOST_PAYLOAD:
                # BAD_FRAME; parser resynchronizes on the next byte.
                del self.parser[:1]
                self._emit_error(0xFF, ERR_BAD_FRAME, 'header length')
                continue
            if len(self.parser) < 3 + length:
                break
            payload = bytes(self.parser[3:3 + length])
            del self.parser[:3 + length]
            self._dispatch(op, payload)

    def command(self, op, payload=b''):
        """Write one command frame; the caller drains replies/events as needed."""
        self.write(frame(op, payload))

    def resync(self):
        """CONTROL flush host-to-card + card-to-host; SYNC advances."""
        self.parser.clear()
        self.outgoing.clear()
        self.frames.clear()
        self.decoder = FrameStream()
        self.sync += 1
        return self.sync

    def soft_reset(self):
        self.resets += 1
        self.resync()
        for n in self.sockets:
            self.sockets[n] = {'connected': False, 'host': None, 'port': None,
                               'to_host': bytearray()}
        # Firmware does not emit a reply for a soft reset; the host re-probes.
        return self.resets

    def timer_probe_pollution(self, data=b'\xFF\x00\xFF'):
        """Simulate the kernel TIMER_PROBE writing to +0 (DATA)."""
        self.timer_probe_bytes += len(data)
        self.parser.extend(data)

    # -- dispatcher --------------------------------------------------------
    def _dispatch(self, op, payload):
        if op == OP_PING:
            if len(payload) != 0:
                self._emit_error(0xFF, ERR_BAD_FRAME, 'PING length')
                return
            self._emit(reply_op(OP_PING),
                       bytes((self.fw_major, self.fw_minor, self.proto, self.caps)))
        elif op == OP_CONNECT:
            self._cmd_connect(payload)
        elif op == OP_SEND:
            self._cmd_send(payload)
        elif op == OP_CLOSE:
            self._cmd_close(payload)
        else:
            self._emit_error(0xFF, ERR_UNSUPPORTED, 'unsupported command')

    def _cmd_connect(self, payload):
        if len(payload) < 5:
            self._emit_error(0xFF, ERR_BAD_FRAME, 'CONNECT length')
            return
        sock, flags = payload[0], payload[1]
        port = payload[2] | (payload[3] << 8)
        n = payload[4]
        if sock >= SOCKET_COUNT or len(payload) != 5 + n or n == 0:
            self._emit_error(0xFF, ERR_BAD_FRAME, 'CONNECT fields')
            return
        host = payload[5:].decode('ascii', 'replace')
        if host != self.host_ip or port != self.host_port:
            self._emit(EV_CONNECTED, bytes((sock, ERR_CONN_REFUSED)))
            return
        s = self.sockets[sock]
        s.update(connected=True, host=host, port=port, flags=flags)
        self._emit(EV_CONNECTED, bytes((sock, 0)))

    def _cmd_send(self, payload):
        if len(payload) < 2 or len(payload) > MAX_HOST_PAYLOAD:
            self._emit_error(0xFF, ERR_BAD_FRAME, 'SEND length')
            return
        sock = payload[0]
        if sock >= SOCKET_COUNT:
            self._emit_error(0xFF, ERR_BAD_FRAME, 'SEND sock')
            return
        data = payload[1:]
        s = self.sockets[sock]
        if not s['connected']:
            self._emit(EV_SEND_ACK, bytes((sock, ERR_SOCKET_STATE)))
            return
        s['to_host'].extend(data)
        self._emit(EV_SEND_ACK, bytes((sock, 0)))

    def _cmd_close(self, payload):
        if len(payload) != 1 or payload[0] >= SOCKET_COUNT:
            self._emit_error(0xFF, ERR_BAD_FRAME, 'CLOSE fields')
            return
        sock = payload[0]
        self.sockets[sock].update(connected=False, host=None, port=None)
        self._emit(EV_CLOSED, bytes((sock, 0)))

    # -- peer injection ----------------------------------------------------
    def peer_send(self, sock, data):
        """Inject bytes from the TCP peer: emitted as <=1024-byte DATA events."""
        if sock >= SOCKET_COUNT or not self.sockets[sock]['connected']:
            raise ValueError('peer_send on closed sock')
        data = bytes(data)
        for i in range(0, len(data), MAX_DATA_EVENT):
            self._emit(EV_DATA, bytes((sock,)) + data[i:i + MAX_DATA_EVENT])

    def sent_data(self, sock):
        return bytes(self.sockets[sock]['to_host'])

    def socket_state(self, sock):
        return 'connected' if self.sockets[sock]['connected'] else 'closed'
