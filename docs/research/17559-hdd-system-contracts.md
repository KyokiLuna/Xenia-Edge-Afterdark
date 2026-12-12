# Combined HDD, local profile, avatar and media gate

The [current profile lifecycle comparison](17559-profile-lifecycle-comparison-20261125.md)
consolidates the 17559 mapped contracts against the active implementation. Use
its distinctions and dependency boundaries with the historical findings below;
a component pass is not whole-profile or whole-gate acceptance.

Upstream changes are subject to the
[project-goal inclusion policy](17559-upstream-integration-policy.md). Changes
that conflict with the accepted console-level behavior are excluded.

Media acceptance requires the Xbox 360's native browser/player and its guest
storage, resource, codec and lifecycle services. Host file references and imports
feed that path. External players, replacement host playback windows and
standalone host decoding do not establish native viewing/playback, seeking or
Guide handoff. Missing genuine codec/update prerequisites remain blockers for
the affected native scenarios.

Approved 2026-11-05, following the accepted Guide foundation release. This gate
is **OPEN**. The Guide AppImage remains the rollback release; new source changes
do not inherit its build or runtime acceptance.

## Added checkpoint before profile feature work

Native notification behavior and settings cleanup precede profile feature
implementation. Achievement notifications must use the real Xbox interface,
the game's requested placement, and native appearance/sound; Xenia provides an
automatic fallback. Validate correct user routing, nonmodal input, exactly-once
audio/presentation, and both native/fallback lifecycle paths. A native success
cannot be inferred from a host toast.

Audit user-facing settings as each subsystem becomes authoritative. Remove
native-owned replacement controls and options whose alternate values cannot
produce a useful supported behavior. Retain genuinely useful emulator choices;
internal diagnostic controls must not appear as product preferences. Include
legacy configuration aliases/migration and upstream changes in each decision.
Existing data-safety fixes remain part of the HDD foundation; further profile
feature work waits for this checkpoint.

Keep the `license_mask` override available in Emulator Settings, per-title
configuration and the command line. The Full choice sets bit 0 for compatible
packages that already contain the full game. Preserve explicit zero and custom
values, and apply the same precedence to title launch and both libraries.

## Common contracts

| Contract | Producers and consumers | Required behavior |
| --- | --- | --- |
| Device/source registry | VFS, content manager, native selectors, profiles, media | Stable device and source identities, one writable backing per device, read-only installed/media sources, current availability and usable space. Preserve HDD device 1. |
| Content catalog | Installed update, packages, loose content, host library, guest enumeration | Exact package/user/title/media/version identity, consistent enumeration/open/metadata/art, source provenance, invalidation and restart reconstruction. Installed sysext content must be visible without being copied into writable content. |
| Transactions | Content operations, profile repair/create, avatar save, media import | Complete verified writes, recoverable metadata backups, cancellation, open-handle protection, crash recovery and shared free-space admission. No successful discarded I/O. |
| Native SYSTEM services | XAM tasks, app dispatcher, native UI and ImGui fallback | Correct caller/user, buffers, completion, input ownership and teardown. Existing native ownership contracts remain authoritative. |
| Local profiles/avatars | Native create/sign-in/editor, ImGui, dashboard, Guide, games | Valid Account/GPD/metadata/picture/appearance; identity-preserving repair; real native stock models and animation; consistent persistence and notifications. |
| Media and presentation | Selected host sources, managed copies, native players, both libraries | Shared discovery/metadata/VFS/decoder paths, real playback, pure entitlement resolution, verified presentation grouping, embedded art independent of profile health. |

### Source and metadata rules

`ContentSourceRegistry` is the initial common source model. A source is a
physical location and access policy, not a title or profile identity. Installed
system content can contribute a read-only source to the logical HDD. Snapshot
values own their strings/paths; consumers must not retain pointers to mutable
registry entries. Availability and space are observed rather than invented.

Use unprivileged filesystem available space, subtract the applicable reserve,
and share that policy with write admission. Registry path resolution performs
no writes; the mutation layer must also protect the actual open/commit against
path changes. Neither registration nor indexing creates host directories.

Keep STFS/SVOD files and existing loose-profile layouts compatible. Validate
legacy metadata; an all-zero sidecar is not valid merely because it is large
enough. Repair recoverable metadata without replacing valid Account/GPD,
achievements, saves, custom pictures, appearance or unknown fields.

### Native service findings

- At gate entry, the installed updater's sysext/Content packages were absent
  from content-root-only searches. The shared source/catalog implementation now
  opens genuine installed packages, including AvatarAssetPack.toc. This is an
  asset-discovery prerequisite; avatar creation, geometry and rendering still
  require their own native-service acceptance.
- Native 17559 XAM contains both avatar services. The built-in SysApp table
  describes avatarcore/app F2 and avatarsyscore/app F3 as distinct roles.
  F2 provides initialization and stock random metadata; F3 serves local
  appearance/signed-out profile operations. These are native XAM callbacks,
  not missing external avatarcore executable files. Recover request ownership
  and completion before enabling asynchronous dispatch.
- The HUD imports reboot confirmation 838 and reboot-to-dashboard 839. The
  accepted manual-run log actually calls the missing confirmation export.
  Recover these native requests and carry owned launch data through the
  existing asynchronous lifecycle. An explicit Xbox Home request is separate
  from the boot_to_dashboard startup preference.
- At gate entry, sign-in, storage selection and profile creation used host
  fallback paths. Native flows now execute through the public-call coordinator,
  but successful native creation and successful native sign-in remain separate
  acceptance conditions. Preserve the original user, OSK behavior, cancellation
  and completion on both surfaces.

### Recovered profile and task boundaries, 2026-11-25

| Boundary | Producer/consumer contract | Current evidence |
| --- | --- | --- |
| Account passcode | The native producer sets `0x10000000` when any of the four passcode bytes is nonzero; existing flag bits are preserved. An empty passcode does not synthesize that flag. | V115 corrects the inverted HLE predicate; registered 230/234 tests cover each byte and caller-data preservation. Existing Accounts are not rewritten from this finding alone. |
| Creation to sign-in | The creator consumes the owned 234 result, then uses a separate four-XUID 20B LogonTask with flags `0x24` when its requested user is not already current. The specific Can't Sign In dialog follows a negative logon result. | V115 observed successful creation, publication and discovery, followed by that native error. Creation success is not sign-in or avatar acceptance. |
| Logon flags and publication | Native `0x20` suppresses the UI sign-in popup; it does not suppress the identity broadcast or refresh. Those are controlled separately by `0x200000`. The ordinary native SignIn interface forwards exact `0x120420`/`0x120424` requests into 224, including their native preflight and error policy. | The original `0xF` mask rejects both creator `0x24` and common SignIn requests before native entry. The composed V120 correction admits the existing local subset plus `0x20` and the two exact SignIn requests. Raw flags, native policy/errors, completion and all publication checks remain unchanged. Its build, 1,389 kernel cases and 62 focused cases passed; native validation is pending. Optional `0x80` machine-service variants remain a separate Live prerequisite. |
| Profile namespace | Prepare source/device/reservation/file-service owners outside namespace and PM locks. Both short mount scopes acquire GCRC before trying PM metadata; resource destruction follows both unlocks. An inherited caller GCRC remains refused. | V116 passed 1,381 default kernel cases and 50 installed-focus cases, including registered ProfileOpen under real namespace contention for cold/reused aliases. Native sign-in needs a new runtime check. |
| Asynchronous Task reference | Each genuine BA3C0 context episode acquires its own native CurrentTask reference before either callback and closes it before returning, including pending episodes. A resumed episode has a fresh worker/frame/reference. This may prove a nonfinal close of an independently held reference; it does not mint a Task allocation generation or revive a historical address. | The completed V118 build passed full kernel and all six lifecycle cases. Actual asynchronous avatar-path and shutdown acceptance remain pending. |
| CPU observation binding | Shared native observation descriptors, frontend builtin storage, registration names and HIR indices must agree. A descriptor-only change is incomplete. | V117's compile-time assertion caught the omitted frontend integration. V118 adds matching ten-slot bindings; the completed relink passed all five direct suites, five CPU cases and 56 installed-focus cases. Its unsigned native Guide opens/reopens and releases dashboard input; native local sign-in and successful shutdown remain unaccepted. |
| Original logon ingress | The default module/import provider leaves 20B/224 on their registered HLE trampolines. The native creator uses a custom XUI task queue; its class name does not prove an ambient XamTask dispatch or absence of a caller-held profile read. | Static routing is recovered. Actual V120 ingress, caller ownership and returned logon status remain unobserved. A scalar journal covering the real export and existing admission checks is being prepared; no caller/read barrier is relaxed from an assumption. |
| Initializer versus publication | Native 224 accesses existing native cache/auxiliary state before queueing work. With an overlap, pending is written into that overlap and the initial function normally returns zero; later C838 publication, protocol status and overlap completion are separate facts. | Moving all protection to the cache-publication edge is not justified. Preserve original short-circuit checks and distinguish initial return from actual completion. Returning to name entry can be native post-logon error recovery after durable profile creation. |

The post-creation logon bridge prepares the roster and mounts its profile before
native execution. This places mounting on the actual sign-in admission path,
although the precise runtime error phase still needs verification. The creator
does not import ProfileOpen directly; do not infer a missing 237 call from its
import table alone.

Use the [checkpoint regression record](17559-checkpoint-guide-regression-20261123.md)
for current build and native-flow results. In particular, closing while a native
error modal remains open is not an idle dashboard shutdown comparison. Native
waits and cancellation still require real lifecycle completion.

### Recovered native container headers, 2026-11-25

The matching 17559 XAM establishes two distinct header extents. `H` is the
declared size at raw offset `0x340`; `R` is `align_up(H, 0x1000)`. Native
`8167C628` authenticates exact raw bytes `[0x344, R)`. It then hashes the
separate signed region `[0x22C, 0x344)`. Existing open paths `81680128` and
`816808C8` read and preserve the real alignment bytes. An H-only digest or
fabricated zero padding disagrees with the console contract.

The native context is discontinuous: raw `[0, 0x971A)` starts at context
`+0x38`, while raw `[0x971A, R)` starts at `+0x98AC`. Control fields between
these regions are not serialized header bytes. Before-image capture must
flatten both actual regions; an unrelated sidecar tail is separate data.

Native create `81686DA0`, exposed by `XamContentCreateAndMountPackage` (`27A`,
`816EF818`), consumes the caller's complete `0x93D6` metadata and optional
extra header. It preserves unknown caller fields and explicitly writes its
new alignment zeros. Its initial fields also include first licensee `-1`;
there is no universal all-zero header template. A producer return or raw
write does not establish authenticated final bytes, durable close or
inventory publication.

The profile-specific constructor is now traced: native `230` reaches
`DC2B0`, `86D78`, `86978` and `857F0`; its concrete object uses vtable
`815F3A44` to reach `EFC8`, `87A10` and `86DA0`. The actual `0x93D6` allocation
is initialized through native services, with profile Title ID `FFFE07D1`,
display/file spelling from the 16-digit XUID, and no extra header bytes.
Console/device identity, title text, online-creator lookup and imagery retain
their real service values and errors. The temporary buffer frees after the
virtual call, so deferred consumers must own the complete captured bytes.

This same object performs directory operations before its final create call.
Provisional source/transaction ownership must therefore begin before those
namespace effects. A receipt issued only at the first header write is too
late. Final kernel descriptor/checkpoint, close and publication duties remain
separate implementation requirements.

| Before state | Required owner and transaction |
| --- | --- |
| Existing authenticated native header | Preserve actual R bytes, source identity and unknown fields; use the issued header participant and real close/I/O/cache joins. |
| Entire package absent | A distinct provisional native-creation participant owns the initial write set, followed by complete package publication after actual finalization. |
| Header missing or validated legacy `0x148` descriptor in an existing profile | Preserve the exact before-image and every Account/GPD/picture member. Require a proven native producer and a variable-length repair transaction; never recreate the profile because discovery is busy. |
| Malformed, foreign or unclassified data | Preserve and report it. Neither size nor failed verification means absence. |

The existing host recipe's `0x148` aggregate is not a native metadata image.
Its appended license mask and unknown tail are not native padding and cannot
be discarded during repair. The V129 source integration supplies the
existing-header foundation and shared preparation progress; it does not
activate the paused native save chain or cold creation. Its build and runtime
acceptance are still pending.

Primary image SHA256:
`f9e44cd6f4b04875ddc5a3b8fd519785ba2b0488b1c4622f818b740ba4064313`.
The local aligned-header proof is `05dda1c54ddd079f0236d407de15f7e25e8616d47f2e8960ea57b5abd34a08a6`;
the cold-producer boundary is `2cc3d8e4c7978009cc07a4aa87c644d68dfdfbaf54943260c42320f2fc3bf7de`.
Its profile-constructor ancestry is closed by
`9a3a23e901496241a3fb4717414ca517cfa0d217a2a3353e39ef3c0172ea70cb`.
These are source contracts, not native profile/avatar acceptance.

## Qualified runtime checkpoint, 2026-11-06

These are partial foundation results, not an HDD release. The tested native ELF
is `7818a8ae9e4183a6af9b7efebe8f5811bb16cf19ce94bbcef43a183ec5508b6b`,
built from the recorded dirty research branch at upstream `b65dd2514`.
All five direct test executables passed: 1,103 cases and 49,446 assertions.
Local records below are relative to the research evidence directory.

| Scenario | Result | Evidence and scope |
| --- | --- | --- |
| Actual kernel file I/O | Passed | `hdd-gate/file-io-overwrite-v5-runtime-runs/first-record-8x98c0k_/root-independent-runtime-audit.json`: 23 records covering 20 substantive groups, including real HLE/PPC APC paths, ordered flush/cancel, completion ports, mounted-path ownership, overwrite/resize/remount and permission-failure preservation. Normal window close/exit, unchanged seed and no surviving owned processes. Cold restart, power loss and removal stress remain unverified. |
| Native notification preferences | Passed | `hdd-gate/native-preferences-v7-independent-acceptance-v1/acceptance.json`: genuine initial293, four native292/293 cases, attributable2BC persistence receipts, exact raw DWORDs, preserved unknown record and revision chain. Three raw window inventories prove one owned first-launch dialog cancellation, retained main window and normal exit. Actual first native PM4 record observed; pixels and sound are not established. |
| Earlier V6 preference capture | Failed | `hdd-gate/native-preferences-v6-runtime-runs/first-record-6f85kt4b/strict-assessment.json`: individual native preference cases were positive, but no window was pinned and cleanup escalated. This failure remains recorded. |

Native290/298 copies its text, optional image and bounded payload before normal
synchronous return. Allocation also requires a genuine native Task; SYSTEM
process context alone is insufficient. The next private implementation extends
the existing native Schedule/Wait/Close owner for one bounded postboot probe,
with owned arguments retained on uncertainty. Public notification routing stays
closed until actual nonmodal rendering, cue and lifecycle requirements pass.

Achievement persistence currently loses write/count/flush outcomes before
reporting an unlock. The shared publication contract requires source-bound load
provenance, missing/unreadable distinction, staged validation, comparison and
publication under common mutation authority, protected recovery ownership and
truthful published/durable results. A paired title/dashboard retry must survive
partial publication; an in-memory unlocked bit cannot suppress that retry or
authorize a toast. This contract is not an implemented profile repair service.

## Locked product decisions

- This gate includes full local profile creation and the native Avatar Editor
  create/edit/save/reload/render loop, both stock body types, installed local
  items, preview and generated tiles. Use the supplied native avatar services.
- Native UI is primary. ImGui shares backend creation/sign-in/storage operations
  and valid avatar defaults/presets/preview; do not build a second full editor.
- Repair incomplete existing profiles automatically and transactionally, with
  recovery backups. Preserve XUIDs and save ownership. Do not regenerate an
  unreadable identity or substitute an empty database for valid user data.
- Select a suitable remembered/default device automatically when permitted.
  Honor explicit selector requests even with one eligible device. Retire the
  always-show option; native selection and fallback share the same policy.
- Host media references are read-only and the default. Explicit managed-copy
  import is also available. Removing a reference cannot delete the host file.
- Require actual JPEG viewing, MP3/WMA music, WMV video and H.264/AAC MP4 playback,
  with seeking/controls, output and restart. Missing required codec assets are
  prerequisites, not a reason to fabricate installation or playback success.
- Both native and host libraries use semantic app/game type and effective
  license state. A configured unlockable full release must not remain labelled
  as a demo; genuine separate demos remain demos. Listing cannot mutate cvars.
- Group verified product families, including supplied Minecraft variants, into
  one presentation card with variant selection. Preserve separate exact launch,
  save and update identities. Never group solely by display name.
- During the media phase, route legacy cache-based title updates through the
  normal **Install Content** command for games and apps. Follow the cache
  package and guest lookup contracts for format, selected device, Title ID,
  Media ID, base version, and installed update precedence. Use the same space,
  transaction, recovery and catalog notification paths as other installs.
- Prefer genuine embedded XEX/STFS art and retain existing cached covers.
  Network cover downloading is not required.
- Live email/Gold/P2P, managed XNA runtime and unrelated system/network apps
  remain later gates. Shared services required above are in scope now.

## Validation and release

Start evidence lives outside tracked source in
`~/.local/state/xenia-edge-research/evidence/hdd-gate`:
the 302-file starting source archive, unchanged index identity, original-file
audit/as-found snapshot, user-confirmed intervening testing, upstream snapshot,
and subsystem contract evidence. Keep personal identifiers and supplied binaries
outside tracked reports.

Run focused persistence/ABI/transaction tests during implementation, then run
the existing base/network/kernel/VFS/UI executables directly. Runtime acceptance
includes two writable devices; native and fallback creation/selection; repaired
and fresh profiles; multiple users and isolated saves; avatar editing/rendering
across restart; media references/copies and required codecs; both library
surfaces; and Guide/OSK/Home/game-return/input/lifetime regressions. Doritos Crash
Course is the supplied native game avatar consumer; Rotastic and Minecraft also
exercise the shared foundations. Keep MangoHud disabled.

For cache-based updates, establish the base Minecraft XBLA release (TU0),
then independently install and cold-launch each available matching early
revision from the SD card's reported TU1–TU6 set. Record actual package layout,
title, media, base and update versions, the install destination, the update
selected at launch, and the corresponding gameplay or tutorial-world change.
Keep the SD card originals read-only and use disposable internal storage and
saves. Also check a matching app update, wrong-title or wrong-media rejection
at selection, coexistence with a content-directory update, and the outcomes
after duplicate import, cancellation and restart.

#### Cache-style update identity and launch ownership

The internal fixture inventory includes installed `TU_…` names from three
titles and an early Minecraft `default.xexp`. These cases keep loose members
and a 332-byte legacy sidecar. That sidecar has no STFS execution-information
header. The XEX delta still carries the exact source and target versions and
the base signature digest. The installed XNA update has a full STFS sidecar
with package version and base version `0x32000100`. Its delta targets
4.0.21021.0. A package row, its source module and its patched version describe
different identities.

The 17559 Updater path at `0x901028F0` consults
`XamUpdateGetTitleUpdateSizeThreshold` and compares the download size and a
request size limit before branching to destination handling. XAM
`0x816CF868` returns 5 MiB when its non-data-center `PV03` expansion call
fails and zero on its other observed branches. The Updater calls
`XamContentGetDeviceVolumePath` on the selected-volume route. The size
threshold does not establish the placement of an already identified cache
package imported through the emulator.

Stock XAM builds the cache name at `0x81676AF0` and appends the version
at `0x81676E48`. The type 0x0B entry uses the `TU` prefix. The
three numeric fields in `TU_<title>_<key>.<revision>` use the alphabet
`0123456789ABCDEFGHIJKLMNOPQRSTUV` and widths 7, 13 and 13. The key
packs the 32-bit base version above the 32-bit media selector. The
directory scan at `0x816786C8` decodes the revision from the filename
and returns it with the file size. For example, the four verified names
below use the all-media selector zero. A name establishes the cache record
fields, and the payload establishes which base executable can be patched.

| Package evidence | Title ID | Base version | Cache revision |
| --- | --- | --- | --- |
| Installed member from `TU_16L62K7_0000008000000.0000000000182` | `4D530A87` | `00000002` | `00000502` |
| Installed member from `TU_16L626M_000000C000000.00000000000O3` | `4D5308D6` | `00000003` | `00000303` |
| Installed member from `TU_1C422AU_0000104000000.00000000000G1` | `5841095E` | `00000101` | `00000201` |
| Pinned raw Creators Club TU2, `TU_1C4S1UH_200000C000000.0000000G000G3` | `584E07D1` | `20000003` | `20000203` |

The raw Creators Club entry is a `LIVE` STFS installer package
(`000B0000`) whose header identifies media `0EDD6F4F` despite the zero
media selector in its cache name. Its execution and base version fields
both read `20000003`. Three XEX delta members independently identify
source `20000003` and target `20000203`. The packed member SHA-256 is
`1703b6bc75b832b572d05b75d688621f9f6705331a07dcbc0abc73c595053f46`.
The package also contains
`HostLoader.dllp` and a nested `runtime/v2.0/NetCFUserMode.dllp`.
The extraction checked 428 STFS blocks. This gives an intact raw cache
fixture for import and byte retention, alongside three loose legacy fixtures
for compatibility. The Creators Club title is separate from XNA launcher
`584E07D2`.

The native lookup at `0x816CEF28` considers two initial title-relative
candidates before its eligible cache branch. That branch reserves one of
three `0x248`-byte cache descriptors and issues `XamCacheOpenFile`
with flags `0x1000`, type 0x0B, the requested title ID, then media-specific
and all-media keys. It admits the cache result only when its revision is
strictly greater than the base and its size is nonzero. The stock
`XamCacheCloseFile` invalidation path sets file disposition for stale
or empty records. Other failed probes close without invalidation. The
flag-0x1000 path returns the name and retained cache descriptor with an
invalid file handle. The consumer opens the translated package path
separately. Normal close of that descriptor unlinks the cache record
without reopening the package. Explicit invalidation can reopen that
same path to set disposition.

The registered update-volume search follows the eligible cache branch. The
exact successful path is retained while the patch descriptor and
`UPDATE:` are published. Teardown at `0x816CEDA8` clears the patch
descriptor and alias, dismounts the package, and closes the retained cache
descriptor. The cache file survives normal teardown.

For a new legacy import, the native consumer therefore needs the original
STFS package in a persistent system cache source before any per-title
cache exists. The normal installer should prove filename, immutable
header and delta identities together and publish through the managed
volume transaction and reservation. The same records must feed native
cache lookup and the host-assisted title loader. The existing managed
content path still needs to read previously installed loose packages.
The cache key's zero media selector cannot override a different nonzero
Media ID in the actual package header. Normal close releases only its
claim. Managed reset, device removal, failed import and restart need
separate checks against the exact cache record owner.

The existing host input adapter already retains the opened STFS backing.
Use that backing for a streamed import into the managed cache source,
including the package bytes through the STFS hash tables. The content tree
transaction currently admits four-component package directories and a header
sidecar. A flat cache entry needs the same storage reservation, durable
publication and recovery guarantees at its own leaf. The per-title utility
cache owner opens after title-update selection, retires at title exit and
deliberately excludes SYSTEM SysCache. A system cache source must be
available to idle import and prelaunch selection. Source registration and
retirement determine whether pending writes may publish and whether retained
readers may continue. An index can be rebuilt from verified flat entries.
Do filename and payload admission on import or when opening a candidate,
so steady-state guest I/O does not repeatedly scan or hash the cache.

