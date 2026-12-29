# Wide-tree source provenance

Littlebear's wide-tree reference tests use the shared implementation at
`containers/tree.h`, adapted from ClojureDart's
`HashRankedWideTreapMap`.

Original copyright (c) Baptiste Dupuch & Christophe Grand. All rights reserved.
See [the shared source notice](../datafriend/NOTICE.md) and the included
[Eclipse Public License 1.0](../datafriend/licenses/epl-v10.html).

Littlebear uses the ordered radix index in `containers/radix.h` in production. The repository's bundled xxHash retains its own BSD-2-Clause notice.

LittleBear's namespace directory is a C99 dense array with a linear-probing index.
The server no longer uses `ankerl::unordered_dense`.
