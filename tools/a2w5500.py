#!/usr/bin/env python3
"""Deterministic host-side W5500 SPI register/socket driver and Slot-6 model.

Mirrors the W5500 SPI frame shape used by firmware/wpu-rp2350/src/w5500_spi.c
(BSB<<3 | RWB, big-endian 16-bit address, auto-incrementing data) and adds a
small pure-Python register/socket/MACRAW device model for HOST tests of the
Slot-6 A2CoGS W5500 bring-up path.  It never opens hardware, /dev/ttyUSB0,
MAME or Docker, and touches no guest/kernel/SDK bytes.

The W5500 on the A2CoGS card is a MAC/PHY in MACRAW mode behind the RP2350
(docs/hardware/a2cogs/techref.md chapter 11): its hardwired TCP/IP sockets are
not used by the card.  The model still exposes the socket register blocks and
the general socket command framing so malformed/negative host tests can cover
the same SPI surface the firmware seam sees.
"""
from collections import namedtuple
import ipaddress

W5500_VERSION = 0x04
W5500_SOCKETS = 8
MAX_SPI_DATA = 0xFFFF

# Block select values (W5500 datasheet / w5500_spi_iface.h).
BSB_COMMON = 0x00
def bsb_socket_reg(n):
    _check_socket(n)
    return 4 * n + 1
def bsb_socket_tx(n):
    _check_socket(n)
    return 4 * n + 2
def bsb_socket_rx(n):
    _check_socket(n)
    return 4 * n + 3

VALID_BSB = frozenset([BSB_COMMON] + [4 * n + k for n in range(W5500_SOCKETS)
                                      for k in (1, 2, 3)])
def _check_socket(n):
    if isinstance(n, bool) or not isinstance(n, int) or not 0 <= n < W5500_SOCKETS:
        raise W5500FrameError('socket must be 0..7')

# Common block registers (offset within BSB_COMMON).
REG_MR = 0x0000
REG_GAR = 0x0001
REG_SUBR = 0x0005
REG_SHAR = 0x0009
REG_SIPR = 0x000F
REG_PHYCFGR = 0x002E
REG_VERSIONR = 0x0039
COMMON_SIZE = 0x40
PHYCFGR_LINK = 0x80
PHYCFGR_LINK_UP = 0xBF
PHYCFGR_LINK_DOWN = 0x3F

# Socket register block offsets.
SR_MR = 0x0000
SR_CR = 0x0001
SR_IR = 0x0002
SR_SR = 0x0003
SR_PORT = 0x0004
SR_DHAR = 0x0006
SR_DIPR = 0x000C
SR_DPORT = 0x0010
SR_RXBUF_SIZE = 0x001E
SR_TXBUF_SIZE = 0x001F
SR_TX_FSR = 0x0020
SR_TX_RD = 0x0022
SR_TX_WR = 0x0024
SR_RX_RSR = 0x0026
SR_RX_RD = 0x0028
SR_RX_WR = 0x002A
SR_IMR = 0x002C
SOCK_REG_SIZE = 0x30

MR_CLOSED = 0x00
MR_TCP = 0x01
MR_UDP = 0x02
MR_MACRAW = 0x04
SR_CLOSED = 0x00
SR_INIT = 0x13
SR_LISTEN = 0x14
SR_SYNSENT = 0x15
SR_SYNRECV = 0x16
SR_ESTABLISHED = 0x17
SR_CLOSE_WAIT = 0x1C
SR_UDP = 0x22
SR_MACRAW = 0x42

CMD_OPEN = 0x01
CMD_LISTEN = 0x02
CMD_CONNECT = 0x04
CMD_DISCON = 0x08
CMD_CLOSE = 0x10
CMD_SEND = 0x20
CMD_SEND_MAC = 0x21
CMD_SEND_KEEP = 0x22
CMD_RECV = 0x40
VALID_COMMANDS = frozenset((CMD_OPEN, CMD_LISTEN, CMD_CONNECT, CMD_DISCON,
                            CMD_CLOSE, CMD_SEND, CMD_SEND_MAC, CMD_SEND_KEEP,
                            CMD_RECV))

IR_CON = 0x01
IR_DISCON = 0x02
IR_RECV = 0x04
IR_TIMEOUT = 0x08
IR_SEND_OK = 0x10
VALID_BUFFER_KB = (0, 1, 2, 4, 8, 16)
DEFAULT_BUFFER_KB = 2

# Error codes mirror w5500_spi_iface.h; the model adds ERR_TIMEOUT.
W5500_OK = 0
W5500_ERR_ARG = -1
W5500_ERR_SPI = -2
W5500_ERR_ABSENT = -3
W5500_ERR_VERSION = -4
W5500_ERR_TIMEOUT = -5


