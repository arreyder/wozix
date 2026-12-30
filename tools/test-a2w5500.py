#!/usr/bin/env python3
"""HOST unit tests for tools/a2w5500.py (A2-2250).

Pure deterministic W5500 SPI register/socket framing and Slot-6 MACRAW
config/probe model: no hardware, no sockets, no MAME, no Docker.
"""
import ast
import os
import sys
import unittest


def read_text(path):
    with open(path, encoding='utf-8') as f:
        return f.read()

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import a2w5500 as w5  # noqa: E402

TOOL = os.path.join(ROOT, 'tools', 'a2w5500.py')
MAC = '02:a2:00:00:00:30'
IP = '192.0.2.197'
SUBNET = '255.255.255.0'
GATEWAY = '192.0.2.1'


class FrameTests(unittest.TestCase):
    def test_header_and_frame_match_firmware_shape(self):
        # VERSIONR read: BSB 0, RWB 0, addr 0x0039.
        self.assertEqual(w5.spi_header(w5.BSB_COMMON, False, 0x0039),
                         b'\x00\x00\x39')
        self.assertEqual(w5.spi_frame(w5.BSB_COMMON, False, 0x0039, b'\x00'),
                         b'\x00\x00\x39\x00')
        # Socket 0 MR write: BSB 1, RWB 1 -> (1<<3)|4 = 0x0c.
        self.assertEqual(w5.spi_frame(w5.bsb_socket_reg(0), True, w5.SR_MR,
                                      b'\x04'),
                         b'\x0c\x00\x00\x04')
        # Socket 3 SR read: BSB 13 -> 13<<3 = 0x68.
        self.assertEqual(w5.spi_header(w5.bsb_socket_reg(3), False, w5.SR_SR),
                         b'\x68\x00\x03')
        for n in range(8):
            self.assertEqual(w5.bsb_socket_reg(n), 4 * n + 1)
            self.assertEqual(w5.bsb_socket_tx(n), 4 * n + 2)
            self.assertEqual(w5.bsb_socket_rx(n), 4 * n + 3)
        self.assertEqual(len(w5.spi_frame(w5.BSB_COMMON, True, 0xFFFF,
                                          b'x' * w5.MAX_SPI_DATA)),
                         3 + w5.MAX_SPI_DATA)

    def test_parse_roundtrip_and_rejects_malformed_frames(self):
        raw = w5.spi_frame(w5.bsb_socket_reg(2), True, 0x0024, b'\x12\x34')
        f = w5.parse_spi_frame(raw)
        self.assertEqual((f.bsb, f.write, f.addr, f.data),
                         (w5.bsb_socket_reg(2), True, 0x0024, b'\x12\x34'))
        for bad in (b'', b'\x00', b'\x00\x00', b'\x00\x00\x39',
                    b'\x01\x00\x00\x00', b'\x02\x00\x00\x00',
                    b'\x03\x00\x00\x00', b'\x20\x00\x00\x00',
                    b'\x03\x00\x00\x00' + b'x' * w5.MAX_SPI_DATA + b'x'):
            with self.assertRaises(w5.W5500FrameError, msg=bad[:8]):
                w5.parse_spi_frame(bad)
        with self.assertRaises(w5.W5500FrameError):
            w5.spi_header(4, False, 0)                 # reserved BSB
        with self.assertRaises(w5.W5500FrameError):
            w5.spi_header(32, False, 0)
        with self.assertRaises(w5.W5500FrameError):
            w5.spi_header(0, False, 0x10000)
        with self.assertRaises(w5.W5500FrameError):
            w5.spi_header(True, False, 0)
        with self.assertRaises(w5.W5500FrameError):
            w5.spi_header('x', False, 0)
        with self.assertRaises(w5.W5500FrameError):
            w5.spi_frame(0, False, 0, b'')
        with self.assertRaises(w5.W5500FrameError):
            w5.spi_frame(0, False, 0, b'x' * (w5.MAX_SPI_DATA + 1))
        with self.assertRaises(w5.W5500FrameError):
            w5.parse_spi_frame(object())

    def test_raw_transfer_shape_and_spi_timeout(self):
        dev = w5.W5500Device()
        tx = w5.spi_frame(w5.BSB_COMMON, False, w5.REG_VERSIONR, b'\x00')
        self.assertEqual(dev.transfer(tx), b'\xff\xff\xff\x04')
        self.assertEqual(dev.transfers, 1)
        # Write response is idle FF, write itself lands in the register.
        self.assertEqual(
            dev.transfer(w5.spi_frame(w5.BSB_COMMON, True, w5.REG_MR, b'\x55')),
            b'\xff\xff\xff\xff')
        self.assertEqual(dev.read8(w5.BSB_COMMON, w5.REG_MR), 0x55)
        dev.fail_at = 1
        with self.assertRaises(w5.W5500Timeout):
            dev.read8(w5.BSB_COMMON, w5.REG_VERSIONR)
        self.assertEqual(dev.transfers, 4)

    def test_malformed_transfers_and_unsupported_commands(self):
        dev = w5.W5500Device()
        for call in (
                lambda: dev.read(w5.BSB_COMMON, 0x003F, 2),
                lambda: dev.read(w5.bsb_socket_reg(0), 0x002F, 2),
                lambda: dev.read(w5.bsb_socket_tx(0), 0, 2049),
                lambda: dev.read(w5.bsb_socket_rx(0), 0, 2049),
                lambda: dev.write(w5.bsb_socket_rx(0), 0, b'x'),
                lambda: dev.read(w5.BSB_COMMON, 0, 0),
                lambda: dev.read(w5.BSB_COMMON, 0xFFFF, 2),
                lambda: dev.command(0, 0x7E),
                lambda: dev.write8(w5.bsb_socket_reg(0), w5.SR_RXBUF_SIZE, 3),
                lambda: dev.write8(w5.bsb_socket_reg(0), w5.SR_TXBUF_SIZE, 32),
                lambda: dev.command(8, w5.CMD_OPEN),
        ):
            with self.assertRaises(w5.W5500Error):
                call()
        # VERSIONR is read-only silicon identity; RX RSR/FSR stay coherent.
        dev.write8(w5.BSB_COMMON, w5.REG_VERSIONR, 0x99)
        self.assertEqual(dev.read8(w5.BSB_COMMON, w5.REG_VERSIONR), 0x04)
        self.assertEqual(dev.read16(w5.bsb_socket_reg(0), w5.SR_TX_FSR), 2048)


