# External Littlebear server

[Deploy Littlebear](../.github/workflows/deploy.yml) builds and checks the server
on pushes and pull requests to main. On main it also packages the tested binary.
Use **Actions → Deploy Littlebear → Run workflow** on main for a manual rollout.
Set the repository variable `LITTLEBEAR_AUTO_DEPLOY` to `true` to also deploy
successful pushes to main. The default leaves production unchanged on push.

Before deploying, configure the Turtle Software repository's Actions secrets
`DODO_SSH_PRIVATE_KEY` and `DODO_SSH_KNOWN_HOSTS` for the deployment account and
verified host key. The workflow uses the existing service at **147.182.181.182:7777**.
Use [bootstrap.sh](bootstrap.sh) only for a new host.

The SSH deployment user is `drawdo-deploy`. On the original development machine,
the authorized identity is `~/.ssh/dodo`. Do not copy that private key into source
archives. Use the existing verified SSH host-key record (`StrictHostKeyChecking=yes`).

## Layout

- `/opt/littlebear/incoming/`: uploaded archives and source build directories.
- `/opt/littlebear/releases/RELEASE_ID/`: immutable packaged server releases.
- `/opt/littlebear/current`: symlink to the active release.
- `/var/lib/littlebear/littlebear.values`: the service's values cache.
- `littlebear.service`: runs as the unprivileged `littlebear` user.

The deployment account can restart/stop only this service through its existing
sudo rule. It has no general administrative privileges. Existing clients reconnect
after a service restart and owners restore their namespaces.

## Upload, compile, and test current sources

Package the current working tree's `littlebear/`, `containers/`,
`third_party/xxhash/`, `scripts/`, and `deploy/`. Exclude
build output, Git metadata, credentials, and app data. Keep their relative paths:
Littlebear uses sibling headers. Record SHA-256 hashes of the uploaded sources
when deploying uncommitted working-tree changes; a Git commit alone is insufficient
provenance for such a snapshot.

Upload the archive into a unique incoming path, extract into a new directory,
and build there while the existing service continues running. The current Ubuntu
x86_64 host already has `cc`, `g++`, Make, Python, liburing-dev, and libsodium-dev.
Use `-j 1` to limit build pressure on the small host.

From the uploaded source root on the server:

```sh
make -C littlebear server test -j 1
python3 scripts/test_littlebear_tcp.py littlebear/build/server
python3 scripts/test_littlebear_delivery.py littlebear/build/server
python3 scripts/test_littlebear_websocket.py littlebear/build/server
python3 scripts/test_littlebear_tls.py littlebear/build/server
```

The transport checks start their own temporary test servers and do not use the
production service's values file. Do not run another writable server against
`/var/lib/littlebear/littlebear.values` while the service is running.

## Package and activate

Choose a unique release ID in the form `40_HEX_GIT_HEAD-NUMBER-NUMBER`; for a manual
working-tree build the middle number can be the build timestamp. Keep the source
manifest alongside the source build so the exact bytes remain auditable.

```sh
python3 deploy/package.py littlebear/build/server \
  /opt/littlebear/incoming/RELEASE_ID.tar.gz
bash deploy/deploy.sh RELEASE_ID
```

`deploy.sh` serializes deployment, validates the package's checksums and native ELF
architecture, preserves the prior release, switches `current`, restarts the service,
and checks the actual protocol. It automatically restores the previous symlink if
startup checks fail. The package includes a compatibility launcher for the existing
unit's `/opt/littlebear/current/littlebear/core` path. A fresh installation can use
the `deploy/littlebear.service` unit directly after an administrator provisions the
service account and dependencies with [bootstrap.sh](bootstrap.sh).

Verify from the development machine:

```sh
python3 deploy/healthcheck.py --host 147.182.181.182 --port 7777
./examples/canvas/test --external
```

The health check is a read-only LBS6 heartbeat. The canvas integration test proves
signed writes, subscription imports, native persistence, and reconnect through
the externally reachable endpoint. These checks serve different purposes.

## Deployment on 2026-12-21

Release `606497132a606b2e7457eaf055b025007c2ec787-1797889622-1` runs
on 147.182.181.182. The previous release
`223367511d834fb2f2518ac669fb196d25c03014-1797387437-1` remains available
for rollback to TCP only. The source build lives at
`/opt/littlebear/incoming/source-606497132a606b2e7457eaf055b025007c2ec787-1797889622-1/`.
Its SOURCE_MANIFEST.json covers 70 files including working-tree changes.
The final rollout.tar.gz SHA-256 is
`989b4234ae077fe44c244f2e9809db5d7bbe9b444677b9410a3c586d7b393f28`.
The Linux server SHA-256 is
`aa2beef49585f18f110a143f99ca4a0685372cee66dc09aee218dc377a5b40f7`.