class W5500Error(ValueError):
    def __init__(self, code, message=''):
        super().__init__(message or 'W5500 error %d' % code)
        self.code = code


class W5500Timeout(W5500Error):
    def __init__(self, message='SPI transfer timed out'):
        super().__init__(W5500_ERR_TIMEOUT, message)


class W5500FrameError(W5500Error):
    def __init__(self, message):
        super().__init__(W5500_ERR_ARG, message)


SpiFrame = namedtuple('SpiFrame', 'bsb write addr data')


def _check_byte(value, what):
    if isinstance(value, bool) or not isinstance(value, int) or not 0 <= value <= 0xFF:
        raise W5500FrameError('%s must be a byte' % what)
    return value


def spi_header(bsb, write, addr):
    """Three-byte W5500 SPI header: BSB<<3 | RWB(bit2), addr hi, addr lo."""
    if isinstance(bsb, bool) or not isinstance(bsb, int) or bsb not in VALID_BSB:
        raise W5500FrameError('BSB 0x%02x is reserved/out of range' % bsb
                              if isinstance(bsb, int) else 'BSB must be an integer')
    if not isinstance(write, bool):
        raise W5500FrameError('write must be a boolean')
    if not isinstance(addr, int) or isinstance(addr, bool) or not 0 <= addr <= 0xFFFF:
        raise W5500FrameError('address must be 0..0xffff')
    return bytes((((bsb << 3) & 0xFF) | (0x04 if write else 0x00),
                  (addr >> 8) & 0xFF, addr & 0xFF))


def spi_frame(bsb, write, addr, data):
    """One CS-bounded SPI frame: 3-byte header plus 1..65535 data bytes."""
    if isinstance(data, str):
        try:
            data = data.encode('ascii')
        except UnicodeEncodeError as exc:
            raise W5500FrameError('frame data must be ASCII') from exc
    elif isinstance(data, (int, bool)) or data is None:
        raise W5500FrameError('frame data must be bytes')
    try:
        data = bytes(data)
    except (TypeError, ValueError) as exc:
        raise W5500FrameError('frame data must be bytes') from exc
    if not 1 <= len(data) <= MAX_SPI_DATA:
        raise W5500FrameError('frame data length must be 1..%d' % MAX_SPI_DATA)
    return spi_header(bsb, write, addr) + data


def parse_spi_frame(raw):
    """Decode one frame; reject short/oversize frames, reserved bits and BSB."""
    if isinstance(raw, (int, bool)) or raw is None:
        raise W5500FrameError('frame must be bytes')
    try:
        raw = bytes(raw)
    except (TypeError, ValueError) as exc:
        raise W5500FrameError('frame must be bytes') from exc
    if len(raw) < 4:
        raise W5500FrameError('SPI frame is shorter than header + 1 data byte')
    if len(raw) > 3 + MAX_SPI_DATA:
        raise W5500FrameError('SPI frame exceeds %d data bytes' % MAX_SPI_DATA)
    hdr0, hi, lo = raw[0], raw[1], raw[2]
    if hdr0 & 0x03:
        raise W5500FrameError('SPI header reserved bits 1:0 must be zero')
    bsb = (hdr0 >> 3) & 0x1F
    if bsb not in VALID_BSB:
        raise W5500FrameError('BSB 0x%02x is reserved' % bsb)
    return SpiFrame(bsb, bool(hdr0 & 0x04), (hi << 8) | lo, raw[3:])


def _ring_copy(ring, start, length, size=None):
    size = size if size is not None else len(ring)
    if size <= 0 or length < 0:
        raise W5500FrameError('invalid ring copy')
    out = bytearray()
    pos = start % size
    while len(out) < length:
        take = min(length - len(out), size - pos)
        out += ring[pos:pos + take]
        pos = (pos + take) % size
    return bytes(out)


def _ring_store(ring, start, data, size=None):
    size = size if size is not None else len(ring)
    if size <= 0:
        raise W5500FrameError('invalid ring store')
    pos = start % size
    off = 0
    while off < len(data):
        take = min(len(data) - off, size - pos)
        ring[pos:pos + take] = data[off:off + take]
        pos = (pos + take) % size
        off += take