The private evidence directory `v86-cache-title-update-contract` contains
the pinned XAM instruction extracts, the seven internal patch member
digests and `stock-cache-name-and-member-proof.json` for the raw package.

The shared cache name decoder passes 50 assertions across three isolated
cases, including stock examples, ASCII case folding, both Media ID roles,
and overflow rejection. Release syntax checks also passed for the importer,
loader and contradiction-test follow-up. The preceding Release candidate
retains its original source fingerprint through its own test and replay.

The flat-file publisher now streams from the same retained handle used
for STFS validation, using the managed storage guard for each write. It
checks the input generation before rename, uses the stage's actual file
lease during a case-insensitive no-replace publication, and reports
publication separately from the directory durability barrier. An interrupted
stage has a name outside the stock cache lookup grammar. Allocation or
source failures leave the final filename absent. Recovery and retirement
of those stages still need their registered cache owner.

The focused publisher test passed 62 assertions for exact bytes and
reopen, duplicate import, early cancellation, changed input, and
insufficient space. The separate stock fixture probe opened the actual
Creators Club package through Xenia's STFS reader, resolved the main and
nested runtime patches, published using the same open handle, and verified
the reopened file and original against the pinned SHA-256. This qualifies
the packed-file publication step. The normal installer route, native
`XamCacheOpenFile` and reusing this file at guest title launch still need
runtime evidence.

The integrated Release linked with the cache name binding and packed-file
publisher. The direct filter `[legacy_cache],[host_import][title_update]`
passed six cases with 157 assertions on protected internal storage. That
suite includes the normal installer's rejection of contradictory title
metadata and the independent cache file publisher.

The shared loader now prepares candidates against their actual registered
backing before publishing `UPDATE:`. It checks package Media ID when the
header supplies it, the delta's source and target versions, and the base XEX
signature digest. Kernel selection prefers an exact base signature, then
the highest applicable target version, with stable device and filename
ordering for ties. This is the current emulator policy pending confirmation
of the stock precedence. DLLs loaded later use the selected title-owned
device and its disc directory. A failed patch returns an NT failure before
the loader resumes the affected executable.

The normal installer currently publishes these STFS inputs through the
existing content transaction. The focused restart fixture uses a cache-style
filename to exercise that path, private preparation, alias contention and
close. Cold native cache installation, the stock lookup and invalidation
paths, and Minecraft TU0–TU6 gameplay remain unverified. The Minecraft
acceptance needs internally available copies of the matching raw fixtures.

Maintain the absolute 20 GiB free-space floor and budget peak build/import/
backup/packaging space. Never rerun completed retention appliers. Original data
and the previous Guide release remain recoverable. Only a new, measured
retention record may reclaim reproducible research duplicates.

Before closure, recheck upstream against both the Guide snapshot and current
fork, account for included/equivalent/deferred/excluded changes, and test the
actual Linux AppImage using fresh and copied state. Deliver AppImage/source.zip
checksums, exact
source/build/dependency/configuration provenance, release notes, repair/recovery
instructions, logs and a controller checklist. Public GitHub release preparation
follows accepted local artifacts; this remains an independent fork. macOS
execution remains unverified. No mandatory scenario may become a pass because a
build or package succeeds.

## Earlier engineering evidence (V24), 2026-11-15

The combined gate remains **OPEN**. There is no new intermediate AppImage;
V62 remains the prerelease. These results qualify the current engineering
source only. They do not establish native avatar, media or final release
acceptance.

The V24 six-target Release build and all fifteen direct test runs passed.
The five base/network/kernel/VFS/UI executables passed 1,700 cases and
99,253 assertions. Ten additional installed-resource and ownership runs
also passed. A separate focused run passed all 19 selected-media cases (688
assertions), the supplied seven-package library case (464 assertions), and the
genuine installed Ghosts catalog case (35 assertions). Source, configuration,
products, protected files and fixture manifest remained unchanged through their
respective audits. Current application SHA256:
`29a066a02ec5c1a280c3b1fb31eba2cf0401609f7d3843644f35d2acd0d61743`.

V24 corrects a real private-metadata contract mismatch: media-reference writes
and deletion now use a friend-only publisher lane restricted to media digest
leaves in an actual retained flat private policy. Ordinary private-target
publication remains denied. This reuses the shared real stages, old-byte backups,
compare-and-publish/delete, directory barriers and space admission. Reused
ProtectFlat views, opaque future bytes, malformed data preservation,
cancellation, missing inputs, read-only mutation denial and unchanged host
originals receive direct coverage. The preceding V23 run's five failures remain
preserved; they were not relabeled as passes.

The supplied-package test also covers real metadata/art decoding and host
library restart. Minecraft's configured full license is reflected in its shared
presentation descriptor; physical standalone GameDemo content remains a trial.
Neither offline metadata nor direct tests prove the native library UI, actual
game entitlement, media browsing/playback or native avatar rendering. Cached
older compiler objects remain in this engineering build; a fresh build with
the current toolchain is required for the stable gate release.

V19 adds bounded, optional avatar outcome/denial tracing using the existing
UI diagnostic sampler. It preserves caller results and records only numeric
metadata after local owner locks are released. These observations do not
establish native completion, buffer validity or rendering.

Evidence paths below are relative to the private research evidence directory.

| Scenario | Result | Scope and first remaining blocker |
| --- | --- | --- |
| Ghosts install disc and HDD write | Passed on the earlier V7 application | Physical-controller sign-in blocked underlying game input, automatic HDD selection worked, and the installer reached Insert Disc 1. The installed 2,099,101,696-byte package matched its disc member byte for byte. Current guest restart/readback has not been exercised. See `hdd-gate/root-ghosts-read-admission-runtime-20261115-v1/result.json` and `hdd-gate/root-ghosts-installed-package-readback-20261115-v2/result.json`. The profile picker was still the host fallback. |
| Ghosts disc-installed content in the reconstructed catalog | Passed in the V16 opt-in integration test | The QA package is the original install disc's **Installed Content**. Title/type enumeration and catalog-location APIs retain its exact identity. Reconstructing the manager rejects the old row and rediscovers the same package with read-only authority. All 35 assertions passed, with package identity, size and modification time preserved. Guest restart, the game info tab and separate downloadable add-ons still require runtime evidence. See `hdd-gate/root-integrated-hdd-engineering-20261115-v16-genuine-ghosts-catalog/genuine-ghosts-catalog-summary.json`. |
| Folder device registration and isolation | Passed in direct tests | An authenticated public namespace ancestor is distinguished from private metadata. Tests exercise actual VFS writes, flush/read, private and raw namespace denial, foreign namespace refusal, physical rename and device identity after restart. Native two-device selector/removal acceptance remains open. |
| Shared profile settings reader | Passed in direct tests | Explicit XUID reads and enumeration share validated Account/GPD observations. Exact mounted-device identity survives normalized keys; sign-out, busy-handle retry, retirement, retained rows and same-root Kernel restart are covered. Native account adoption and the complete create/repair/editor flow remain open. |
| Native avatar engine and resource cleanup | Blocked by native execution prerequisites | The coherent F2/F3 owner is integrated and compiled; eight real memory-backing/contract cases pass. It retains original callers, native Tasks, callbacks, source devices and cleanup ownership. A complete isolated plan is prepared but unselected. Actual native control Tasks, genuine client callbacks, asset buffers, event/poller reuse, failed-start shutdown and rendering remain unexecuted. Animation, MiniCreator and Editor extensions remain open. |
| Native media source/query services | Selected-source producer passed direct tests; native prerequisites remain open | All 19 corrected cases passed against actual filesystem/VFS/source services. Read-only references, identity persistence, replacement/removal and private metadata publication are covered. Genuine native objects, cursor retirement, source attachment, import UI and player remain separate unfinished consumers. |
| JPEG, MP3, WMA, WMV and H.264/AAC MP4 | Untested for actual viewing/playback | Genuine ExtraAV codec modules are present and hash-verified. Their presence is not playback evidence. All required formats, seeking, Guide handoff, missing sources and restart remain mandatory. |

The V24 build and complete regression records are in
`hdd-gate/root-integrated-hdd-engineering-20261115-v24-private-media-publication/`.
The corrected selected-source and both genuine-package runs are in
`hdd-gate/root-selected-media-verification-focus-20261115-v2/`.
The V23 failed focused run remains in
`hdd-gate/root-selected-media-verification-focus-20261115-v1/`.
The interim upstream review at c628a23d is in
`hdd-gate/upstream-interim-20261115-v1/`; per-product logical cache adaptations
remain required and the certificate-only verifier was excluded as written.
A final current-head review remains mandatory before closure.
The V18 focused records are in
`hdd-gate/root-native-avatar-verification-focus-20261115-v1/`.
The preceding V17 build's single x64 label-reference error, cleanup and unchanged
audits are preserved. Its reviewed two-file correction also moves A64's epilog
label allocation ahead of guards that use it; A64 execution remains unverified.
The current media contract audit is
`hdd-gate/media-system-contract-readonly-v1/REPORT.md`. Static native queries
remain distinct from runtime passes; incomplete callback or provider proofs
must not enable a native route.

Isolated avatar inputs and the controller/lifetime checklist are in
`hdd-gate/root-native-avatar-runtime-inputs-20261115-v1/`. Only six QA profile
metadata files were copied (24,303 bytes). The supplied DCC package was hashed
in place; its observed header identifies title 58410A71, media 261A2859 and
version 0.0.0.2. No emulator was launched. The existing eight small media
fixtures also retain their original hashes; see
`hdd-gate/root-existing-media-fixture-readback-20261115-v1/result.json`.
Neither input preparation nor host codec probes count as guest playback.

Before release, also complete native account/device/profile UI and Xbox Home,
profile repair and four-slot/save isolation, real Avatar Editor and Doritos
Crash Course consumers, both libraries and entitlement/artwork checks, the
remaining storage/recovery cases, fresh-toolchain testing, latest upstream
accounting, and fresh/copied-state testing of the finished AppImage itself.

The genuine-package test is hidden from ordinary unit runs and requires an
explicit `XENIA_TEST_GHOSTS_CONTENT_ROOT` pointing at the isolated install's
Content directory. Run `xenia-kernel-tests "[genuine_ghosts_catalog]"`; a missing
fixture fails the explicit test. It neither copies the supplied package into
the repository nor grants managed or write authority to that directory.

## Current qualified engineering source (V26), 2026-11-15

The native profile/media source integration and its three dependency-only
corrections now build successfully. All fifteen required direct runs passed.
The five core executables passed 1,743 cases and 101,500 assertions:

| Executable | Cases | Assertions |
| --- | ---: | ---: |
| Base | 290 | 25,498 |
| Network | 125 | 11,212 |
| Kernel | 1,089 | 52,339 |
| VFS | 115 | 7,622 |
| UI | 124 | 4,829 |

The focused selected-media run passed 22 cases / 823 assertions, retaining the
original 19 plus three actual operation/admission lifetime cases. Its first
wrapper expected the old case count; the immutable successful executable run
was retained and the expectation corrected without rerunning it. The seven
supplied packages passed 464 assertions in one case; installed Ghosts content
passed 35 assertions in one case. Source, configuration, products, protected
files and fixture audits stayed unchanged throughout qualification.

Records: `hdd-gate/root-v26-engineering-qualification-20261115-v1/result.json`,
`hdd-gate/root-integrated-hdd-engineering-20261115-v26-native-dependency-correction/`
and `hdd-gate/root-native-identity-media-focus-20261115-v2/`.
The V25 compiler failure and dependency corrections remain preserved.
The qualified application ELF SHA256 is
`a14e05b52a298359563bb50dddb5508e5479625c0abdd81193549c4fddef49c1`.
This incremental engineering build still contains older Clang objects; the
stable gate requires a fresh build with the current toolchain.

The next coherent source cohort adds the reviewed per-product cache engine,
three folder-backed roles and logical table, installed-device/launch lifetime
joins, ordinary transactional library/cache writes, retained legacy metadata
and artwork, source-bound model updates and removal tombstones, and shared
native-path NUL rejection. At this report update that cohort is source-reviewed
only: it has not been compiled or tested. Its added native-floor test must run
alone in a separate process. Cache unknown-XNA identity, native utility/SysCache
request families and genuine failed-launch behavior remain explicit gaps.

Native profile/renderer ownership tests and real custom counted-Kernel
primitives do not establish native avatar initialization, real models, Editor,
MiniCreator, DCC consumption, native account/device UI or actual media playback.
The isolated combined profile/avatar plan remains unselected. The exact Flash
Dashboard static route uses a separate FA7002B source-list request before the
24E/24F/7001C cursor path; current ordinary TITLE routing and the source-list
consumer still require actual runtime witnesses and coherent implementation.
The supplied Sysext Dashboard differs from that mapped Flash image. See
`hdd-gate/native-dash-media-consumer-route-readonly-v1/report.json`.

No checkpoint or AppImage was made. V62 remains the prerelease. The combined
HDD gate stays open until its mandatory runtime, migration, media, profile,
avatar and release scenarios pass; macOS execution remains unverified.


## Current engineering baseline and native startup failure, 2026-11-15

V29 supersedes the V26 engineering baseline above. It includes the cache,
library metadata and native-path corrections, plus two corrections exposed by
real V27/V28 qualification failures. All fifteen direct runs and four focused
runs passed. The five core executables passed 1,781 cases / 104,119 assertions:
base 313 / 27,173; network 125 / 11,212; kernel 1,098 / 53,170; VFS 121 / 7,735;
UI 124 / 4,829. The hidden native-filesystem floor case ran alone, last, in a
separate process. All cleanup, source/configuration/product, protected-file
and fixture audits passed. The failed V27/V28 runs remain preserved.

Evidence: `hdd-gate/root-v29-engineering-qualification-20261115-v1/result.json`.
Application ELF SHA256:
`6490df857b3124d2b211dcb60a628cec1741ea8d8b08dd2626f70c494b84549d`.
This remains an incremental mixed-Clang engineering build, not a release.

The first actual combined native profile/avatar launch failed with C0000001.
The exact native input auxiliary initializer at 816F44D0 returned 80004004;
startup stopped at function 4/5, before DCC and avatar initialization. The new
identity owner had no registered receipt for that legitimate bootstrap call.
The missing update-file probes in the same log have not been established as
its cause. The user closed the window; OS cleanup completed without timeout
or termination signals, but exit 1 does not prove healthy native shutdown.
All 174 supplied system files and the DCC package retained their original
hashes. Only copied QA metadata was writable. Evidence:
`hdd-gate/root-native-avatar-first-runtime-observation-20261115-v1/result.json`.

The corrective source cohort admits only that exact once-only bootstrap call
and verifies its four actual Task publications. Physical task allocations keep
their original source and birth across repeated callbacks. Finite sign-in/UI
and settings reads retain a separate read generation; only genuine joined
publication advances it. Typed raw-instruction and import evidence takes
precedence over a decompiler simplification of the optional device-stats loop.
Ordinary virtual input returns opaque zero and performs one sweep; the generic
nonzero case has no proven cancellation or drain contract.

The shared stop path distinguishes strict native drain from exact retained
ownership through actual CPU/IO/GPU stop. Entered startup calls, unreturned
executor/deleter host frames and active native modal waits remain conservative
failures. Retained ownership never supplies native Complete, Wait, Close or
free success. Callback admission seals before the bootstrap host join while
physical polling/output remains available to genuine native cleanup. Stopped
heap holders and exact old registry entries release resources only at their
factual lifecycle boundary. Unknown modal Task descendants still block profile
publication; their callback/return closure is a separate prerequisite.

At this source-cohort preparation the correction is uncompiled and untested.
Fresh build/direct qualification and another isolated actual native launch
are required. No avatar rendering, editor flow, media playback or complete
native account/device selection has passed because of this static work.
The combined HDD gate remains open; no new checkpoint or AppImage is produced.

The nullable dispatcher-domain change also covers every storage consumer.
A separate pre-existing storage lifecycle gap remains: an escaped shared
NativeContentStorageDriver can keep its old Kernel pointer and guest-path
allocations after the service drops it. Actual stopped retirement, exact
registry withdrawal and safe escaped-holder destruction need their own
coherent correction and acceptance before gate closure; these four null-safe
snapshot changes do not close that boundary.


## V31 qualification and frontend startup blocker, 2026-11-15

The combined input/identity and shared-stop source cohort was integrated.
V30 exposed two invalid object_ref comparisons at compile time. The exact
underlying-thread pointer comparisons were corrected without changing strong
ownership; the failed build and its after-audits remain preserved. V31 then
built successfully. All fifteen direct and four focused runs passed with
complete cleanup and unchanged source/configuration/products/protected inputs
and fixtures. Core totals: 1,791 cases / 104,237 assertions (base 313 / 27,173;
network 125 / 11,212; kernel 1,108 / 53,288; VFS 121 / 7,735; UI 124 / 4,829).
The ten new cases passed. The native filesystem floor ran alone, last.
Evidence: `hdd-gate/root-v31-engineering-qualification-20261115-v1/result.json`.
ELF SHA256:
`04c3e1c660ba72f15d31de9d9bb30e75a466e394d46bad941b88e794db56108d`.

The actual isolated native retry still failed to launch, as the user confirmed.
It progressed beyond the earlier auxiliary abort, then native-system-fe-init
at 816BDE90 returned 80004004. The frontend saves the SysApp initializer's
result before loading hud.xex, so the later HUD load does not identify the
first failure. The fixed fifteen-entry initializer dispatch and the saved raw
code narrow the producer, but the first rejecting guard remains unobserved.
The final target result is C0000001 after the shared/receiver prerequisite
timeout. The run closed after 26.68 seconds with exit 1, no signals and complete
OS cleanup. This does not prove healthy native drain. Evidence:
`hdd-gate/root-native-avatar-v31-runtime-observation-20261115-v1/result.json`.
All 174 original system files, DCC and original QA seed retained their hashes;
one copied QA GPD changed. No avatar model/render/editor or game pass follows.
A prelaunch attempt was refused before Xenia started because the unused QA
root was 0755; only that isolated directory mode was corrected to 0700.

The next source cohort adds advisory owner-local first-loss and first-denial
records. Native capture uses preallocated scalar storage without locks,
allocation or logging. The exact Bootstrap host phase reports the saved line,
entry and registers before cleanup PPC; source/ELF identity binds the line.
No-cell prebound fast paths remain explicitly outside this diagnostic. It
changes no admission, native return, completion, readiness or ownership rule.

The same cohort addresses the previously recorded escaped-storage boundary:
strict source/callback drain and the factual Service stop boundary precede
in-place configuration/path-resource retirement and exact registry withdrawal.
An additional real host-resource lifecycle test covers counted-tail refusal,
known host path allocation/release, actual OS/IO joins and inert escaped
metadata. It does not fabricate native Driver installation or GPU readiness.
At source preparation this cohort and its new test are uncompiled/unrun;
actual native and release acceptance remain open.

Fresh current DCC evidence binds its stored default.xex SHA256
`6c4fa5a12ef2ad51db4809d5d654b487300a1ace06c2cdf6cb14258fd273dfc1`
to the supplied package, with all 1,099 data leaves verified. Import record
addresses match the historical census; exact current avatar ordinals inside
the AES/LZX image remain unverified. No extracted package copy was made.
No checkpoint/AppImage is created; the combined gate remains incomplete.


## V32 qualification and coordinator diagnostic correction

V32 built and all nineteen direct/focused processes passed, including the
new real host storage lifetime case. Core totals are 1,792 cases / 104,281
assertions; kernel is 1,109 / 53,332. The other four core totals match V31.
All cleanup/source/configuration/product/protected/fixture audits passed.
ELF SHA256: `593a1b3d4f1f8c04d332a563ffa27e16547fbadaf5616663920a1d4e881a07c9`.
Evidence: `hdd-gate/root-v32-engineering-qualification-20261115-v1/result.json`.

The next actual native run still returned C0000001 after frontend 816BDE90
returned 80004004 and readiness timed out. It closed after 24.25 seconds,
exit 1, no signals, complete OS cleanup. The Bootstrap diagnostic did not
emit. That absence cannot distinguish an unreachable host turn from an empty
capture and does not identify the first rejecting guard. All original system
files, DCC and QA seed bytes, and qualified R source/configuration/products
remain exact. Evidence:
`hdd-gate/root-native-avatar-v32-runtime-observation-20261115-v1/result.json`.

The source-only successor adds an external-coordinator report at the existing
pre-title failure path. It validates the exact current Service/Kernel, keeps
strong owners while metadata locks are released, then explicitly reports
owner presence and empty/writing/complete scalar capture state. Original
capture sites and Bootstrap reporting remain unchanged; native admissions,
results and BeginStop behavior remain unchanged. This successor is uncompiled
at source preparation. First native refusal and gate acceptance remain open.


## V33 first observed listener ABI failure and coherent correction

V33 built and all nineteen qualification runs passed (1,792 core cases /
104,281 assertions), with clean source/configuration/products/protected-file
and fixture audits. ELF SHA256:
`2ee6f66997f16e81d6b0eb59642b77ab62d6171481110e35b1a2c4ae71383300`.
Evidence: `hdd-gate/root-v33-engineering-qualification-20261115-v1/result.json`.

The actual forced coordinator snapshot captured the first rejection at
native listener registration 816A8498, caller 816A8BE0, owner source line 2088:
r3=FFFFFFFF81A821FC, r4=300B1018. The guard rejects a valid sign-extended
DWORD. The authenticated native ABI also shows manager r3 / listener r4;
using r3 as a counted listener would independently fail the next check.
The run closed after 22.89 seconds, exit 1, no signals and complete OS cleanup.
Original system174/DCC/QA seed and the qualified source/configuration/products
remained exact. Native launch and graceful native drain did not pass.
Evidence: `hdd-gate/root-native-avatar-v33-runtime-observation-20261115-v1/result.json`.

The coherent source correction covers the whole quartet: register takes
manager r3 and listener r4; destruction takes listener r3; broadcast takes
DWORD event r3 and opaque DWORD data r4; GetNext takes HANDLE r3, filter r4,
ID output r5 and optional data output r6. Canonical normalization is metadata
only, never a valid-call register rewrite. GetNext binds a body only after the
actual counted ObReference succeeds, then releases its reference through the
real paired ObDereference. Exact final-reference nested destruction and real
failed-initialization cleanup before registration remain distinct from native
registration, queue retirement and own return. Observer frame tails block
stopped retirement until all local owning holders actually unwind.

Six existing code/test paths and five new regression cases are source-reviewed
only at this preparation; fresh compilation, direct checks and the same native
startup scenario remain required. No new translation unit or CMake change is
needed. Admission, references and cleanup are not fabricated from metadata.
The retained V33 loader trace separately binds all nine current DCC parsed
avatar ordinals to the supplied package and exact loader source; this proves
imports, not avatar initialization or rendering. No AppImage/checkpoint is
created and the combined gate remains open.


## V34 listener qualification and child-module ownership boundary

