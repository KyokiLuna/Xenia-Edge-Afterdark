# Primary XNA launcher update reference

The supplied `tu32000100_00000000` in
`/home/kyoki/Documents/emulations/360/XNA Title update/584E07D2/000B0000/`
is the version-specific primary reference for Afterdark's XNA work.

## Pinned identity

| Field | Verified value |
| --- | --- |
| Package bytes | 28,303,360 |
| SHA-256 | `2e5a4f44cfd9135a940954474f67bd6100050844c0093ec73a70dfc7d239c249` |
| Container | `LIVE` / STFS |
| Title / media | `584E07D2` / `00000000` |
| Content type | `000B0000` (`XContentType::kInstaller`) |
| Container header / base version | **3.2.1.0** |
| Launcher delta | **3.2.1.0 → 4.0.21021.0** |
| Ten full native modules | **4.0.21021.0** |

## Download sources

These three user-selected Digiex sources are pinned separately from the
[official 17559 USB update](https://download.microsoft.com/download/8/f/4/8f456817-e264-4207-9b95-6efc990fee98/SystemUpdate_17559_USB.zip).
The SHA-256 pins identify the exact downloaded bytes.

The launcher archive contains a single package with the exact byte count and
SHA-256 shown above. The XNA Creators Club TU2 archive contains a separate
`LIVE` package named `TU_1C4S1UH_200000C000000.0000000G000G3` for Title ID
`584E07D1`, media ID `0EDD6F4F`, content type `000B0000` and header version
`20000003`. The original managed importer must keep those identities and
filenames through storage and update selection.

| Source | Archive bytes | Archive SHA-256 |
| --- | ---: | --- |
| [Optional Media Update (2011)](https://digiex.net/attachments/optional-media-update-12-12-2011-zip.7794/) | 381,934 | `268fa24767b64d0b3230f164f11fe600acbb54a4b457cd967602678165753400` |
| [XNA Launcher title update](https://download.digiex.net/Consoles/Xbox360/TitleUpdates/IndyGameTitleUpdate.zip) | 20,497,473 | `d63552b6ffe0b36c2d182394e3c5168b787df5b2d2139d40a1dc39c036fd644b` |
| [XNA Creators Club TU2](https://download.digiex.net/Consoles/Xbox360/TitleUpdates/XNACreatorsClub_TU2.zip) | 1,754,025 | `dc224b6491fa571ce6618f56bd1f463de07100db0fe3880c7f38777b04ed27bc` |

The [supplied Fonts.zip](https://www.mediafire.com/file/jnnxmp0lec3afys/Fonts.zip/file)
contains identical `xenonjklatin.xtt` bases in its Segoe UI and Convection
folders. The 1,736,704-byte file has SHA-256
`9f20409bbe22ca92d483c24aa0930ac8ec761712c16d00c477f145071e707425`.
Afterdark's automatic installer fetches the byte-identical base from a
[pinned direct mirror](https://github.com/dps-910/Original-Fonts-Xbox-360/blob/3efc90aa65356c2f3c5a65c601785d98d754220c/xenonjklatin.xtt)
when an official system download needs it. Installation still validates the
retail font and checks that its signature matches the 17559 patch.

On December 11, a private Linux wx session exercised the live downloader
against all five sources. The official installer reported the missing base,
fetched the matching font, rewound the same verified Microsoft ZIP and
completed the fresh install. The installed font matched the pinned SHA-256.
The three Digiex downloads also produced their expected package members and
identities at the importer boundary. This run exercised the installer
components. The earlier R11 run below covers managed import and cold reopen
through the normal menu.

The Creators Club package SHA-256 is
`1703b6bc75b832b572d05b75d688621f9f6705331a07dcbc0abc73c595053f46`.
All three archives returned HTTP 200 over HTTPS and matched their pinned
archive digests. The Optional Media archive contains the same `FFFE07DF` /
`00000002` package as the supplied local copy, with SHA-256
`5d256dcc633fae7ae6c6b3d4dc53ed0a6c72226fdc0a4b67c8fcb0e82376e895`.
A fresh retrieval of the three supplied links verified the pinned archive and
package digests and compared the Media and Launcher members byte for byte
with the local originals. Native codec checks are recorded in the
[media qualification notes](17559-native-signin-lifecycle-20261126.md#remaining-acceptance).

**Tools → Download Console Updates** verifies the archive URL, size and hash,
then passes the selected member under its original basename to the managed
**Install Content** importer. The isolated R11 Linux Release executable
downloaded and installed all three packages through the ordinary menu. The
managed Header files matched the original package headers. The payloads
retained all 73 Launcher, 5 Creators Club and 3 Optional Media members byte
for byte across a cold reopen.

The duplicate Optional Media import reported `C0000035` and preserved installed
data. Each of the four product processes closed normally and was fully reaped.
The final disk comparison verified cleanup and identical source archives and
system files. The reproducible case is `digiex-r11-startup-02` under
`r11-ordinary-updater-acceptance-v1`, with `acceptance.json`, the per-run UI and
process receipts, and `observation-host-final.json`. The latest HTTPS, archive
and package checks are recorded in `digiex-retrieval-refresh-20261204.json`
in the same acceptance evidence directory. Each request completed directly
with a valid TLS certificate and no redirect.

An isolated run of the same Linux Release build canceled a transfer after
writing 32,768 bytes. The connection closed, the partial ZIP was removed,
and the menu returned to idle. A second request returned the expected ZIP
length with an incorrect digest. Afterdark displayed the verification error,
discarded the temporary ZIP, and exited normally. No update was installed,
and the 174 System files matched the pre-run snapshot. The fixture served
those responses locally using a private TLS trust store. The case is
`r11-ordinary-updater-acceptance-v1/cases/r11-local-digiex-negative-02`.
The verification receipt is `r11-updater-local-negative-label-v2/completed-negatives.json`.

The AppImage HTTPS path, title update selection and application, and native
XNA execution still need runtime tests. Static inspection shows that the
current loader chooses the first installer returned for a title. Listing
orders the candidates by source and filename, without comparing media IDs or
versions. The loader also ignores the content-open result before following
`UPDATE:`. A stale alias can therefore point at a different package. Local
patch errors are positive integers passed to the main launch's `XFAILED`
check, which only treats values with the failure bit set as errors.

The derived stock 4.0.21021 launcher reads `UPDATE:\HostLoader.dll` after
applying its module delta. Its load path uses the `UPDATE:` string at
`82003930` and reaches `XexLoadImage` at `8204C360`. The correct update
mount must stay available through that load. The runtime test should trace
candidate selection, mount ownership, the actual patched module version,
the HostLoader load, and title teardown. A stale alias and an incompatible
first candidate cover the shared failure paths.

## Launcher version

The header version does not describe a successfully patched launcher. The
launcher becomes 4.0.21021.0 only after its delta is applied to the compatible
verified base. Presence of the TU file alone does not establish installation,
index selection, application or successful execution.

The [member manifest](sources/xna-tu-4.0.21021/package-manifest.json) records all
73 filenames, sizes, hashes and format/version metadata. All 6,857 allocated
data blocks, 41 level-zero hash tables and the root hash were checked with the
existing STFS reader, including member chains, bounds, paths and duplicates.
This establishes internal content integrity, not publisher RSA verification or
runtime compatibility. The initial inventory was read-only and memory-only;
the later bounded launcher derivation is recorded below.

## Verified launcher derivation

The preserved Metro and NXE Kinect source launchers supply the exact patch
base. Following `KernelState::IsPatchSignatureProper`, SHA-1 of their public
256-byte XEX RSA-signature field equals descriptor digest
`0586e913a1cbf032f1811c082217fec24789c68c`. This comparison is not a hash of the
whole XEX or decoded PE image, and does not verify the publisher signature.

Only `xna_titlelauncher.xexp` was extracted into a new private research folder.
The existing offline patch tool applied it to the verified base and checked
its ten encrypted delta blocks. The target header identifies native PowerPC
title `584E07D2`, version **4.0.21021.0**, base `0x82000000`, entry `0x8204BE48`.
The older mapped launcher's base is `0x92000000`; its addresses must not be
reused. All 2,762 target function extents fit the native text section; 183
unique kernel/XAM import ordinals resolve against the current export tables.

| Derived research output | Bytes | SHA-256 |
| --- | --- | --- |
| Native resident image | 1,507,328 | `a6483b0bcc8003533f350b91fc6a62fac4e67c8ac16bf740b39b603e835bcf60` |
| Target header | 8,192 | `f4e717ce3c60a8086817c00663b742d3cc69d9ef0c05da3b486e33277d02a143` |

These private outputs are decoded research inputs, not a signed/repacked
launcher or an installed runtime. The PE relocation tail exceeds the supplied
native resident span. Plaintext interpretation of page-descriptor hashes is
unresolved for both the known base and target; no page-authentication pass is
claimed. Originals and tools were preserved; new private outputs total about
2.06 MiB. Version-specific Ghidra mapping and runtime validation remain ahead.

## Runtime corpus and analysis order

The TU contains ten full native XEX modules, one launcher delta, 32 managed CLR
PE assemblies and 30 NLP assets, across `Runtime/v3.0`, `v3.1` and `v4.0`.
`HostLoader.dll` and NetCF DLL-suffixed files are native XEX wrappers. Managed
`.dlx` PE machine value `014C` does not make their IL Xbox native x86 code.

The existing mapped dashboard launcher is 3.2.1.0. Its addresses and behavior
cannot be substituted for the target launcher. Only six of the 32 managed TU
binaries exactly match the checked older NXE corpus; the other 26 require
updated analysis. Retain version/folder aliases even when file hashes match.
The separately supplied Game Studio Connect/offline bundle is a distinct
`584E07D1` route, not this `584E07D2` retail launcher update.

Use the exact pin now for HDD catalog, installed-resource and update-lookup
contracts. After the meaningful HDD test AppImage/source sync, the core pass
must use the derived target launcher, decode the updated native
modules, build matching Ghidra maps, and export managed C#/dependency/native-
bridge records with the established workflow. Preserve originals and preflight
space before writing any derived corpus.

Trace installation and TU selection through `KernelState::FindTitleUpdate`
and `LoadTitleUpdate`, the UPDATE mount and module-relative patch resolution.
Trace real dashboard/XBLIG launch data, GameInfo and managed dependency/runtime
resolution. CastleMiner and CastleMiner Z keep their distinct internal product
identities despite sharing launcher host Title ID `584E07D2`.

Then recover profile/storage/avatar services, XMA/audio and graphics consumers
from those binaries, and compare emulator work against the
[standing console-fidelity rule](17559-console-fidelity-policy.md). Preserve real
native failures and later Live prerequisites; do not replace the official
runtime with a host workaround or a title-specific success patch.

## Current limits

The supplied TU and its members are pinned and structurally verified. The
isolated Digiex case verified installation and cold retention. Selection by
the guest loader, the user's populated library and actual XNA execution still
need separate checks. The bounded offline delta application above passed its
stated checks. The 20 GiB floor and
private profile/console-key exclusions remain in force.