class W5500Device:
    """Deterministic W5500 register/socket/MACRAW model driven by SPI frames."""

    def __init__(self, fail_at=-1, force_miso=None, connect_mode='accept',
                 connect_ttl=2, link_up=True):
        if isinstance(fail_at, bool) or not isinstance(fail_at, int) or fail_at < -1:
            raise W5500Error(W5500_ERR_ARG, 'fail_at must be -1 or a non-negative integer')
        if force_miso is not None:
            force_miso = _check_byte(force_miso, 'force_miso')
        if connect_mode not in ('accept', 'timeout'):
            raise W5500Error(W5500_ERR_ARG, "connect_mode must be 'accept' or 'timeout'")
        self.fail_at = fail_at
        self.force_miso = force_miso
        self.connect_mode = connect_mode
        self.connect_ttl = connect_ttl
        self.link_up = link_up
        self.transfers = 0
        self.tx_frames = [[] for _ in range(W5500_SOCKETS)]
        self.rx_injected = [[] for _ in range(W5500_SOCKETS)]
        self.ticks = 0
        self.chip_reset()

    # -- power-on state ---------------------------------------------------
    def chip_reset(self):
        """Reset register state (models a rail dip/reset behind the RP2350)."""
        self.common = bytearray(COMMON_SIZE)
        self.common[REG_VERSIONR] = W5500_VERSION
        self.common[REG_PHYCFGR] = PHYCFGR_LINK_UP if self.link_up else PHYCFGR_LINK_DOWN
        self.sreg = [bytearray(SOCK_REG_SIZE) for _ in range(W5500_SOCKETS)]
        for n in range(W5500_SOCKETS):
            self.sreg[n][SR_RXBUF_SIZE] = DEFAULT_BUFFER_KB
            self.sreg[n][SR_TXBUF_SIZE] = DEFAULT_BUFFER_KB
        self.tx_mem = [bytearray(16384) for _ in range(W5500_SOCKETS)]
        self.rx_mem = [bytearray(16384) for _ in range(W5500_SOCKETS)]
        self.sock = [{
            'tx_rd': 0, 'tx_wr': 0, 'rx_rd': 0, 'rx_wr': 0,
            'pending_connect': 0, 'connect_ttl': 0,
        } for _ in range(W5500_SOCKETS)]
        self.tx_frames = [[] for _ in range(W5500_SOCKETS)]
        self.rx_injected = [[] for _ in range(W5500_SOCKETS)]

    def _buf_size(self, n, which):
        kb = self.sreg[n][SR_RXBUF_SIZE if which == 'rx' else SR_TXBUF_SIZE]
        return kb * 1024 if kb in VALID_BUFFER_KB else 0

    def _check_span(self, bsb, addr, length):
        if length < 1:
            raise W5500FrameError('data length must be positive')
        if addr < 0 or addr + length > 0x10000:
            raise W5500FrameError('address span exceeds 16-bit space')
        if bsb == BSB_COMMON:
            if addr + length > COMMON_SIZE:
                raise W5500FrameError('common register span out of range')
            return
        for n in range(W5500_SOCKETS):
            if bsb == bsb_socket_reg(n):
                if addr + length > SOCK_REG_SIZE:
                    raise W5500FrameError('socket register span out of range')
                return
            if bsb == bsb_socket_tx(n):
                size = self._buf_size(n, 'tx')
                if size == 0 or addr + length > size:
                    raise W5500FrameError('TX buffer span out of range')
                return
            if bsb == bsb_socket_rx(n):
                size = self._buf_size(n, 'rx')
                if size == 0 or addr + length > size:
                    raise W5500FrameError('RX buffer span out of range')
                return

    def _dynamic_reg(self, n, off):
        s = self.sock[n]
        pairs = []
        if SR_TX_FSR <= off < SR_TX_FSR + 2:
            used = (s['tx_wr'] - s['tx_rd']) & 0xFFFF
            pairs.append((SR_TX_FSR, max(0, self._buf_size(n, 'tx') - used)))
        if SR_RX_RSR <= off < SR_RX_RSR + 2:
            avail = min(self._buf_size(n, 'rx'),
                        (s['rx_wr'] - s['rx_rd']) & 0xFFFF)
            pairs.append((SR_RX_RSR, avail))
        if SR_TX_RD <= off < SR_TX_RD + 2:
            pairs.append((SR_TX_RD, s['tx_rd']))
        if SR_TX_WR <= off < SR_TX_WR + 2:
            pairs.append((SR_TX_WR, s['tx_wr']))
        if SR_RX_RD <= off < SR_RX_RD + 2:
            pairs.append((SR_RX_RD, s['rx_rd']))
        if SR_RX_WR <= off < SR_RX_WR + 2:
            pairs.append((SR_RX_WR, s['rx_wr']))
        for base, value in pairs:
            return bytes(((value >> (8 * (1 - (off - base)))) & 0xFF,))
        if off == SR_SR:
            return bytes((self.sreg[n][SR_SR],))
        if off == SR_CR:
            return b'\x00'
        return None

    def _read_data(self, bsb, addr, length):
        if self.force_miso is not None:
            return bytes((self.force_miso & 0xFF,)) * length
        if bsb == BSB_COMMON:
            return bytes(self.common[addr:addr + length])
        for n in range(W5500_SOCKETS):
            if bsb == bsb_socket_reg(n):
                out = bytearray()
                for off in range(addr, addr + length):
                    dyn = self._dynamic_reg(n, off)
                    out += dyn if dyn is not None else bytes((self.sreg[n][off],))
                return bytes(out)
            if bsb == bsb_socket_tx(n):
                return _ring_copy(self.tx_mem[n], addr, length,
                                  self._buf_size(n, 'tx'))
            if bsb == bsb_socket_rx(n):
                return _ring_copy(self.rx_mem[n], self.sock[n]['rx_rd'] + addr,
                                  length, self._buf_size(n, 'rx'))
        raise W5500FrameError('unmodeled BSB')

    def _write_data(self, bsb, addr, data):
        if bsb == BSB_COMMON:
            for i, b in enumerate(data):
                # VERSIONR is read-only silicon identification.
                if addr + i != REG_VERSIONR:
                    self.common[addr + i] = b
            return
        for n in range(W5500_SOCKETS):
            if bsb == bsb_socket_reg(n):
                for i, b in enumerate(data):
                    self._write_socket_reg(n, addr + i, b)
                return
            if bsb == bsb_socket_tx(n):
                _ring_store(self.tx_mem[n], addr, data, self._buf_size(n, 'tx'))
                return
            if bsb == bsb_socket_rx(n):
                raise W5500FrameError('RX buffer is read-only from the host')

    def _write_socket_reg(self, n, off, value):
        s = self.sock[n]
        if off == SR_CR:
            self._command(n, value)
            return
        if off == SR_IR:
            self.sreg[n][SR_IR] &= (~value & 0xFF)
            return
        if off in (SR_RXBUF_SIZE, SR_TXBUF_SIZE):
            if value not in VALID_BUFFER_KB:
                raise W5500FrameError('socket buffer size must be one of 0/1/2/4/8/16 KB')
            which = SR_RXBUF_SIZE if off == SR_RXBUF_SIZE else SR_TXBUF_SIZE
            total = sum(self.sreg[k][which] for k in range(W5500_SOCKETS)
                        if k != n) + value
            if total > 16:
                raise W5500FrameError('total %s buffers exceed 16 KB' %
                                      ('RX' if off == SR_RXBUF_SIZE else 'TX'))
        self.sreg[n][off] = value
        if off in (SR_TX_WR, SR_TX_WR + 1):
            s['tx_wr'] = (self.sreg[n][SR_TX_WR] << 8) | self.sreg[n][SR_TX_WR + 1]
        if off in (SR_RX_RD, SR_RX_RD + 1):
            s['rx_rd'] = (self.sreg[n][SR_RX_RD] << 8) | self.sreg[n][SR_RX_RD + 1]

    def transfer(self, raw_tx):
        """Clock one raw SPI frame; returns MISO bytes of the same length."""
        frame = parse_spi_frame(raw_tx)
        self.transfers += 1
        if self.fail_at >= 0 and self.transfers > self.fail_at:
            raise W5500Timeout('SPI transfer %d exceeded fail_at %d' %
                               (self.transfers, self.fail_at))
        self._check_span(frame.bsb, frame.addr, len(frame.data))
        if frame.write:
            self._write_data(frame.bsb, frame.addr, frame.data)
            data = b'\xff' * len(frame.data)
        else:
            data = self._read_data(frame.bsb, frame.addr, len(frame.data))
        # MISO during the header is idle/high; only data bytes are meaningful.
        return b'\xff\xff\xff' + data

    def read(self, bsb, addr, length):
        if (isinstance(length, bool) or not isinstance(length, int)
                or not 1 <= length <= MAX_SPI_DATA):
            raise W5500FrameError('frame data length must be 1..%d' % MAX_SPI_DATA)
        raw = spi_frame(bsb, False, addr, bytes(length))
        return self.transfer(raw)[3:3 + length]

    def write(self, bsb, addr, data):
        self.transfer(spi_frame(bsb, True, addr, data))

    def read8(self, bsb, addr):
        return self.read(bsb, addr, 1)[0]

    def write8(self, bsb, addr, value):
        self.write(bsb, addr, bytes((_check_byte(value, 'value'),)))

    def read16(self, bsb, addr):
        b = self.read(bsb, addr, 2)
        return (b[0] << 8) | b[1]

    def write16(self, bsb, addr, value):
        if isinstance(value, bool) or not isinstance(value, int) or not 0 <= value <= 0xFFFF:
            raise W5500FrameError('16-bit value out of range')
        self.write(bsb, addr, bytes(((value >> 8) & 0xFF, value & 0xFF)))

    # -- socket command model ---------------------------------------------
    def _socket_ir(self, n, bit):
        self.sreg[n][SR_IR] |= bit

    def _command(self, n, cmd):
        self.sreg[n][SR_CR] = 0               # W5500 clears Sn_CR after command
        if cmd not in VALID_COMMANDS:
            raise W5500FrameError('unsupported socket command 0x%02x' % cmd)
        s = self.sock[n]
        sr = self.sreg[n][SR_SR]
        mode = self.sreg[n][SR_MR] & 0x0F
        if cmd == CMD_CLOSE:
            self.sreg[n][SR_SR] = SR_CLOSED
            s['pending_connect'] = 0
            return
        if cmd == CMD_OPEN:
            if mode == MR_MACRAW and n != 0:
                raise W5500FrameError('MACRAW is only valid on socket 0')
            if mode == MR_TCP:
                self.sreg[n][SR_SR] = SR_INIT
            elif mode == MR_UDP:
                self.sreg[n][SR_SR] = SR_UDP
            elif mode == MR_MACRAW:
                if not (self._buf_size(n, 'rx') and self._buf_size(n, 'tx')):
                    self.sreg[n][SR_SR] = SR_CLOSED
                else:
                    self.sreg[n][SR_SR] = SR_MACRAW
            else:
                self.sreg[n][SR_SR] = SR_CLOSED
            return
        if cmd == CMD_LISTEN:
            if mode == MR_TCP and sr == SR_INIT:
                self.sreg[n][SR_SR] = SR_LISTEN
            return
        if cmd == CMD_CONNECT:
            if mode != MR_TCP or sr not in (SR_INIT, SR_LISTEN):
                self._socket_ir(n, IR_TIMEOUT)
                return
            if not self.link_up:
                self.sreg[n][SR_SR] = SR_CLOSED
                self._socket_ir(n, IR_TIMEOUT)
                return
            if self.connect_mode == 'timeout':
                s['pending_connect'] = 1
                s['connect_ttl'] = max(1, self.connect_ttl)
                self.sreg[n][SR_SR] = SR_SYNSENT
            else:
                self.sreg[n][SR_SR] = SR_ESTABLISHED
                self._socket_ir(n, IR_CON)
            return
        if cmd == CMD_DISCON:
            if sr in (SR_ESTABLISHED, SR_CLOSE_WAIT):
                self.sreg[n][SR_SR] = SR_CLOSED
                self._socket_ir(n, IR_DISCON)
            return
        if cmd in (CMD_SEND, CMD_SEND_MAC, CMD_SEND_KEEP):
            if mode == MR_MACRAW:
                ok = sr == SR_MACRAW and cmd in (CMD_SEND, CMD_SEND_MAC)
            elif mode == MR_TCP:
                ok = sr == SR_ESTABLISHED and cmd in (CMD_SEND, CMD_SEND_KEEP)
            elif mode == MR_UDP:
                ok = sr == SR_UDP and cmd == CMD_SEND
            else:
                ok = False
            if not ok or not self.link_up:
                self._socket_ir(n, IR_TIMEOUT)
                return
            length = (s['tx_wr'] - s['tx_rd']) & 0xFFFF
            if length == 0 or length > self._buf_size(n, 'tx'):
                self._socket_ir(n, IR_TIMEOUT)
                return
            payload = _ring_copy(self.tx_mem[n], s['tx_rd'], length,
                                 self._buf_size(n, 'tx'))
            self.tx_frames[n].append(payload)
            s['tx_rd'] = s['tx_wr']
            self._socket_ir(n, IR_SEND_OK)
            return
        if cmd == CMD_RECV:
            if mode in (MR_TCP, MR_MACRAW):
                avail = min(self._buf_size(n, 'rx'),
                            (s['rx_wr'] - s['rx_rd']) & 0xFFFF)
                if avail:
                    self._socket_ir(n, IR_RECV)
            return

    def tick(self):
        """Advance deterministic time; expire pending SYN_SENT connect timeout."""
        self.ticks += 1
        for n, s in enumerate(self.sock):
            if s['pending_connect'] and self.sreg[n][SR_SR] == SR_SYNSENT:
                s['connect_ttl'] -= 1
                if s['connect_ttl'] <= 0:
                    s['pending_connect'] = 0
                    self.sreg[n][SR_SR] = SR_CLOSED
                    self._socket_ir(n, IR_TIMEOUT)
        return self.ticks

    # -- host-friendly socket operations ----------------------------------
    def command(self, sock, cmd):
        _check_socket(sock)
        self.write8(bsb_socket_reg(sock), SR_CR, cmd)

    def socket_status(self, sock):
        _check_socket(sock)
        return self.read8(bsb_socket_reg(sock), SR_SR)

    def socket_irq(self, sock):
        _check_socket(sock)
        return self.read8(bsb_socket_reg(sock), SR_IR)

    def tx_reset(self, sock):
        _check_socket(sock)
        self.sock[sock]['tx_rd'] = self.sock[sock]['tx_wr'] = 0

    def queue_tx(self, sock, data):
        """Write bytes at the current TX_WR ring offset and advance TX_WR."""
        _check_socket(sock)
        if isinstance(data, (int, bool)) or data is None:
            raise W5500FrameError('TX payload must be bytes-like')
        try:
            data = bytes(data)
        except (TypeError, ValueError) as exc:
            raise W5500FrameError('TX payload must be bytes-like') from exc
        size = self._buf_size(sock, 'tx')
        if not data or size == 0 or len(data) > size:
            raise W5500FrameError('TX payload does not fit socket buffer')
        s = self.sock[sock]
        used = (s['tx_wr'] - s['tx_rd']) & 0xFFFF
        if used + len(data) > size:
            raise W5500FrameError('TX buffer full')
        _ring_store(self.tx_mem[sock], s['tx_wr'], data, size)
        s['tx_wr'] = (s['tx_wr'] + len(data)) & 0xFFFF
        self.write16(bsb_socket_reg(sock), SR_TX_WR, s['tx_wr'])

    def send_socket(self, sock, data, command=CMD_SEND):
        _check_socket(sock)
        s = self.sock[sock]
        old_tx_wr = s['tx_wr']
        # Clear stale completion/timeout interrupts so a recovered link can succeed.
        self.write8(bsb_socket_reg(sock), SR_IR, IR_TIMEOUT | IR_SEND_OK)
        try:
            self.queue_tx(sock, data)
            self.command(sock, command)
        except Exception:
            self._rollback_tx_wr(sock, old_tx_wr)
            raise
        irq = self.socket_irq(sock)
        if irq & IR_TIMEOUT:
            self._rollback_tx_wr(sock, old_tx_wr)
            return False
        return bool(irq & IR_SEND_OK)

    def _rollback_tx_wr(self, sock, old_tx_wr):
        self.sock[sock]['tx_wr'] = old_tx_wr
        self.write16(bsb_socket_reg(sock), SR_TX_WR, old_tx_wr)

    def peer_send(self, sock, data, macraw_prefix=False):
        """Inject RX bytes; MACRAW adds the 2-byte big-endian length prefix."""
        _check_socket(sock)
        if isinstance(data, (int, bool)) or data is None:
            raise W5500FrameError('RX payload must be bytes-like')
        try:
            data = bytes(data)
        except (TypeError, ValueError) as exc:
            raise W5500FrameError('RX payload must be bytes-like') from exc
        if macraw_prefix:
            data = len(data).to_bytes(2, 'big') + data
        size = self._buf_size(sock, 'rx')
        if size == 0 or len(data) > size:
            raise W5500FrameError('RX payload does not fit socket buffer')
        s = self.sock[sock]
        avail = (s['rx_wr'] - s['rx_rd']) & 0xFFFF
        if avail + len(data) > size:
            raise W5500FrameError('RX buffer full')
        _ring_store(self.rx_mem[sock], s['rx_wr'], data, size)
        s['rx_wr'] = (s['rx_wr'] + len(data)) & 0xFFFF
        self.sreg[sock][SR_RX_WR] = s['rx_wr'] & 0xFF
        self.sreg[sock][SR_RX_WR + 1] = (s['rx_wr'] >> 8) & 0xFF
        self.rx_injected[sock].append(data)
        self._socket_ir(sock, IR_RECV)
        return len(data)

    def receive_socket(self, sock, max_bytes=None):
        """Read available RX bytes, advance RX_RD, and issue RECV."""
        _check_socket(sock)
        s = self.sock[sock]
        avail = min(self._buf_size(sock, 'rx'),
                    (s['rx_wr'] - s['rx_rd']) & 0xFFFF)
        n = avail if max_bytes is None else min(avail, max_bytes)
        if n <= 0:
            return b''
        data = _ring_copy(self.rx_mem[sock], s['rx_rd'], n,
                          self._buf_size(sock, 'rx'))
        s['rx_rd'] = (s['rx_rd'] + n) & 0xFFFF
        self.write16(bsb_socket_reg(sock), SR_RX_RD, s['rx_rd'])
        self.command(sock, CMD_RECV)
        return data

    def slot6_configure_macraw(self, sock=0, rx_kb=16, tx_kb=16):
        """Program socket 0 buffer split and MACRAW open per techref ch. 11."""
        if isinstance(sock, bool) or not isinstance(sock, int) or sock != 0:
            raise W5500Error(W5500_ERR_ARG, 'MACRAW is only valid on socket 0')
        for value in (rx_kb, tx_kb):
            if (isinstance(value, bool) or not isinstance(value, int)
                    or value not in VALID_BUFFER_KB):
                raise W5500Error(W5500_ERR_ARG, 'buffer size must be 0/1/2/4/8/16 KB')
        # Zero the non-target sockets first so the 16 KB total cap is
        # never transiently exceeded while moving the buffer split.
        for n in range(W5500_SOCKETS):
            if n == sock:
                continue
            self.write8(bsb_socket_reg(n), SR_RXBUF_SIZE, 0)
            self.write8(bsb_socket_reg(n), SR_TXBUF_SIZE, 0)
        self.write8(bsb_socket_reg(sock), SR_RXBUF_SIZE, rx_kb)
        self.write8(bsb_socket_reg(sock), SR_TXBUF_SIZE, tx_kb)
        self.write8(bsb_socket_reg(sock), SR_MR, MR_MACRAW)
        self.command(sock, CMD_OPEN)
        return self.socket_status(sock) == SR_MACRAW