V34 built and all nineteen qualification processes passed: 1,797 core cases /
104,386 assertions, including five new listener ABI/lifetime regressions.
Source, configuration, products, protected files, fixtures and process cleanup
checks passed. ELF SHA256:
`a83738c6dfadbf4f0ff493a6f1942221d880921838e383ab8d2d1c6c63ee17a5`.
Evidence: `hdd-gate/root-v34-engineering-qualification-20261115-v1/result.json`.

The actual startup cleared the prior listener registration ABI rejection.
Its first observed rejection moved to XamTaskSchedule 816BA440, caller
91246948, callback FFFFFFFF91246770. The installed Xam.Community.xex loads at
91240000 and owns this caller/callback; the callback is outside the six known
profile callbacks. The old root-only caller check runs before task relevance
classification, incorrectly claiming this ordinary child-module call. The
frontend returned 8007139F and the target still failed with C0000001. The run
closed after 21.35 seconds with exit 1, no signals and complete OS cleanup;
healthy native drain remains unproved. Original system174, DCC and QA seed
hashes and qualified source/configuration/products/protected bytes stayed exact.
Evidence: `hdd-gate/root-native-avatar-v34-runtime-observation-20261115-v1/result.json`.

The source successor establishes task claim scope before owned admission.
Ordinary transport uses neutral records solely to route exact native returns;
it receives no profile source, read ticket, task authority or readiness.
Active unknown frames still prevent retained-stop acceptance. Genuine owned
child calls retain the existing exact current-domain module execution lease,
recheck it on their own return and revoke it in place only after actual stop.
The verified slow listener quartet shares that caller proof; fast queue cuts,
counted-body bindings, sources and paired reference/destruction gates remain
unchanged. Incoming profile callback binding cannot hide behind an existing
execution-only allocation, and ordinary destructor/free nesting cannot claim
an owned task merely because a neutral routing marker exists.

This is source preparation, not a successful native launch or avatar test.
Fresh compilation and direct qualification precede the same isolated runtime
scenario. No checkpoint/AppImage is created; the combined gate remains open.


## V35 qualification and common continuation claim regression

V35 built and all nineteen qualification processes passed, including the
three new Task scope cases. Core totals are 1,800 cases / 104,459 assertions;
kernel is 1,117 / 53,510. All process cleanup, source/configuration/product,
protected-file and fixture checks passed. ELF SHA256:
`ff03d8f72e1e42813bb2372855ba051bba101e76834f6ea067d0d962da1917b2`.
Evidence: `hdd-gate/root-v35-engineering-qualification-20261115-v1/result.json`.

The actual native run failed earlier than V34, at the first common STARTUP
continuation's callback publication: 816B9BB8, caller 816BA4D8,
r3=401E6B00, r4=81696558, r5=10000, r6=1. Source line 2254 rejects the
incoming known callback because Schedule was deliberately classified neutral
when there was no profile-specific Expected. The common continuation service
already owns an actual Invocation, Admission and registry entry for this
STARTUP call. Callback address 81696558 is shared by startup, diagnostic,
media and profile continuations; its address alone cannot classify ownership.
The newly added claim check therefore regressed this existing ingress.
The prior Community caller correction is not runtime-verified by this run.

The target reported C0000001. The bounded supervisor stopped the failed run
after 125.19 seconds; it returned 143, recorded termination/cleanup signals
including SIGKILL, and reported no remaining live/unverified processes.
The underlying exit code was unavailable and leader_reaped was false.
This is failed bounded cleanup evidence, not graceful native shutdown.
An owned-window close was refused because focus escaped the test window;
a later activation was refused after process disappearance. Neither request
establishes successful UI closure. All original system174, DCC and original
six seed files, qualified source/configuration/products and protected files
retained their hashes. Only the copied QA GPD changed.
Evidence: `hdd-gate/root-native-avatar-v35-runtime-observation-20261115-v1/result.json`.

The next contract correction must connect the existing exact common
continuation receipt to the entire native Task transport and callback
lifetime. Actual bootstrap thread, domain/catalog, ticket, output and call
arguments precede Schedule; handle/allocation identity comes from native
output. A generic continuation must not acquire profile read, commit or
readiness authority by sharing a callback address. Existing identity observers
and the separate F44D0 executor receipt remain distinct. Source review,
fresh compilation and actual runtime acceptance are still required.
No intermediate checkpoint/AppImage is created; the combined gate stays open.

The continuation ABI applies to both generic and typed profile calls. Tickets
such as 10001 are valid opaque DWORDs, not aligned guest payload pointers.
The typed profile route must preserve its exact Expected/job/source and callback
read scope while using that ABI; other profile payload pointer checks remain.
The source successor covers this distinction and failure cleanup before the
outer Schedule return. New tests are metadata/contract tests; actual native
allocation, callback execution, rendering and healthy shutdown remain unverified.


## V36 qualification and resident F3/frontend startup contract

V36 built and all nineteen qualification processes passed: 1,803 core cases /
104,977 assertions, including three continuation contract cases. The kernel
suite passed 1,120 / 54,028. Source/configuration/products/protected files,
fixtures and process cleanup checks passed. ELF SHA256:
`ab95c34a84fe49428254e51e6b8ea83c74aa7d1d1d77f74ad948f34002331a9c`.
Evidence: `hdd-gate/root-v36-engineering-qualification-20261115-v1/result.json`.

The actual run cleared the prior initial shared-publication rejection and
loaded Xam.Community. It still failed frontend initialization after five of
ten functions, returning 8007139F and finally C0000001. The run closed after
16.64 seconds with exit 1, no signals and complete OS cleanup. All original
system174/DCC/seed6 bytes and qualified source/configuration/products/protected
files retained their hashes; only the copied QA GPD changed. Native avatar,
media and healthy native drain remain unverified. Evidence:
`hdd-gate/root-native-avatar-v36-runtime-observation-20261115-v1/result.json`.

The captured profile-owner refusal at source line 2348 (Close body 816B7490,
sentinel caller, task401E6B00) is secondary. InitializeFrontend closes new
allocation admission immediately after frontend failure, then verifies/releases
its retained current Task. ReadFrame requires allocation.IsAccepting even on
this existing-resource cleanup. That deterministic ordering explains a later
cleanup refusal, not the preceding frontend result. Raw context/PCR/domain
values at that refusal were not captured.

Earlier actual log events 2472/2473 show Avatar ingress denying shared setup
816BCC38 and load816BCD08 with8007139F, before HUD load and frontend return.
The avatar filter claims only F2/F3 descriptors; the fixed native frontend
initialization loop skips F2 and includes unsuppressed F3. This derives a
resident F3 ownership/order conflict from native code and actual events.
Descriptor/LR/row were not recorded dynamically, so nested initializer paths
are not excluded by those events alone. The correction must join the actual
frontend parent, exact native row/callsite, Task, inputs and original returns.
A global descriptor exemption would not establish those facts.

Storage/source/index already run before frontend initialization. The later
queued content lookup/open uses frontend transport and cannot simply be moved
before its producer. Native F3's 80000004 init path initializes a read/write
lock through81982088 and ExInitializeReadWriteLock; this path does not consume
avatar packages, profile data, geometry or asset arenas. Resident init ownership
can therefore be separate from later package/request readiness. Later actual
lookup/open and avatar source checks must remain mandatory; initialization
must be observed once without replaying descriptor setup/load in a later phase.

Existing Task release also needs a real native entry/own-return/reference-count
receipt. PolicyAny or an executed guest call alone can accept a guard's abort
value without releasing the acquired reference. New-allocation admission and
retained-resource lifetime must stay distinct, with exact generation/caller
proof, truthful failure retention, no automatic retry, and real stop/tail joins.
The source successor is still private at this preparation. No intermediate
checkpoint/AppImage is created; the combined HDD gate remains open.

The private combined successor includes two disjoint six-path components.
Avatar callbacks distinguish raw native context Task bodies from GetCurrentTask
AddRef handles tagged body|1; comparison normalization never rewrites registers
or creates references. All relevant acquired Avatar reference releases consume
the same native-close receipt. Exact retained F2/F3 Control.schedule witnesses
permit execution-only allocation observation on real TITLE/SYSTEM contexts;
stopping permits only actual unload while allocation remains open. The real
allocation output supplies generation. Known foreign TITLE lifetime operations
remain distinct from profile/read/source authority. Opaque proof holders are
revoked in place only after actual stop, including escaped aliases.

Three Avatar contract cases and four Task lifetime/receipt cases are authored
but unrun at source preparation. The existing 55-call plan remains unchanged;
later avatar roles report adopted native FE receipts with executed_now=0,
not duplicate PPC execution. Final source review, fresh guarded build, direct
checks and actual runtime acceptance remain required for this whole cohort.


## V37 compiler correction before runtime qualification

The combined twelve-code-path cohort was applied with its reviewed report.
The guarded V37 build planned31 commands and failed after93.91 seconds.
The new Avatar header incorrectly forward-declared PPCContext as a struct,
conflicting with the canonical typedef of aligned PPCContext_s. CPU and kernel
compilation reported the same root error. Source/configuration/protected-file
and process-cleanup audits passed. No completed build pin, tests, extras or
native run follows from V37; partial objects are not qualification evidence.

The narrow successor includes xenia/cpu/ppc/ppc_context.h directly and removes
that incorrect declaration. The canonical header has no Avatar dependency;
the exact twelve-path scan found no second matching declaration. There is no
runtime behavior change or new translation unit. Fresh compilation, the direct
qualification processes and native acceptance remain required. The previously
reviewed cohort's source GREEN is qualified by this compiler finding. No
checkpoint/AppImage is produced.


## V38 qualification failure and selected-source fixture staging

The corrected V38 build passed (17 commands /88.31 seconds). All fifteen
direct processes ran with complete cleanup. Fourteen passed. Kernel had
1,126 passing cases and one failed case, with54,212 passing assertions and
one failure. All seven new native-lifecycle cases passed. The failure was
content_source_test.cc1051 captured_a=false in the existing concurrent
selected-source publication test. No extras or native run was qualified.
Source/configuration/products/protected-file audits remained unchanged.

That test assumed two concurrent preparations necessarily reach a later
barrier. Native selected-file admission intentionally uses nonwaiting
HostStorageSpace::TryBegin on their shared filesystem and can refuse one
preparation with busy before its checkpoint. The actual internal errno/site
was not captured in V38; this is a source-proven invalid fixture assumption,
not a runtime claim that a specific TryBegin was observed. Increasing the
wait cannot revive a worker that already returned.

The fixture successor starts A and waits its real prepared checkpoint before
starting B; both then wait for the same release and compete concurrently at
final publication. All duplicate-device identity, VFS, exactly-one-publication
and cleanup-before-assertion checks remain. Production behavior, timeout and
registration outcome rules are unchanged. Fresh build/direct qualification
and actual native acceptance remain required; no checkpoint/AppImage exists.


## V39 qualification and observed frontend/F3 startup

V39 built (two commands /25.99 seconds) and all nineteen qualification
processes passed, including the staged selected-source publication test.
Core totals:1,810 cases /105,172 assertions; kernel1,127 /54,223. The four
focused fixture processes passed, with the native filesystem-floor case
last and alone. Source/configuration/products/protected files, fixtures and
all process cleanup checks passed. ELF SHA256:
`360ad4011b6a196dc9dd8ad0b4f5079c2979185d011ef7f870a9d9a46ca0807f`.
Evidence: `hdd-gate/root-v39-engineering-qualification-20261115-v1/result.json`.

The actual native run records frontend_resident_observed with result0,
resident_loaded1 and fe_call_succeeded1. It separately records both deferred
F3 roles adopting those original Task/SP/LR receipts with executed_now0; the
actual load returned0. This proves the prior frontend/F3 initialization
frontier advanced without replaying descriptor setup/load or synthesizing
asset readiness. Title heap and preference readback also progressed.

The target still failedC0000001 with native owned-bootstrap progress/cleanup
uncertainty. The first owner loss is source line3098, which combines an exact
return mismatch, sticky Task-ledger loss and wake loss without identifying
which operation or condition first failed. Its atomic capture is printed
later, so it may predate the observed FE/adoption reports on another worker.
The later Close denial2514 occurs after owner uncertainty and has LR816B8104,
source-authenticated to the native B80C8 borrowed getter's internal release.
It is not evidence for a new Close-first fix. Nearby undefined kernel calls
and HDD-root access refusals are observed but not uniquely causal.

The run reached its bounded supervisor stop after125.31 seconds, returned143,
with underlying exit unavailable and termination/cleanup signals recorded.
No live/unverified survivors remained; healthy native drain was not proved.
Root's later targeted stop check found the process already closed and sent
no signal. Original system174/DCC/seed6 and qualified source/configuration/
products/protected bytes remained exact; only the copied QA GPD changed.
Evidence: `hdd-gate/root-native-avatar-v39-runtime-observation-20261115-v1/result.json`.

The next cohort is diagnostic only: preallocated first failed-return metadata
and first Task/wake loss provenance, armed from owner creation. Safe existing
Bootstrap/coordinator turns emit the scalars; capture must not allocate, log
or introduce locks under native/global critical regions. Native admission,
return values, source/read/ready/stop behavior remain unchanged. This will
identify the first actual broken invariant before a functional correction.
No checkpoint/AppImage is produced; combined gate acceptance remains open.

The frozen diagnostic cohort covers every existing ObserveReturn owner-loss
cut. Full metadata capture stays under the existing State mutex; unlocked
frame/exception cuts explicitly record partial scalars. A one-writer0/1/2
publication permits safe host reporters to read only complete payloads.
Tasks57/Wake13 existing loss sites retain their first method/line provenance;
two focused tests check that later errors cannot overwrite the first failure.
All prior24 task/wake cases remain. No new translation units, readiness,
admission, return-value or lifecycle behavior changes are introduced.
Source review is distinct from the still-required build, tests and actual
native run. Freeze: `native-profile-first-return-diagnostic-private-v1`.


## V40 startup observation and first-failure publication contract

The diagnostic-only V40 build and all19 qualification processes passed.
Core totals are1,812 cases/105,205 assertions, including both added first-
failure preservation cases. ELF SHA256:
`08da954d07a4f668cf458cc9a8753de30e7ac620729c7f32a797f9e5e88b4418`.
Evidence: `hdd-gate/root-v40-engineering-qualification-20261115-v1/result.json`.

Its actual isolated run again observed FE/F3 initialization and adoption of
both original receipts. This run did not reproduce V39's own-return loss:
both safe-host reports had loss0 and return payload state0. The first denial
was the already-stopping listener cutoff at owner line2630, from81A3F890.
The coordinator reported its combined transport/backend/startup-stop branch,
which does not distinguish the individual predicates; the12s deadline error
was absent. These observations do not establish a GPU or transport fault.
The run reached bounded125.15s/143 termination with signals, no live or
unverified survivors, and no proof of healthy native drain. Original
system174/DCC/seed6 and qualified source/config/products/protected bytes were
unchanged. Only the isolated QA GPD changed.
Evidence: `hdd-gate/root-native-avatar-v40-runtime-observation-20261115-v1/result.json`.

Source review found a concrete first-cause publication gap: Bootstrap's
fail(text) calls stop_owned_on_bootstrap, which sets stopping and begins
identity cleanup, before Poison(text) publishes the original failure text.
Cleanup may wait or execute guest work in between. The launch coordinator
can therefore see stopping with an empty reason and emit a generic error.
The successor must publish/preserve that first text before the unchanged
cleanup tail, and report the already-fetched coordinator predicate tuple.
This changes failure visibility without relaxing native readiness, task
admission, ownership, or drain obligations. Native workflows and the combined
HDD gate remain incomplete; no AppImage/checkpoint is produced.

The two-path source correction also records the first Bootstrap-owned progress
stage (identity, media, or missing startup/bootstrap) without changing native
call order or short-circuit behavior. No new test is claimed: existing
continuation tests do not exercise the real Service/Bootstrap ordering, and
no meaningful Service fixture currently exists. Exact source inverse/order
checks supplement required build/direct tests and the next actual runtime.


## V41 first notification-listener completion failure

The first-failure publication correction compiled (eight commands/46.53s)
and passed all19 qualification runs, with1,812 core cases/105,205 assertions.
The actual isolated launch again observed genuine FE/F3 success and adoption
of both original receipts. Its original identity-step failure now reached
the coordinator before native cleanup completed, validating the corrected
failure visibility. ELF SHA256:
`c7216d2945b6def9fd48b65c19ec0288bbc5a8d16465fe2e11075b2322cbf4f3`.
Evidence: `hdd-gate/root-v41-engineering-qualification-20261115-v1/result.json`.

The first recorded return failure is Broadcast816A93C8, LR818CA068,
SP7083F820, thread12/PCR30044000, phase1, flags00020000 and prior owner loss0.
It has ordinary source1/noTask birth; current read source2 and prepared job3
exist separately, with native-entered flag absent. The original notification
is02000003 (LiveLinkStateChanged), not a profile publication proof. The
owner becomes uncertain at3193 only after this captured failure; later
Close denial2581 is downstream. Tasks/Wake had no first-failure reason.
The sampled graphics capacity/immutable flags were true, epochs2 agreed,
stop proof was not stopped and transport was not stopping or retired. This
is not native graphics/rendering acceptance.

Broadcast's returned R3=FFFFFFFF81A82204 is manager-lock residue: native
caller and bridge both ignore it. Authenticated f9 instruction/contracts
prove a static zero-without-enqueue path in8328 only when the incoming ID
has its high bit set and area+10 is0. The actual selected normalized ID and
area flag were not captured, so this path is not established as the cause.
The first failing bridge cell/frame/inner/lost/CAS or ledger predicate is
still unknown. No return-ABI change or authority relaxation is justified.

The run stopped at its125.29s bound with supervisor143/native exit-9 and
signals; the leader was reaped and no live/unverified survivors remained.
Healthy native drain remains unproved. Original system174/DCC/seed6 and
qualified source/config/products/protected bytes stayed exact; only copied
QA profile metadata changed. Evidence:
`hdd-gate/root-native-avatar-v41-runtime-observation-20261115-v1/result.json`.
Native contracts: `native-v41-broadcast-return-contract-readonly-v1` and
`native-v41-broadcast-listener-contract-readonly-v1`.

The next source cohort is diagnostic only across the whole ListenerBridge
and queue-origin lifecycle. It must preserve the first actual failure site
and prebound cell/selected-ID/area/inner/linearization scalars without adding
allocation, IO, native memory reads or locks under guest critical regions.
Only existing safe host cuts may report complete published snapshots.
Native semantics and the combined HDD acceptance remain unchanged/open.

The frozen diagnostic covers all54 original Bridge and18 Ledger failure
sites plus invalid-root construction. First Ledger provenance is published
before its original lost store; direct Bridge scalars are complete before
that delegated loss becomes visible. Scalar availability distinguishes
invalid-context partial captures from validated current-cell state and
clears completed/per-iteration data. Two metadata regression cases preserve
all7 earlier cases and exercise original-loss retention, partial fields,
reuse within one Broadcast and a bounded concurrent lost observer. These
are host metadata checks, with no native compatibility success implied.


## V42 measured native enqueue word-operand mismatch

V42 compiled (six commands/31s) and all19 qualification processes passed:
1,814 core cases/105,282 assertions. Both diagnostic metadata regressions
passed. ELF SHA256:
`57dde092889fdaca7f78fc3c1894e7eead43c150d577524594e3435caf896426`.
Evidence: `hdd-gate/root-v42-engineering-qualification-20261115-v1/result.json`.

The actual first Bridge failure is FastBeforeUnlock466/reason16 at native
LR816A8410. The same active Broadcast cell/inner8328/frame is validated;
SP7083F6B0 equals innerSP7083F730 minus80, r31 equals area300D3008,
r28 equals data0, and lock address300D2034 equals listener300D2018+1C.
The first failing predicate is the canonical-DWORD check on R29's full64-bit
value0200000302000003. Prior ledger provenance is0: this is the direct
Bridge failure, not queue-capacity/orphan loss. Native unsigned range
checks in the bridge are short-circuited here and were not observed.

Authenticated native8354/8360 and the existing wrapping rlwinm emitter/test
goldens explain the exact64-bit value: wrapping word-mask semantics preserve
the duplicated high half. Native8364/8370 compare only the low word; native
word indexing/store operations use that32-bit key. The decoder/emitter is
consistent with the captured register and its existing goldens. Native
area minimum/maximum offsets+4/+8 match CaptureAreas header[1]/header[2].
Pointer, frame, handle, opaque-data and API parameter checks have separate
contracts; no blanket canonical-value exemption is justified.

The coherent correction derives one typed32-bit normalized queue ID at this
native word-consumption seam and uses it for the same unsigned bounds and
ledger replacement key. It leaves CPU behavior, raw registers, pointer/frame
validation, native queue instructions and source/ownership authority intact.
A production metadata regression must cover both captured and unequal-half
legal wrapped values, invalid low-ID bounds and forged pointer high halves,
plus queue-origin transfer/whole-work retention. Host metadata tests do not
substitute for the next actual native startup/profile/avatar run.

V42 ended at125.22s bounded stop/supervisor143 with signals, no remaining
live/unverified process, and no healthy native drain proof. Original system174,
DCC andseed6 plus qualified source/config/products/protected bytes stayed
exact. Only copied QA GPD metadata changed. Actual evidence:
`hdd-gate/root-native-avatar-v42-runtime-observation-20261115-v1/result.json`.
Read-only ABI proof: `native-v42-enqueue-word-abi-proof-readonly-v1` and
`native-listener-word-operand-contract-readonly-v1`. Gate acceptance stays
open; no checkpoint/AppImage is produced.


## V43 actual launch milestone and sign-in/avatar frontier

The typed native queue-word correction built (six commands/30.34s) and all19
qualification processes passed, including the four-mode production metadata
regression:1,815 core cases/105,346 assertions. ELF SHA256:
`3619afc29ff7806a8c203ae33cd738c9ca1cf05f1505d2b20fbb3d9be4d1f3e7`.
The actual native run established pre-foreground startup prerequisites at
backend epoch2, then DCC executed thousands of frames. The user confirmed:
"it reaches game but sign in is looping". Captured listener state/ledger and
owner loss were0; the prior false canonical-word rejection was cleared.
This is native startup/foreground progress, not complete identity or avatar
acceptance. Evidence: `hdd-gate/root-native-avatar-v43-runtime-observation-20261115-v1/startup-milestone-and-open-blockers.json`.

DCC's admitted AvatarInitialize1500 returned80070005 at frame2; shutdown1501
then refused the failed owner state. The actual F2 TOC Open importEFD80 is
bound to HLE ContentOpenFile/Avatar asset admission, so the guest-only
EE500 denial branch is not the executed path. First negative Prepare/Start/
overlap/asset-open stage and actual adapter-versus-ContentManager result
remain unmeasured. Later TaskClose advisory5 lacks issuer/timing and does
not establish the source of the error.

Source contracts expose two independent sign-in gaps: pre-foreground
readiness does not include stable identity convergence, and pending native
publication closes ordinary unscoped TITLE roster reads. Imported2BC is
also routed only to a legacy host dialog, whose lease refuses active native
input ownership. No actual getter/job/2BC call tuple was captured, so these
conditional gaps do not uniquely establish the user's loop cause. Waiting
for every profile/render join before foreground has a possible genuine
Running-input dependency and must not be introduced without its contract.
Contracts: `native-v43-initial-profile-projection-audit-readonly-v1` and
`native-v43-avatar-signin-shared-contract-readonly-v1`.