class DeviceAndProbeTests(unittest.TestCase):
    def test_probe_version_absent_wrong_and_timeout(self):
        dev = w5.W5500Device()
        self.assertEqual(w5.probe_w5500(dev), (True, 'ok', 0x04))
        self.assertEqual(w5.slot6_probe(dev)['ok'], True)
        self.assertTrue(w5.slot6_probe(dev)['link_up'])
        for miso in (0x00, 0xFF):
            dev2 = w5.W5500Device(force_miso=miso)
            ok, why, ver = w5.probe_w5500(dev2)
            self.assertFalse(ok)
            self.assertEqual(ver, miso)
            self.assertIn('VERSIONR', why)
        # Wrong version via a read callable.
        ok, why, ver = w5.probe_w5500(lambda bsb, addr, n: b'\x03')
        self.assertFalse(ok)
        self.assertEqual(ver, 3)
        self.assertIn('expected', why)
        # Short read.
        ok, why, _ = w5.probe_w5500(lambda bsb, addr, n: b'')
        self.assertFalse(ok)
        self.assertIn('short', why)
        # SPI timeout fails closed.
        dev3 = w5.W5500Device(fail_at=0)
        ok, why, ver = w5.probe_w5500(dev3)
        self.assertFalse(ok)
        self.assertIsNone(ver)
        self.assertIn('timeout', why)
        # Bad source type.
        with self.assertRaises(w5.W5500Error):
            w5.probe_w5500(object())
        # Link down is reported by Slot-6 probe even with a valid VERSIONR.
        dev4 = w5.W5500Device(link_up=False)
        dev4.common[w5.REG_PHYCFGR] = w5.PHYCFGR_LINK_DOWN
        info = w5.slot6_probe(dev4)
        self.assertFalse(info['ok'])
        self.assertFalse(info['link_up'])
        self.assertIn('link down', info['reason'])

    def test_register_bursts_endianness_and_reg_readonly(self):
        dev = w5.W5500Device()
        dev.write(w5.BSB_COMMON, w5.REG_GAR, b'\x0a\x00\x00\x02')
        self.assertEqual(dev.read(w5.BSB_COMMON, w5.REG_GAR, 4),
                         b'\x0a\x00\x00\x02')
        dev.write16(w5.BSB_COMMON, w5.REG_SIPR, 0x0A2B)
        self.assertEqual(dev.read16(w5.BSB_COMMON, w5.REG_SIPR), 0x0A2B)
        self.assertEqual(dev.read(w5.BSB_COMMON, w5.REG_SIPR, 2),
                         b'\x0a\x2b')
        # Socket blocks are independent.
        dev.write8(w5.bsb_socket_reg(3), w5.SR_PORT, 0x19)
        dev.write8(w5.bsb_socket_reg(4), w5.SR_PORT, 0x68)
        self.assertEqual(dev.read8(w5.bsb_socket_reg(3), w5.SR_PORT), 0x19)
        self.assertEqual(dev.read8(w5.bsb_socket_reg(4), w5.SR_PORT), 0x68)
        with self.assertRaises(w5.W5500FrameError):
            dev.write16(w5.BSB_COMMON, w5.REG_SIPR, 0x10000)