This host uses the **existing core launcher**. With
`/opt/littlebear/tls/tls-name` present and no separate systemd TLS drop-in,
deploy.sh generates a launcher that runs both the server and the Node
bridge as littlebear. The bridge uses /usr/local/bin/node. The launcher
uses a private temporary directory for the Unix socket and exits on either
child's failure so systemd restarts them together. Keep deploying this version
of the launcher or a successor. A deployment from older sources will turn
off 7778. The separate systemd instructions below are for other installations.

The tls-name file contains 147.182.181.182. The deploy account owns the
tls directory and its server.pem and server.key. The service user has
traverse permission on the directory and read access to those two files
via ACLs. Keep the key on the server and outside release archives. The
public leaf certificate is trusted only at this endpoint in Studio.
SHA-256 fingerprint
`8A:EB:A1:02:15:A7:D1:87:7E:8E:48:24:BC:BA:BC:CC:8E:7E:34:D0:11:A0:B3:AA:81:A3:FE:B1:9F:94:8E:B9`.
Before **December 20, 2028**, provision a new IP SAN certificate and
key with the same permissions. Distribute both public certificates
together in Studio's sync/littlebear.pem first. After clients update,
switch the files on the server, restart littlebear.service, check both
ports and remove the old leaf from future builds.

Linux component, TCP, TLS, WebSocket and delivery tests passed. Public
probes passed on both ports. A signed creation on 7777 was visible through
7778. Two Studio test processes used the live TLS service for late join,
live edits, undo and recovery of 120 offline inputs in each direction.
Check again from a Studio checkout using Python with TLS 1.3 support.

```sh
python3 ../turtle_software/deploy/healthcheck.py --host 147.182.181.182 --port 7777
python3 ../turtle_software/deploy/healthcheck.py --host 147.182.181.182 --port 7778 --tls-name 147.182.181.182 --ca studio/sync/littlebear.pem
```

## Serving Studio on 7778 alongside TCP on 7777

Run one cache. [tls.conf](tls.conf) keeps the public signed TCP listener
on 7777 and adds a private Unix listener for [the bridge](tls.cjs). The
bridge accepts TLS 1.3 with ALPN `lbs/7` on 7778. Both services run as
`littlebear`. Keep the socket under the service's mode 0700 runtime directory.
The bridge opens a separate upstream per client and supplies its TLS channel
binding. Do not point a generic TCP proxy at the private socket. The cache
still provides public reads on both ports.

Before enabling TLS, run the TCP, TLS and WebSocket tests with a supported
Node.js release and OpenSSL installed. Deploy the dual-capable build using the
existing 7777 service and check it first. The following one-time host setup
requires an administrator, systemd with LoadCredential and %d support, and
Node.js at /usr/bin/node. Provision /etc/littlebear/fullchain.pem and
/etc/littlebear/privkey.pem (root only for the private key). Store the
certificate DNS name or IP SAN in /etc/littlebear/tls-name as one line
readable by the deploy account. The Studio launcher defaults to the IP
147.182.181.182, so a DNS certificate requires the matching launcher override.
Allow inbound TCP 7778 in the host and provider firewalls. Keep 7777 open.

From the tested source directory, as the administrator:

```sh
install -m 0644 deploy/littlebear-tls.service /etc/systemd/system/littlebear-tls.service
install -D -m 0644 deploy/tls.conf /etc/systemd/system/littlebear.service.d/tls.conf
systemctl daemon-reload
systemctl restart littlebear.service
python3 deploy/healthcheck.py --port 7777
python3 deploy/healthcheck.py --port 7778 --tls-name "$(cat /etc/littlebear/tls-name)"
```

Repeat both probes with `--host 147.182.181.182` from outside the host.
Also run Studio's `./run-canvas-peer --remote-test` with the matching
`GENESIS_LITTLEBEAR_TLS_NAME` to exercise real publishing. Restart only
`littlebear-tls.service` after certificate renewal. Later deploys check
both endpoints when the drop-in is present. To undo first-time enablement,
move the tls.conf drop-in out of the unit directory, reload systemd, stop
littlebear-tls.service and restart littlebear.service. Do that before
reverting to a binary without --tls-socket support.

## Enabling WebSockets

New builds support an optional `--ws-port PORT` in addition to the existing TCP
`--port`. The recorded deployment below predates this feature; deploying a new
binary alone does not enable the second listener. Add the flag to the service's
actual server command and restart after testing the build. The legacy `core`
compatibility launcher in `deploy.sh` currently supplies only TCP flags, so a
service using that launcher must instead use the packaged `littlebear/build/server`
path with explicit arguments (or update its launcher configuration).