The native2BC/2BE entries are recovered from the actual f9 export table:
2BC16B tails2BE80B with userFF, which submits20B{0,user,users,flags,0} through
816C1868. Its actual AppRequestLoadEx299 admission reserves UI ownership,
then sends FE message21001. The result adapter maps request acceptance,
not selected-account completion. Original caller/process and native modal
lifetime must be preserved when this route is implemented. Evidence:
`root-native-signin-public-contract-20261115-v1`.

V43 ended at125.19s bounded stop/supervisor143 with signals, no live or
unverified survivors and no healthy native drain proof. Original system174,
DCC/seed6 and qualified source/config/products/protected bytes stayed exact.
The next diagnostic cohort correlates actual initial profile phase/read
projection, getter/UI dispatch and first negative avatar asset admission
without changing native routing/readiness/authority or fabricating success.
The combined gate stays open; no checkpoint/AppImage is produced.

The frozen11-path diagnostic preserves original guest behavior. Its host PM
reporter takes no profile lock, because adding a reporter lock could make
existing try-lock getters return signed out. Mirrors are scalar atomics from
original mutation/read cuts and prebound publication; cross-cut tuples are
explicitly observational. First projections are per valid user, queries per
ordinal/user plus an invalid bucket, including original XUID type-mask.
Owner job joined bit13 is unavailable rather than reading an unsynchronized
shared pointer. Avatar phases distinguish guard, HRESULT and Win32 outcomes
and asset admission predicates using original evaluated operands. No new TU
or test is claimed: no real live TITLE/PM/Avatar fixture exists, and a mock
state would not establish these native ordering facts. Existing direct tests
and the next actual native run remain required.


## V44 pre-title refusal and V45 sign-in/alignment correction

V44 passed all19 direct/focused qualification processes (1,815 core cases,
105,346 assertions), but the actual native run failed before foreground at
`identity-step`. PM operation2 was canceled before an owner job was published;
no TITLE query or first listener failure was captured. The precise original
Prepare/Enqueue refusal is unknown. Stopping was observed after failure and
is not established as its cause. Original system174, DCC and seed6 plus the
qualified source/config/products/protected files stayed exact. Evidence:
`hdd-gate/root-native-avatar-v44-runtime-observation-20261115-v1/startup-frontier-and-open-blockers.json`.

The V45 source cohort corrects two independently established contracts. Initial
profile alignment retries only actual pre-native contention within a bounded
budget, retaining the exact failed PM attempt until cancellation completes.
Both native descendant-closure checks remain. Unpublished event producers are
retired before another attempt; stale authority, unsupported data and capacity
failures remain truthful failures. Fatal startup does not prevent factual stop
cleanup. First refusal/fatal records capture original stage, error and evaluated
predicates rather than assigning causality from a later stopping snapshot.

Recovered 2BC/2BE sign-in calls now use the existing original-caller native
creating-UI broker. A private prebound ThreadState observer records the exact
helper/sender frames without locks, guest reads or IO. Authenticated normal
public return supplies explicitly derived continuation evidence where a native
tail restore bypasses an own-return hook; actual raw receipts stay distinct.
A real no-UI0 releases only temporary creation ownership, while an accepted
FE request0 retains normal native pending ownership. Missing or contradictory
observations retain the uncertain operation. Exact HRESULT adaptation is
checked. Selected host fallback retains its issued lease and dispatch-owned
completion/input isolation. Ex/Nui routes remain unchanged.

The user clarified V43: the picker appeared, and selecting QA62 returned to
the sign-in prompt. The old fallback can accept an already selected host XUID
after void LoginMultiple discards an adoption failure; that is not proof of a
native commit. Native profile convergence, fallback truthfulness and the actual
DCC/avatar result remain open. New57-call plan `cf0a9fbd...` preserves all55
previous entries and the14 phases/11 bridges; consumed `a949...` is untouched.

Six focused cases are authored across three existing test translation units,
with existing case bodies preserved. Source review is not build, test, native
or gate acceptance. The next integrated build must run all required direct
processes and an actual isolated consumer test. No checkpoint/AppImage or
release is produced; macOS execution remains unverified.


## V46 qualification and native Task/Avatar frontier

The V45 build passed304 commands, but a new test consumed its cancellation
Fence twice. The V46 test-only correction keeps the dispatch run as the sole
waiter. All19 processes passed:1,821 core cases/106,579 assertions. Qualified
engineering ELF SHA256 is33d11afb5018bb34348fc38cbac20bb8632e57fa7c6c81f11ac55948cb317946.
Source/config/products/protected and fixtures stayed exact. Evidence:
`hdd-gate/root-v46-engineering-qualification-20261115-v1/result.json`.

Fresh QA14 reached DCC. Actual2BC returned0 with complete helper/sender/
withdrawal receipts223, queued decision2 and native UI visibility1. TITLE
slot0 reported local sign-in1 with XUID E030000003E5BE18. Alignment remained
Prepared/ordinary1, so the prior post-publication data-read hypothesis was
not reached. Native UI delivery triggered the first manager Query and old
source-drain transition; completed account selection remains unverified.

The user reported a guest crash and frozen input. At816B9CAC, native Task
publication reaches lwarx with a null/tag-zero scheduling object plus4,
before callback C838 executes. Host address100000004 is membase100000000
plus guest EA4. The original options/provider result is unobserved. BAAD0000
also exists in the native constructor; nearby missing XeKeys exports do not
establish causality. The first Avatar asset-open denial is Win325, phase14,
evaluated3/failed2: owner uncertainty predates unevaluated source/Task/core
and ContentManager checks. Existing Control receipts precede their validation
tails. Source and actual evidence:
`hdd-gate/root-native-avatar-v46-runtime-observation-20261115-v1/`,
`native-v46-task-publication-fault-readonly-v1` and
`native-v46-profile-avatar-frontier-readonly-v1`.

QA14 exited0 after166.84s without signals or surviving owned processes.
Original system174, DCC, seed6 and qualified R stayed exact. GUI Cheap-skate
quick_exit can bypass teardown and its reports; native drain remains
unverified. The next diagnostic-only cohort correlates actual provider/
options/native Task operands and the FIRST Avatar uncertainty setter, with
exact Control short-circuit masks. A safe live host snapshot before GUI exit
must preserve these records if bootstrap is waiting. It grants no shutdown,
native completion or stopped-CPU claim. Existing native admission, results,
profile authority and lifetime rules remain intact; whole erasure restores
V46. No new TU/mock-native test is claimed. Build/direct19/actual-run results
remain required after integration.

The user authorized scripted controller input and careful screenshots while
unavailable. A dedicated idle pad was observed through its own helper/sysfs
identity and the actual SDL library; SDL presents it as Xbox360 Controller.
The transient slot_bindings_passthrough argument will select its observed
GUID in guest slot0 and the physical pad in slot1. Metadata alone does not
prove guest routing: verify the real owned window, Controllers mapping and
permitted native sampling before inputs. Preserve installed data and the
keyboard/Guide policy. This combined gate stays OPEN; no checkpoint/AppImage
or release is produced.

## Verified R11 update installation on Linux

The ordinary Microsoft 17559 update menu passed an isolated run with blank
System storage. Canceling the compatible-font chooser left System empty. A
fresh attempt downloaded the official ZIP, accepted the supplied compatible
base font, and installed all 174 System files. The independent whole-tree
comparison verified every installed path, size and SHA-256 against the sealed
reference. Cold restart preserved the complete System and content snapshots
and showed an enabled Dashboard menu. All three application processes closed
normally. The original archive and font kept their recorded hashes.

Evidence is under `r11-ordinary-updater-acceptance-v1/cases/microsoft-r11-font-01`,
including `acceptance.json`, `whole-tree-follow-up.json` and the separate
install, cancel and restart observations.

A separate owned run used that exact installed System through a read-only
bind. The ordinary **File → Start Dashboard** command loaded title `FFFE07D1`
version `2.0.17559.0` from the mounted `dash.xex` and displayed the stock Home
tab in two owned captures. The application closed normally and all 174
System files kept their recorded hashes. The result and log and screenshot
digests are under `r11-ordinary-updater-acceptance-v1/cases/microsoft-r11-dashboard-02`.
Guide behavior from this installation and AppImage qualification remain
separate checks.

