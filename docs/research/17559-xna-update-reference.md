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

The AppImage HTTPS path and multiple-update selection still need runtime
tests. The isolated V86 case below verifies one pinned update. The current
loader chooses the first installer returned for a title. Listing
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
isolated Digiex case verified installation and cold retention. The exact V86
AppImage selected and executed the updated launcher using the isolated copy
described below. The user's populated library and stock Dashboard-to-game
handoff remain separate checks. The bounded offline delta application above
passed its stated checks. The 20 GiB floor and private profile/console-key
exclusions remain in force.

### Internal installed corpus and mount ownership after the checkpoint

The original Documents path was absent during the December 12 check. The
internal Afterdark V156 and V157 installations each contained all 73
members under the recorded title and package name. Every member's size and
SHA-256 matched the supplied-package manifest. Both managed headers had the
same SHA-256. The retained 4.0.21021.0 derived image and target header also
matched their recorded hashes. This establishes an internal fixture for
the core review. The audit is in
`ordinary-signed-profile-20261211-v1/v86-profile-sync/xna-installed-member-audit.json`.

The launch path calls `ApplyTitleUpdate` on the root executable before its
imports are finalized. The ordinary `XexLoadImage` path calls the same
method for a newly loaded secondary module. `OpenContent` claims the root
name and can report `X_ERROR_ALREADY_EXISTS` for a second caller. The
current `LoadTitleUpdate` opens `UPDATE` before checking whether the module
path comes from the running title's base mount. It then follows the current
alias regardless of the open result. The derived stock launcher later
reads `UPDATE:\HostLoader.dll` itself. Selection and alias ownership
therefore belong to the title launch, with secondary loads sharing the
selected generation and its mount lifetime. A failed fresh open or an
alias owned by another package has a different result from reuse by the
same title. The existing relaunch stops guest execution and destroys the
Kernel and content owners before setting up the next title. Runtime
qualification now covers native HostLoader resolution and a fresh mount on
the launcher error relaunch. Multiple competing installed updates and
retirement across different title identities still need separate tests.

### Exact V86 launcher replay and native module inventory

The published V86 AppImage read `xna_titlelauncher.xexp` from the installed
update and applied the patch from 3.2.1.0 to 4.0.21021.0. Execution reached the
updated launcher's entry continuation at `0x8204BE50`. With no product launch
data and no games installed, the direct launcher boot entered Afterdark's
empty Indie Games picker. A separate run observed `UPDATE:\HostLoader.dll`
resolve to the same `\Device\Content\1` mount and read its 4.0.21021.0 native
image header during shutdown. That observation covers mount readability.

All ten native XEX files in the pinned update decoded against the recorded
module SHA-256s. The per-module image digests, entry points and imports are in
`ordinary-signed-profile-20261211-v1/v86-xna-launcher/native-update-decoding.json`
and `native-update-imports.tsv`. The HostLoader image is 2,359,296 bytes, with
167 distinct imported ordinals across XAM and the kernel. Recovered names in
the import table identify candidate dependencies for the managed/native
handoff review. Per-call runtime behavior still requires validation.

Metadata extraction covered all 32 pinned CLR assemblies. All 64 assembly
references matched an exact name, version and public-key token in their own
runtime directory. The inventory records 1,847 P/Invoke or `InternalCall`
declarations. `managed-update-dependencies.tsv` and
`managed-update-native-bridges.tsv` preserve these relationships. ILSpy
9.1.0.7988 produced reference C# for all 32 assemblies, with each runtime's
pinned dependency members kept together. The three private
`managed-update-*-reference-csharp.tar.zst` archives carry the input and
output digests. An `InternalCall` declaration still requires a native
binding match.

The read-only internal STFS fixture inventory confirms these two distinct
execution identities from the packaged `GameInfo.xml` files. Both share host
title `584E07D2` and content type `00000002`. Their outer package Media ID,
version and base version are all zero. The version 4.0.21021.0 in the launcher
trace belongs to its update.

