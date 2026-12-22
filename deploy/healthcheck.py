"""Check the selected protocol using a read-only heartbeat."""
import argparse
import socket
import ssl
import struct
import sys


def blob(value):
    return struct.pack('!I', len(value)) + value


def exact(connection, size):
    data = bytearray()
    while len(data) < size:
        part = connection.recv(size - len(data))
        if not part:
            raise ValueError('Incomplete health response')
        data.extend(part)
    return bytes(data)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', type=int, default=7777)
    parser.add_argument('--host', default='127.0.0.1')
    parser.add_argument('--tls-name', help='require verified TLS 1.3 and ALPN lbs/7 for this identity')
    parser.add_argument('--ca', help='explicit CA file for a private test endpoint')
    args = parser.parse_args()
    if args.tls_name == '' or (args.ca and not args.tls_name):
        parser.error('a nonempty --tls-name is required for TLS')
    try:
        magic = b'LBS\7' if args.tls_name else b'LBS\6'
        request = (magic + struct.pack('!IIB', 1, 0, 7) + blob(b'')
                   + struct.pack('!QQ', 0, 0) + blob(b''))
        with socket.create_connection((args.host, args.port), timeout=2) as connection:
            if args.tls_name:
                ctx = ssl.create_default_context(cafile=args.ca)
                ctx.minimum_version = ssl.TLSVersion.TLSv1_3
                ctx.set_alpn_protocols(['lbs/7'])
                connection = ctx.wrap_socket(connection, server_hostname=args.tls_name)
            with connection:
                if args.tls_name and connection.selected_alpn_protocol() != 'lbs/7':
                    raise ValueError('Server did not negotiate lbs/7')
                connection.sendall(blob(request))
                length, = struct.unpack('!I', exact(connection, 4))
                if length != 25 or exact(connection, length) != struct.pack('!IIBQQ', 1, 0, 0, 0, 0):
                    raise ValueError('Unexpected health response')
    except (OSError, ValueError, AttributeError) as error:
        print(f'Littlebear health check failed: {error}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