def _read_adapter(source):
    if isinstance(source, W5500Device):
        return lambda bsb, addr, length: source.read(bsb, addr, length)
    if callable(source):
        def read(bsb, addr, length):
            try:
                out = source(bsb, addr, length)
            except W5500Error:
                raise
            except Exception as exc:
                raise W5500Error(W5500_ERR_SPI, 'read failed: %s: %s' %
                                 (type(exc).__name__, exc)) from exc
            if isinstance(out, bool):
                raise W5500Error(W5500_ERR_SPI, 'read returned non-bytes')
            if isinstance(out, int):
                return bytes((out & 0xFF,))
            try:
                return bytes(out)
            except (TypeError, ValueError) as exc:
                raise W5500Error(W5500_ERR_SPI, 'read returned invalid data') from exc
        return read
    raise W5500Error(W5500_ERR_ARG, 'source must be a W5500Device or read callable')


def probe_w5500(source, expected=W5500_VERSION):
    """Read VERSIONR once; returns (ok, reason, version)."""
    read = _read_adapter(source)
    try:
        data = read(BSB_COMMON, REG_VERSIONR, 1)
    except W5500Timeout as exc:
        return False, 'spi timeout: %s' % exc, None
    except W5500Error as exc:
        return False, 'spi error: %s' % exc, None
    if len(data) != 1:
        return False, 'short VERSIONR read (%d bytes)' % len(data), None
    version = data[0]
    if version in (0x00, 0xFF):
        return False, 'VERSIONR is 0x%02x (absent device)' % version, version
    if version != expected:
        return False, 'VERSIONR 0x%02x != expected 0x%02x' % (version, expected), version
    return True, 'ok', version


