# Raiders NUP import

In **Game Files**, select Splatoon Raiders, choose **Choose NUP…**, then **Prepare Splatoon Raiders**. The existing
decrypted-folder option remains available. This works in the Swift macOS launcher and the Qt Windows/Linux launcher.
No prod.keys or title.keys are needed for NUP input.

The implementation follows the published [NUP v1 specification](https://github.com/a55uka/nup/blob/meow/SPEC.md).
It supports raw files and Zstandard frames, a Raiders base package (`0400380020056000`), and bundled updates.
The highest numeric update version is selected. Its ExeFS overlays the base ExeFS; its RomFS is used as a complete
replacement. An update must contain ExeFS and a complete RomFS, rather than a delta. A base without updates is supported.
Files are extracted before compilation; this does not mount or stream the NUP during gameplay.

The runtime checks the TOC SHA-256 before reading its records, checks the Raiders package identity, validates tree
and extent bounds, and verifies the size and SHA-256 of each extracted file. Shared extents are accepted only with
matching sizes, hashes and codecs. Names must be valid UTF-8, must stay inside the extraction tree, and must be
portable across the desktop platforms. Ambiguous names and unsafe Windows names are rejected.

Extraction uses a fresh staging directory and publishes it only after successful verification. Existing output
directories and symlinks are never replaced. A normal error or handled cancellation removes the staging directory;
forcibly terminating the process can leave an `.extracting-*` directory, which is not treated as prepared content.
The original NUP is opened read-only. Allow disk space for the expanded content as well as the original archive.

Verified extraction folders are kept under `<data>/work/raiders-nup/<fingerprint>`. The fingerprint includes the
source path, header (including its TOC digest) and archive size. Repeating preparation can reuse that extraction;
selecting a different package header creates a different folder. Keep the managed extraction directory with the
game's data. Choosing a loose folder clears the NUP selection, and choosing a NUP clears the loose-folder selection.
The source choice is remembered separately for each game.

Current limits are NUP major/header version 1, codecs 0 and 1, a 128 MiB TOC, at most one million directories and
one million file records, a 128 MiB Zstandard window, and two TiB of selected expanded content. Update-only packages,
NUP DLC, reserved package kinds and unknown codecs fail with an explanation. This is archive support, not a change
to Raiders' experimental game compatibility.

The runtime can also perform this import explicitly:

```sh
scarletnx --data /path/to/data -x /path/to/Raiders.nup --out /path/to/new/extraction
```

`nup_import` builds synthetic containers without game content and tests raw/zstd data, updates, deduplication,
optional metadata, corruption, truncation, unsafe names, cycles, overlapping extents and existing-output protection.
Run `python3 tests/nup_import.py <scarletnx executable> --runtime` to exercise the real command-line entry point.
The Qt game-selection test also exercises NUP selection persistence and the extraction-to-recompile sequence with
a synthetic subprocess. Swift path tests cover extraction identity and source precedence. Actual Raiders NUP
gameplay still requires testing with a compatible dump.
