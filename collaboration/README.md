# Collaboration

A document is a live UTF-8 [Fugue](../fugue/README.md) replica backed by
Datafriend. A version is an immutable text snapshot with up to two parents.
A file is an ordinary local copy with a remembered text base. Any document
can have multiple writers and multiple files. The name `main` has no
special behavior.

Use `add_subdirectory(path/to/turtle_software/collaboration)` and link
`collaboration::collaboration`. The version and POSIX file adapters can be
disabled independently with `COLLABORATION_VERSIONS` and
`COLLABORATION_FILES`. The latter defaults on for Unix targets.

## Try a shared experiment

This example takes two fresh scoped databases and a new local file path.
Alice forks a snapshot and Bob edits the experiment from his own database.
Alice incorporates Bob's change while keeping her independent edit to main.

```c
#include "collaboration_files.h"
#include "collaboration_versions.h"
#include <stdlib.h>

char *example(DatafriendDatabase *alice, DatafriendDatabase *bob, const char *path) {
  Collaboration *main_doc = collaboration_create(alice, "main", 41, "g1", "x=1; y=2;");
  CollaborationVersion initial = collaboration_versions_snapshot(main_doc);
  Collaboration *trial = collaboration_versions_fork(alice, initial, "trial", 41, "g1");
  Collaboration *peer = collaboration_join(bob, "trial", 42, alice);
  char *result = NULL;
  if (!main_doc || !trial || !peer) goto done;
  if (collaboration_files_checkout(main_doc, path) != COLLABORATION_OK) goto done;
  if (collaboration_edit(peer, &(FugueEdit){7, 1, "20"}, 1) != COLLABORATION_OK) goto done;
  if (collaboration_pull(trial, bob) != COLLABORATION_OK) goto done;
  CollaborationVersion change = collaboration_versions_snapshot(trial);
  if (collaboration_edit(main_doc, &(FugueEdit){2, 1, "10"}, 1) != COLLABORATION_OK) goto done;
  if (!collaboration_versions_snapshot(main_doc)) goto done;
  if (collaboration_versions_merge(main_doc, change, NULL) != COLLABORATION_OK) goto done;
  if (collaboration_files_refresh(main_doc, path) != COLLABORATION_OK) goto done;
  result = collaboration_text(main_doc);
done:
  collaboration_close(peer);
  collaboration_close(trial);
  collaboration_close(main_doc);
  return result; // caller frees "x=10; y=20;"
}
```

## Documents

[collaboration.h](../collaboration.h) accepts a single stable document
name. This replaces the experimental document/session pair. Choose a name
independent of paths if files may move. Use a fresh database or assign
distinct names when exporting multiple old sessions of one document.

* Use a separate scoped database per publisher. A publisher may host many
  documents. Keep each actor ID unique within its document, in the range
  1 through INT64_MAX. Names and generation labels are 1 to 255 bytes.
  `collaboration_open(db, name)` restores the writer and its sequence.
  Avoid resuming two independent copies of the same actor.
* `collaboration_edit` accepts sorted, non-overlapping changes in UTF-8 byte
  coordinates against the original text. It produces one atomic packet.
  Live CRDT edits can converge to unintended code when writers change
  overlapping text. Three-way review applies to file saves and version merges.
* `collaboration_pull(local, peer)` reads a publisher or a Datafriend
  mirror. It appends previously unseen packets in one database transaction.
  Call it in both directions for two-way updates. The last peer's position
  is cached. Switching publishers can require scanning a full log.
* Install the local schema with `collaboration_ensure(mirror)` before
  applying Datafriend deltas to a fresh mirror. Keep publishers' raw
  deltas in separate mirrors because numeric entity IDs are database-local.
  Schedule pulls and supply transport in the host application.
* Query `COLLABORATION_DOCUMENT` by name and observe `COLLABORATION_TAIL`
  for changes. Reopen stale handles. Serialize operations on the database
  owner thread outside other edit batches and synchronous change callbacks.
  Databases are borrowed. Close document handles before their databases.

## Sharing an application