def phy_link_up(phycfgr):
    return bool(phycfgr & PHYCFGR_LINK)


def slot6_probe(source, expected=W5500_VERSION):
    """Probe VERSIONR plus PHY link; returns dict with ok/reason/version/link."""
    read = _read_adapter(source)
    ok, reason, version = probe_w5500(read, expected)
    info = {'ok': ok, 'reason': reason, 'version': version, 'link_up': False,
            'phycfgr': None}
    if not ok:
        return info
    try:
        phy = read(BSB_COMMON, REG_PHYCFGR, 1)
    except W5500Error as exc:
        info['ok'] = False
        info['reason'] = 'PHYCFGR read failed: %s' % exc
        return info
    if len(phy) != 1:
        info['ok'] = False
        info['reason'] = 'PHYCFGR read returned %d bytes' % len(phy)
        return info
    info['phycfgr'] = phy[0]
    info['link_up'] = phy_link_up(phy[0])
    if not info['link_up']:
        info['ok'] = False
        info['reason'] = 'PHY link down (PHYCFGR 0x%02x)' % phy[0]
    return info


def _mac_bytes(mac):
    if isinstance(mac, (bool, int)):
        raise W5500Error(W5500_ERR_ARG, 'MAC must be 6 bytes')
    if isinstance(mac, str):
        parts = mac.replace('-', ':').split(':')
        if len(parts) != 6 or any(len(p) != 2 for p in parts):
            raise W5500Error(W5500_ERR_ARG, 'MAC must be six hex octets')
        if any(c not in '0123456789abcdefABCDEF' for p in parts for c in p):
            raise W5500Error(W5500_ERR_ARG, 'MAC has non-hex octet')
        mac = bytes(int(p, 16) for p in parts)
    try:
        mac = bytes(mac)
    except (TypeError, ValueError) as exc:
        raise W5500Error(W5500_ERR_ARG, 'MAC must be 6 bytes') from exc
    if len(mac) != 6:
        raise W5500Error(W5500_ERR_ARG, 'MAC must be 6 bytes')
    if mac == b'\x00' * 6 or mac == b'\xff' * 6 or (mac[0] & 1):
        raise W5500Error(W5500_ERR_ARG, 'MAC must be a unicast non-zero address')
    return mac