class Slot6ConfigTests(unittest.TestCase):
    def test_configure_probe_and_readback(self):
        dev = w5.W5500Device()
        cfg = w5.slot6_configure(dev, MAC, IP, SUBNET, GATEWAY)
        self.assertEqual(cfg['mac'], MAC)
        self.assertEqual(cfg['ip'], IP)
        self.assertEqual(cfg['subnet'], SUBNET)
        self.assertEqual(cfg['gateway'], GATEWAY)
        self.assertEqual(cfg['socket_mode'], w5.MR_MACRAW)
        self.assertEqual(cfg['socket_status'], w5.SR_MACRAW)
        self.assertEqual((cfg['rx_kb'], cfg['tx_kb']), (16, 16))
        self.assertTrue(cfg['link_up'])
        self.assertTrue(w5.slot6_config_matches(dev, MAC, IP, SUBNET, GATEWAY))
        self.assertEqual(w5.slot6_probe(dev)['ok'], True)
        # Byte inputs are accepted and normalized identically.
        dev2 = w5.W5500Device()
        cfg2 = w5.slot6_configure(
            dev2, bytes.fromhex(MAC.replace(':', '')),
            bytes((192, 0, 2, 197)), bytes((255, 255, 255, 0)),
            bytes((192, 0, 2, 1)))
        self.assertEqual(cfg2, cfg)

    def test_config_rejects_bad_mac_ip_and_buffers(self):
        dev = w5.W5500Device()
        for bad_mac in ('00:00:00' ':00:00:00', 'ff:ff:ff' ':ff:ff:ff',
                        '01:00:5e' ':00:00:01', '02:00:5e:10:20',
                        'zz:00:5e:10:20:30', b'\x02\x00\x5e'):
            with self.assertRaises(w5.W5500Error, msg=str(bad_mac)):
                w5._mac_bytes(bad_mac)
        for bad_ip in ('192.0.2', 'not-an-ip', '256.1.1.1', b'\x01\x02\x03',
                       '192.0.2.197/24'):
            with self.assertRaises(w5.W5500Error, msg=str(bad_ip)):
                w5.slot6_configure(dev, MAC, bad_ip, SUBNET, GATEWAY)
        with self.assertRaises(w5.W5500Error):
            w5.slot6_configure(dev, MAC, IP, 'bad', GATEWAY)
        with self.assertRaises(w5.W5500Error):
            w5.slot6_configure(dev, MAC, IP, SUBNET, 'bad')
        # Buffer split must sum to <= 16 KB per direction.
        with self.assertRaises(w5.W5500FrameError):
            dev.write8(w5.bsb_socket_reg(0), w5.SR_RXBUF_SIZE, 16)
        cfg = w5.slot6_configure(dev, MAC, IP, SUBNET, GATEWAY, link_up=False)
        self.assertFalse(cfg['link_up'])
        self.assertEqual(cfg['socket_status'], w5.SR_MACRAW)
        self.assertFalse(w5.slot6_probe(dev)['ok'])
        self.assertTrue(w5.slot6_config_matches(dev, MAC, IP, SUBNET, GATEWAY))
        # MACRAW only on socket 0.
        dev2 = w5.W5500Device()
        dev2.write8(w5.bsb_socket_reg(1), w5.SR_MR, w5.MR_MACRAW)
        with self.assertRaises(w5.W5500FrameError):
            dev2.command(1, w5.CMD_OPEN)

    def test_reset_behind_us_reprograms_shar_split_and_macraw(self):
        dev = w5.W5500Device()
        w5.slot6_configure(dev, MAC, IP, SUBNET, GATEWAY)
        self.assertFalse(w5.slot6_recover_if_reset(dev, MAC, IP, SUBNET, GATEWAY))
        dev.chip_reset()                           # rail dip clears SHAR/split
        self.assertFalse(w5.slot6_config_matches(dev, MAC, IP, SUBNET, GATEWAY))
        self.assertTrue(w5.slot6_recover_if_reset(dev, MAC, IP, SUBNET, GATEWAY))
        self.assertTrue(w5.slot6_config_matches(dev, MAC, IP, SUBNET, GATEWAY))
        self.assertEqual(w5.slot6_read_config(dev)['socket_status'],
                         w5.SR_MACRAW)