For a fresh service binding both listeners only to loopback, an example command is:

```ini
ExecStart=/opt/littlebear/current/littlebear/build/server --bind 127.0.0.1 --port 7777 --ws-port 7779 --values /var/lib/littlebear/littlebear.values
```

Choose the bind address to suit existing TCP clients; `--bind` applies to both
listeners. If TCP must remain publicly reachable with `--bind 0.0.0.0`, restrict
the WebSocket port to the proxy with the host firewall. Changing the systemd unit
or firewall requires the server administrator; the deployment user's restart-only
sudo rule does not grant those configuration permissions.

For browser applications served over HTTPS, use an HTTPS reverse proxy with a
certificate for your hostname. Forward `wss://YOUR_HOST/sync` to the plain local
listener. An nginx location inside an existing TLS-enabled server block is:

```nginx
location /sync {
    proxy_pass http://127.0.0.1:7779;
    proxy_http_version 1.1;
    proxy_set_header Upgrade $http_upgrade;
    proxy_set_header Connection "upgrade";
    proxy_set_header Host $host;
    proxy_read_timeout 60s;
}
```

Clients still send an LBS heartbeat at intervals shorter than Littlebear's
30-second inactivity timeout. Proxying does not replace Littlebear's signed write
authorization. See the [transport contract](../littlebear/README.md#websocket-listener)
for binary framing and limits. Test through the final `wss://` URL after enabling
TLS; local transport regressions do not validate a proxy or certificate setup.

## Deployment on 2026-12-15

- Release `223367511d834fb2f2518ac669fb196d25c03014-1797387437-1` uses one arena per tree rank, shared across namespaces. LBS6 and the TCP listener are unchanged.
- Source build `/opt/littlebear/incoming/source-223367511d834fb2f2518ac669fb196d25c03014-1797387437-1/` includes uncommitted allocator and test changes. All 69 file hashes in `SOURCE_MANIFEST.json` were verified before the build.
- Server binary SHA-256 `29639ee3d1ea84bbfb85d6909d5e5d27d7dd5341bc9b5b5a9aafe2af77a0aee2`.
- The previous release `fd3ad8fb313793379345fd16acb8aae415e9904f-1796002378-1` remains available for rollback.
- Linux component, signed TCP, delivery and WebSocket tests passed. Local and external heartbeats passed after restart. Two independent native clients synced in both directions and converged after offline edits and reconnect.

## Deployment on 2026-11-29

- Release: `fd3ad8fb313793379345fd16acb8aae415e9904f-1796002378-1` (LBS6; no application attribute schema).
- Source build: `/opt/littlebear/incoming/source-fd3ad8fb313793379345fd16acb8aae415e9904f-1796002378-1/`.
- `SOURCE_MANIFEST.json` records all 69 uploaded source files; every hash was
  verified before the host build. This release includes uncommitted source changes.
- Server binary SHA-256: `494ec4cc00fe73c11c60cb1508175afd490b5773718c13103f29eb2018aa1a78`.
- Previous release retained: `fd3ad8fb313793379345fd16acb8aae415e9904f-1793559355-1`.
- Host component, signed TCP, delivery, and WebSocket tests passed before activation.
- Service restart, local and public LBS6 heartbeats, and an external Dart/native
  signed create/update/delete test all passed. The sync test included `UINT32_MAX`
  as an attribute absent from the app enum and used only an ephemeral test identity.
- Existing listener (`0.0.0.0:7777`) and values-cache path were preserved.

## Deployment on 2026-10-28

- Release: `564750d2f6c7617f2b7fd51c5fb4d2dc295c5575-1793211721-1`.
- Source build: `/opt/littlebear/incoming/canvas-source-1793211721/`.
- Its `SOURCE_MANIFEST.json` records and verifies all 55 uploaded source files.
- Server binary SHA-256: `c8b2372e3a0654da07776ab931900764605f51c924e92f1712713844df49d101`.
- Previous release retained: `633d74ad56dde61f8a60ffb108e50fac93fcf2ac-40531874540-1`.
- Native build, all ten component suites, signed TCP checks, and delivery tests passed
  before activation. The service restarted successfully and both local and external
  protocol health checks passed. The canvas's independent-host external integration
  also passed, including offline edits and reconnect.

Littlebear provides public reads and signed owner writes. Its native endpoint is
plain TCP, without TLS or authenticated server responses. It is a disposable sync
cache, not the only durable copy of application data. Preserve native owner data
and identities; server cache contents can be reconstructed from connected owners.