| Product | Internal Title ID | Virtual Title ID | STFS filename |
| --- | --- | --- | --- |
| CastleMiner | `58550900` | `95332a3ac7f1405581f6427aa57e0edb` | `B7B6A914B8AF059621DFA57A917BEE652CE4207958` |
| CastleMiner Z | `585509DC` | `ffb7219618e24d57a9a0962c8a3ac917` | `27441C951EBC6652AACBFF925B6DBA23FD9D820658` |
| Baby Maker Extreme | `585504AE` | `f8d81bf43fa94738a713db600ae4b7b3` | `0D7E07BD3737677DBAEF3BD86433B3F1D1A827C458` |
| Uncraft Me ! | `58550D4C` | `9e99ea533065424799cb03bc5684dbe2` | `CB6500AF21C5BAEF8FF1E7051067D266F3E1C8FA58` |

The four user-supplied files were inspected through the specified paths in
read-only mode. All four are `LIVE` packages of content type `00000002`
with the shared XNA host Title ID `584E07D2`. The two CastleMiner files
match the sealed internal fixtures byte-for-byte. The additional files
provide two independent products for later launcher acceptance.

| Product | Package ID | Bytes |
| --- | --- | ---: |
| Uncraft Me ! | `CB6500AF21C5BAEF8FF1E7051067D266F3E1C8FA58` | 171,835,392 |
| Baby Maker Extreme | `0D7E07BD3737677DBAEF3BD86433B3F1D1A827C458` | 19,824,640 |

Package digests and original locations are in
`v86-xna-launcher/user-supplied-xna-package-inventory-20261212.json`.
The integrated candidate's `xna-gameinfo/identity-receipt.json` records the
four internal and virtual IDs from the STFS `GameInfo` records. The supplied
fourth package identifies itself as Uncraft Me ! in both its package metadata
and `GameInfo`.
Read-only STFS inspection and managed IL analysis identified three avatar
consumers. CastleMiner and CastleMiner Z call
`AvatarDescription.BeginGetFromGamer` and `EndGetFromGamer` in their game
executables. Their shared `DNA.Common.dll` constructs and draws the avatar
and reads the bind pose and parent bones. Baby Maker Extreme constructs
and draws avatars in `RenderLibrary.dll`, which also supports a random
description. Its runtime test should distinguish the player's saved
appearance from a generated one. Uncraft Me ! has no direct avatar calls
in its inspected managed executable and can exercise game rendering and
controller input independently. The two additional products still need runtime
tests. Member digests and call counts are
in `v86-xna-launcher/user-supplied-xna-avatar-calls-20261212.json`.

Once native launch reaches gameplay, use the same isolated profile in
Avatar Editor, Doritos, and both CastleMiner games. Save a visible change
in the stock editor, restart, and capture whether each game's rendered
avatar reflects that change. For Baby Maker Extreme, first identify the
scene that selects the signed-in player's description and record its
appearance separately from any generated character. Record launcher
continuation and avatar rendering as distinct results for every title.

The private Release AppImage with the revised update selector retained
the genuine launcher update when three earlier incompatible candidates
were present. It rejected the wrong media, wrong source signature and
truncated delta cases, applied the pinned 4.0.21021.0 patch, and loaded
HostLoader. CastleMiner arrived as a 52-byte launch packet with device
1 and package ID `B7B6A914B8AF059621DFA57A917BEE652CE4207958`.
The artifact closed normally and the isolated System and package bytes
were restored. See `v86-cache-title-update-contract/competing-title-update-acceptance.json`.

### Both pinned games reach native HostLoader and return Code 3

Boot the V86 AppImage with the installed 17559 launcher, the pinned TU, a
disposable signed local profile and both unmodified STFS fixtures under
`584E07D2/00000002`. Select each game separately from the direct-launch
Afterdark chooser using a controller. The isolated guest consumed a distinct
52-byte `CAFEBABE` request with the selected package filename and device 1
in each run. It resolved `UPDATE:\HostLoader.dll` at `\Device\Content\1`
and logged `r3=0` on the original `XexLoadImage` return at `0x8204C364`.

Both games then returned `DEADBEEF 00000003 00000000` to the launcher. The
stock launcher relaunched, loaded HostLoader from the fresh
`\Device\Content\3` mount and displayed its Xbox LIVE Indie Game **Code 3**
dialog. No gameplay or managed RuntimeHost load was observed. This is an
observed product bootstrap failure after successful update and HostLoader
loading. Network isolation and the local profile were run conditions.