The ordinary Digiex menu separately installed the Optional Media Update, XNA
Launcher 4.0 Update and XNA Creators Club TU2 in disposable storage. The
package headers and all extracted members matched after restart. A second
Optional Media installation reported a collision and preserved existing
files. [Update source and installation details](17559-xna-update-reference.md#download-sources)

After all four Digiex startup phases had closed, the case's disposable System
tree was compared with its before/after receipt and two preserved sources.
All 174 files matched by path, size and SHA-256. Reclaiming that duplicate
freed 159,870,976 allocated bytes. The installed update packages, logs and
screenshots remain in the closed case. The manifest, removal journal and
restore command are under `r11-retain-digiex-startup-system-v1`.

## R11 media folder references

The ordinary folder picker saved a read-only reference to the isolated WMV
fixture directory. The saved record identified device 3, `\Device\Mass0`,
and the intended `seek.wmv` member. A fresh process showed the same source
active in Manage and preserved the record byte for byte. Closing Manage with
Cancel and starting Dashboard led to two owned captures of the stock Home tab.
Both application processes closed normally. The original folder and the
installed System were unchanged. Evidence is under
`r11-ordinary-updater-acceptance-v1/cases/r11-ordinary-media-folder-03`.

The detached stock Video Player build linked with its native open and
retirement paths enabled. Its kernel tests passed 19 media cases with 936
assertions and one installed-codec case with 68 assertions. The first report
export checked case locations against the checkout and rejected the relocated
tests. The corrected export validated them against the exact compiled
overlay. The two test processes exited normally. Receipts are under
`r11-integrated-stock-xmf-open-v1/overlay-qualified-direct-media-release`.
Guest source browsing, output and seeking still need runtime qualification.

With the verified R11 startup plan and dedicated virtual controller, the
activated runtime restored the folder reference, booted the installed 17559
Dashboard, and navigated from Home to Apps. The stock My Apps screen displayed
System Video Player among six tiles. Groove Music held the initial focus.
The run closed normally before selecting the Video Player. This confirms
the stock app surface and leaves native browser and playback checks open.
Evidence is under `r11-ordinary-updater-acceptance-v1/cases/r11-stock-video-activation-04`.

One Down press in the next isolated run moved focus from Groove Music to HD
DVD. The stock screen identified HD DVD as `2 of 6`, establishing
column-major numbering for the first column. The runner had expected `4 of
6` and stopped before sending further input. Both application processes
closed normally. The stock player and playback remain untested in this run.
Evidence is under `r11-ordinary-updater-acceptance-v1/cases/r11-stock-video-activation-05`.

The next run qualified HD DVD as `2 of 6`. One Right press then raised
Picture Viewer and changed the stock caption to `4 of 6`. The capture crop
clipped the shifted Picture Viewer label, so the runner stopped before a
further Right press. Both applications closed normally and preserved their
inputs. Evidence is under
`r11-ordinary-updater-acceptance-v1/cases/r11-stock-video-activation-06`.

The next isolated run identified Picture Viewer and advanced to the raised
System Video Player tile at `6 of 6`. Two captures show the stock tile and
the `A Launch` footer. Its text recognizer clipped the first letter and
withheld A. Both product processes closed normally. The run's next action
can be qualified against the complete captured tile, its caption and focus.
Evidence is under `r11-ordinary-updater-acceptance-v1/cases/r11-stock-video-activation-07`.

The following run verified the selected tile using the prior capture, sent
one A, and opened the stock System Video Player's **Select Source** screen.
The only row was **Computer**, with **No computers found** in the detail
pane. The host import record had already restored device 3 and `seek.wmv`.
Two stock FA `0x7002B` calls returned success, but that status alone cannot
prove that either returned a usable device row. Source publication into the
stock list is the first unproved boundary. The browser and playback were
never entered, and both processes closed normally. Evidence is under
`r11-ordinary-updater-acceptance-v1/cases/r11-stock-video-activation-08`.

The matching XAM enters the genuine source-list formatter from `0x81703A2C`.
At that instruction r3 through r6 hold connected-only, row buffer, capacity
and count-output pointer. The outer Dashboard return at `0x922497EC` only
shows status. The host XMP fallback can return that same success with zero
rows. After proving formatter entry, the row call at `0x818631C0` can identify
which native slot reaches the formatter. Native USB uses slots 7 through 9,
distinct from the host registry's device ID 3.

The next isolated run observed both genuine formatter calls. The first
asked for a count with no row buffer. The second supplied a ten-row buffer.
The only observed row formatter call was slot 0, which returned
`0x8007139F` and caused the original loop to publish its empty prefix before
visiting slots 7 through 9. The captured screen still listed only Computer.
The matched stock row formatter returns the zero saved from `0x818621F0`.
The activated adapter's admission guard supplies `0x8007139F` before that
body. The process closed normally. Evidence is under
`r11-ordinary-updater-acceptance-v1/cases/r11-stock-video-activation-09`.

The installed 17559 constructor writes vtable `0x81618930` to the media
index at `0x81AE49F8`. Its slot-0 child is at `0x81AE4A48` and receives
`0x81618940`. The adapter used the child value for the parent index, so
it stopped even ordinary rows. The common index comparison used for row
admission, token capture and video lookup now uses the parent value. The
change retains all original lock, frame, slot and output-range
checks and the USB vtable `0x816196D0`. The linked kernel ran 20 media and
row cases with 944 assertions and one installed-codec case with 68
assertions. Evidence is under `r11-media-index-root-v1`.

The exact corrected Release binary ran the original formatter through all
ten slots, with status zero for each, including USB slots 7 through 9. The
stock selector restored Downloaded Videos and showed Current Disc, Portable
Device and Computer. Portable Device remained disabled. The saved folder
reference still named the expected `\Device\Mass0` fixture, but the stock
selector offered no connected USB source to browse. Native source
availability is the next boundary. No source was selected and both
processes closed normally. Evidence is under
`r11-ordinary-updater-acceptance-v1/cases/r11-stock-video-activation-10`.

The corrected run's SYSTEM log shows the stock insertion worker accessing
the selected `Mass0` path. The matching XAM ignores the preliminary
security-file and dismount results and enters its type-16 storage handler.
That handler references the named device object at `0x8167AB50` and, on
success, sends its `0x002D001C` volume-control request at `0x8167AB7C`.
The follow-up exact Release run recorded `STATUS_OBJECT_NAME_NOT_FOUND`
(`0xC0000034`) on `\Device\Mass0`, followed by false USB admission and
false storage processing on the same SYSTEM worker. The control call and
attachment were never reached. Afterdark had restored the read-only VFS
mount without publishing the corresponding kernel device name. The
missing security files are separate preliminary calls. Both processes
closed normally and preserved the installed System and fixture. Evidence
is under `r11-ordinary-updater-acceptance-v1/cases/r11-stock-video-activation-11`.

On successful insertion, the original handler synchronously publishes
`0x8000000F`, which can reach the stock USB attach routine at `0x8187AE98`
before the outer storage call returns its native ID. The existing Media
attachment logic looks for a binding published only from that outer return.
The bridge must join the real attachment and eventual successful insertion
for the same source generation. A native formatter row can still return
zero when the original object's connected state is absent.

A detached attachment change implements that join with the original
worker's pending insertion cookie and the existing nonwaiting device-binding
admission. The provisional row records the genuine USB slot and its
identity, then waits for successful processing of the same source and its
real native ID before granting selected-media authority. All three affected
translation units passed exact Release syntax, and a standalone probe of the
actual storage protocol passed the same-worker, return, removal and overlap
cases. Guest qualification still needs the named-device publisher and its
bufferless control. Evidence is under `r11-media-insertion-attachment-v1`.

The named-device call uses an ANSI name and case-insensitive lookup. Its
object-type and parse arguments are zero. The later no-buffer control call
consumes the actual returned device body, and the original caller drops the
reference after the control returns. Device-name publication, device-control
admission and attachment must therefore preserve one source generation.
The existing object table can own the guest body and references while the
registered VFS source owns file access. Replacement must withdraw the same
name binding, allow acquired references to drain and leave the selected
folder read-only. A collision, disappearance or negative native return must
never grant either the old name or an unrelated device to the next source.

The mapped NXE Kinect XAM, version 2.0.12581.0, independently uses the same
bufferless control at `0x81858AF8`. Its only direct caller at `0x8185BE28`
takes the type-16 branch and discards the candidate when the control returns
a negative status. In the mapped 17559 XAM the equivalent caller is
`0x8167E608`. Both pass the device
body acquired by name and dereference it immediately after the control.
This verifies the two Dashboards' admission contract. The retail kernel's
internal implementation of the control is still unverified.

The combined private Release links the named volume, scoped control and
attachment join. Its kernel passed 34 focused cases with 1,364 assertions.
During a cold stock Dashboard run, the original lookup and control returned
success on the same named body. The type-16 worker accepted the source,
the root opened, and the original `test.tmp` write probe received access
denied. The later FA scan attached the device and the stock Video Player
displayed an enabled Portable Device row. This run exercised the later
scan path. The synchronous hotplug join still needs guest validation.
Evidence is under `r11-portable-source-composition-v1` and case
`r11-stock-video-portable-composition-12`.

The next isolated run verified the original Current Disc focus transition,
focused the enabled Portable Device row and opened it with the controller.
The stock Portable Device screen stayed at its loading indicator. The first
TITLE browser submission at `0x922B6804` returned `0x8007139F`, while scene
creation returned zero at `0x922B8B20` on the same thread. The imported
`seek.wmv` file never reached the native open path. The next boundary is the
folder query's original enumerator and async completion ownership. Both
processes closed normally and preserved the imported reference and originals.
Evidence is under `r11-stock-video-portable-composition-13`.

The same stock route with additional original continuation probes recorded
successful returns from the raw FA/`7001C` folder initializer and its outer
caller. The `0x334` row stride matches the first read's `0x1F0158` buffer.
The TITLE read again returned `0x8007139F` before reaching the enumerator's
body-reference continuation. Those native continuation probes fired on
other threads during the same run. The remaining distinction is whether
the exact TITLE import witness or the associated typed read admission
refuses the request. The next diagnostic records that decision without
changing the guest result. Evidence is under
`r11-stock-video-portable-browser-14` and `r11-portable-browser-frontier-v1`.

The compact diagnostic replay recorded `dispatch-declined` for the exact
original TITLE import. That decision proves the JIT witness was issued and
the media dispatch then declined the read. The two folder initializers
succeeded again, the public call returned `0x8007139F`, and the original
enumerator reference still did not run. The remaining admission checks
include the initialized cursor, selected source lifetime, and writable
read window and overlap backing. Both guest processes closed normally and
the supplied data remained unchanged. Evidence is under
`r11-stock-video-portable-import-15`.

The first folder read was refusing the original factory client `FFFFFFFF`.
The fixed composition authenticates the client against the creator and
preserves it into the queued packet. The real folder worker opens the
portable volume and reaches native completion. The next file initializer
exposed a separate handle publication error. The object manager checked the
folder extent for every family, so the `0x15D8` video body failed adoption
after the native allocation and insertion succeeded. The checkout now uses
the authenticated factory extent and reports a cancelled factory when a
successful native call cannot publish its handle. The matching isolated
Release passed 35 focused kernel cases and returned a real file-enumerator
handle, private body and successful `70022` initializer in two guest runs.
Evidence is under `r11-video-enumerator-publication-v1`.

The file read returned pending in the first run. In the second it returned
`0x8007139F` before entering the original body reference. This second file
read reused the same row buffer and overlap three guest frames after the
folder completion callback returned, while that worker still had cleanup
left. Both the media reservation and request provenance currently treat
those coordinates as occupied until worker retirement. The stock completion
finishes using the caller's rows and overlap before it releases its retained
Task and packet. Qualify that handoff and keep generation-aware cleanup for
the earlier request. The second process exited normally and preserved
originals. Evidence is under `r11-stock-video-file-publication-19` and
`r11-stock-video-file-worker-20`.

The next private Release separates the caller's rows and overlap from the
packet and Task retained for native cleanup. It observes the original final
Status store and authenticates the stock browser that reads that result before
reusing its buffers. The linked build passed 35 focused kernel cases. In the
cold Case 22 run, the file submission reused the folder overlap and returned
pending while the folder worker was still alive. The file worker opened
`\Device\Mass0\`, published one row, and the stock Portable Device screen
listed `seek.wmv`. The process closed normally and the source and System
files matched their pre-run state.

The preview and the file's actions view both reached `FA/70057` and fell
through to HLE, returning `80004005` before the selected file opened. The
actions view calls `HasBookmark` before it dispatches its separate `VideoPlay`
command. The request reads a `0x3F8` descriptor and a `0x310` local reply,
which exceed the native wait reader's default 256-byte limit. The private
playback candidate opts into the documented bounds for these records and the
native URI while keeping whole-range validation and RAM-only access. Its
linked kernel executable passed four direct snapshot cases with 46 assertions,
including unchanged output on an unmapped tail and physical backing without
provider callbacks. In Case 24, a controller confirmed the highlighted Play
button in the stock actions view. `VideoPlay` reached the selected
`Video.xur` scene's `922B0504` call. Preview, `HasBookmark` and selected Play
each returned `8007139F` from the scoped route. The selected file open and
playback remain unverified. The process closed normally and preserved the
test source and System files. Case 25 repeated the Play return and captured
original Start copy, wait and TLS return sites on unrelated requests. It
recorded none of those returns on the video request and saw neither the
video provider lookup nor its return. The full sign-extended status also
matches the host's early-refusal result. The next qualification needs to
distinguish descriptor or ownership admission from a Start call that fails
to enter. Evidence is under
`r11-media-destination-completion-v1`,
`r11-stock-video-completion-22`, `r11-stock-video-snapshot-24` and
`r11-stock-video-start-cuts-25`, with the source and runtime receipts in
`r11-stock-video-snapshot-v1`.

Case 26 identified the same descriptor rejection for preview, bookmark and
the focused Play action. The original `70023` file producer sends ordinary
portable rows through the `+0xC8` object. Its vtable writes subtype 1 and
places the relative UTF-16 filename at descriptor `+0x2C`. The alternate
object writes subtype 2 and the original provider reads its filename at
`+0x32`. The dashboard preserves the first `0x23C` bytes when it constructs
the playback descriptor. The private Release now uses one layout mapping in
the file identity, row and Play parsers, and checks the original provider
for the selected layout. The focused native fixture passed both filename
layouts, unsupported tags, malformed names and path admission cases.
In Case 28 the original preview, bookmark and Play requests all supplied
subtype 1. The original provider returned success, then the selected XMF
worker opened `\Device\Mass0\seek.wmv`. The owned window captured the
fixture at its 10.292-second timecode, corroborated against its decoded
reference frames. The stock app exited normally with the source and System
preserved. This proves visual WMV playback in the isolated Release. Audio,
transport and seeking remain open. The private data root was backed by the
project filesystem, while the executable and captures stayed in RAM.
Evidence is under `r11-stock-video-admission-26`,
`r11-stock-video-admission-observation-v1` and
`r11-stock-video-usb-file-layout-v1`. Case 28's retained raw evidence is in
`r11-media-tmpfs-evidence-v1/evidence-r11-stock-video-usb-file-layout-28`.

The named USB volume, stock bufferless control and FA attachment join are
now applied to the checkout as one 11-file source change. Eight affected
C++ units passed the current Linux Release compile flags against the exact
postimages. The application verified the preimages, inverse patch and
unchanged Git index. Evidence is under
`r11-portable-usb-foundation-checkout-review-v1`.

Case 29 reused the exact Case 28 executable and issued Play after reopening
the media reference. The selected native provider returned success and then
opened `\Device\Mass0\seek.wmv`. The private sink saw the emulator's stream
and captured 20.08 seconds of stereo PCM. The recording contains a short
440 Hz burst from the first fixture tone followed by over 17 seconds of
digital silence, with no 660 or 880 Hz tones. Both phases closed normally.
The cause of the interrupted audio remains unverified. The raw PCM and
receipts are in `r11-stock-wmv-audio-v1/evidence-r11-stock-video-wmv-audio-29`.
The windowed signal check is `r11-stock-wmv-audio-v1/pcm-signal-analysis.json`.

The counted folder and file paths, native cancellation and selected XMF
file-open path now share the checkout's USB and Avatar source. The 20-file
composition passed 12 Linux x64 Release syntax checks. The preimages,
postimages, strict inverse check and Git index were verified. The private
combined x64 Release link also passed. It verified 1,286 reused archive
members and confirmed the original processor allocates the frontend's current
928-byte layout. The combined link evidence is under
`r11-combined-avatar-media-thin-link-v1`. The application and syntax records
are under `r11-counted-media-after-avatar-checkout-review-v1`.
The exact combined app archives also linked a focused Linux kernel executable.
Direct runs passed 38 media, message and wait cases, 37 Avatar and System
content cases, 13 profile identity cases, and one installed codec loader
case. The media fixture needed its private managed root on the project
filesystem to meet the space reserve. Earlier tmpfs refusals and the final
passing XML are preserved in the same evidence directory. These runs cover
the selected contracts. Full kernel and ARM64 require separate checks.

Case 30 ran the combined ELF through cold media-reference browsing, an
explicit Play request, and the selected native WMV open. The stock dashboard
registered its actual `926BB728` audio callback. The worker repeatedly
received WaitAny result 1 and reached the corresponding XAudio Submit call
3,455 times. The 20.08-second owned recording begins with a brief 440 Hz
tone and ends with 17.58 seconds of exact zeros. Submitted sample values
and SDL acceptance remain unmeasured. The original capture selector
retained no independently verified decoded frame in this run. Both phases
closed normally. Evidence is under
`r11-stock-wmv-audio-v1/evidence-r11-combined-stock-wmv-30`.

Case 31 used the same exact combined ELF with three timed captures after
stock Play. The selected provider reopened `\Device\Mass0\seek.wmv` and
all three decoded captures matched different reference frames. The middle
capture visibly shows the fixture's 6.000-second timecode. Both application
phases and the input process closed normally. This verifies visual WMV
playback on the combined executable. Case 31 did not exercise audio or
seeking. The captures, frame comparison and phase receipts are under
`r11-stock-wmv-audio-v1/evidence-r11-combined-stock-wmv-31`.

Case 33 added a private sample witness bound to the same selected native WMV
open and the authenticated stock audio callback. All 512 observed frames
were queued by the guest-side callback, observed at SDL and accepted by the
audio stream. The same 21 sequence numbers contained nonzero samples at queue
ingress and SDL. The following 421 frames in the sampled window were already
silent at ingress. The private 20.08-second recording contained the short
440 Hz pulse and 17.727 seconds of trailing digital silence. This places the
sampled loss upstream of SDL. The stock decode/refill producer still needs
investigation. The process and its private input device closed normally.
The result and manifest are under
`r11-stock-wmv-audio-v1/evidence-r11-combined-wmv-audio-witness-33`.
The mapped Dash code calls the processor at `926D7440` and checks its output
buffer flag before releasing the ready buffer. The captured `926AB0F0` target
matches the documented `IXAPO::Process` argument order and its separate
`BufferFlags` and `ValidFrameCount` fields. The console code reads and writes
those fields separately. [Microsoft XAPO buffer contract](https://learn.microsoft.com/en-us/windows/win32/api/xapo/ns-xapo-xapo_process_buffer_parameters)

In the corrected WMV producer replay, release 67 supplied valid audio with
256 frames and 480 nonzero samples. Release 88 switched the output flag to
silent with the same 256-frame count, and the stock Dashboard explicitly
zeroed the buffer before signaling the callback. The corresponding SDL
ingress blocks were 96 and 117. SDL accepted all 512 sampled blocks, and the
owned monitor recording ended in 17.855 seconds of exact digital silence.
The trace locates the cutoff at the guest processor output. Both application
phases closed normally. The receipts are under
`r11-stock-wmv-audio-v1/evidence-r11-native-wmv-producer-02`.

The next replay captured the original input descriptor before that same
processor call. The first audible block arrived with input flag 1, and the
first quiet block arrived with flag 0. Both referred to the same input
descriptor and sample buffer. Input and output each still described 256
frames, and the measured processor control fields matched between the two
blocks. The processor propagated the upstream silence flag to the stock
release. Releases 62 and 83 match SDL labels 96 and 117. The first sampled
silence therefore already existed at processor ingress. The producer of
that input flag and why its data stopped becoming available remain open.
Both application phases and the private input device closed normally. See
`r11-native-wmv-processor-input-v1/processor-input-verification.json` and its
sealed runtime, build and source records.

The upstream WMV replay matched 21 stock effect dispatches to their returns
for the selected output descriptor. The last captured flag-1 publication
came from effect `926AB0F0` through wrapper `449E1620` with a distinct
input descriptor `449DB464` already marked valid for 256 frames. The
renderer first received flag 0 at release 92 on the same selected output
descriptor. The transition-only observer retained no clearing write.
All 512 selected blocks reached the SDL stream, including the same 21
audible blocks. Sustained audio remains failed. The replay and its audio
processes closed normally. See
`r11-native-wmv-graph-publisher-v1/CASE04.md`.

The combined ELF also installed the pinned Optional Media package through
ordinary **Tools → Install Content**, reporting one successful import. The
managed Header and all three codec modules matched the original byte for byte.
The harness stopped before launching Dashboard because it expected the wrong
success-row label. A cold follow-up then changed the guest-visible managed
directory pathname and was refused by the persisted storage authority before
guest admission. Case 35 retained the original managed pathname in a new
private namespace. The stock player browsed the portable device, returned
success from the explicit Play request, opened `\\Device\\Mass0\\seek.mp4`,
and loaded the installed `CodecPack02.xex` on the selected worker. All four
managed files retained their hashes, and both processes closed normally.
Three owned captures did not match the decoded H.264 reference frames, and
the owned audio recording contained none of the fixture's AAC tone anchors.
Seek and transport remain untested. The case receipts are under
`r11-stock-mp4-qualification-v1`.

The Case 35 trace also records actual H.264 GPU work after the file opened.
An offline analyzer matched 23 of the 30 subsequent translated shader
hashes to byte-exact stock `dash.ExtraAVCodecs.xex` microcode. The same
shader analysis used by the emulator identified memory exports in all 23,
including dequantization, inverse transforms, prediction and deblocking.
A separate vertex shader, `B6C9863F710683EC`, had 49 no-pixel-shader draws
skipped while its pipelines were queued. Its origin and effect require a
controlled replay. The same run used staged guest-memory copies because
Vulkan could not import guest RAM. The current staging path already arms
waits through the enabled pixel-export setting, so enabling the vertex
setting alone would not change that path. The byte identities, analysis code
and exact skipped-draw positions are under `r11-mp4-h264-shader-contract-v1`.

Case 37 reopened the same media reference and selected the stock player's
Restart action after verifying the earlier bookmark. The codec loader's
ordinal 1 returned `0x37CA`. The selected XMF worker opened successfully,
published 398 compressed samples and recorded 262 successful video transform
output returns. Both native audio voices opened and 24 buffer submissions
returned success. All five owned frame captures still failed reference
comparison. The 22.08-second sink recording contained one 120 ms interval
of the 440 Hz fixture tone and no matching 660 or 880 Hz intervals. The
independent reference has four seconds of each tone. The results move the
next diagnostic to decoded buffer contents and transfer rather than HRESULT
propagation. The same-alias run closed normally. See `CASE37.md` in the MP4
evidence directory and `case37-pcm-fine-window.json` in the shader contract
directory.

Case 38 repeated the same native Restart route with the same executable and
one cold-launch change, `--async_shader_inline_hashes=B6C9863F710683EC`.
The 73 skipped draws for that hash fell to zero. All five frames still failed
reference comparison, and sustained AAC output remained absent. The replay
preserved the installed codec and saved media reference and closed normally.
The stock video path writes to a decoder surface and uses a separate native
destination for presentation. The mapped transfer and fetch sites identify
where to verify that the expected backing, format, pitch and ordering survive
that transfer. The actual frame data at those boundaries remains unmeasured.
See `evidence-r11-combined-stock-mp4-inline-38/verification.json` and
`H264-BUFFER-CONTRACT.md` in the MP4 evidence directory.

Case 40 used a private observer on the same native Restart route. It paired
twelve real transform calls and returns and captured sixteen authenticated
texture submissions to slot zero. The transform used stock vtable
`9206A690` and slot target `924A4408`. All recorded returns were zero.
The actual one-buffer output sample led to buffer vtable `92040F04`. Its
stock constructor retains an incoming buffer at offset `0x10`. The observer
stopped there because it authenticates a different wrapper.

The presentation operand matched the player's separate presentation texture.
The captured fetch words decode through the compiled Xenia texture helpers
as a tiled 160×96 `k_8_8_8_8` texture with a 640-byte row pitch and 61,440
bytes of base data. The header establishes the resource used for presentation.
Decoded frame and transfer output bytes remain unmeasured. All five frames
failed comparison, the 4,254,720 captured PCM bytes yielded no sustained
reference anchors, and seeking remains unverified. The application, audio
processes and controller all closed normally. See
`evidence-r11-combined-stock-mp4-surface-40/{surface-observation,verification}.json`
and `surface-descriptor-analysis-v1/case40-present-layout.txt` in the MP4
evidence directory.

## R11 stock Avatar Editor asset and render evidence

The private two-object diagnostic Release launched the installed 17559
Avatar Editor. The native local manifest call returned success, and the
first observed `5E1` completion wrote the CPU prefix and two sampled GPU
windows. Two owned Editor captures show the same rendered stock model in
different idle poses. The same model then invoked `5E2` with a `0x64000`
mip destination. The current handler generated no mip output. The installed
`F2/600007` path owns generation, texture metadata, completion and teardown,
so that missing operation remains a fidelity issue. The capture establishes
visible rendering in this Editor run. Editing, Save and Exit, cold reopen
and in-game rendering still need qualification. The guest closed normally
and preserved the source System seal. Evidence is under
`r11-avatar-asset-output-shm-replay-v1` and `avatar-native-mips-v1`.

The checked-out source now includes the combined Avatar Task lifetime and
indexed 0x640 package bridge. The 19 verified source inputs include 16 files
changed by the patch. Both earlier USB source admission and the existing Git
index were preserved. The stock Editor diagnostic ran on the same combined
source lineage. Qualification of the assembled release remains open.
Evidence is under `combined-avatar-indexed-checkout-review-v1`.

The first isolated Save rehearsal rendered the local avatar and reached the
native Hair Color grid with its original swatch selected. It reaped normally
when the test window expired. The canonical INFO1 appearance hash matched
before and after this rehearsal. The retry used the same owned store and
changed the actual rendered hair from golden brown to black. **Save and Exit**
showed the stock storage-device error. Original `XamAvatarSetManifest`
returned `0x80070525` (`ERROR_NO_SUCH_USER`) at the Editor's `920C27A8` call
site. The process closed normally above the storage reserve, and the
canonical INFO1 appearance stayed unchanged. The Editor never reached the
subsequent profile sync call, so edited appearance restart remains blocked.
The marked captures, log and before/after hashes are under
`r11-avatar-save-restart-qualification-v1` in `save-evidence.tar.gz`.

The follow-up repeated the edit in a new isolated store and recorded both
original F3 provider returns. Its offline XUID lookup for slot 0 and mask 1
returned success. The following settings provider returned Win32 `0x525`,
which F3 converted to `0x80070525`. The pinned startup plan binds that
provider's `0x21A` entry to `XamUserWriteProfileSettings`. Its `0x525`
occurs when `CaptureGpdWriter` supplies no model, before reading the profile
setting. The guest therefore did not reach original B000D or profile sync.
It closed normally with INFO1 unchanged. The replay evidence is under
`r11-avatar-save-provider-probe-v1`.

A second owned Save request on the exact combined ELF found the slot and
XUID model, selected the current roster, acquired both writer-side locks,
then refused admission because the same XUID was in `preparing_profiles_`.
The trace ties that reservation to the initial native roster alignment.
The job remained in `DrainingOld` while the stock SYSTEM manager stayed idle
and produced no authenticated old-frame Query. The mapped native manager
requires demand before entering that frame routine. Profile sync and storage
commit remained unreached, and INFO1 stayed unchanged. The replay archive
and original XAM audit are under `r11-avatar-save-writer-tail-replay-v1`.

The private early-drain prototype remains outside the checkout. Its transport
snapshot does not reserve the old source through writer admission. An actual
Query whose Poll has not retired the source can still enter old work after
the snapshot. Moving the initial roster reservation to genuine native demand
would keep ordinary writers available during an idle title launch. That
ordering needs a cold first-Guide and first-native-sign-in check alongside
Avatar Save, since `20B` and `224` require an aligned roster and Guide output
uses the matching presentation source. Mapped Dashboard call sites
`92313DD8` and `922ED630` invoke `20B` directly without first checking for a
render manager frame. Their cold-start order against profile publication has
not been observed. Stop and cancellation must still drain the exact prepared
operation if one exists. The caller and scene handoff review is under
`r11-avatar-startup-demand-contract-v1`.

An occupied cold Dashboard run on the exact combined ELF reached the
ordinary writer admission branch at frame 0. After one verified Guide tap,
native System UI announced the scene at frame 279, and the first native
manager Query arrived at frame 281. The trace joined twelve `CD920`
render iterations to their retired host work. Initial roster alignment
settled at frame 558, and later owned screenshots show the visible native
Guide over Dashboard. The guest and its controller closed normally. The
observed order supports keeping the native Show route available before the
first render demand. No direct `20B` or `224` caller appeared in this run,
and no later writer or Save transaction was exercised. The independent pixel
check and chronology are recorded in
`r11-cold-guide-chronology-v1/r11-cold-guide-first-04-scope-summary.json`.

A separate occupied run reached an aligned native Guide at frame 570 and
projected the same persisted profile into ordinary Dashboard slot zero, with
matching roster and selected epochs and no pending preparation. After Guide
closed, the stock Social tab displayed the local badge, an Xbox Live
disconnected state, and no Me/avatar tile. The ordinary Dashboard route
stopped at that screen before launching stock Editor or attempting Save.
INFO1 and INFO2 remained unchanged, and the application and controller
closed normally. The result and its first unconfirmed boundary are recorded
in `r11-cold-guide-chronology-v1/r11-cold-guide-avatar-01-avatar-save-comparison.json`.

The 17559 Guide has a separate Profile action. Its real HUD caller passes
the Guide user's slot to `2C4` and the stock GamerProfile scenes can reach
Edit Profile and Avatar. In the occupied run, the SYSTEM HUD import was
already bound directly to the installed XAM. Ordinary TITLE exports
`2C4` and `3BC` previously both entered the host Gamercard dialog. The
current source gives those exports their original 17559 calls through the
same UI owner used for selectors, while the admitted host fallback retains
the local XUID. The original entries send mode 0 or 3 in separate owned
`0x220` requests to the same FE command `0x21008`. No host request is
replayed after native execution.

An isolated Linux Release link succeeded and all eight focused native
public ABI cases passed. A full test relink with a mixed historical object
set failed on unrelated media signatures. The scoped executable used the
fresh ABI test object and the same linked Kernel archive as the app.
See `r11-native-profile-dialog-dispatch-v1/result.json` and
`native-wrapper-verification.json` in that evidence directory.
The new TITLE route still needs a runtime test with an original title caller.
The Editor action also checks `646` package-manager experience mode.
Static inspection ties that result to the initialized native package
manager and its current package record. The requested bit must come from
that provider. The existence of Editor files alone does not establish it.

The unchanged combined Release later opened the signed-in stock Profile
card through Guide Settings. Original HUD `2C4` returned zero and the
installed `gamerprofile.xex` loaded. An owned capture shows the local
profile and **Edit Profile**. The actor's `646` and `647` imports were
unresolved. The controller decision window began during the blank loading
frame and expired before Edit Profile was selected. The run closed
normally before the Avatar action, Editor launch or Save. The stock Guide
result is independent of the new TITLE route. See
`r11-cold-guide-chronology-v1/r11-cold-guide-gamerprofile-02-runtime-boundary.json`.

The next unchanged run confirmed the populated Profile card and opened its
stock Edit Profile scene. The private controller issued one A press and
release with **Avatar** selected. The scene stayed on that row. The input
driver receipt establishes the issued button action. There was no matching
actor `646` call, rejection message, `7DB` handoff or Save in this run.
See `r11-cold-guide-chronology-v1/r11-cold-guide-gamerprofile-03-runtime-boundary.json`.

The combined source now binds GamerProfile's `646` and `647` to
installed XAM through the existing SYSTEM import domain. Ordinary TITLE
callers use the original `646` entry on their own thread. The invocation
checks the initialized System content owner and retains the caller's
four-byte output allocation through the guest call. The native manager
owns the FE reply and computes the experience mode from its package state.
The content query does not acquire a render operation. The original
GamerProfile resource strings still come from the guest `647` entry.

The source and both full stock export bodies matched the supplied 17559
image. The bounded Linux Release linked and passed all 13 selected System
content and public ABI cases. The newer app and startup plan are pinned
separately from the unchanged Guide case. See
`r11-native-package-experience-v1/{native-contract,result}.json`.

## R11 storage and Social runtime boundaries

The native storage screen listed both disposable devices. Canceling kept both
devices intact. Format reached the stock serial keyboard. Neither desktop
typing nor the controller run provided a verified serial. The controller run
sent Right from the initial `1` focus and saw the same focus and empty field
in the following owned captures. Both runs closed normally before committing
and preserved both devices. The controller status trace used in that build
only captured Guide and B bits. It leaves Right delivery to the stock
keyboard unmeasured.

A bounded follow-up traced the stock serial keyboard's XAM keystroke reader.
All 43 captured polls returned `0x10D2` (empty), including the polls around
one controller Right press and one desktop digit. The keyboard focus and
empty field stayed the same. Both disposable devices retained their starting
generations and sentinel bytes. That run left delivery through the native pad
reader unmeasured.

A corrected capture run distinguished the shader-progress caption change
from a window identity change and reached the keyboard again. One Right
press on the same R11 executable advanced the stock focus from `1` to `2`.
The native trace recorded the selected slot-0 controller's `0x0008` sample,
success through the stock `191` and `19D` reads, and the following release.
The app closed normally without submitting the serial, and both disposable
devices were preserved. The difference from the earlier empty polls does not
establish a cause. The case is `r11-format-vk-owner-03-vk-driver` under
`r11-format-native-vk-caption-v1`.

The ordinary R11 build repeated Cancel and reached the serial keyboard with
the CPU instruction probes disabled. Three separate Right presses moved
the focus from `1` to `4`. The fourth press was present in the controller
driver's input record and absent from the observed slot-0 native input
transitions. The next two frames still showed `4` and an empty serial field.
The app closed normally before serial submission, and both devices remained
unchanged. Evidence is under
`r11-format-native-hdd-commit-v1/r11-format-native-hdd-commit`.

An ordinary R11 retry qualified one missed Right press against two owned,
unchanged frames. The retried press moved focus from `1` to `2`, and one
further press reached `3`. Two of four actual 180 ms Right actions appeared
in the stock slot-0 input trace. The app closed normally with both device
trees and System unchanged. The serial and commit remain open. Evidence is
in `r11-format-native-hdd-retry-v1/retry-runtime-result.json`.

The bounded-pulse run using the archived R11 startup plan closed before
opening storage. Its screenshot crossed the normal title change from the
startup window to `FFFE07D1` Dashboard, on the same owner and window. The
capture was rejected, so no input was sent from it. The process exited
normally and both disposable sentinels survived. Serial submission, commit
and cold reopen remain open. Evidence is under
`r11-format-native-hdd-build-plan-v1/r11-format-bounded-01-controls`.

The corrected caption run then reached native Storage. Canceling Format
preserved both registered devices. Reopening Format brought up the stock
serial keyboard and moved focus from `1` to `6`. The checker missed focus
`6` because its sample crossed the digit glyph. No digit or Start was
sent and the app closed normally. All 35 entries in the disposable USB
tree matched before and after the run. The successor uses background-only
strips above and below each glyph, verified against the observed keyboard
frames. Evidence is under `r11-format-native-hdd-numeric-bands-v1`.

The next private run verified all ten numeric focus positions in both
directions and entered the initial `0`. It moved back to `1` and issued one
verified A pulse. Three captures still showed only `0`. The attempt stopped
before Start and exited normally. The complete HDD and USB snapshots matched,
including 19 and 34 entries respectively. Serial submission, Format commit
and cold reopen remain open. Evidence is under
`r11-format-native-hdd-space-admission-v1/r11-format-space-01-controls`.

In the later isolated SDL-only Release comparison, the stock keyboard
accepted `01`. A measured third A on digit `2` left `01` visible in three
captures. The stock input probe recorded two exact A-only sample groups,
in order with the two accepted digits. It recorded no third exact
`0x1000` sample. This leaves the delivery of the third pulse, including
a possible combined button mask, unverified. The run stopped before
submission and closed normally. All 19 HDD and 35 USB entries matched.
Native Format commit and cold reopen remain open. Evidence is under
`r11-format-sdl-confirm-diagnostic-v1/r11-format-sdl-01-controls`.

The detached Social diagnostic build recorded the original Dashboard Lua
caller receiving XAM ordinal `227` success for slot 0 with sign-in state 1
(local). That witness preceded the Social transition. Two owned Social
captures showed the local account in the Dashboard header and the same
selected roster epoch. The Me tile was absent.

A second detached Release run observed the Dashboard's original listener
registration and delivery of sign-in `0xA` and storage `0xB` to that same
listener. The original refresh prepared a changed local owner for slot 0
before the Home-to-Social transition. Two later frames retained the same
local owner in the header and still lacked the Me tile. The process exited
normally. The next boundaries are the stock Lua receiver and Me slot
construction. The launch and controls receipts are under
`r11-social-owner-events-composed-v1` for `r11-avatar-editor-social04`.

Two direct Avatar Editor launch probes stopped before loading the title.
System refresh refused both the explicit shared read-only bind and the
read-only bind at the private local `data/system` path. In both cases the
application reported `C0000001` before title mount, and the isolated
supervisor reaped the app and preserved the installed files. These probes
leave the Editor's Dashboard handoff, rendering, editing and persistence
unverified. Cases
`r11-avatar-editor-direct01` and `r11-avatar-editor-direct05` are under
`r11-owned-avatar-executable-v1` and `r11-owned-avatar-executable-local-v1`.

The linked diagnostic narrowed the refusal to Flash device initialization
for candidate generation 1, with mounted generation 0. The same failure
appeared during standard mount setup and again before title mount. The
current initializer returned a Boolean at this boundary. It supplied no
specific error code. The isolated close required a signal, and a subsequent
process scan found no remaining members. Evidence is under
`r11-installed-system-refresh-refusal-v1` for `r11-avatar-editor-direct05`.

A refined diagnostic recorded `EBUSY` from `ContentNamespaceReady` when
the Flash initializer requested a subroot. A separate test against the real
storage implementation reproduced the refusal with a read-only bind and a
live reservation on an independent synthetic profile directory. The ordinary
path stayed accessible, and retiring the reservation made the bind accessible
again. This is the storage guard's conservative interpretation of an
unproven same-filesystem alias. Evidence is under
`r11-installed-flash-mount-refusal-v1/namespace-alias-probe-result.json`.

A controlled follow-up used the same seeded profile, diagnostic executable,
and launch options with all 174 System files copied into ordinary private
storage. Flash mounted and Avatar Editor title `584D07D1` started. Both
owned captures showed a guest crash dialog. The log reports a read at
`0x100000000` on guest thread `0x16`, at PC `0x920AC6BC`. The preceding line
records an unresolved call on that thread to XAM ordinal `0x640`,
`XamPackageManagerFindPackageContainingIndexedXEX`. Closing the window
then hit the native SYSTEM stop admission check and exited with code 1.
The supervisor reaped the process without a signal, and all source and
copied System files matched. Evidence is in
`r11-installed-flash-mount-direct06-v1/r11-avatar-editor-direct06-host-observation.json`
and the run's log and captures. Dashboard handoff, appearance loading,
rendering and persistence remain open.

The matching Editor calls ordinal `0x640` for `Database.gmsodf` before
opening a `NUIPACK` content handle. The installed `FFFE07DF00000008` package
under `FFFE07DF/00008000` matches the Metro asset manifest and contains that
member. The missing package lookup and the failed object dispatch are both
observed. Their causal relationship remains unverified. [Metro package inventory](sources/decomp-maps-assets/decoded_metro/reference/assets.tsv)

The same 17559 lookup runs during the existing native SYSTEM bootstrap to
resolve `AvatarAssetPack.toc`. That bootstrap checks the indexed path and
opens the retained installed source through `ContentManager`. The original
export dispatches a 16-byte request to app `0xFE`, message `0x25002`, and
returns the caller's extended error after successful dispatch. The current
ordinary title path lacks that message route. A shared route needs to preserve
the native index, caller status and package ownership through the following
`XamContentOpenFile` call.

The matching XAM receiver at `0x816EBC58` passes the four request fields to
the index search at `0x816E9BF8`. On success the search writes the package
path and a big-endian word from the native index metadata. It returns
`0x80070057` for invalid arguments, `0x80070002` for an absent index or member,
and `0x8007006F` when the output path cannot fit. The Editor provides a
`0x104`-byte path buffer. A package-size substitution would give other
consumers the wrong auxiliary value.

The installed manifest's real `Database.gmsodf` row points to package
`FFFE07DF00000008`. The original metadata reader takes auxiliary DWORD
`0x20449700` from that row's bounded package record. The installed PIRS
header carries the same version and the STFS directory contains the named
member. In the original TITLE path, `0x640` starts the FE request with a
private native overlap and waits for the original worker. The integration
needs to preserve both that completion and the later reference and packet
retirement. Evidence is under `indexed-package-640-contract-v1`.

A detached `0x640` change now calls the original XAM wrapper on the TITLE
caller. It checks the worker's copied FE packet and current installed source,
publishes the native path and auxiliary word together, and keeps scratch alive
through the native task retirement receipt. The existing `0x269` mount uses
its ordinary path. All six affected Linux Release translation units passed
syntax checks, and the patch applies after the Avatar task-lifetime change.
Guest execution and the subsequent `NUIPACK` mount remain unverified.
Evidence is under `indexed-package-native-bridge-v1`.

The combined detached overlay also passed all seven affected Linux Release
syntax checks. Reversing the combined patch restored all 19 pinned inputs
byte for byte. Its subsequent isolated Release linked, loaded the stock
Editor and closed normally. The prior undefined `0x640` call disappeared.
The replay did not verify the TITLE lookup's returned values or subsequent
`NUIPACK` access. Evidence is under `r11-avatar-indexed-compact-replay-v1`.

A longer isolated run reused the sealed System through the ordinary
read-only source setting. The active Editor took the preset fallback and
reached the stock picker. Real `5E0` and `5E1` wrapper calls returned zero.
The captured picker had no visible models, and the output buffers were not
verified. The next check follows one request through native completion and
the Editor's first reads of that CPU and GPU data. Editing and Save still
need independent tests. Evidence is under `r11-avatar-model-qualification-v1`.

The same Direct06 run also reported lost native Task tracking before the
unresolved Editor call. The first refusal occurred at
`ReturnDetachedAllocation`. The native allocator had returned a distinct
successful address for an Avatar Task, while the ledger had no reusable
entry in its 64 slots. The next recorded Close refusal and the SYSTEM stop
failure followed that point. The trace did not identify the other occupied
nodes or show whether native release observation was missing. A detached,
opt-in diagnostic captures the 64 ledger rows at that exact allocation's
first failed return and emits them once from the existing host reporter.
The Release syntax check and a 64-row model probe passed. The exact
diagnostic Release build also reproduced the Editor crash. It recorded
64 distinct Task addresses and generations, including 34 newest foreign
Avatar allocations, 26 execution-only rows, two resident physical rows
and two other persistent rows. None had a recorded destructor or free
milestone. Two older execution-only rows had active execution serials.
The investigation now centers on how the burst of Avatar allocations is
retired. Physical frees remain unobserved. The guest was fully reaped
without a signal after it exited with code 1. Both System trees matched
their manifests. Evidence is under `r11-task-capacity-observation-v1`.

The same replay joins 31 of those Avatar allocations to the original error
finalizer's calls to `0x816A2588`, with return PC `0x81965814`. The identity
fault refuses those completions before they can publish the failure and drop
the envelope's Task reference. The finalizer still frees its private job.
Three ledger rows have no matching completion sample. The ownership change
needs to reserve Task tracking before native allocation publishes a body and
preserve exact error completion for previously admitted work. The package
lookup import remains an independent Editor dependency.

The exact task-lifetime candidate passed the next owned Direct06 replay's
startup and close. The Editor remained visible on two captures and closed
normally. The replay again reached the successful animation submission sample
at count 32. A distinct animation request reached successful native writer,
core and job returns. The prior capacity failure and the sampled worker and
completion refusals did not recur. The visible Editor was still at its loading
screen and the unresolved `0x640` call remained in the log. Model display,
editing, payload persistence and complete native retirement still need their
own verification. Evidence is under `r11-avatar-lifecycle-compact-replay-v1`.

The SDL driver now uses the existing joystick lock for controller snapshots
and unregisters its event watcher before closing gamepads. The worktree
source matches the isolated Release build's SDL source byte for byte. The
private headless SDL test passed again after the source change. It observed
64 virtual edges across two concurrent sample and hotplug cycles, then
dispatched hotplug with a second SDL owner after driver teardown. Native
Format missed pulses before this change and their cause remains unverified.
Evidence is under `r11-sdl-snapshot-rundown-v1`.

A separate isolated Format run started the stock numeric keyboard empty,
confirmed Right moved focus from 1 to 2, and sent a single measured 180 ms A
press. Slot 0 had 46 of its 64 state-transition entries used before the test.
The field stayed empty on three captures. The native host-state trace and
the original A-only sample both stayed silent, while the text pump continued.
This reproduction narrows the missing input to the state-read boundary or
earlier. A retained SDL edge joined to the actual native read attempt can
distinguish device delivery, sampling time and host filtering. The two
disposable device trees and the installed System passed byte verification
after normal close. The run stopped before Format submission. Evidence is under
`r11-format-native-a-short-probe-v1`.

The detached input witness passed exact Release syntax checks in the SDL
driver, InputSystem and native input driver. It joins one SDL press and
release on the captured virtual device to existing native reads, separating
raw SDL state, host filtering and the final report to the guest. A distinct
capture epoch prevents reads from an earlier owner session from being
credited after reopen. The diagnostic defaults off. The live witness still
needs qualification. Evidence is under `r11-format-a-event-witness-v1`.

The private input-witness overlay also linked against the combined R11
Release after rebuilding the SDL constructor and its factory together. Its
launcher passed isolated System, controller-device and storage preflight.
It retains the genuine Format cancellation and one stock numeric-keyboard
press, with a new writable research mount and read-only checkout and input
directories. The one-press run and a separate Format commit and cold reopen
remain open. The link and runner are under `r11-format-a-witness-combined-v1`.

The first launch attempts stopped in the private harness before starting
the guest. After checking the imported helper and the isolated tmpfs pins,
the third attempt created the dedicated virtual gamepad but SDL could not
enumerate it. The controller closed and removed its node. An independent
mount check found that the earlier read-only binding carried `nodev` on
`/dev/input`. The harness now uses the same device-capable binding as the
owned Guide replay and pins the earlier build's source snapshot. The stock
Format input witness still needs a real guest run. See
`r11-format-a-witness-combined-v1/private-pad-mount-audit.json`.

After exposing the exact shared Format lock, attempt 05 admitted the
isolated Release, observed the virtual pad on slot zero, and started the
application. Standard mount setup reported that the installed-system source
was unavailable. The harness closed before sending controller input.
The process exited zero, the controller closed, and the installed System
digest stayed intact. This startup refusal leaves Format input, commit and
cold reopen unverified. See
`r11-format-a-witness-combined-v1/r11-format-a-witness-05/result.json`.

## December 10 Release build and native Editor handoff

The Linux Release build linked the application and all five direct test
executables from the measured checkout. Its lowest recorded project free space
was 31,727,415,296 bytes. The reused generated header reports `2418ae0aa3`.
The build request records checkout `678d9f10df35` and the dirty source hashes.
Generate the version header from the accepted release source before packaging.
The initial suite run passed network, VFS and UI.
Restoring an independent `/dev/shm` mount in the private test namespace
resolved the base suite's mounted-volume case. The full base rerun passed.

The first full kernel run exposed test isolation defects. A media test raised
the process-wide reserve for the common filesystem above its capacity and
affected later kernel fixtures. Two following cases passed alone and failed
when run after the space-refusal test. The refusal now has its own direct test
process under `[.media_reference_native_space]`. The ambiguous Task regression
also indexed an unallocated second deque element. It now appends a duplicate
of a live row so the lookup actually encounters both generations. After
relinking just the test executable, the full kernel rerun passed 282,325
assertions and the separate space-refusal case passed 15. With a verified
private System image and fixture state on one mount, the installed codec and
profile-default cases passed 68 and 155 assertions. The installed profile
suite still reported 15 failed assertions across save ownership, checkpoint
metadata and publication. Two earlier asset-capture failures cleared, and
the expanded writer case reached a failed roster-commit assertion.

The current Linux Release opened the original 17559 Avatar Editor through
Guide Settings, Profile, Edit Profile and Avatar. GamerProfile bound both
`0x646` and `0x647`, the Editor launch returned zero and title `584D07D1`
became the foreground title. The first captured Editor image was blank.
The harness requested window close immediately after the title appeared.
The native teardown logged its entry and the inferior exited on SIGSEGV.
The same run logged repeated unresolved `XamPngDecode` calls. The two
observations do not identify a common cause. Both installed System receipts
verified the retained source bytes and all owned processes were reaped.

The supplied Metro maps identify PNG decode at `0x816B11C0` and extended
encode at `0x816B1140`. The original XAM wrappers send `0x24002` and `0x24001`
to app `0xFE` with `0x1C` and `0x20` byte requests, respectively. The stock
Editor decode call at `0x920B8840` supplies the input and output buffers and
their byte counts, with the final three parameters zero. The Editor also
imports extended encode for its capture/save path. Qualifying this family
requires the original request owner and completion behavior in both TITLE
and SYSTEM, as well as the rendered and saved result.

The pinned 17559 XAM image traces both requests through app FE's
`0x816BD930` provider. Its image family calls `0x816B10A8`, which
dispatches decode to `0x816B0D98` and encode to `0x816B0BA8`.
`0x816A3128` takes the direct route only for SYSTEM with no overlap.
It uses the start path for TITLE and overlapped SYSTEM requests.
The image handler completes a supplied overlap through `0x816A2588`,
with the HRESULT and the handler's byte-result word. Decode checks both
dimensions against 2048 and compares the linear or surface extent to the
supplied output capacity before writing rows. The optional surface path
has its own stride and finalization. The trace is static evidence for
implementing the guest route and qualifying its buffer leases. See
`cache-committed-members-final/png-stock-protocol.json` under the
`r12-durable-release-current-v1` evidence directory.

The linear synchronous `0x835` route now binds the pinned native export
through the same original-caller executor. It borrows the compressed
input and writable output backing for the native call and preserves the
native HRESULT. The direct kernel content/ABI tests passed 275 assertions.
See `native-png-linear-build/direct-result.json` under the same evidence
directory.

The isolated direct launch of the supplied Avatar Editor title
`584D07D1` reached its dashboard with a visible 3D avatar and textured
menu tiles. Eleven sampled TITLE calls to `0x835` returned native zero,
with the final sample at observation 64. Four owned frames, a normal
close and matching System hashes are retained under
`native-png-linear-build/editor-direct-observation`. The separate
Dashboard run stopped at the first Guide capture, which still showed
Dashboard Home. It provides no Editor handoff evidence.

The encode handler reads input rows from base, width, height and stride.
Its output capacity is an in/out DWORD read before encoding and rewritten
from the writer's remaining count. Bit 0 of the encode flags selects the
alpha lane. The legacy export supplies flags zero and forwards its overlap
as the final extended argument. The synchronous route lends a private
capacity word so a later guest write cannot enlarge the admitted output
buffer. It bounds the returned count and copies it back after the native
call. The Linux Release linked. Its focused kernel content/ABI run passed
288 assertions and its default kernel suite passed 282,354 assertions.
See `native-png-encode-build/{application-result,direct-result}.json` and
`native-png-encode-build/full-kernel-complete-run/result.json`.
The supplied GamerProfile image has two concrete synchronous consumers.
`0x90109F80` and `0x9010AD54` decode into 16 KiB linear buffers, and
`0x90109FF4` and `0x9010ADDC` use legacy encode with no overlap to produce
32 × 32 pictures from 128-byte source rows. Metro Dash's `0x922949F4` calls
EncodeEx with flags zero and forwards the caller's overlap. The two guest
paths make both synchronous and asynchronous encode relevant to this gate.

The matching Metro Editor maps identify `0x923116D4` as the `0x836` import.
The capture job's vtable at `0x92006FB4` gives the submit routine at
`0x92207070` and the source-buffer cleanup at `0x922070C8`. The call at
`0x9220709C` passes the packed pixels from `job+0x2C`, width and height from
`+0x34` and `+0x38`, stride equal to four times width, and output from
`+0x3C`. The count lives at `+0x40`, the flags are 1, and the embedded
overlap starts at `+8`. The Editor translates `0x800703E5` to `0x8000000A`.
Its submit path at `0x92206638` zeroes the 28-byte overlap before calling
the job vtable. This capture submits without a caller event.
Its poll at `0x92206730` waits for that overlap's status to leave `0x3E5`
before running the job's completion method. Its cancel at `0x922066C8`
calls `XMsgCancelIORequest(overlap, 1)` at `0x922066F8` before cleanup.
`0x92207058` returns the resulting output pointer and count to the next job.
This is a separate lifecycle from the appearance settings write through 5E4.

Native Start stores the same overlap in the copied XMsg envelope at `+8`
and installs the envelope at `overlap+8` before publishing pending status.
The FE image provider calls common Complete from `0x816B1120` using that
overlap. Complete writes the count and extended HRESULT before the terminal
status store at `0x816A2630`. The encoder's scratch count therefore has to
reach the original count word before that store. The scope must authenticate
the copied FE request and its Task rather than correlate a reused overlap
address alone. The provider may finish before the outer wrapper returns.
Buffer access ends at publication, while native envelope and Task retirement
have their own completion boundaries. The original Cancel at `0x816A26F8`
uses the active envelope and Task for `wait=1`. The current fallback Cancel
only waits on the caller event once dedicated media and format routes have
been considered. Async encode needs its matching native Cancel route and
retirement proof before the Editor can safely reclaim the job. The optional
decode surface also needs its matching ownership path. The pinned bytes and
instruction evidence are in `native-png-encode-build/native-encode-lifecycle-static.json`.

The isolated Gamer Picture attempt on the encoder build showed the preset
page with no selectable model before its authenticated main-menu deadline.
The test issued no controller actions and closed normally. Stock System hashes
and the six managed profile payload/header hashes matched the earlier
rendered Editor run. At the same observed `5DE` local manifest read the
rendered run returned zero, while the preset run returned `0x8007065B`
before its first logged PNG decode. The stock F3/600003 handler at
`0x81982518` resolves the user with mask 7 and then reads the dashboard
avatar setting `0x63E80044`. The native wrapper's terminal result alone
cannot determine which stage failed. Both runs recorded successful linear
decode samples. The preset run did not exercise picture submit or save.
See `native-png-encode-build/gamer-picture-observation` for the capture,
controller record, exact build and exit receipts.

A second run of the same encoder ELF with register cuts reached the rendered
model and Editor main menu. At `0x81982544` the mask-7 user lookup returned
zero. Both avatar settings calls and the public `5DE` return also returned
zero. The test closed normally and preserved both System hashes. This
qualifies the observed successful read path on the encoder build. See
`native-png-encode-build/manifest-provider-observation-03/verification.json`.

Another Gamer Picture attempt captured the failing route with the same ELF.
The mask-7 user lookup again returned zero at `0x81982544`. This time the
settings read returned Win32 `0x65B` at `0x81982488` and the title received
`0x8007065B`. Static inspection identifies the read as FB/B000C, submitted at
`0x816B17E4` with a `0x28`-byte payload. FB dispatches it through `0x8190A518`
and `0x8190A000`. The read wrapper maps both a negative Start result and a
nonzero synchronous wait result to `0x65B`. The next narrower boundary is
the original Start and FB completion status. The failure preceded picture
submission and the process closed normally with both System hashes intact.
See `native-png-encode-build/gamer-picture-observation-02/xenia.log`,
lines 6680–6685, and its exit receipt.

The follow-up confirmed that the candidate has the pinned `0x22A` bridge
installed at `0x816B16A8`. The failed run reached that export and recorded
the same `0x65B` on return, with no recorded FB producer or completion cut.
The reported runtime failure belongs to the bridge's shared settings reader.
FB/B000C provides the reference contract for resolving the reader mismatch.
The reader's existing bounded Debug trace now includes single-account
dashboard reads by explicit XUID. It records the failing capture, lookup or
publication stage.
See `native-png-encode-build/manifest-provider-observation-04/xenia.log`,
lines 2266 and 6484–6492.

The diagnostic Release relink loaded the same System and reproduced the
successful branch. The bridged reader requested `0x63E80044` with a 16,648-byte
capacity and published one 1,000-byte binary setting. The candidate returned
zero in the reader and public manifest export. The guest closed normally
with System preserved. The outer log parser then encountered a non-UTF-8
debug line. The raw log and independent exit receipt remain available under
`native-manifest-reader-observation-build/reader-observation-02`. Lines
52227–52264 contain the matched read. The failing reader stage remains open.

The settings reader also returned an error when a different thread held
the kernel namespace lock during a host-only Account inventory check.
A controlled test reproduced this for both signed-in and signed-out XUID
reads, before any mount could wait for the namespace. The inventory now
uses its existing profile metadata lock. The actual registered mount still
validates the source and acquires the namespace outside that lock, and the
reader still checks the exact identity at publication. See
`profile-read-namespace-qualification/control/specific-regression/catch.xml`.
The control failed four assertions. The corrected executable passed 99
assertions in the focused contention case and 787 across the settings
reader suite. That suite still covers rejection of an actual contending
profile metadata owner during publication. The earlier stock Editor failure
did not record enough internal data to tie it to this particular defect.
See `profile-read-namespace-qualification/corrected/{direct-result,provider-result}.json`.

The corrected Release reached the stock Editor main menu with the offline
profile's model and accepted controller input through Awards to Gamer
Picture. The stock scene rendered the same avatar and displayed “This
feature is only available with an Xbox Live profile.” It offered Back and
the test closed normally with both System hashes preserved. This qualifies
the observed offline restriction on this capture action. The local
appearance edit and durable Save and Exit path remains a separate test.
See `profile-read-namespace-qualification/corrected/gamer-picture-controller-route-02`.

The same corrected Release accepted a separate local Hair Color change.
The model preview changed from brown to black, and controller input reached
the stock Save and Exit action. The Editor's manifest write returned
`0x80070525` at `0x920C27A8` and displayed its stock storage error. The
profile's manifest and appearance hashes matched before and after, and
the profile sync cut did not run. Current source maps `0x525` from the
bridged settings writer when its writer capture yields no model. The earlier
roster-preparation refusal is a candidate for this run and still needs a
matching receipt. The capture harness lost its owned process after the
error frame and reaped the isolated case. Both System hashes matched.
See `profile-read-namespace-qualification/corrected/stock-local-appearance-save/{save-result.json,post-save-frame.png}`.

### Bootstrap roster alignment and local avatar writes

The unchanged-owner startup alignment can wait for the old Guide frame while
the Editor is rendering on its title path. The original preparation paused all
occupied profile database models during that wait. The alignment now retains
its slot, Account and source reservations, and excludes writers at native entry
instead of preparation. Ordinary roster changes retain the earlier exclusion.
Native entry validates the source again and either pauses all affected models or
unwinds the pauses it acquired. A real in-flight writer can still refuse native
entry, and cancellation releases the prepared alignment.

The focused Release test passed 184 assertions for writer admission, real
contention, cancellation and unchanged-owner publication. The unchanged-frame
and reader filters passed 597 and 787 assertions respectively. Receipts are under
`r12-durable-release-current-v1/bootstrap-alignment-gpd-write-qualification`.

On the same build the stock Editor's Save and Exit action changed the durable
local appearance from SHA-256 `e274e4adc15d…` to `b8734a2547db…`. The XUID and
body type matched. A second process opened the same disposable store without
reseeding, read the exact saved appearance and rendered the dark-haired model.
Both processes closed normally and both installed-System copies were preserved.
See `stock-local-appearance-save-01/save-result.json` and
`stock-local-appearance-restart-01/{restart-result.json,editor-4.png}` under that
qualification directory.

The stock Save and Exit action still returned `0x80070002` from `5E4` before
reaching the Editor's ProfileSync call. The matching XAM image shows a successful
settings write proceeds into the temporary `ProfileAssetCache` mount, then
writes the avatar asset list under `AvatarAssets`. A `Partition1` open returned
`0xC0000043` immediately before the manifest error in the same log.

A replay with original PPC cuts confirmed a second failure path. The
appearance bytes again reached disk, while the host published profile-setting
completion `0x65B`. The settings return at `0x8198285C` was `0x65B`, and the
Editor received `0x8007065B` before the asset-cache mount. The remaining
in-process transaction stage responsible for that return needs its own receipt.
See `stock-local-appearance-cache-trace-01/save-result.json` and `xenia.log`.

### Storage root coordinates used by the stock avatar cache

The matching 17559 XAM uses the local XUID to obtain its profile device
before opening the temporary asset-cache mount. A diagnostic replay captured
this sequence on an unedited Save and Exit call. The profile-setting writer
returned zero, the read-only HDD root open from `0x8167D310` returned
`0xC0000043`, and device resolution returned Win32 `2` at `0x816DBC9C`.
The temporary mount propagated `0x80070002` to the Editor before the asset
list writer or ProfileSync ran. See
`save-causal-build/observed-save-01/xenia.log`, lines 8051–8062, under the
same qualification directory. The replay deviated before reaching the intended
Hair Color selection, so its unchanged profile is a control for this native
failure path.

The HDD root enters host storage as an empty relative coordinate. Converting
the concrete path back to a lease coordinate yielded `.` for the same directory.
That derived value looked like invalid ancestry to the conflict check, so a
descendant's reservation blocked a non-structural root open. Lease tracking and
overlap checks now use the same empty coordinate for the retained directory
itself. Guest-supplied dot paths still fail validation. A descendant remains
exclusive and a structural rename of its parent still fails with the
reservation live. The controlled Release fixture failed two assertions before
the change and passed 23 after it. The corrected stock guest also opened the
HDD root successfully during startup. See `volume-root-coordinate` under the
same qualification directory.

The full VFS executable passed 10,338 assertions with the corrected storage
objects. The direct base executable passed 31,012 assertions with an isolated
`/dev/shm` mounted as its own filesystem. In the first base run the sandbox made
`/dev/shm` a directory on its synthetic `/dev`, which failed the test of host
mount-root format eligibility on both the old and corrected storage objects.
The same case passed with the separate mount on both builds. The initial
failure and corrected results are retained in the qualification directory.

The edited Save and Exit replay on the corrected executable still failed.
All 16 controller actions reached their expected sequence and the Hair Color
choice rendered. Before Save, an original SYSTEM avatar Finalize completion
returned without the host's matching client-publication receipt. The service
recorded its first uncertain state at site 52, and `5E4` was refused with
`0x8007139F`. The selected appearance stayed unchanged on disk in this run.
The case exited with status 1, reaped all owned processes, and preserved both
System copies. This failure occurred before the repaired root open could be
exercised by Save. The next check is to pair this completion's entry, client
status store and return against the actual overlap, envelope and Task. See
`volume-root-coordinate/corrected/observed-save-01/{save-result.json,xenia.log}`.

The diagnostic retest on the corrected storage objects exercised a separate
failure. The edited GPD and its Done record were durable, and the model commit
guard was acquired. `TryCommitSnapshotCache` then returned `EBUSY` before
model/cache publication. The bridge completed with `0x65B`, and the Editor
returned `0x8007065B` before the temporary avatar cache mount. The process
closed normally with the changed appearance on disk and both System copies
preserved. This pins the intermittent settings failure to the final VFS cache
admission. Its refusal can distinguish namespace contention, changed capacity
and a live entry. The probe captured the aggregate status, so those cases
remain unresolved. The probe did not reproduce the separate missing client
publication receipt. See
`volume-root-coordinate/completion-probe/observed-save-01/xenia.log`,
lines 10672–10679, under the same qualification directory.

### Ordinary settings publication across namespace contention

A narrower replay identified both points of contention on an edited Save and
Exit. One run reached durable Done and failed to acquire the namespace for
cache preparation. The second reached final cache admission and recorded
`kNamespaceBusy`, with the same durable state. In both runs the `5E4` settings
callback returned `0x8007065B` after writing the appearance and before the
native asset-cache operation. Both guests closed normally. See
`volume-root-coordinate/cache-admission-probe/observed-save-{01,02}/xenia.log`.

Ordinary settings transactions now wait for the namespace during cache
preparation, before entering the filesystem and model publication guards.
If final admission encounters namespace contention, it drops both guards,
lets the competing namespace owner leave, and revalidates the original
prepared plan. The same pending request and durable intent remain owned
through handoff. The first implementation permitted one revalidation. After
a stock run observed two successive refusals, the retry path uses a 250 ms
budget for revalidation work following actual contention. There is no sleep
or periodic wake. Native SAVE callers retain nonwaiting admission, and
retired sources, active entries and exhausted contention retain their errors.

The direct regression held the namespace on a second thread and observed the
physical Done record. The control incorrectly completed early and returned
`EBUSY`. The corrected writer waited, committed the original model generation
once, and exposed the new setting. The focused test passed 57 assertions, the
GPD transaction group passed 1,355 and the publication phase group passed 403.
See `volume-root-coordinate/settings-handoff` under the same qualification.
The first fixture's observer attempted to read the guarded journal during
publication. It was replaced with passive observation of the final filename,
and both controls and corrected executables were relinked with that fixture.

The one-handoff diagnostic also recorded an actual final `kNamespaceBusy`
followed by successful model/cache publication. The native settings callback
returned zero. The guest then opened the HDD root and queried its size
successfully. The subsequent profile-device search looked for
`F1411111FE017751` under the profile content type when the local profile's
actual XUID was `E0300000EDF06641`. The lookup returned Win32 `2`, which
propagated through `5E4` as `0x80070002`. See
`volume-root-coordinate/settings-handoff/terminal-probe/observed-save-01/xenia.log`,
lines 9928–9942.

The guest `_snprintf` integer conversion computed an unsigned remainder with
a signed quotient. The old algorithm reproduces the malformed XUID exactly.
The formatter now divides the unsigned magnitude throughout, including signed
minimum-value conversion without signed overflow. It preserves the original
profile identity and directory names. The control failed seven of 12 direct
assertions. All 12 pass with the corrected formatter, covering uppercase
profile-style formatting, full-width hexadecimal, octal and decimal, signed
minimum and ordinary 32-bit formatting. See
`volume-root-coordinate/settings-handoff/integer-format` under the same
qualification directory.

The integrated Release with both changes passed the focused formatter,
transaction and publication-phase groups. Its first native run stopped on an
unaccepted Right input in My Features. The follow-up verified that focus was
still on Hairstyles before retrying that input, then reached Hair Color and
Save and Exit. The stock Avatar Finalize path again returned without a matching
client-publication receipt. The later `5E4` request returned `0x8007139F`
before the settings callback or device lookup. Both System copies matched, the
guest's appearance stayed unchanged, and all owned processes were reaped.
That attempt stopped before exercising the corrected stock device lookup.
See `integer-format/{integrated-result.json,observed-save-01,observed-save-02}`
under the settings-handoff qualification.

### Stock profile Account mount after Avatar save

Two isolated stock Editor runs changed Hair Color, submitted Save and Exit and
committed the same updated appearance to the dashboard GPD. The native settings
caller returned zero at `0x8198285C`. Stock XAM opened the HDD volume, queried
its capacity and resolved the full, correct profile path. The separate asset
cache update then failed in both runs. The intermittent missing Avatar Finalize
receipt from the earlier run did not recur in these two edited saves.

The matching 17559 XAM first tries its native roster, then enumerates local
profiles when that lookup misses. It found the offline profile in that fallback
and invoked `FE/0x23004` synchronously. The request gives the provider a native
device DWORD at `+0x00`, an offline XUID QWORD at `+0x08` and a borrowed Account
output pointer at `+0x10` in a `0x18`-byte packet. The provider derives a private
mount alias and checks the package path before reading and authenticating the
`0x194`-byte `Account` member. This path is separate from Afterdark's host
profile roster and Account load.

A repeat with the same disposable profile submitted stock Save and Exit with
its current appearance. The path builder succeeded and `NtQueryFullAttributesFile`
returned `STATUS_SUCCESS` at the original package-check caller. The stock
helper `0x816E0540` rejected the directory attribute in its file-only branch.
The next disposition returned `0x80070003` and the Editor asset-cache call
returned `0x80070002` before native Account I/O. The fixture has an existing
`Account` member inside a loose profile directory and a `0x148` legacy aggregate
sidecar. This identifies the package-file presentation as the first failure in
this request. The underlying Account payload was never read by this consumer.

Keep the kernel's truthful directory attributes. The storage/profile boundary
must publish a validated native package view of the same profile before stock
XAM mounts it. Existing loose-profile repair can replace missing or empty
aggregate metadata. The mount census activates a signed `CON ` layout only
after it exists. `FreshProfileConEpoch` can preserve the exact legacy sidecar
and payload through that transition. Its production repair caller needs the
exact Account/source admission and complete metadata from the
[native package producer](#recovered-native-container-headers-2026-11-25).

New profiles need the same package contract. Both registered `230` and host
creation end in `CreateInitialPackage` through `CreateProfileDetailed`, using
the loose package recipe. The recovered metadata producer and source binding
therefore belong in both initial publication and legacy repair. Keep new
creation inside its existing transaction and require the repair transaction
to preserve existing Account, XUID, GPDs and owned content. Validate the
resulting file view with `FE/0x23004`, the Account read and the asset-cache
update, then repeat Save and Exit and cold reload.

The V13 wizard now has a runtime example where initial storage writes and live
attribute lookup both succeed, and `FE/0x23004` still rejects the loose package
view. The [Metro lifecycle trace](17559-metro-avatar-lifecycle.md#current-runtime-evidence)
records that distinction. The installed 17559 XAM was reverified against the
original cold-create cut. All 14 function windows, 46 direct edges and 12 ABI
pins matched the retained contract. See
`ordinary-signed-profile-20261211-v1/metro-cold-profile-producer-pins-v13.json`.

The current `230`/`234` route owns a host-created result, while the original
nonblocking `230` worker allocates and frees a guest task packet. Both result
calls need the same producer's ownership. Native `8167EFC8` obtains the real
console ID, selected-device identity, localized XUID spelling, title name and
default/title pictures for its complete `0x93D6` metadata. Its original task
passes that metadata to `81686DA0` after the first directory operations. Those
directory operations and the raw creation must share the exact absent-package
claim. `StfsCreateDevice` currently opens an existing folder policy or a packed
read-only PIRS container. The provisional, writable CON has a distinct absent
before-state and requires the corresponding private member mount. Its native
Account and direct checkpoint/close receipts can then feed the same signed
package verification and durable publication as later SAVE operations.

The current `ContentMutationOwner` already journals and recovers a complete
initial tree with its Header. `NativeFolderContent` already recognizes a
verified signed package during source mount preparation. The V14 candidate
reuses that policy preparation for one newly committed package. The new HDD
entry retains the policy, and a raw open follows the same existing backend
used after restart. The folder's Account and member layout stay in place.
The exact source, mount and policy checks happen before the entry can become
visible, without rebuilding the existing tree. The component fixture starts
from already signed bytes and compares the mounted raw read with the persisted
header. The guarded V14 Release build completed with its Git index preserved.
The two direct package-publication cases passed 75 assertions. The regular
package case retains an open sibling on the same mount. The signed case
checks rejection of a stale generation, raw file attributes, exact signed
header reads and unchanged Account bytes. All five V14 executables then
passed directly with 31,369 base, 11,204 network, 285,330 kernel, 10,834 VFS
and 4,863 UI assertions. On the existing disposable signed profile, the
stock Editor reopened at the previously saved hair color and exited normally.
The saved swatch matched its reference exactly. Account, GPD, Header,
AvatarAssets and installed System hashes matched before and after. This
was a read-only replay of the saved appearance. The original wizard still
needs its writable staging
mount and authenticated producer. A separate retained-stage prototype demonstrates the
mutation layer with detached synthetic members, but duplicates the current
creation preparation and supplies no guest writable mount. Reuse the existing
creation namespace and finalization within one owner as the native participant
is introduced. For existing profiles, keep the authenticated Account and
complete historical before-image under the existing repair authority.

The current checkout's streamed importer uses a completion receipt that holds
both package and Header reservations through consumer publication. That code
landed after the archived private-stage prototype. The prototype was rebased
in an isolated source directory so ordinary creation, streamed creation and
private staging can share the namespace reservation and journal preparation.
The rebase preserves stream withdrawal, exclusive completion custody and
restart reobservation. The isolated Linux test executable passed 80 cases and
7,362 assertions for private-stage interruption, ordinary package mutation,
stream publication custody and restart recovery. All seven affected base
objects were rebuilt against the rebased header. The candidate remains
isolated from the checkout. Source and test evidence are under
`ordinary-signed-profile-20261211-v1/rebase-cold-package-reservation-v15`.

The follow-up isolated candidate passes the two existing reservations to the
completed-publication owner after durable Done. A test forces an unrelated
root to fail before commit, then commits on the actual root and closes the
producer. Writes to the real Account and Header remain fenced until the
consumer releases its owner. A mismatched receipt is refused. The Linux run
passed 81 cases and 7,409 assertions, including the earlier recovery and stream
checks. This qualifies storage ownership. The live publication path still
needs to prepare its raw policy from the admitted Header and package layout
while those fences are held. Ordinary-source recapture is outside that
admission. The candidate and test receipt are in
`ordinary-signed-profile-20261211-v1/cold-package-reservation-custody-v16`.

The V17 component captures the committed package layout and Header through
those same held reservations. It checks the exact receipt key and physical
identities before accepting the layout. The binding records the originating
ordinary source so it can still qualify after reservation release. The
test refuses ordinary capture while fenced, a mismatched key, and an open of
the same host path without the original source lineage. The isolated Release
rebuild covered 14 affected base-library objects and the direct executable
passed 81 cases and 7,426 assertions. These results cover synthetic committed
bytes and a private scoped observation. The native profile producer and
public mounted-file handoff remain unverified. The source patch and direct
test receipt are in
`ordinary-signed-profile-20261211-v1/cold-package-publication-observation-v17`.

V18 connects the initial publication receipt to the same signed Header
validator used on a cold mount. It checks the exact committed member census.
The retained namespace policy binds the committed values to the registered
source without carrying its temporary metadata guard into the VFS join.
The mounted tree attaches the validated raw leaf in place. The existing
ordinary package path keeps its ordinary storage checks. The new regression
commits a signed fixture with both reservations still held, tests rejection
of stale source and mismatched package identity, then opens and reads the
normal raw file after the owner releases custody. The guarded Release build
and direct qualification are in progress.

The next native boundary uses the original raw XFile identity throughout.
At `0x81686EE0` the original constructor calls `NtCreateFile` with
read/write access, share access 1 and disposition 2 or 3, controlled by
bit 16 of its flags argument. The constructor copies the returned handle
into the `0x58` mount packet at `+0x18`. It writes signature class 2 at
`+0x53` and calls `StfsCreateDevice` at `0x816871B8` while the device is
still provisional. The existing read-only packed branch accepts class 4
and existing folder mounts require an authenticated Header before image.
The initial writable operation needs an exact handle-owned stage before
either of those normal open paths.

The stock profile worker calls the direct Flush and Close workers at
`0x81686D48` and `0x81686D54`. The surrounding routine returns its saved
result in r31 at `0x81686D58`, independently of both returns. The close
worker also preserves its own earlier status across the dismount call.
The producer integration needs the actual raw checkpoint and dismount
receipts before it can publish the new profile for sign-in. The pinned
instructions and kernel import rows are in
`ordinary-signed-profile-20261211-v1/metro-cold-profile-raw-create-handoff-v18.json`.

Inside the provisional member mount, the cold Account branch calls the
original file-open wrapper at `0x81686BDC` with disposition 2. It retains
the returned handle in r28 and validates the input Account. The original
selector-1 obfuscation at `0x81686B7C` consumes `0x17C` bytes. A synchronous
write at `0x81686B94` sends exactly `0x194` bytes on that same handle. The
worker checks the transferred count. It passes r28 to the actual
`NtClose` wrapper at `0x81686CF4` and continues cleanup independently of
the wrapper result. This is the contour that must attach the private
Account member, its real write and its terminal close to one create owner.
The existing-profile Account read and rewrite enter other branches and
retain their existing authorization.

V19 isolates the Account store behind the existing initial stage. It
accepts a whole envelope on the stage's exact private file and uses the
observed write count, retained file identity and completed close to admit
the Account to the same initial journal as the sibling profile files. An
abandoned writer cannot be filled by the fallback recipe. Cancellation
revokes new writes and keeps the fences until an already-open file closes.
The isolated Linux executable rebuilt 14 affected base-library objects and
passed 655 assertions in the initial-stage cases. Those cases cover exact
byte persistence, incomplete close, duplicate admission, cancellation with a
retained writer, and destruction without a close receipt. The stock Account
codec and kernel File admission remain outside this storage component.
Verified instruction pins, the candidate patch and its test artifacts are under
`ordinary-signed-profile-20261211-v1/cold-package-native-account-writer-v19`.

The Metro no-extra Header path writes `0x344` bytes of prefix,
`0x93D6` bytes of metadata and `0x8E6` actual zero padding before
the class-2 mount. The mount copies the 36-byte descriptor from the same
metadata and uses a `0xA192` context. The later `C628` checkpoint rewrites
`[0,0x971A)` on the same raw file. The extra-length field is zero, so that
checkpoint skips its second write and retains the original aligned padding.
The signed Header validator still authenticates through `0xA000`.

The V20 component records those bounded writes and checks the provisional
packet against the staged bytes and expected profile identity. That stage
can accept the original descriptor before the member allocation updates it.
The checkpoint then uses the existing signed Header validator and returns
owned bytes for publication. The isolated Linux executable passed two
cases with 43 assertions, including rejection of mismatched mount fields
and incomplete initial writes. It accepted a genuine local signature over
the retained aligned bytes and refused the same Header after tampering.
The containing guest operation still owns
the actual File and Device, Control 4, Flush, dismount and publication.
The verified 28 instruction words, seven branch targets and candidate
sources are in
`ordinary-signed-profile-20261211-v1/cold-package-native-con-header-v20`.

The stock allocation checkpoint brackets the original device at
`0x81680EA4` and `0x81680FA4`. Control 2 allocates, Control 3 returns the
36-byte descriptor, and the native caller checks both results. It compares
all 36 bytes against the descriptor in its raw Header context. On change it
signs and writes that Header, sends the same descriptor to Control 4, then
checks the raw Flush result. The Control 4 return is discarded, so final
publication must capture that acknowledgement independently.

V21 joins the private Account writer and staged profile members to the
existing canonical STFS allocator. The stage matches the actual stored
member digests and transfers the already-owned recipe buffers in journal
census order. That supplies stable allocation bytes without reopening or
hashing each staged file again at the handoff. Commit retains the existing
on-disk revalidation. The retained allocation reader loses permission when
the new-package stage retires.

The isolated integration test passed 66 assertions. An actual canonical
descriptor and hash proof were built from the sealed members. The fixture
signed that descriptor with the local CON signer, committed the Header and
members through the ordinary initial journal, and re-read the exact stored
bytes. The underlying stage suite also passed 655 assertions after rebuilding
14 affected base objects. The original guest control carrier did not run.
The native close path still needs to preserve the resulting compact map with
the signed Header. The existing canonical readers require a validated legacy
before-image, so a fresh native package needs an explicit absent origin.
The source, tests and 13 verified words and seven branch targets are under
`ordinary-signed-profile-20261211-v1/cold-package-member-allocation-v21`.

V22 adds a proof-bearing `XEPCM003` map for an exact absent-before native
create. The allocation retains the sealed stage source and its package and
managed-volume identities. The compact encoder reuses the member digests
already checked by the initial journal. It binds the map only when the real
aligned Header is locally authenticated and carries that allocation's
descriptor. The proof-only and full cold readers recognize the absent
origin. Formats `001` and `002` still require a valid legacy before-image,
and subsequent canonical edits preserve the original lineage.
The isolated Linux integration case passed 93 assertions. It rejected a
locally signed Header with a different descriptor and a checksummed
`002` map with its legacy origin missing. It committed the `003` map with
its original signed bytes, closed and reopened the managed volume, and
reconstructed the exact descriptor and nested member proof through the
full cold decoder. The stage cases passed 655 additional assertions.
The existing mounted raw-package consumer compiled against both proof
markers. The candidate, build inputs and test results are in
`ordinary-signed-profile-20261211-v1/cold-package-fresh-canonical-map-v22`.

Live raw creation can use the existing managed-leaf dispatch only after the
real device and parent directories resolve. `OpenFile` refuses a missing
parent before consulting a leaf policy. The initial operation must therefore
join the stock directory work before admitting its temporary exact-leaf
policy. Its raw handle also survives independent references from
`StfsCreateDevice` and the member mount. Use actual guest handle release and
dismount receipts to qualify publication. A File destructor alone provides
no evidence of the original close result.

The stock Account wrapper maps its Win32 disposition 2 to NT
`FILE_OVERWRITE_IF` (5), forwarding it at `0x8171C090`. The same stock close
path may revisit the Flush worker before it calls `IoDismountVolume`, then
calls `NtClose` at `0x81681140` with the original raw handle retained at
owner offset `0x14`. The close worker saves a separate status across these
calls. These distinctions matter for a truthful initial create receipt.
The checked instructions and branch targets are in
`ordinary-signed-profile-20261211-v1/cold-package-provisional-stfs-mount-v23/metro-provisional-close-contract.json`.

V23 puts the provisional Account file behind an exact managed-device VFS
mount. The selected parent uses the registry's admitted storage projection.
The member device refuses opens before mount admission and after withdrawal,
including a foreign capability or an unscoped open for the same name. It
admits stock disposition 5 and allocates from the actual closed private
Account writer. The signed Header is bound to the returned descriptor and
its bounded allocation before the transaction can proceed. The signed
allocation and VFS integration cases passed 170 assertions together. They
covered aborted mount preparation, a wrong packet, duplicate/raw opens,
member close before allocation, wrong descriptor, mount removal and
unpublished recovery. The base stage cases passed another 655 assertions.
The host fixture exercised the existing VFS registration and file open.
It directly invoked the shared mount admission contract and does not
qualify guest PPC, raw Flush, original dismount or publication. Results
and inputs are in
`ordinary-signed-profile-20261211-v1/cold-package-provisional-stfs-mount-v23`.

V24 moves the raw Flush into the same initial-creation transaction. The
private Header preparation reuses the existing plan, target reservations,
file flush and parent-directory barrier. A later commit uses that exact
prepared file without rewriting it. Before commit, recovery can abandon
the private preparation with the package and Header still absent. A repeated
Flush of the same staged bytes reuses the retained preparation. A different
Header cannot replace it. The isolated signed commit and VFS mount cases
passed 182 assertions, including rejection of an early Flush, durable private
preparation, cancellation and recovery, and a signed commit followed by a
cold reopen. The base stage suite passed 655 assertions. The original
guest's package close result and native profile publication still need a
joined runtime owner.
`ordinary-signed-profile-20261211-v1/cold-package-durable-flush-v24`
contains the exact test receipts and candidate patch.

V25 exercised the provisional backend through the registered kernel exports.
A real aliased XFile and guest mount packet reached `StfsCreateDevice`. The
test verified both guest outputs, used `StfsControlDevice` to obtain and
return the descriptor, and called `NtFlushBuffersFile` on a real XThread
with its guest IO status block. `IoDismountVolume` retired the exact member
device while the raw handle remained valid. `NtClose` then removed that
original handle, and the private preparation recovered without exposing a
package. The isolated kernel case passed 84 assertions. The package was
driven by a fixture and still requires a stock wizard and resulting profile
publication run. The decoded constructor also has a conditional
`NtSetInformationFile` end-of-file call at `0x81686F3C` when the requested
content size is nonzero. This zero-initial-size fixture does not exercise
that branch.
`ordinary-signed-profile-20261211-v1/cold-package-kernel-abi-v25`
contains the test source, link recipe and qualification receipt.

V26 joins the actual kernel return boundaries to the existing content
publication. The exact mounted device must deliver the descriptor, the
original raw handle must return from synchronous Flush, the guest must
dismount the member device, and that same raw slot must leave the object
table. Common teardown can retire a mount and clean up files without
authorizing publication. The content manager holds one exclusive package
claim and only consumes the captured terminal state once. The existing
initial journal commits the already-flushed Header and the mounted HDD
publishes its signed raw view. The two kernel cases passed 185 assertions
for successful publication, live reopen, duplicate refusal, and recovery
after teardown without a guest dismount.

V27 attaches the raw file to the real managed-leaf VFS path. The package
claim precedes the original guest directory operations. The backing stage
waits for their actual parent entries and admits only the exact selected
device, package leaf and issued operation capability. With no existing
parent, it reports path-not-found without creating the ancestors. The
real VFS rejects a foreign or unscoped open and does not expose the scratch
file on disk. Both complete scoped cases passed 221 assertions. This
backend and its regression cases are now in the checkout. The stock
`230`/ `234` task must carry the claim through the actual account worker,
join its durable result before completion, and release the native record
through the original status consumer. The fixture creates the directories
and drives the exact kernel exports, so a stock dashboard run remains
necessary.

`ordinary-signed-profile-20261211-v1/cold-package-original-raw-open-v27`
contains the kernel result, checked source diff and a verified task contract.
The stock allocator reserves `0xAC0` bytes, schedules the callback at
`0x816DC2B0` with the same packet and puts the task reference at `+0xAB8`.
The callback can run before `0x816DC57C` publishes the caller's result pointer.
Its local-storage call at `0x816DC450` reloads the actual device, passes the
XUID and the packet's Account bytes, and returns its saved HRESULT to that
task. The status consumer checks readiness before it reads the final result,
writes the XUID and frees the original task and packet. A mere numeric task
address or a successful constructor return cannot substitute for this
ownership and publication sequence.

The guarded V18b build completed after the publication fixture's private
test access was corrected. Its three focused cases passed 117 assertions.
The five direct executables passed with 31,915 base, 11,204 network, 285,372
kernel, 10,834 VFS and 4,863 UI assertions. These results identify the V18b
source snapshot. The V27 integrated backend has its own guarded build and
test queue.

The V28 candidate binds the original local `230` and `234` operations to
the same native task. It checks the selected device and copies the Account
from the task's actual local-storage call. The raw and Account opens carry
the existing device and file authorities, and the storage return publishes
and re-reads the profile before letting the original callback report success.
The completion path leaves pending records with the original status
consumer. The partial kernel fixture passed 229 assertions, including
refusal of a corrupt Account envelope and a valid envelope for a different
Account. This fixture covers authentication and the live package, not the
guest scheduler or dashboard wizard. The deferred call and worker frame
pins matched the decoded 17559 image. A separate V28 Release relink and
private stock wizard run are queued. The wizard requires actual original
create/status results, a signed persisted Header and the observed same-user
projection. Candidate sources, receipts and the runtime harness live in
`ordinary-signed-profile-20261211-v1/cold-package-native-task-worker-v28`.

The follow-up acceptance run uses the same privately created Account and
the same Release executable. It launches the installed Avatar Editor, saves
a stock hair color, and starts a second emulator process to check the saved
checkmark. It checks the signed Header's native file and block hashes, the
dashboard GPD's avatar setting at `0x63E80044`, and the matching XUID and
body asset GUID. The save must change the appearance while preserving Account
bytes. Cold reopen must preserve the committed package and cache. An empty
signed AvatarAssets directory is valid for an appearance using installed
stock assets.

The verifier reproduced the signed member and appearance digests from the
earlier saved Editor fixture. A derived absent-before map exercised the
`003` parser and the negative checks rejected an altered GPD and a foreign
XUID. The private Xwayland display also started successfully. The queued
Editor test waits for genuine native wizard publication and sign-in. Its
direct Editor launch isolates the package consumer. Dashboard-to-Editor,
mini-creator, cancellation and in-game avatar acceptance still need their
own runtime evidence.

The retained Guide-to-Editor run records the 17559 `7DB` call copying its
launch data, admitting the replacement and returning zero. The Editor
became foreground, but the image was blank and closing ended in SIGSEGV.
The current regression driver visits Guide Home, Media and Settings, then
opens GamerProfile, Edit Profile and Avatar using the actual highlighted
rows. Its classifiers reproduced all eight decisions from the retained
screenshots. The launch-receipt check rejected uncertain and refused
requests. The queued integrated run requires an accepted native request,
the Editor menu rendered twice in the same emulator process, a normal
close and the same Account and appearance afterward. This exercises the
Guide route into the title. The Dashboard Social tile needs its own test.

The package mount also exposes two missing kernel exports on the stock Account
path. The read at `0x81686C7C` calls `XeKeysUnObfuscate` (`255`) after checking
for an exact `0x194`-byte read. It expects a nonzero BOOL before validating
the decoded `0x17C`-byte Account. The write at `0x81686B7C` calls
`XeKeysObfuscate` (`254`) with the same selector `1` and a `0x17C` input. Other
stock callers establish zero as the obfuscation success status. The Account
caller's output length DWORD has no initialized capacity on first use.

The Account lane now shares the authenticated envelope codec between the guest
exports and the host profile reader/writer. The guest write uses a fresh
confounder. Both exports validate guest memory and publish the output and
length together. A failed authentication publishes neither. This implementation
covers the fixed local Account record and reports unsupported requests for
other selectors or record sizes. Stock Account I/O still needs to run after
the native package view is available.

The isolated Release relink passed the registered `254`/`255` ABI case with
33 assertions and the 28 profile persistence cases with 2,142 assertions. The
ABI case exercised both host/guest codec directions, the output length, and
output preservation for truncated, overlapping and unauthenticated requests.
The application relink also succeeded. See the instruction windows and build
receipts in `volume-root-coordinate/settings-handoff/integer-format/`
`account-wire-qualification-r2`.

#### Stock Account read from a signed package view

An isolated positive control published a signed `CON ` view for the same
disposable profile through `FreshProfileConEpoch`. The first attempt used
the volume's raw subroot and returned busy before publishing. The successful
attempt retained the profile manager's authenticated Account and joined its
current storage view to the same managed source. The transaction kept a
byte-identical backup of the legacy sidecar. All five existing profile members,
including Account and the dashboard GPD, matched their control copies afterward.
The control used minimal synthetic creation metadata. Native metadata production
and initial package creation remain separate acceptance requirements.

Stock XAM's file check accepted the projected package, and the original mount
returned success at `0x81686A54`. XAM opened and read the real Account. Kernel
`255` returned true at `0x81686C80`, the native payload validation returned
true at `0x81686C94` and `FE/0x23004` returned zero. Stock XAM then opened its
second `ProfileAssetCache` mount successfully at `0x816DBD1C`.

The first subsequent failure was `NtCreateFile` for the `AvatarAssets`
directory inside that temporary profile mount. The kernel returned
`STATUS_ACCESS_DENIED`, and the Editor received `0x80070005` before the cache
update. In source, the canonical member mount installs the authenticated STFS
tree view, whose generic host entry creation path denies namespace mutations.
The build used in this trace also limited profile snapshots to flat membership.

The run submitted Save and Exit without editing the appearance and reaped all
owned processes. Both System copies matched. The diagnostic reserved 32 MiB
above the same 20 GiB hard floor before launch. The final replay required
5.5 GiB RAM at host admission and 5.25 GiB after compositor startup, with the
2 GiB active stop still in force. See `canonical-account-mount-qualification-r2/`
`native-canonical-account-receipt.json` and `observed-01/xenia.log` under the
same `integer-format` evidence directory.

#### Avatar asset cache tree and namespace publication

The matching XAM builds a `ProfileAssetCache%p` alias and a `_profile` package
mount. The path at `0x819818D8` creates `AvatarAssets` in that package with
`FILE_CREATE` and directory options. After creation or Win32 error `0xB7`
or `0x50`, XAM translates the existing package link and binds the cache alias
to that directory. The stock code enumerates the cache, names each asset
with two concatenated 16-digit hexadecimal identifiers and validates existing
asset packages. Its copy path uses `FILE_OVERWRITE_IF`, sets the allocation,
copies the bytes and applies the source's basic file information. A failed
copy or an explicit prune marks disposition before closing the destination.
The runtime trace stopped at the directory create. These later operations
are recovered from the matching XAM executable.

The F3 body at `0x81981560` dispatches cache update `0x600017` to the
combined open/update/close worker. It receives two words from the packet.
The same body separately supports cache open `0x600019` with XUID and alias,
close `0x600020` with the alias, and lookup `0x600021` with the alias and both
halves of the asset key. The Avatar Editor's `5E4` request uses `0x600009`.
Its provider at `0x81982768` reads the slot from the copied request and builds
the appearance setting `0x63E80044`. After that settings call succeeds, it
calls the same cache worker at `0x81982880` with the slot and input manifest.
The prior Avatar Editor trace shows this direct call and the subsequent cache
mount. The settings worker has a separate `0x600017` producer. Both call
paths reach the same profile cache open, and the explicit open/close pair
uses those same ownership rules. The pinned dispatch is in
`canonical-map-journal-qualification-r2/native-cache-f3-dispatch.json`.

The settings producer at `0x8191649C` takes that path only after the setting
worker succeeds for `0x63E80044` with a nonnull 1,000-byte value. Its wrapper
at `0x81674FC8` sends an eight-byte F3 request containing the exact DWORD
from the profile object at `+0x10` and the value pointer. The cache worker
passes that DWORD as the user slot to `XamUserGetXUID` with mask 1. Its
profile opener resolves the resulting local XUID and sends `FE/0x20001`
with a 0x268-byte request for `FFFE07D1` profile content, `OPEN_EXISTING`.
The source binding is the resolved XUID and the actual returned member
mount. Both the failure cleanup and ordinary teardown use the original
profile close operation. See the pinned mount request in
`canonical-recovery-tree-qualification-r2/native-cache-mount-request.json`.

On the fresh-file branch of `FE/0x20001`, the resolved package path goes
through `0x81682860` to the common opener `0x81680128`. The `NtOpenFile`
at `0x81680550` can request `0x0012019F` on the writable branch. The fallback
at `0x81680594` uses read-only `0x00120089`. Account lookup and unrelated
content mounts can reach the same opener. The cache-specific authority must
follow the original F3 request and the resolved profile source through the
open worker. An alias spelling, access mask or shared return address is
insufficient to select it. See
`avatar-cache-raw-mount/native-cache-raw-open-contract.json`.

At `0x81981964` XAM calls the `ObCreateSymbolicLink` import to bind the cache
alias. The export now retains the exact directory coordinate on the resolved
signed mount. The alias survives asset replacement within that directory. If
the directory is removed, the alias denies new opens even when a retained file
handle can still read its bytes and a new directory takes the same path. The
directory identity check uses the mounted namespace under its existing lock,
with no host I/O or file-open logging. The signed fixture exercised those
cases and demonstrated that a path-only control alias follows the replacement.
The Linux Release overlay linked the emulator and passed all 178 focused VFS,
10,642 full VFS, and 3,057 selected kernel assertions. The first kernel run
could not bind-mount its fixture and the same binary passed in a private mount
namespace with that capability. See
`canonical-cache-alias-qualification-r2/direct-results.json`.

XAM formats the cache search as `%s:\*` at `0x81981AE0`. The wrapper splits at
the last separator, opens the alias directory with `NtOpenFile` at
`0x817218AC` and issues `NtQueryDirectoryFile` on that handle at `0x817218DC`.
The prior VFS split the untranslated SYSTEM name at its own namespace
separator and the directory open returned `0xC000003A`. Absolute opens now
translate the whole name before splitting the parent and leaf, preserving
the source check and using the translated target for an exact mounted root.
The signed test fixture opens the directory with stock access, enumerates an
asset, reopens it through the directory handle and verifies that both the
retired alias and retained directory handle refuse new opens after removal.
The pinned XAM instructions and test results are in
`canonical-cache-directory-open-qualification/`.

The settings worker
keeps its earlier result across the cache callback. A successful setting
write therefore cannot prove the mounted asset cache is durable. The pinned
producer is in `canonical-map-journal-qualification-r2/native-cache-setting-producer.json`.

The cache worker keeps its update result across teardown. Teardown removes
the alias and calls the original `XamProfileClose`, which sends `FE/0x20003`
with the package mount name in a 0x44-byte request. `0x81680FC0` checks the
context flags, calls `0x81680E60` at `0x8168103C` on the writable branch,
then decrements the reference count at `0x81681040`. The count governs
dismount; it does not govern entry to the flush. This is the same
flush/descriptor/signing path used by the profile save owner. The cache
worker returns the earlier update result even if teardown fails. A cache
transaction needs the actual close worker, retained mount and descriptor/
header I/O to establish publication. The outer cache return alone cannot
establish persistence. See the 42 pinned sites in
`canonical-namespace-visibility-qualification/native-cache-copy-close-contract.json`
and the complete instruction windows in
`avatar-cache-member-close/native-cache-save-open-close.json`.

A cache membership change can change the compact Header length even though
the native signed prefix has a fixed extent. The joined profile journal now
has a distinct signed-map record for that case. It can recover a grown or
shrunk map through the original managed source and retained Header, using the
same completion guard as the profile members. The protected stage and
typed cache journal pass the storage fixtures. The stock cache still needs
to attach that workspace at open and use the `FE/0x20003` ownership join. See the
[native save and member epochs](17559-native-save-member-epochs.md).

The STFS serializer and verifier already represent directories and check the
authenticated parent indexes. The same-device mount now uses the signed type
of a detached parent candidate when preparing its children and translates host
path separators into guest separators for both live publication and reopening.
The directory and its children become visible together when the prepared view
is applied. A canceled preparation leaves the old view and existing handles
live. This consumer change still needs a package mutation producer to own the
temporary mount's creates, copies and prunes and publish the new signed tree.
The owner must carry the real source and namespace lifetime across the create,
I/O and close calls so the temporary alias sees its own admitted work and
other package readers see a consistent committed epoch.

The managed profile snapshot now captures directories and nested files from
the same retained source. Directory identity and metadata come from its
guarded tree census. Regular members retain their authenticated byte tokens.
The identity check after an ordinary flat member write requires every nested
member and directory to survive unchanged. The rule applies to empty
directories as well. Physical changes to the cache subtree still need their
own admitted mutation transaction.

Cold reopen compares compact map rows with the exact signed FileTable path
and allocation ordinal. The map's source traversal and the FileTable's sort
on full paths can place a prefixed sibling in different positions. Each signed
row must still be matched exactly once, with the same type, extent and FAT
timestamps.

The mounted namespace now also applies verified removals. It detaches a
removed asset or directory tree when the matching signed successor becomes
visible. A file that was already open can still read its original retained
descriptor and proof. A second open under the retired entry is refused. The
last reader close releases the detached entries. This consumes a committed
successor and grants no permission to perform the underlying storage mutation.

The previous build refused both prune cases. The fixed Linux Release build
passed 199 focused assertions and all 10,537 VFS assertions. The cases cover
removing one asset or a subtree, reading through retained descriptors, refusing
relative reopen, releasing entries on the last close and remounting. The Linux
application linked, and the project filesystem stayed above 20 GiB. The run
and binary identities are in `volume-root-coordinate/`
`canonical-cache-prune-qualification-r2/direct-results.json`.

Before publication, file existence and create collisions now follow the
currently signed namespace. The ordinary host-path existence probe could
turn a committed entry into a missing name while its physical prune was in
progress. The regression moves an asset or tree out of the physical path,
then checks that the original name still returns a create collision until
the signed successor is applied. Both cases reproduced the error against
the previous archive. The fixed build passed 205 focused assertions and all
10,543 VFS assertions. The linked Linux application and direct test identities
are in `canonical-namespace-visibility-qualification/direct-results.json`.

The before-build controls refused both the nested snapshot and preparation of
its signed epoch. Their fixed counterparts passed 1,510 base assertions and
121,164 kernel assertions. Coverage includes retaining the subtree through a
flat write, carrying it into the successor snapshot, rejecting a removed empty
directory and reopening a signed profile with a prefixed sibling. The Linux
executable linked and the combined build passed all 10,404 VFS assertions.
Receipts are under `volume-root-coordinate/nested-profile-snapshot-qualification`.
Fixtures ran on a separate ext4 volume with the project disk above 20 GiB.

The direct Linux VFS control failed while preparing the nested tree. The
fixed build passed 66 focused assertions covering cancellation, publication,
retained file handles, byte reads and reopening the nested tree. All 10,404
assertions passed in the full VFS run. See `canonical-directory-publication-r2/`
`native-avatar-cache-tree-contract.json` and
`canonical-directory-publication-r3/direct-results.json` in the
`volume-root-coordinate` evidence directory.

An earlier full-suite attempt used the project filesystem. A generated STFS
stress fixture crossed the 20 GiB reserve before the polling guard stopped
the suite. The retained fixture's checksum matched after transfer to tmpfs,
and relinquishing the original generated copy restored the reserve. The final
suite ran its fixtures in a new private directory on the separate ext4 volume.
The project filesystem stayed above 20 GiB throughout that run. The interrupted
run and transfer are recorded under `all-vfs-project-filesystem`.

See `volume-root-coordinate/settings-handoff/integer-format/avatar-completion`
for `observed-save-02`, `observed-save-03`, `native-profile-account-contract.json`
and `native-account-kind-receipt.json`. These were observation-only Release runs
on isolated profile copies. They used a 6 GiB host RAM admission, 5.5 GiB at the
second check after compositor startup and a 2 GiB active stop. They preserved
both System copies and stayed above the 20 GiB filesystem reserve.

The build and test receipts are under `r12-durable-release-current-v1`.
The retained Editor log, frame and debugger output are under
`profile-replay/current-artifacts` in that directory.

The rebuilt app reached the stock Storage screens and confirmed Format
cancellation on the disposable HDD. Both the HDD and the second device
matched their original trees afterward. The genuine serial keyboard moved
focus to `0`, but the measured A press did not enter the digit. The case
closed normally before submission, with both devices and System preserved.
The input trace recorded the preceding Right transitions. It did not record
an A sample at the native read boundary. The paired SDL/native A witness was
rebuilt from the same Release objects and pinned private sources. Its run
reached the numeric keyboard and registered a visible text owner, but the
witness never armed. The run stopped before sending A and closed cleanly.
A separate probe with the same SDL library confirmed that an owned virtual
controller's SDL path matches its authenticated event node. The native
witness binding and Format commit still need runtime verification. See
`r12-owned-format/r12-format-commit-03`,
`r12-owned-pad-witness/r12-format-a-witness-02` and
`r12-durable-release-current-v1/controller-witness/sdl-path-enumeration`.

The real working-GPD test reproduced two access-time failures from internal
verification reads on a private snapshot stage. Linux now opens newly
created read/write stages with `O_NOATIME` so the guest's explicit timestamp
survives verification and the subsequent flush. The focused snapshot
transfer tests passed 78 assertions and the installed working-GPD case
passed all 216 assertions with the relinked test executables. The full
base rerun passed 30,994 assertions. The full installed-profile rerun
covered 18,783 assertions and resolved exactly the two access-time
failures. The other 13 failures remain in the report. See
`r12-durable-release-current-v1/snapshot-time-qualification/` for the
focused and full rerun receipts.

### RootDirectory opens and native profile save tests

The common VFS lookup discarded the retained parent for an absent
single-component path opened relative to a directory handle. This let an
ordinary OpenIf miss its managed policy and made an authorized native open
return device disconnected. The lookup now carries the resolved parent
through source and managed-file checks. Ordinary creation uses that same
parent entry, including after an overwrite fallback. A protected leaf
still requires its registered policy and an applicable authority.

All VFS tests passed 10,338 assertions, including absent managed and
ordinary relative leaves. The installed profile tests for a missing
protected PNG and native PNG stage close passed 101 and 104 assertions.
The paired-picture case staged, sealed and published both PNGs and their
GPD key. Its fresh committed-picture open returned `0xC0000043` (sharing
violation). See
`r12-durable-release-current-v1/root-directory-leaf-qualification` and
`kernel-test-fixture-rebuild/installed-same-mount/protected-relative-picture`
under the same build receipt.

The two signed-header component tests had tried to seed their synthetic
CON through the ordinary whole-package writer after sign-in. The debugger
observed the refusal at package I/O admission. Sign-in deliberately holds
the Account leaf reservation at that point. The fixtures now use the same
content-owner transaction before sign-in and preserve the nonzero header
alignment bytes. This exercises an existing signed header and leaves actual
legacy repair as a separate acceptance case. The Header-first save passes
through publication and restart. The early-parent case reached late
adoption and the joined cache checkpoint. That run failed on two
post-promotion raw-header reads returning `0xC0000043` and one competing
reservation fixture. See `signed-header-fixture-qualification/results.json`
and `kernel-test-fixture-rebuild/installed-same-mount/trace-header-owner`
under the same build receipt.

The relink with the VFS fix and corrected header fixtures passed all
282,325 assertions in the default kernel suite. The full installed-profile
suite ran 21,361 assertions with 12 failures. This comparison uses the
installed System fixture and test state on the same host mount. The
separate-mount run failed stock source admission and is retained as a
harness result. See `signed-header-fixture-qualification/default-kernel` and
`kernel-test-fixture-rebuild/installed-same-mount/signed-header-and-relative-open-same-mount`
under the same build receipt.

### Profile member reservations after cache publication

For saves without a native cache checkpoint, publication now releases
the transaction's member reservations after model and VFS commit. For
standalone and joined native cache handoffs, it releases the member
reservations after the actual cache Apply and guard release. The durable
record and parent Header and intent ownership stay with native rundown.
The canonical allocation path retains its scope through the original
Control3 bracket and raw-input close.

The installed paired-picture test passed 394 assertions, including reopen
of the committed pair and cancellation of a malformed second output.
Both joined-header post-promotion reads now pass. The focused header group
ran 3,951 assertions with one remaining failure in its competing CM flush
fixture. The canonical continuation suite passed 1,346 assertions,
including the post-bracket descriptor refusal. The first build released
canonical scope too early and failed two descriptor-refusal assertions.
Its application binary is recorded as superseded. See
`cache-committed-members-final/results.json` and
`cache-committed-members-qualification/application-disposition.json`
under the same build receipt.

The full installed-profile rerun on the corrected relink ran 21,620
assertions with nine failures. Compared with the previous same-mount
run it resolved exactly the three committed-read failures and introduced
no new failed assertions. The pinned System source and the 174-file
test copy matched their recorded hashes. The Linux Release application
linked against the same updated objects for guest verification. See
`cache-committed-members-final/full-installed-result.json` and
`application-result.json` in that directory.
The reservation-fix build also passed all 282,325 assertions in its
default kernel rerun. See `cache-committed-members-final/default-kernel`.

The [Metro avatar lifecycle](17559-metro-avatar-lifecycle.md) records the
native profile wizard and MiniCreator dispatch, the embedded preset assets,
and the distinction between the verified signed Editor path and the pending
fresh-profile handoff.