def _ipv4_bytes(value, what):
    if isinstance(value, (bool, int)):
        raise W5500Error(W5500_ERR_ARG, '%s must be 4 bytes' % what)
    if isinstance(value, str):
        try:
            return ipaddress.IPv4Address(value).packed
        except ipaddress.AddressValueError as exc:
            raise W5500Error(W5500_ERR_ARG, 'invalid %s address: %s' % (what, value)) from exc
    try:
        raw = bytes(value)
    except (TypeError, ValueError) as exc:
        raise W5500Error(W5500_ERR_ARG, '%s must be 4 bytes' % what) from exc
    if len(raw) != 4:
        raise W5500Error(W5500_ERR_ARG, '%s must be 4 bytes' % what)
    return raw


def slot6_configure(device, mac, ip, subnet, gateway, link_up=True):
    """Configure Slot-6 W5500 MAC/network + MACRAW socket 0; returns readback."""
    if not isinstance(device, W5500Device):
        raise W5500Error(W5500_ERR_ARG, 'slot6_configure needs a W5500Device')
    mac = _mac_bytes(mac)
    ip = _ipv4_bytes(ip, 'IP')
    subnet = _ipv4_bytes(subnet, 'subnet')
    gateway = _ipv4_bytes(gateway, 'gateway')
    device.link_up = bool(link_up)
    device.common[REG_PHYCFGR] = (PHYCFGR_LINK_UP if device.link_up
                                   else PHYCFGR_LINK_DOWN)
    device.write(BSB_COMMON, REG_SHAR, mac)
    device.write(BSB_COMMON, REG_GAR, gateway)
    device.write(BSB_COMMON, REG_SUBR, subnet)
    device.write(BSB_COMMON, REG_SIPR, ip)
    if not device.slot6_configure_macraw(0, 16, 16):
        raise W5500Error(W5500_ERR_SPI, 'MACRAW socket did not enter $42')
    return slot6_read_config(device)


