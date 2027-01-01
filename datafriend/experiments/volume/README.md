# Datafriend as a mounted volume

These macOS experiments test whether ordinary programs can read a changing
fact and edit a source draft through a real filesystem. The NFS probe mounts a small
[NFSv3](https://www.rfc-editor.org/rfc/rfc1813.html) server on IPv4 loopback
using the built-in macOS client. The files have no backing checkout.

## NFS on loopback

Run from the repository root with CMake, Apple Clang, Node with development
headers and ripgrep. No npm packages or kernel extensions are required.

```sh
sh datafriend/experiments/volume/run.sh
```

The script builds a C fixture and a static Datafriend in `build/volume`.
It creates a fresh database and mount point under a private temporary
directory. The probe unmounts the volume and removes the fixture on normal
completion. Pass `build` to skip mounting. Set `TRACE=1` to log RPC calls
other than GETATTR.

### Scope of the NFS probe

Only use the synthetic fixture. The Node harness implements a small subset
of NFS for this test. It has fixed file handles and paths, no authentication
and no production durability guarantees. A local process could issue RPCs
directly. It never opens a Genesis database or launches an agent.

The C fixture watches four facts in one scoped store. Each request reads
the view on the same thread and exposes only three approved values.

| Path | Contents | Test |
| --- | --- | --- |
| `0/pointer_x` | Transient integer | Read after each change, deny writes |
| `42/title` | Local text | List and search |
| `42/source` | Local C source | Overwrite, then replace by renaming `42/new` |
| `42/private` | Hidden local text | A lookup must report ENOENT |

Only the two editor paths can accept bytes. Writes, truncation and rename
affect an in-memory draft. The test harness calls Apply explicitly after
each save and checks the original fact remains unchanged until then. The
rename test supports a single replacement. It does not model arbitrary
directory operations, open handles surviving unlink, or concurrent editors.

### Observations on Apple Silicon, macOS 27.2.1

* The built-in client mounted without sudo. Recursive listing, ripgrep,
  cat, shell redirection and temporary-file replacement all worked.
* With `noac` and an unchanged modification timestamp, updating 100 to 150
  still returned 100. A 1 ns timestamp change exposed 151 on the next open.
  In the timed loop the harness advances mtime by 1 ms per update.
* All 100 same-length updates were visible on the next asynchronous
  open/read/close. One run measured 0.20 ms median and 0.58 ms p95 with
  500 GETATTR and 100 READ calls. This excludes the database edit and
  process startup. This tiny fixture does not predict a whole-tree scan.
* A separate loopback WebDAV trial handled reads and both save patterns,
  but repeated opens returned the old pointer for over six seconds despite
  HTTP no-store. The script here reproduces only the NFS experiment.

## FSKit on macOS 27

Two separate probes exercise the filesystem and the native API. Neither
installs a Genesis extension. All test data is synthetic.

### Mounted passthrough

The optional test uses an existing signed VisualizeFS installation and
its local helper. It requires that extension to support a path URL and
to expose the supplied directory as `project` inside the volume.

```sh
sh datafriend/experiments/volume/run.sh build
VZFS="$HOME/visualize/bin/vzfs" node datafriend/experiments/volume/passthrough.cjs "$PWD/build/volume/fixture.node"
```

The script stages three values as ordinary files. Each sample changes the
database and updates the backing file, then times a fresh open/read/close
through the mount. This excludes staging time. Two runs saw 100/100 updates,
0.45–0.50 ms median and 1.22–1.93 ms p95. Search, direct writes and a
temporary-file rename succeeded. This measures the installed passthrough
implementation. The extra backing files and different server make a speed
comparison to the NFS experiment inconclusive.

Two mounts were active concurrently. A second process under the same user
could read both. A test subprocess denied access to the sibling mount and
its backing directory could read its own file and failed to read or overwrite
the sibling's file. This narrow negative control uses `sandbox-exec` and
does not establish full isolation for an agent or its children.

### Direct Datafriend handlers

Run with the macOS 27 SDK, Apple Clang and CMake. No Node or VisualizeFS
installation is needed for these checks.

```sh
sh datafriend/experiments/volume/native.sh
```

`fskit.m` subclasses FSVolume and uses the macOS 27 read/write, cache and
access-check protocols. The harness invokes the handlers on one thread
with a buffer test double and no caller context. It reads Datafriend
directly, requests no caching and checks all 100 changed pointer values.
It tests denied pointer writes, staged source bytes, edit revocation after
open, separate publish permission, a successful atomic source and revision
edit, and rejection of another writer's stale revision. The synthetic host
and handlers share a process. There is no compile, activation or mount in
this test, so kernel cache negotiation and actual host transport remain open.

### Query prototype

After running the native checks, pass a literal Datafriend initializer to
the fixture CLI. It accepts a declaration or a comma-separated clause list.

```sh
build/volume/query <<'EOF'
DatafriendMatch rows[] = {
  {datafriend_var(0), DF_LOCAL | TITLE, datafriend_string_z("Layout\n"), false},
  {datafriend_var(0), DF_LOCAL | SOURCE, datafriend_var(1), true},
};
EOF
```

Expected output is `[{"attribute":"source","entity":42,"value":"int x = 1;\n"}]`.
Each invocation creates and disposes of its own sample store. `query.m`
parses a bounded subset of literals, calls `datafriend_query_once` and returns
projected facts. It never compiles or executes submitted text. It accepts
`datafriend_var`, `datafriend_int`, `datafriend_entity` or `datafriend_string_z`,
and three named attributes. Input is limited to 16 KiB and the engine's
32 clauses including injected permissions. Strings support escaped
newline, tab, backslash and double quote. It has no arbitrary C expressions,
macros, comments or unrestricted all-facts queries.

The fixture allowlists attributes even in non-projecting predicates.
A host-only visibility clause per distinct subject keeps entity 43 from
affecting matches. In a real workspace the session must have no write
access to the grant data. A policy that varies by both entity and attribute
needs a guard per permitted pair. Budget query cost and result size before
accepting arbitrary queries against a large store.

## Implications for Studio

Keep the serving loop independent of the process doing synchronous file
operations. A synchronous change of working directory into the mount
blocked the same loop needed to answer that lookup in an early test.
For a larger store, index directory membership and use point reads instead
of iterating an entire view per RPC. Advance modification times when the
corresponding attributes change, including transient updates. Provide
aggregate query files for scans that would otherwise open many small files.

Before exposing real data, restrict reads and writes at the host and isolate
each session from the other mounts and from direct database access. Existing
Datafriend IPC peers can read every namespace. A client that can install code
into such a worker can also gain that worker's read authority. Keep changes
as drafts until a trusted host validates revisions, compiles the candidate
and approves publication with the appropriate worker permissions.

For a native implementation, [FSKit](https://developer.apple.com/documentation/fskit)
supports URL-backed volumes and [uncached data I/O](https://developer.apple.com/documentation/fskit/fsvolume/kernelcachecoherencytype/nocache).
The [macOS 27 programmatic mount API](https://developer.apple.com/documentation/fskit/fsclient/mountsinglevolume%28resource%3Abundleid%3Aoptions%3Acompletionhandler%3A%29)
requires an entitlement. [FSContext](https://developer.apple.com/documentation/fskit/fscontext)
exposes user and group IDs, which do not distinguish agents running as
the same user. An extension for Genesis needs its own signing and provisioning.
A mounted test of that extension against a host connection is the remaining
comparison to make before choosing a backend.
