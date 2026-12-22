"""Exercise TCP and TLS on the same Linux Littlebear cache, using disposable identities."""
from pathlib import Path
import select
import socket
import ssl
import struct
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from test_littlebear_tcp import Signer, blob, body, connect, exchange, mutation, start, stop

DEPLOY = Path(__file__).resolve().parents[1] / 'deploy'
V7 = b'LBS\7'


def check(cache, port, tls_port, cert):
    for args in (['--port', str(port)], ['--port', str(tls_port), '--ca', cert, '--tls-name', 'littlebear.test']):
        subprocess.run([sys.executable, DEPLOY / 'healthcheck.py', *args], timeout=8, check=True)

    ctx = ssl.create_default_context(cafile=cert)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_3
    ctx.set_alpn_protocols(['lbs/7'])
    alice, bob = Signer(45), Signer(46)
    with connect(port) as plain, ctx.wrap_socket(connect(tls_port), server_hostname='littlebear.test') as tls:
        assert tls.selected_alpn_protocol() == 'lbs/7'
        for client, wrong in ((plain, V7), (tls, b'LBS\6')):
            assert exchange(client, body(b'', 7, b'', magic=wrong, channel=0))[0] == 2
        status, epoch, rev, _, nonce = exchange(plain, body(alice.public))
        assert status == 3 and len(nonce) == 32
        assert exchange(plain, mutation(alice, nonce, 0, epoch, rev))[:3] == (0, epoch, 1)
        assert exchange(tls, body(alice.public, 8, b'\1', magic=V7))[:3] == (0, epoch, 1)

        # Model a same-uid terminator with known binding to test signed session writes.
        with socket.socket(socket.AF_UNIX) as upstream:
            upstream.settimeout(5)
            upstream.connect(cache)
            binding = bytes(range(32))
            upstream.sendall(blob(binding))
            status, boot, rev, _, nonce = exchange(upstream, body(bob.public, magic=V7))
            assert status == 3 and boot == epoch and len(nonce) == 32
            def write(seq):
                payload = struct.pack('!IQB', 1, 42, 0) if seq else struct.pack('!I', 0)
                data = body(bob.public, 3, payload, boot, rev + seq, magic=V7)
                data += struct.pack('!Q', seq)
                if not seq:
                    data += binding + nonce
                    data += bob.sign(data)
                return exchange(upstream, data)
            assert write(0)[:3] == (0, epoch, 1)
            assert write(1)[:3] == (0, epoch, 2)
            assert exchange(plain, body(bob.public, 8, b'\1', channel=2))[:3] == (0, epoch, 2)


def run(binary):
    with tempfile.TemporaryDirectory() as root:
        cert, key, cache = [str(Path(root) / name) for name in ('cert.pem', 'key.pem', 'lbs7.sock')]
        subprocess.run(['openssl', 'req', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:prime256v1',
                        '-nodes', '-x509', '-days', '1', '-subj', '/CN=littlebear.test',
                        '-addext', 'subjectAltName=DNS:littlebear.test', '-keyout', key, '-out', cert], check=True)
        server, port = start(binary, root, ['--tls-socket', cache])
        try:
            bridge = subprocess.Popen(['node', DEPLOY / 'tls.cjs', cert, key, cache, '127.0.0.1', '0'],
                                      stdout=subprocess.PIPE, text=True)
            try:
                if not select.select([bridge.stdout], [], [], 8)[0]:
                    raise TimeoutError('TLS bridge failed to start')
                tls_port = int(bridge.stdout.readline().split()[-1])
                check(cache, port, tls_port, cert)
            finally:
                bridge.terminate()
                bridge.communicate(timeout=5)
        finally:
            stop(server)
        assert not Path(cache).exists()
        print('TCP and TLS shared one cache with separate authentication and verified heartbeats.')


if __name__ == '__main__':
    run(sys.argv[1])