class SocketTests(unittest.TestCase):
    def test_tcp_open_listen_connect_send_recv_close(self):
        dev = w5.W5500Device()
        n = 1
        reg = w5.bsb_socket_reg(n)
        dev.write8(reg, w5.SR_MR, w5.MR_TCP)
        dev.write16(reg, w5.SR_PORT, 6504)
        self.assertEqual(dev.socket_status(n), w5.SR_CLOSED)
        dev.command(n, w5.CMD_OPEN)
        self.assertEqual(dev.socket_status(n), w5.SR_INIT)
        dev.command(n, w5.CMD_LISTEN)
        self.assertEqual(dev.socket_status(n), w5.SR_LISTEN)
        dev.command(n, w5.CMD_CONNECT)
        self.assertEqual(dev.socket_status(n), w5.SR_ESTABLISHED)
        self.assertTrue(dev.socket_irq(n) & w5.IR_CON)
        self.assertTrue(w5.wait_socket_status(dev, n, w5.SR_ESTABLISHED)[0])
        self.assertTrue(dev.send_socket(n, b'hello'))
        self.assertEqual(dev.tx_frames[n], [b'hello'])
        self.assertTrue(dev.socket_irq(n) & w5.IR_SEND_OK)
        self.assertEqual(dev.read16(reg, w5.SR_TX_FSR), 2048)
        self.assertTrue(dev.send_socket(n, b'again'))
        self.assertEqual(dev.tx_frames[n], [b'hello', b'again'])
        self.assertEqual(dev.peer_send(n, b'world'), 5)
        self.assertEqual(dev.read16(reg, w5.SR_RX_RSR), 5)
        self.assertEqual(dev.receive_socket(n), b'world')
        self.assertEqual(dev.read16(reg, w5.SR_RX_RSR), 0)
        dev.command(n, w5.CMD_CLOSE)
        self.assertEqual(dev.socket_status(n), w5.SR_CLOSED)
        # SEND on a closed socket fails closed with TIMEOUT and no capture.
        dev.write8(reg, w5.SR_MR, w5.MR_TCP)
        dev.queue_tx(n, b'bad')
        dev.command(n, w5.CMD_SEND)
        self.assertTrue(dev.socket_irq(n) & w5.IR_TIMEOUT)
        self.assertNotIn(b'bad', dev.tx_frames[n])

    def test_connect_timeout_link_down_and_send_timeout(self):
        dev = w5.W5500Device(connect_mode='timeout', connect_ttl=2)
        n = 2
        reg = w5.bsb_socket_reg(n)
        dev.write8(reg, w5.SR_MR, w5.MR_TCP)
        dev.command(n, w5.CMD_OPEN)
        dev.command(n, w5.CMD_CONNECT)
        self.assertEqual(dev.socket_status(n), w5.SR_SYNSENT)
        self.assertFalse(dev.socket_irq(n) & w5.IR_TIMEOUT)
        ok, status, irq = w5.wait_socket_status(dev, n, w5.SR_ESTABLISHED,
                                                max_ticks=10)
        self.assertFalse(ok)
        self.assertEqual(status, w5.SR_CLOSED)
        self.assertTrue(irq & w5.IR_TIMEOUT)
        # Link down: CONNECT fails immediately and send times out.
        dev2 = w5.W5500Device()
        dev2.link_up = False
        dev2.common[w5.REG_PHYCFGR] = w5.PHYCFGR_LINK_DOWN
        dev2.write8(w5.bsb_socket_reg(0), w5.SR_MR, w5.MR_TCP)
        dev2.command(0, w5.CMD_OPEN)
        dev2.command(0, w5.CMD_CONNECT)
        self.assertEqual(dev2.socket_status(0), w5.SR_CLOSED)
        self.assertTrue(dev2.socket_irq(0) & w5.IR_TIMEOUT)
        self.assertFalse(dev2.send_socket(0, b'x'))
        self.assertEqual(dev2.tx_frames[0], [])
        # wait_socket_status also succeeds immediately for an established socket.
        dev3 = w5.W5500Device()
        dev3.write8(w5.bsb_socket_reg(0), w5.SR_MR, w5.MR_TCP)
        dev3.command(0, w5.CMD_OPEN)
        dev3.command(0, w5.CMD_CONNECT)
        self.assertEqual(w5.wait_socket_status(dev3, 0, w5.SR_ESTABLISHED),
                         (True, w5.SR_ESTABLISHED, w5.IR_CON))

    def test_macraw_socket_framing_rx_tx_and_register_path(self):
        dev = w5.W5500Device()
        w5.slot6_configure(dev, MAC, IP, SUBNET, GATEWAY)
        reg = w5.bsb_socket_reg(0)
        self.assertEqual(dev.read8(reg, w5.SR_MR), w5.MR_MACRAW)
        self.assertEqual(dev.socket_status(0), w5.SR_MACRAW)
        self.assertEqual(dev.read16(reg, w5.SR_TX_FSR), 16384)
        self.assertEqual(dev.read16(reg, w5.SR_RX_RSR), 0)
        # RX: peer injects a MACRAW frame with its 2-byte length prefix,
        # host reads it at offset 0, advances RX_RD, and issues RECV.
        frame = bytes(range(64))
        dev.peer_send(0, frame, macraw_prefix=True)
        want = len(frame).to_bytes(2, 'big') + frame
        self.assertEqual(dev.read16(reg, w5.SR_RX_RSR), len(want))
        raw = dev.read(w5.bsb_socket_rx(0), 0, len(want))
        self.assertEqual(raw, want)
        dev.write16(reg, w5.SR_RX_RD, len(want))
        dev.command(0, w5.CMD_RECV)
        self.assertEqual(dev.read16(reg, w5.SR_RX_RSR), 0)
        self.assertEqual(dev.receive_socket(0), b'')
        # Partial receive advances only the requested bytes.
        dev.peer_send(0, b'abcdef')
        self.assertEqual(dev.receive_socket(0, 3), b'abc')
        self.assertEqual(dev.read16(reg, w5.SR_RX_RSR), 3)
        self.assertEqual(dev.receive_socket(0), b'def')
        # TX through the raw register path, then SEND_MAC captures it.
        tx = b'MACRAW-TX-FRAME'
        dev.write(w5.bsb_socket_tx(0), 0, tx)
        dev.write16(reg, w5.SR_TX_WR, len(tx))
        dev.command(0, w5.CMD_SEND_MAC)
        self.assertEqual(dev.tx_frames[0], [tx])
        self.assertTrue(dev.socket_irq(0) & w5.IR_SEND_OK)
        self.assertEqual(dev.read16(reg, w5.SR_TX_FSR), 16384)
        # Helper path and zero-length/large payload guards.
        self.assertTrue(dev.send_socket(0, b'\x02\x00hi', w5.CMD_SEND_MAC))
        self.assertEqual(dev.tx_frames[0][-1], b'\x02\x00hi')
        with self.assertRaises(w5.W5500FrameError):
            dev.queue_tx(0, b'')
        with self.assertRaises(w5.W5500FrameError):
            dev.peer_send(0, b'x' * 20000)

    def test_ring_buffers_wrap_at_configured_socket_size(self):
        dev = w5.W5500Device()
        reg = w5.bsb_socket_reg(1)
        dev.write8(reg, w5.SR_MR, w5.MR_TCP)
        dev.command(1, w5.CMD_OPEN)
        dev.command(1, w5.CMD_CONNECT)
        first = bytes((i & 0xFF for i in range(2048)))
        self.assertTrue(dev.send_socket(1, first))
        self.assertEqual(dev.tx_frames[1], [first])
        # TX_WR has wrapped to 2048; the next 100 bytes live at ring offset 0.
        dev.write16(reg, w5.SR_TX_WR, 2048)
        self.assertTrue(dev.send_socket(1, b'Z' * 100))
        self.assertEqual(dev.tx_frames[1][-1], b'Z' * 100)
        # RX ring wraps too: fill 2048, drain 300, inject 200, read all.
        filled = bytes(range(256)) * 8
        self.assertEqual(dev.peer_send(1, filled), 2048)
        self.assertEqual(dev.receive_socket(1, 300), filled[:300])
        self.assertEqual(dev.peer_send(1, b'Q' * 200), 200)
        rest = dev.receive_socket(1)
        self.assertEqual(len(rest), 1748 + 200)
        self.assertEqual(rest, filled[300:] + b'Q' * 200)
        self.assertEqual(dev.read16(reg, w5.SR_RX_RSR), 0)
        self.assertFalse(w5.slot6_config_matches(dev, 'bad', IP, SUBNET, GATEWAY))

    def test_socket_command_and_buffer_negative_cases(self):
        dev = w5.W5500Device()
        reg = w5.bsb_socket_reg(0)
        dev.write8(reg, w5.SR_MR, w5.MR_TCP)
        dev.command(0, w5.CMD_OPEN)
        with self.assertRaises(w5.W5500FrameError):
            dev.command(0, 0x7F)
        self.assertEqual(dev.socket_status(0), w5.SR_INIT)
        # CLOSE clears state; a second CLOSE is harmless.
        dev.command(0, w5.CMD_CLOSE)
        dev.command(0, w5.CMD_CLOSE)
        self.assertEqual(dev.socket_status(0), w5.SR_CLOSED)
        # TX overflow when writing past the configured buffer.
        with self.assertRaises(w5.W5500FrameError):
            dev.queue_tx(0, b'x' * 2049)
        # A send without data times out and does not capture.
        dev.write8(reg, w5.SR_MR, w5.MR_TCP)
        dev.command(0, w5.CMD_OPEN)
        dev.command(0, w5.CMD_CONNECT)
        dev.command(0, w5.CMD_SEND)
        self.assertFalse(dev.tx_frames[0])
        # RX buffer writes are rejected; oversize/out-of-range spans rejected.
        with self.assertRaises(w5.W5500FrameError):
            dev.write(w5.bsb_socket_rx(0), 0, b'x')
        with self.assertRaises(w5.W5500FrameError):
            dev.write(w5.bsb_socket_tx(0), 2048, b'x')
        with self.assertRaises(w5.W5500FrameError):
            dev.write8(w5.bsb_socket_reg(0), w5.SR_RXBUF_SIZE, 32)


