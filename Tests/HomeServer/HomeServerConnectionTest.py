"""Real loopback UDP and failure-path checks for the standalone operator tool."""
import importlib.util
from pathlib import Path
import socket
import struct
import tempfile
import threading
import unittest

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location('homeConnection', ROOT / 'Tools/Diagnostics/HomeServerConnection.py')
TOOL = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(TOOL)

# このツールが扱う旧形式を固定し、現行クライアント設定の移行で試験条件を変えない。
LEGACY_SETTINGS = b'''HKCLIENT_SETTINGS 1
select_profile 1
profile 1
server_address "localhost"
server_port 54000
end_profile
profile 2
server_ipv4_address "192.168.0.2"
server_port 54000
end_profile
profile 3
server_ipv6_address "2606:4700::1001"
server_port 54000
end_profile
profile 4
server_ipv4_address "1.1.1.1"
server_port 54000
end_profile
'''


class ConnectionTests(unittest.TestCase):
    def testPreserveOtherProfilesAndBackup(self):
        original = LEGACY_SETTINGS
        for newline in ('\n', '\r\n'):
            for isBom in (False, True):
                with self.subTest(newline=newline, bom=isBom), tempfile.TemporaryDirectory() as folder:
                    source = original.decode('utf-8-sig').replace('\r\n', '\n').replace('\n', newline)
                    if isBom:
                        bom_prefix = b'\xef\xbb\xbf'
                    else:
                        bom_prefix = b''
                    data = bom_prefix + source.encode()
                    path = Path(folder) / 'client.hksettings'
                    path.write_bytes(data)
                    result = TOOL.Configure(path, 3, '2606:4700::1111', 54001)
                    self.assertEqual(Path(result['backup']).read_bytes(), data)
                    updated = path.read_bytes()
                    self.assertEqual(updated.startswith(b'\xef\xbb\xbf'), isBom)
                    text = updated.decode('utf-8-sig')
                    self.assertIn('select_profile 3' + newline, text)
                    self.assertIn('server_ipv6_address "2606:4700::1111"' + newline, text)
                    self.assertEqual(text.split('profile 2' + newline)[1].split('end_profile')[0], source.split('profile 2' + newline)[1].split('end_profile')[0])
                    self.assertNotIn('\r\r', text)
                    if newline == '\r\n':
                        self.assertNotIn('\n', text.replace('\r\n', ''))
                    self.assertEqual(TOOL.Configure(path, 3, '2606:4700::1111', 54001)['status'], 'unchanged')

    def testRejectInvalidAddressWithoutChangingFile(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'client.hksettings'
            original = LEGACY_SETTINGS
            path.write_bytes(original)
            for profile, host in ((3, 'fe80::1'), (4, '192.168.0.2'), (3, '127.0.0.1'), (3, '::'), (3, 'bad"\nprofile 1')):
                with self.subTest(host=host), self.assertRaises(ValueError):
                    TOOL.Configure(path, profile, host, 54000)
                self.assertEqual(path.read_bytes(), original)
            self.assertEqual(len(list(Path(folder).iterdir())), 1)

    def testRejectAmbiguousProfiles(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'client.hksettings'
            for extra in ('select_profile 1\n', 'profile 3\nend_profile\n', 'profile 2\n'):
                data = LEGACY_SETTINGS + extra.encode()
                path.write_bytes(data)
                with self.assertRaises(ValueError):
                    TOOL.Configure(path, 3, '2606:4700::1111', 54000)
                self.assertEqual(path.read_bytes(), data)

    def testReliableBundleValidation(self):
        valid = TOOL.Packet(30, struct.pack('!BHBH', 1, 1, 32, 1) + b'x')
        self.assertEqual(TOOL.Decode(valid, 0), ([(32, b'x')], 1))
        self.assertEqual(TOOL.Decode(valid, 1), ([], 1))
        for data in (b'', b'\x01', valid + b'x', TOOL.Packet(30, b'\x01'), TOOL.Packet(30, valid[5:] + b'x')):
            with self.subTest(data=data), self.assertRaises(ValueError):
                TOOL.Decode(data, 0)

    def RunPeer(self, _family, _isValidPong):
        errors = []
        completed = threading.Event()
        with socket.socket(_family, socket.SOCK_DGRAM) as peer:
            if _family == socket.AF_INET6:
                host = '::1'
            else:
                host = '127.0.0.1'
            try:
                peer.bind((host, 0))
            except OSError as error:
                if _family == socket.AF_INET6:
                    self.skipTest(str(error))
                raise
            peer.settimeout(2)
            endpoint = peer.getsockname()

            def Serve():
                try:
                    while not completed.is_set():
                        data, client = peer.recvfrom(65535)
                        kind, size, _ = TOOL.HEADER.unpack_from(data)
                        self.assertEqual(size, len(data) - 5)
                        if kind == 1:
                            self.assertEqual(struct.unpack_from('!H', data, 5)[0], TOOL.PROTOCOL_VERSION)
                            peer.sendto(b'bad', client)
                            # Real wire shape, including name and map fingerprint.
                            payload = struct.pack('!IIB', 2, 100, 7) + b'HKProbe' + struct.pack('!Q', 12345)
                            peer.sendto(TOOL.Packet(2, payload), client)
                        elif kind == 20:
                            stamp, _ = struct.unpack_from('!II', data, 5)
                            if not _isValidPong:
                                stamp ^= 0xffffffff
                            peer.sendto(TOOL.Packet(21, struct.pack('!II', stamp, 101)), client)
                        elif kind == 30:
                            messages, _ = TOOL.Decode(data, 0)
                            self.assertEqual(messages, [(31, b'\x01')])
                            break
                except BaseException as error:
                    errors.append(error)

            thread = threading.Thread(target=Serve)
            thread.start()
            try:
                result = TOOL.ProbeEndpoint(_family, endpoint, 0.7)
            finally:
                completed.set()
                thread.join(3)
            self.assertFalse(thread.is_alive())
            if errors:
                raise errors[0]
            return result

    def testIpv4HandshakeAndPong(self):
        result = self.RunPeer(socket.AF_INET, True)
        self.assertEqual(result['status'], 'udp_ok')
        self.assertGreaterEqual(result['ignored_packets'], 1)

    def testIpv6HandshakeAndPong(self):
        self.assertEqual(self.RunPeer(socket.AF_INET6, True)['status'], 'udp_ok')

    def testUncorrelatedPongCannotPass(self):
        result = self.RunPeer(socket.AF_INET, False)
        self.assertEqual((result['status'], result['stage']), ('timeout', 'pong'))

    def testSilentUdpPortDoesNotPass(self):
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as silentPeer:
            silentPeer.bind(('127.0.0.1', 0))
            result = TOOL.ProbeEndpoint(socket.AF_INET, silentPeer.getsockname(), 0.1)
        self.assertEqual((result['status'], result['stage']), ('timeout', 'handshake'))


if __name__ == '__main__':
    unittest.main()