def slot6_read_config(device):
    if not isinstance(device, W5500Device):
        raise W5500Error(W5500_ERR_ARG, 'slot6_read_config needs a W5500Device')
    return {
        'mac': device.read(BSB_COMMON, REG_SHAR, 6).hex(':'),
        'gateway': '.'.join(str(b) for b in device.read(BSB_COMMON, REG_GAR, 4)),
        'subnet': '.'.join(str(b) for b in device.read(BSB_COMMON, REG_SUBR, 4)),
        'ip': '.'.join(str(b) for b in device.read(BSB_COMMON, REG_SIPR, 4)),
        'socket_mode': device.read8(bsb_socket_reg(0), SR_MR),
        'socket_status': device.read8(bsb_socket_reg(0), SR_SR),
        'rx_kb': device.read8(bsb_socket_reg(0), SR_RXBUF_SIZE),
        'tx_kb': device.read8(bsb_socket_reg(0), SR_TXBUF_SIZE),
        'phycfgr': device.read8(BSB_COMMON, REG_PHYCFGR),
        'link_up': phy_link_up(device.read8(BSB_COMMON, REG_PHYCFGR)),
    }


def slot6_config_matches(device, mac, ip, subnet, gateway):
    try:
        want = {
            'mac': _mac_bytes(mac).hex(':'),
            'ip': '.'.join(str(b) for b in _ipv4_bytes(ip, 'IP')),
            'subnet': '.'.join(str(b) for b in _ipv4_bytes(subnet, 'subnet')),
            'gateway': '.'.join(str(b) for b in _ipv4_bytes(gateway, 'gateway')),
        }
        got = slot6_read_config(device)
    except W5500Error:
        return False
    return (got['mac'] == want['mac'] and got['ip'] == want['ip'] and
            got['subnet'] == want['subnet'] and got['gateway'] == want['gateway'] and
            got['socket_mode'] == MR_MACRAW and got['socket_status'] == SR_MACRAW and
            got['rx_kb'] == 16 and got['tx_kb'] == 16)


def slot6_recover_if_reset(device, mac, ip, subnet, gateway):
    """Recover SHAR/buffer-split/MACRAW if a rail dip reset the W5500."""
    if not isinstance(device, W5500Device):
        raise W5500Error(W5500_ERR_ARG, 'slot6_recover_if_reset needs a W5500Device')
    if slot6_config_matches(device, mac, ip, subnet, gateway):
        return False
    slot6_configure(device, mac, ip, subnet, gateway, link_up=device.link_up)
    if not slot6_config_matches(device, mac, ip, subnet, gateway):
        raise W5500Error(W5500_ERR_SPI, 'Slot-6 W5500 recovery failed')
    return True


def wait_socket_status(device, sock, wanted_status, max_ticks=8):
    """Poll Sn_SR; returns (ok, status, irq).  Ticks the model each poll."""
    _check_socket(sock)
    for _ in range(max(1, max_ticks)):
        status = device.socket_status(sock)
        irq = device.socket_irq(sock)
        if status == wanted_status:
            return True, status, irq
        if irq & IR_TIMEOUT:
            return False, status, irq
        device.tick()
    return False, device.socket_status(sock), device.socket_irq(sock)