class HygieneTests(unittest.TestCase):
    def test_tool_is_pure_stdlib_and_has_no_hardware_access(self):
        src = read_text(TOOL)
        tree = ast.parse(src)
        imports = set()
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                imports.update(alias.name.split('.')[0] for alias in node.names)
            elif isinstance(node, ast.ImportFrom):
                imports.add((node.module or '').split('.')[0])
        self.assertEqual(imports, {'collections', 'ipaddress'})
        for forbidden in ('subprocess', 'serial', 'eval(', 'exec('):
            self.assertNotIn(forbidden, src)

    def test_module_constants_match_firmware_header(self):
        header = read_text(os.path.join(
            ROOT, 'firmware', 'wpu-rp2350', 'include', 'w5500_spi_iface.h'))
        for token in ('W5500_BSB_COMMON        0x00u',
                      'W5500_BSB_SOCKET_REG(n) ((uint8_t)(4u * (n) + 1u))',
                      'W5500_BSB_SOCKET_TX(n)  ((uint8_t)(4u * (n) + 2u))',
                      'W5500_BSB_SOCKET_RX(n)  ((uint8_t)(4u * (n) + 3u))',
                      'W5500_REG_VERSIONR  0x0039u',
                      'W5500_VERSION       0x04u',
                      'W5500_SR_OPENED     0x13u',
                      'W5500_CMD_OPEN      0x01u',
                      'W5500_CMD_CLOSE     0x10u'):
            self.assertIn(token, header)
        self.assertEqual(w5.W5500_VERSION, 0x04)
        self.assertEqual(w5.REG_VERSIONR, 0x0039)
        self.assertEqual(w5.SR_INIT, 0x13)
        self.assertEqual((w5.CMD_OPEN, w5.CMD_CLOSE), (0x01, 0x10))


if __name__ == '__main__':
    unittest.main(verbosity=2)