Use [collaboration_sharing.h](../collaboration_sharing.h) for a dedicated source
database. Open one publisher on the database owner thread with its existing
network and signing identity. The database name must be that identity's lowercase
public key in hex. Reuse the database and identity across launches.

```c
CollaborationPublisher *publisher = collaboration_publisher_open(program, network, identity);
if (!publisher) return false;

// In response to the user's choice, outside callbacks.
if (!collaboration_set_sharing(publisher, COLLABORATION_SHARING)) return false;

// In the host's existing network loop, before preparing the next wait.
datafriend_network_pump(network, 2000);
if (!collaboration_publisher_update(publisher)) return false;

// At shutdown, before releasing the network, database or identity.
if (!collaboration_publisher_close(publisher)) return false;
```

Open restores the last choice. A new publisher starts private. Only call the
setter when changing that choice. Use `collaboration_sharing(publisher)` to
read it. The publisher owns the outgoing channel. The host can follow other
publishers on separate channels throughout.

| Choice | Effect |
| --- | --- |
| `COLLABORATION_PRIVATE` | Keep the source local and withdraw this publisher's previous records. |
| `COLLABORATION_SHARING` | Publish all documents, retained edits, forks, snapshots and merge history, including edits made privately or while paused. |
| `COLLABORATION_PAUSED` | Detach the outgoing channel. Previously sent updates may still arrive. The last published version stays available. |

Pause is available after sharing starts. Withdrawing changes distribution and
records the pending work in one edit. While `collaboration_withdrawing(publisher)`
is true, the old publication may still be visible. Keep pumping on reconnect.
After a restart the publisher resumes outstanding work. Choosing sharing again
supersedes a pending withdrawal. The two persistent local facts on entity zero
are `COLLABORATION_SHARING_MODE` and `COLLABORATION_WITHDRAWING`.

Use this API instead of pushing the same database directly. The publisher
manages the collaboration columns. Keep unrelated published attributes and app
data in separate databases. Checkout paths and bases stay local. Littlebear
allows public reads. Withdrawal cannot revoke downloaded copies or other
people's publications.

Run `./collaboration/run test` from the repository root for offline coverage.
For the live test, run `collaboration/build/collaboration_sharing_test ADDRESS PORT`
against a test relay. It uses two disposable identities and withdraws both on success.

## Versions

[collaboration_versions.h](../collaboration_versions.h) records a full
snapshot when requested. A snapshot moves the local head and leaves live
updates and the generation intact. Forking creates an independently editable
document at a selected version. Forks can be joined like any other document.

Version handles are local entity IDs. The head and ancestry are published
for inspection on mirrors. Joining or pulling a live document leaves the
publisher's own history independent. To merge a collaborator's edits, pull
their live document into the database containing the fork, then snapshot it
there. Cross-database import of version graphs is outside this API.

Snapshot the target before merging. A merge follows both parent edges to
find the common ancestor. It fast-forwards an ancestor, ignores already
merged sources, and records two parents for divergent histories. The head
and live edit commit together. A dirty target, unrelated histories or
ambiguous common ancestors stop automatic merging. For a manual decision,
pass the reviewed target head, source version and complete resolved text
to `collaboration_versions_resolve`.

## Files

[collaboration_files.h](../collaboration_files.h) provides explicit operations
for trusted POSIX directories. The host can schedule them after editor saves
or peer changes. The adapter canonicalizes the parent and follows the
filename across editor rename operations. It rejects final symlinks,
non-regular files, embedded NULs, malformed UTF-8 and unresolved marker lines.

| Operation | Behavior |
| --- | --- |
| `track` | Create a new document from an existing file and bind it in one Datafriend edit. |
| `checkout` | Write the live text to a new path with exclusive creation. |
| `attach` | Bind an existing untracked file whose bytes equal the live text. |
| `save` | Merge the file's changes into the current document without rewriting disk. |
| `refresh` | Replace an unchanged file with the live text. A dirty file remains untouched. |
| `resolve` | Use the complete edited file after confirming the reviewed live text still matches. |

The canonical path, document reference and exact last exchanged plain text
are persistent local facts. After a save the base matches the editor's file,
even when the merged document contains additional peer edits. The update
and new base commit together. Subsequent saves work without refreshing,
even across restart and compaction.

