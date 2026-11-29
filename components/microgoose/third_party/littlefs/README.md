# littlefs

[littlefs](https://github.com/littlefs-project/littlefs) 2.11.3, the
filesystem under the board's `flash/` folder (`mg_fs_flash.c`). It keeps
files whole through a power cut and spreads its writes over the flash. Its
licence is in `LICENSE.md` (3-clause BSD).

The files are copied unchanged from the v2.11.3 tag (commit 6cb4e865405e),
from the repository's top level:

| File | SHA-256 |
|---|---|
| lfs.c | a36d6a095785ddea9571d541d68d3e4ef01d5b255a99d17d3f07fb6ea60ea132 |
| lfs.h | b1befd7288d08815accc8f9af744c55686c0b9e3ac0061c32ceee38a1b3eb96d |
| lfs_util.c | f2fbde533670560434bd9f5a547174cc7c5a4670a02c47b4bd85180dced8b2ec |
| lfs_util.h | 548d46aa524dc7449e16739286c1a422a52f9de727ff0be0c2ffc5593f5ca981 |

MicroGoose builds them with `LFS_NO_ERROR`, `LFS_NO_WARN` and `LFS_NO_DEBUG`
(errors come back as return codes, which `mg_fs_flash.c` turns into
`errno`). To update, copy the same files from a newer tag, update the table
and the version in `NOTICE`, and run `tests/test_flash.py`.
