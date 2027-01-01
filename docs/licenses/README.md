# Third-party licenses

Every file here is the verbatim license text of a vendored dependency, copied
from `source/thirdparty/<dep>/` or, where upstream ships no separate file,
extracted from the source header named at the top of the file. `ZSTD-LICENSE`
is from upstream's v1.5.7 tag; psnd uses zstd under BSD-3-Clause, not GPL-2.0.
`scripts/build_release.py` copies this directory into every release archive.

Adding a dependency means adding its license text here.

## Known gaps

One dependency is shipped without its license text:

- **JUCE** - `source/thirdparty/minihost/CMakeLists.txt` fetches JUCE 8.0.4 at
  configure time, so nothing is vendored to copy. JUCE is AGPL-3.0 or
  commercial, which affects redistribution of the `minihost` variants.

