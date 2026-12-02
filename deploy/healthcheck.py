"""Check the LBS6 request loop with a read-only connection heartbeat."""
import argparse
import socket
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
    args = parser.parse_args()
    try:
        request = (b'LBS\6' + struct.pack('!IIB', 1, 0, 7) + blob(b'')
                   + struct.pack('!QQ', 0, 0) + blob(b''))
        with socket.create_connection((args.host, args.port), timeout=2) as connection:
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
