// One verified TLS session per private Littlebear stream. No upstream pooling.
'use strict';
const fs = require('node:fs');
const net = require('node:net');
const tls = require('node:tls');

function options(cert, key) {
  return {
    cert: fs.readFileSync(cert), key: fs.readFileSync(key),
    minVersion: 'TLSv1.3', maxVersion: 'TLSv1.3',
    ALPNProtocols: ['lbs/7'], handshakeTimeout: 10000
  };
}

function connect(client, openBackend) {
  if (client.alpnProtocol !== 'lbs/7' || client.getProtocol() !== 'TLSv1.3') {
    client.destroy();
    return;
  }
  let backend;
  function close() {
    client.destroy();
    if (backend) backend.destroy();
  }
  client.on('error', close).once('close', close);
  client.setTimeout(60000, close);
  try {
    const binding = client.exportKeyingMaterial(32, 'EXPORTER-Channel-Binding', Buffer.alloc(0));
    backend = openBackend();
    backend.on('error', close).once('close', close);
    const prefix = Buffer.alloc(36);
    prefix.writeUInt32BE(binding.length);
    binding.copy(prefix, 4);
    backend.write(prefix);
    client.pipe(backend);
    backend.pipe(client);
  } catch {
    close();
  }
}

module.exports = { options, connect };
if (require.main === module) {
  const [cert, key, socket, host, port] = process.argv.slice(2);
  if (!socket?.startsWith('/') || !net.isIP(host) || !/^[0-9]+$/.test(port) || +port > 65535)
    throw new Error('Usage: node tls.cjs CERT KEY ABSOLUTE_SOCKET BIND_IP PORT');
  const server = tls.createServer(options(cert, key), client => {
    client.setNoDelay(true);
    connect(client, () => net.createConnection(socket));
  });
  server.maxConnections = 1024;
  server.listen(+port, host, () => console.log('Littlebear lbs/7 listening', server.address().port));
}