On `COLLABORATION_CONFLICT`, save and merge can return a caller-owned
Git-style preview with live, base and incoming blocks. Free it with
`free()`. The live text and disk stay untouched. Review against the same
live text used for the save, edit the file, then call
`collaboration_files_resolve(doc, path, reviewed_live)`. This accepts the
entire resolved file, including any decision about peer changes.

Refresh prepares a complete sibling, checks the destination again and
renames it. Serialize external writes during refresh because the final
check and rename cannot form a single filesystem transaction. Disk and
Datafriend also commit separately. If metadata persistence fails after
checkout, use attach on the created file. After an interrupted refresh,
inspect the file and use save to reconcile the base.

## Buffer and filesystem notifications

[collaboration_checkout.h](../collaboration_checkout.h) provides a portable
in-memory checkout. It borrows a live document and owns a base string.
Copy `collaboration_checkout_base` into an editor when opening. Pass the
editor's complete text to `collaboration_checkout_save`. On an incoming
edit, call `collaboration_checkout_refresh` with the editor's current text.
If it succeeds, copy the new base into the editor. A dirty buffer is
preserved. The disk adapter uses the same merge and refresh operations
with its persistent local base.

On macOS and Linux, [collaboration_watch.h](../collaboration_watch.h)
connects a bound file to native [directory notifications](../filesystem/README.md)
and a Datafriend watch on the document's tail.

```c
// On the database owner thread, after track, checkout or attach.
CollaborationWatch *watch = collaboration_watch(doc, path, signal_owner, context);
if (!watch) return false;

// After a wake, on the owner thread and outside Datafriend callbacks.
char *preview = NULL;
CollaborationResult result = collaboration_watch_sync(watch, &preview);
// Handle conflicts and errors before discarding the preview.
free(preview);

// At teardown, before closing the document or destroying context.
collaboration_watch_stop(watch);
```

`signal_owner` may run during registration, in a synchronous Datafriend
callback or off-thread. It should only queue a wake. Keep a stable context
for the callback. The first wake reconciles changes made while offline.
The host never needs to call sync while idle. A filesystem event saves
changes and refreshes a clean file. A database-only event attempts a
refresh and leaves a dirty file untouched until the editor saves it.
The watch accepts changes committed through another local handle using
`collaboration_catch_up`. This reads missing log entries or rebuilds the
replica on a generation change. It never writes to the database.

A missing file leaves the document intact. A conflict leaves both sides
unchanged. Handle the result in the host and use the file API for resolution.
Stop watches before moving their parent directory. On storage failure,
repair the error and restart the watch for an initial reconciliation.


## Limits and verification

* Reserve attributes 2000 and 2002 through 2019. Only the last three
  file-binding attributes are local. Use trusted publisher databases.
* Each document stores a seed and an append-only chain of packets. Seeds,
  packets and snapshots use checksummed 48 KiB parts. Each is limited to
  16 MiB. File bases must fit the local Datafriend value limit minus five
  framing bytes. The log caps at 1,048,576 updates, subject to Fugue memory
  and Datafriend transaction limits.
* Coordinate compaction after synchronizing writers. Use a never-reused
  generation label. Compaction discards the local live log and preserves
  versions and file bases. Pull rejects different generations. Rejoin
  accepts a new generation only when both visible texts match.
* The text comparison uses a bounded Myers trace on UTF-8 boundaries.
  Above 2,048 insertion/deletion bytes in the differing region it treats
  that region as a single replacement. Large rewrites can require
  additional manual review. A textual merge cannot check program meaning.
* Run `./collaboration/run test` and `./collaboration/run sanitize` from
  the repository root. The tests cover native databases, a Datafriend
  mirror, offline files, overlapping edits, three writers, forks, merges,
  compaction, multipart recovery and injected commit failures. They also
  check 10,000 randomized UTF-8 comparisons. The file tests
  exercise native notification delivery and editor-style file replacement.
  See [Genesis](../genesis/README.md) for the runtime integration test
  and a runnable example. The host supplies network transport.