An exact-image CastleMiner replay traced the producer of Code 3. HostLoader's
user probe at `0x840E9A74` returned local sign-in state 1, which that branch
accepts. Its factory initialization returned zero at `0x840519CC`. The
launcher later called `XamUserLogon` with flags `0x80` and an overlap at
`0x820402CC`. The profile bridge rejected it before calling native code,
with admission reason 11 (`!s.aligned`) and `0x80004004` (`E_ABORT`). The
launcher branches on the negative result at `0x820402D4`, passes code 3
at `0x820402E0`, and publishes the error packet at `0x82051E88`. The trace
establishes this rejection on the CastleMiner path. CastleMiner Z records
the same `0x20B` request, admission reason and `E_ABORT` return in its
original-caller journal.

Foreground startup and profile alignment have distinct readiness cuts. In
the occupied-title control, one bootstrap job remained in `DrainingOld`
through the 115-second chooser observation, with over 4,000 pre-entry
checks and no native frame Query. The matching occupied Avatar Editor
control issued real Queries after opening Guide and reached alignment. An
empty-roster CastleMiner control consumed the existing native empty baseline
and reached alignment before the logon. It then rejected the request in
the parser with reason 21 (`operation_not_supported`) and reproduced Code 3.
These controls confirm two distinct refusals. The occupied XNA fixture
copied a signed folder Header to another managed volume without its
original console identity. Its profile startup therefore needs a replay
on a correctly bound occupied roster before attributing the alignment
delay to XNA. The comparison includes the source log digests in
`v86-original-logon-identity-handoff.json`.

The launcher initializes all four request XUIDs to zero and supplies a
stack-owned overlap. If the initial call returns a nonnegative result, the
launcher watches the overlap's first DWORD for pending value `0x3E5`, with
100 ms delays and a 10 s guest timer, at `0x820402F0` through `0x82040328`.
It sends Code 3 again if the overlap is still pending at expiry. The
matching `0x20B` body expands the XUIDs into four `0x188`-byte rows and
forwards the flags and overlap unchanged. The stock `0x224` body can retain
`0x80` or change it to `0x84` at `0x8199E5FC` through `0x8199E608`, based on
its native checks. It also initializes the original overlap and schedules
native continuation work. Preserving existing roster slots, changing them,
and publishing overlap completion each require their own native evidence.

### Private parser probe and the original title caller

A private Release candidate admitted `0x80` only when all four supplied
XUIDs and the aligned local roster were empty. This keeps the prepared roster
empty for either stock `0x80` or `0x84` branch, independent of the unresolved
occupied-roster policy. The candidate classified the overlap as a queued
initializer request. The guest still passed its original flags and overlap
to the emulator. The candidate is confined to research output.

The real XNA Main thread passed parsing and prepared a roster operation.
Both existing issuer checks reported `kCallerExecution` with no matched
dispatcher function. `NormalOriginalCaller` requires an owned native
execution Task, and the direct title Main was not in that Task context. The
prepared operation therefore had `initializer_ready=0` and waited for
render-driven old-source retirement before invoking any native body. The
guest stayed in the export before return to `0x820402D0`; no native pending
write was observed. Controlled shutdown released the guest with `E_ABORT`,
and the process returned 1 with a native drain failure. The fixture seals
still matched. Input, screenshots and the journal are in
`castleminer-empty-machine-native-probe`.

The shared change must cover the actual original title caller as well as
native Task and render issuers. It needs independent data and presentation
retirement cuts during startup, plus lifetime ownership for the original
stack overlap and its real worker. The current graphics transport already
has a no-sampling result for a production transport that has never attempted
plane binding. This alone does not establish exclusive ingress or close
old CPU and listener work. A new path must prove those conditions with
the existing owner and keep normal renderer retirement where a source was
admitted. The parser probe left the stock offline response and runtime
load unverified.

The private evidence is under
`ordinary-signed-profile-20261211-v1/v86-xna-launcher`. The
`castleminer-controller-handoff` and `castleminer-z-controller-handoff`
directories hold the exact image receipts, controller actions, XAM packet
logs, and screenshots of the error. `castleminer-code3-origin` contains the
follow-up trace, `launcher-error-producer-map.txt` the exact launcher
instructions, and `stock-xam-original-logon-map.txt` the mapped 17559 XAM
entries. All controller runs restored the staged games and all 174 sealed
System files.
