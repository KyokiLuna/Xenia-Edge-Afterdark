# Native SAVE and mounted member epochs

Status: integration in progress after V157; not native runtime or HDD gate
acceptance. V157 remains the published experimental checkpoint.

The matching Metro XAM maps in
`sources/decomp-maps-assets/decoded_metro/reference/ghidra/342c8fdca6d4__flash_xam.xex.functions.tsv`
and the corresponding calls table identify the producer chain. The supplied
17559 executable remains the authority for instruction and packet behavior.

## One operation, several durable epochs

The native public/personal picture-key writers can flush the main profile
package before their enclosing SAVE returns. The E60 path performs Control0,
checked Control2, and a checked 36-byte Control3 descriptor read. A changed
descriptor enters C628 signing and raw writes, then the checked raw Flush.
An unchanged descriptor skips that tail. Required member writes must therefore
be durable at the actual checked Control2 return in that branch. Waiting for
a final raw Flush would miss the operation.

The original native child must retain its actual mounted member Device from
`XStfsDevice::CaptureMemberForOriginalUse`. The raw Header File's parent Device
and the profile model's storage Device are different objects. A matching path
or XUID cannot replace the original mount/backing relationship.

Prepare Header, GPD/picture, storage, roster/model, and member namespace
successors before publishing their common cut. Device preparation reserves
Entry capacity before the final namespace lock; long namespace ownership
begins only after fallible model/roster preparation. Apply performs no I/O or
allocation. Release the namespace lock before dropping model, File, source,
or old-view holders.

An intermediate epoch keeps the same cached mutable GPD File and stage for
the next native key write. Final close seals that parent operation. A failure
after durable Done retains the unresolved cache-switch/recovery obligation;
it cannot roll back an earlier completed epoch or report fabricated success.

The physical Header includes a fixed-size native signed prefix and a compact
host map. A change in the member list or allocation can grow or shrink the
map. The profile journal records that distinction in format 06, issued only
after the actual Header stage has sealed a canonical map. The fixed-length
format 05 keeps its existing grammar and thumbnail policy. Recovery of a
format 06 record checks both signed prefixes, the replacement proof and its
original managed source and profile provenance. It restages the complete
recorded Header if the original is still present. If the replacement is
already present, it verifies that state without publishing the Header again.
The same-guard Done still joins the Header and all recorded member receipts.
Opening a managed volume with format 06 history requires a build that reads
that format. Keep the matching build available for recovery across checkpoints.

The previous journal refused a signed map size change before writing an
intent. The replacement passed 601 focused assertions across growth and
shrink. The fixture reopened after the durable intent, after the GPD had
been replaced, and after both replacements but before Done. Each reopen
verified the complete signed map against the resulting member bytes. Results
are in `volume-root-coordinate/canonical-map-journal-qualification-r2/`
`direct-results.json`. The full Linux Release base and kernel executables
passed 31,025 and 283,426 assertions respectively. They used isolated ext4
fixtures. The Linux application linked and the project filesystem stayed
above the 20 GiB reserve.

The live signed-map producer now carries its exact member write set into the
Header stage. Before intent creation, the profile journal compares the
submitted changes with the signed plan, including the member path, whether
it existed, and the exact output bytes. An observed member contributes no
write. The comparison uses already-owned changed bytes, with no extra tree
census or hashing pass. The prior implementation could record a valid GPD
with bytes different from the signed plan or an observation in place of a
required write. Either case could leave the signed Header describing a
different result. The journal now rejects both before publishing an intent.
The Linux Release fixture then committed the matching plan and verified the
signed Header and member bytes after restart. It passed 186 focused kernel
assertions, 123,435 related kernel assertions and 10,652 VFS assertions. See
`volume-root-coordinate/canonical-live-journal-join-qualification-r2/direct-results.json`.

The same map builder accepts the avatar cache's directory creation and net
per-asset creates, replacements and prunes over the authenticated profile.
It preserves unrelated entries and the existing directory's spelling and
FAT times. New and replaced assets carry their staged bytes and FAT times.
The stock 32-hex-digit asset names identify direct children of the cache.
The output descriptor and signed proof cover the complete successor tree.
Directory creation and deletion of an asset are explicit entries in the
required write set. The current flat journal refuses that set before intent
creation. The actual writable mount and a journal that owns and recovers
those tree changes are still required for stock close to publish this map.
Linux Release fixtures covered absent and existing caches, verified the
successor's signed FileTable and asset blocks, and confirmed that a Header
for the updated cache could not be accepted by the flat journal. The build
passed 373 focused and 123,435 related kernel assertions, plus 10,652 VFS
assertions. See
`volume-root-coordinate/canonical-avatar-cache-map-qualification/direct-results.json`.

The cache's working files now use the managed volume's protected snapshot
storage and its existing space admission. Opens retain a private stage for
the requested asset. Copies apply their bytes, allocation and native times
to that stage. Delete-on-close discards an uncommitted new asset or records
the removal of an existing asset after its writer drains. Preparing close
requires all writers to have closed. It flushes completed stages, verifies
the retained files while reading their final bytes, and builds the signed
map candidate from those bytes and the authenticated profile baseline.
Cancellation denies further writes and keeps the public directory and
Header unchanged. Stage files are retained in protected recovery storage
until a publication owner takes responsibility for them. The initial
fixture opened those staged handles directly. Native close still needs a
durable journal for the cache tree.
The Linux Release fixture wrote, read and resized private files, set native
times, rejected a busy close and prune, then verified the resulting signed
asset blocks. An independent canceled stage left the original profile intact.
All 442 focused kernel, 123,435 related kernel, and 10,652 VFS assertions
passed. See
`volume-root-coordinate/canonical-avatar-cache-stage-qualification/direct-results.json`.

An initial mounted profile now receives an authenticated member view from
the same verified census used to bind the live profile. A staged asset File
retains that exact mounted Device. The kernel File path sends allocation,
length, times, flush and disposition to that File. A second mount of the
same profile cannot open against the original mount's working files. The
fixture closes guest File handles before preparing the cache map and
verifies that a new asset marked for deletion is absent from the successor.
An explicitly admitted mount now routes cache paths through this File
backend after the usual alias, source and managed-file checks. The fixture
creates the directory using the profile alias, binds its SYSTEM cache alias,
copies a staged asset, and lists and reopens that asset through the retained
directory handle. Its second mount still sees the original signed tree.
Delete-on-close removes a staged asset from the owning directory. For a
committed asset, the mapped 17559 XAM prune wrapper opens with DELETE access,
sets a one-byte FileDispositionInformation value, and closes the handle.
The owning working mount now reports delete pending until close, then hides
that path. Clearing the disposition before close preserves the pathname.
Retained descriptors can still read the committed bytes, and independent
mounts retain their committed view. The working mount accepts only the signed
successor prepared by its cache owner, and that successor must omit the
withdrawn asset. The stock wrapper map and instruction bytes are recorded in
`volume-root-coordinate/canonical-mounted-cache-prune-qualification/mapped-prune-wrapper.json`.
Activation from stock XAM and durable publication of the complete cache
tree remain open.
The Linux Release build passed 490 focused kernel assertions, 123,435
related kernel assertions and 10,652 VFS assertions. The test exercises
the real kernel File object on an isolated registered mount. See
`volume-root-coordinate/canonical-avatar-cache-file-qualification-r4/direct-results.json`.
The pathname fixture passed 531 focused kernel assertions, 123,435 related
kernel assertions and 10,652 VFS assertions. It also checked the closed
asset's size through the ordinary kernel directory query. See
`volume-root-coordinate/canonical-avatar-cache-path-qualification-r2/direct-results.json`.
The mounted prune build passed 545 focused kernel assertions, 123,435
related kernel assertions and all 10,704 VFS assertions. The 52-assertion
VFS join fixture checks exact signed successor admission and retained-reader
bytes with an isolated host rename standing in for the durable storage step.
See `volume-root-coordinate/canonical-mounted-cache-prune-qualification/direct-results.json`.

Actual snapshot replacement and deletion now distinguish an authenticated
read-only member from an ordinary open handle. A retained reader owns the
descriptor and verifies its blocks against its admitted view. It can coexist
with reservation, replacement or deletion, final snapshot validation and
durability retry. When a slot is empty, the snapshot guard confirms that
absence before accepting it. Ordinary opens still block reservation, and
ordinary namespace deletion still respects both kinds of open handle.
The Linux Release fixture published an asset replacement and deletion on
disk through the normal snapshot publisher, joined each result to the
mounted view, and read the original bytes from the retained descriptor.
A fresh lookup saw the replacement or absence. The control using the old
read-open path failed both reservations. The application linked and the
direct runs passed 130 focused VFS, 10,834 full VFS, 31,025 full base and
1,660 related kernel assertions. The base suite required an independent
tmpfs mount for its small-volume fixture. See
`volume-root-coordinate/signed-retained-member-publication-r2/direct-results.json`.

The snapshot publisher can now admit the exact existing `AvatarAssets`
directory from a profile's captured tree. One directory reservation grants
write authority only for the declared asset slots, so a cache update can
exceed the flat writer's reservation depth. The publisher checks the
resolved native parent before staging, replacement, deletion and durability
checks. Final validation joins the write and deletion receipts with all unchanged
profile members under the same guard. The fixture replaced one asset,
deleted one, and created nine. It rejected ordinary open-handle conflicts,
an omitted receipt, and a foreign directory at the same path before any
file was staged there. The applied successor kept the unlisted asset.
The Linux Release build linked and passed 118 focused base, 1,510 related
base, 10,834 full VFS and 1,660 related kernel assertions. See
`volume-root-coordinate/avatar-cache-shared-namespace-r2/direct-results.json`.

First-time cache creation now stages an empty directory privately, makes
its native identity durable, and reserves the absent profile slot. It
publishes with a no-replace rename. Content mutation recovery recognizes
the private stage role and leaves it for the profile owner even when package
recovery runs first. A fresh profile owner given the exact key can finish
publication from the recorded private inode or confirm the same inode at
the public slot. Asset writes can follow a verified directory publication.
The final guard also supports a directory-only update.

The fixture rebuilt the managed-volume owner both before the rename and
after the rename plus a real asset write. It rejected a substituted target
and a wrong recorded identity, preserved the existing asset, and carried
out the next write using the original directory. The Linux Release build
linked and passed 299 focused base, 1,952 related base, 10,834 full VFS
and 1,660 related kernel assertions. See
`volume-root-coordinate/avatar-cache-directory-materialization/direct-results.json`.

Format 07 now records the cache directory identity and net asset changes from
the sealed map alongside the flat profile members and signed Header. The
profile journal writes the intent before any public cache changes. It
publishes the directory and assets before the Header and checks the complete
tree and that Header under one guard before writing Done. Formats 03–06
retain their existing wire formats.

The signed fixtures exercised first-time creation, replacement, and pruning.
A cold managed-volume reopen replayed the same intent after four cuts:
intent only, directory rename, asset publication, and Header publication
before Done. In each case it verified the resulting signed package and
reopened it with the original flat members intact. The prior final storage
guard refused the new Done format. The corrected guard requires a complete
validated cache census for that format. The Linux Release build linked and
passed 726 focused kernel, 2,457 related kernel, 2,251 related base and
10,834 full VFS assertions. See
`volume-root-coordinate/avatar-cache-signed-intent-r3/direct-results.json`.

Avatar asset writes now stage in the managed recovery vault. That keeps a
partial write outside the signed profile census. Publication checks the
retained cache directory and the protected source inode, renames on the
same filesystem, and makes both parent directories durable. A new asset
uses a no-replace rename. Replay reconciles the vault's directory barrier
when it finds an asset already published.

Two additional cold-restart fixtures interrupted an actual write after
4 KiB, one creating an asset and one replacing an existing asset. The partial
file stayed in the vault. The public target stayed absent or retained its
original bytes. The reopened journal published the complete signed asset,
and the fixture verified that the old partial file remained recoverable.
The Linux Release build linked and passed 934 focused kernel, 2,457 related
kernel, 2,251 related base and 10,834 full VFS assertions. See
`volume-root-coordinate/avatar-cache-protected-stage/direct-results.json`.

The original allocation path now uses the member device retained by
`XStfsDevice`. When the final close owns a workspace from the same canonical
profile epoch, it builds one allocation map from both the staged cache and
the flat profile writes. Intermediate flushes and a separately bound epoch
cannot seal that workspace. The fixture grew the GPD while creating or
replacing cache assets and pruning an old asset in the same signed intent.
It checked the resulting map and durable files, including the unchanged
Account and opaque member bytes. The Linux Release application linked. The
direct runs passed 950 cache, 2,457 related kernel and 1,346 existing
whole-profile epoch assertions. See `volume-root-coordinate/avatar-cache-member-close/`.

The scoped cache authority now carries the workspace through the exact raw
profile `File`. `StfsCreate` reserves it while preparing the member device
and transfers it at the original guest device/context output stores. Before
those stores, a failed registration or rejected output leaves the workspace
on the raw File and the member namespace exposes only committed data. A
successful transfer prevents any second mount from that backing. A temporary
body is removed from the kernel's retained device list once rollback has
completed. If retirement fails, the kernel retains the body for rundown. The
final allocation checks for the issued workspace on that exact member mount.

The signed component fixture reserved the original raw File, collided with an
existing namespace alias, withdrew that alias, and retried through the same
File. The previous build returned `0xC0000022` on that retry. The corrected
build left the failed call's device/context outputs untouched, mounted on
retry, refused a second workspace from the same File, then published and
verified the cache and existing profile members after cold restart. See
`volume-root-coordinate/avatar-cache-mount-publication/` for the direct
validation and negative control.

The first real mount fixture published the signed files and Done, then
failed the model commit. Format 07 requires the complete after-tree under
the native filesystem guard. The model and its VFS consumer were passing
only their flat tokens. The repaired path projects those exact flat tokens
and metadata from the verified complete batch without a second scan at that
boundary. It keeps the census and its guard through both model and flat VFS
publication. The mount fixture now passes signed close, dismount and cold
restart, with the Account, GPD and save preserved. The Linux Release app
linked. The direct runs passed 1,557 whole-epoch, 950 cache, 2,457 related
kernel, 2,805 STFS, 2,251 focused base and 10,834 full VFS assertions. The
full base run exceeded its 155-second fixture limit. See
`volume-root-coordinate/avatar-cache-model-batch/` for the receipts.

The fixture issues the cache-open authority and signed Header. Stock Avatar
Editor still needs the authenticated F3 producer to issue that authority at
its `FE/0x20001` raw open and carry ownership into its `FE/0x20003` close.

Startup recovery now checks the complete intended tree against the signed
hash tables before publishing. It uses the captured bytes for unchanged
members and the journal bytes for recorded edits. It then rechecks the
captured tree and its own durable replacements under the same final guard as
the Header and Done. These checks run on recovery. The original control
would accept a same-length foreign change to an unlisted `AvatarAssets`
member. The fixed build refused that change both before startup replay and
after explicit recovery preparation. The signed profile recovered once the
fixture restored the original asset bytes. All 1,115 focused assertions and
1,242 related typed-journal and snapshot assertions passed. See
`volume-root-coordinate/canonical-recovery-tree-qualification-r2/direct-results.json`.

## Stock Avatar Editor cache requests

The stock Save and Exit path sends F3/`0x600009`. Its manifest worker writes
the appearance setting, resolves the selected local XUID and sends a
`0x268`-byte FE/`0x20001` request to open the matching profile. In the isolated
17559 replay with the signed QA Account fixture, the Account read and profile
open succeeded. The subsequent `NtCreateFile` for `AvatarAssets` under that
mount returned `0xC0000022`. The editor saw `0x80070005` and the appearance
bytes stayed unchanged. The existing cache-stage fixtures grant their test
mounts the missing workspace explicitly. Stock runtime must bind that
workspace to the File and mount produced by this request before it can
exercise durable close through FE/`0x20003`.

The producer observation follows the manifest worker's saved LR and stack
backchain across the native internal calls. The first replay recorded live LR
`0x816EE350` at the FE send instruction `0x816EE3A0`, with the actual caller
return `0x816EE4F4` saved in the stack. The observer now uses the saved LR for
the ancestry proof and retains the live LR for XMsg transport matching. A
subsequent replay passed the stack and code checks. It reached the packet
read, which used the 256-byte limit for small native wait records. The real
FE/`0x20001` packet is 616 bytes. The corrected producer, receiver and shared
XMsg copy path request explicitly bounded snapshots of these larger records.
The same limit issue also affected both reads of the 600-byte FE/`0x20016`
content-resolution packet. Those reads now specify the size of that ABI.

The FE provider uses an indirect branch table. The receive observations moved
to the original open and close worker entries, paired with their exact caller
returns. The next replay reached the alias check. The stock packet carries
the full `\System??\ProfileAssetCache…_profile` name, while the caller's scratch
buffer holds the cache name alone. The observer now joins those two exact
forms and retains the fully qualified mount name across close. It shares the
native XMsg owner and runs under `native_system_ui_trace`. It grants no
workspace and leaves original guest completion in control. The isolated
replays, build identities and focused results are in
`volume-root-coordinate/avatar-cache-stock-transport/`.

The final replay recorded `open_producer=1` and `open_delivered=1` on the stock
FE/`0x20001` transfer. The original FE worker received the matched packet and
the signed QA profile mounted. `AvatarAssets` still returned `0xC0000022`, so
the run did not reach the stock cache close. Connecting the verified FE
dispatch to the storage capability on the original raw File is the next
integration boundary. The matching Linux Release build linked and passed
1,945 focused kernel assertions covering the native avatar contract, bounded
memory snapshots, XMsg provenance and signed cache maps. See
`observed-05/save-result.json`, `compare-replays-r2.json` and
`qualified-alias-direct-results.json` in that evidence directory.

The matching XAM image separates an open request, a successful raw File, and
an actual STFS mount. From the FE worker's entry stack, the open chain has
frames of `0x410`, `0x560`, and `0x410` bytes. It calls `NtOpenFile`
with access `0x12019F` or `0x120089`. The retry at `0x81680594` specifically
follows access denied and uses `0x120089`. The returned raw handle at
`sp+0x50` must be the backing handle in the `StfsCreateDevice` packet
at `sp+0xB0`. The successful mount's body and context then identify the
same opened folder and member device. During FE/20003, original context
cleanup calls `IoDismountVolume` with the matched body while the raw handle
is still live. The native close can skip that dismount, for example while a
reference remains. Receipt of FE/20003 alone cannot prove teardown.

Optional trace mode now joins those three original syscall returns to the
same captured FE dispatch, saved stack and folder owner. It records the
read-only retry separately and does not retain the File or grant write
authority. The flat 17559 XAM image and exact instruction windows are pinned
by SHA-256 in `ordinary-signed-profile-20261211-v1/stock-avatar-cache-io-windows.txt`.
The stock replay of the new observation is pending.

The close worker has two independent results. At `0x81682F9C` the FE
worker calls the selected context's close routine, then returns its saved
`r30` status at `0x81682FA8`. The close routine's result in `r3` never
reaches that return. The F3 helper at `0x81981748` also returns zero after
retiring the alias and calling the close interface. Its own caller returns
the earlier asset-update result held in `r31`. Neither of those returns nor
a successful dismount proves the writable flush completed. The writable
flush performs controls 0, 2 and 3, compares the original 36-byte descriptor,
and on change invokes the native Header writer at `0x8167C628`, followed by
control 4 and the raw `NtFlushBuffersFile` at `0x81680F70`. Its epilogue
uses control 1. Accepting a live edit requires evidence of the current
asset and appearance bytes in a signed durable epoch after cold reopen,
in addition to the original native product and teardown results.
The pinned instruction windows are in
`ordinary-signed-profile-20261211-v1/stock-avatar-cache-close-order.txt`.

The original SetManifest wrapper at `0x81674DE0` copies the caller's slot
into the first DWORD of F3/`0x600009`, followed by exactly 1,000 appearance
bytes. The `0x81982768` worker calls the local-XUID provider with that copied
slot and mask 1, then writes the appearance for the same slot. A zero return
from the settings provider permits the call to `0x81981FE0`. That worker
looks up the slot a second time, and the XUID from its `sp+0x50` becomes the
cache package owner. The two lookups can straddle an ordinary settings
publication. A cache writer must use the current signed epoch of the
profile resolved for that second lookup and bind it to the actual FE raw
open. An earlier settings success or a matching package filename cannot
provide the cache source or validate a retained mount. The precise wrapper,
both provider sites and actual mount out-pointer offsets are pinned in
`ordinary-signed-profile-20261211-v1/stock-avatar-cache-selected-profile.txt`.

### Stock appearance changes and signed profile metadata

Using the signed QA Account fixture with the mount-publication build, the
stock editor applied a different hair color and invoked Save and Exit. The
profile-settings call returned success before the verified FE cache-open
transfer. The new appearance was in the on-disk `FFFE07D1.gpd`, and the later
`AvatarAssets` create still returned `0xC0000022`.

The on-disk canonical Header recorded the old GPD digest. Its native root
hash authenticated the hash table, and the table authenticated the FileTable
row for the GPD. Three of the four GPD blocks still matched. The last block
matched the old appearance only. The unedited control passed all four block
comparisons. The matching native profile open still succeeded in the edited
run, so opening the mount is insufficient evidence that its member data
matches the signed epoch.

Preserve the stock ordering of settings before cache work. The settings
publication for a signed profile must keep the GPD and canonical Header in
the same durable epoch before a later cache-open request uses that Header.
The cache capability must come from the authenticated FE request for the
then-current profile members and source identity, with its own real close
publication. The replay's ordinary settings writer published the GPD apart
from the signed Header. See `avatar-cache-mount-publication/` under
`volume-root-coordinate/` for `observed-edit-01/save-result.json`, the native
trace and `signed-edit-verification.json`. The signed fixture supplies the
opening Header. This replay establishes the inconsistent member bytes and
the later guest error. Cold boot with that edited profile remains untested.

The ordinary GPD transaction now admits the registered canonical Header
alongside the member mutations. It validates the original signed tree,
derives the successor FileTable from the planned writes and deletions, and
signs the successor with the same local console identity. The existing
profile journal owns both the new Header and its member bytes. This signing
step supplies the storage translation for a settings export implemented by
the emulator. The native cache-close path still takes its signature and
completion from the guest. The new fixture calls `XamUserWriteProfileSettings`
with a changed stock appearance and checks both the cold signed epoch and
the selected profile's preserved Account and saved game. The signed-member
and journal-recovery component tests passed 1,301 assertions with the new
sealing code. Their negative controls reject a journal that omits a required
member change or carries different bytes. The integrated export fixture and
stock Editor replay are still pending.

The previous R12 build reproduced the mismatch directly through the
`XamUserWriteProfileSettings` export in a separate 69-assertion control.
Writing a different stock preset returned success and the new appearance
could be read from the GPD. The Header bytes were unchanged and signed
member verification returned `bad_message`. See
`ordinary-signed-profile-20261211-v1/legacy-avatar-save-control-result.json`
and `check-legacy-avatar-save.run.log`. A separate, unedited stock replay
fixture passed 37 assertions, including profile login and signed member
verification after a cold reopen. Its canonical Header was constructed
for the diagnostic and does not establish production Header creation.

The same direct export linked against the new ordinary sealing code passed
85 assertions when the managed HDD's raw profile policy was mounted. The
selected profile retained its Account and the edited preset reopened in a
valid signed epoch. Omitting the raw mount reproduced the old mismatch
despite using the new sealing code. Setup had already registered the
managed storage and the selected roster allowed ordinary profile writes.
The raw VFS projection registry therefore cannot decide whether a managed
profile write requires a signed Header. The ordinary writer now captures
the exact Header through its managed volume metadata owner before choosing
the journal format. This needs one bounded sidecar observation at actual
write preparation and replaces the raw projection's package lookup and
member census for that decision. The typed journal still validates the
signed member view before preparing either write. The integrated test now
exercises both mount states. The mounted proof and pre-mount failure are
in `ordinary-signed-profile-20261211-v1/` with their compile and run logs.

The corrected kernel archive passed 85 direct assertions with the raw mount
and 82 before mounting it. Both edited appearance settings survived restart
with their Accounts intact. The independent disk verification matched all
four signed GPD blocks in both stores. These runs use a diagnostic signed
initial Header and exercise the registered settings export, with the stock
editor and asset close tested separately. The executable and kernel archive
hashes are in `check-source-owner-avatar-save-r2-results.json` in the same
evidence directory.

The assembled Linux Release kernel test executable also passed both mount
states independently. The mounted case passed 92 assertions and the pre-mount
case passed 91, including cold sign-in on slot 1, an unchanged Account and the
same owned saved game. See `integrated-avatar-result.json` and the two JUnit
reports in the same evidence directory.

The same pre-cancellation Release build passed the direct base, network,
kernel, VFS and UI suites. The base suite's independent-filesystem case needs
`/dev/shm` backed by its own tmpfs in the private namespace. A first run
inherited a plain directory under bubblewrap's private `/dev` and failed the
mount-root eligibility assertion. The unchanged base executable passed the
targeted case and then the full run with `--tmpfs /dev/shm`. The executable
hashes and JUnit counts are in `direct-hdd-verified-summary.json` under the
same evidence directory.

## Stock editor scale-up

The same Linux Release build rendered the stock model from the signed QA
profile with installed System on the managed storage root. In
`stock-editor-edit-local-4`, selecting a different Hair Color swatch and
backing out first rendered Color, then My Features. The crash occurred at
the second transition. `Save and Exit` had yet to run. The Account, signed
Header and GPD had identical hashes before and after termination.

The exact 17559 XAM map identifies `RtlFreeHeap` at `0x81720910`. It
subtracts 16 from the supplied allocation pointer and passes that block to
the merge routine. At the fault, the block pointer is `0x006F005E` and the
heap handle is `0x40000000`. By that argument conversion, the supplied
pointer was `0x006F006E`. The crash at `0x8171DFE8` dereferences the zero
link loaded from the computed adjacent block. The pinned disassembly
identifies seven direct call sites and one tail branch. The caller in this
replay could also be an indirect transfer. The guest log, captured frames
and disassembly are in `ordinary-signed-profile-20261211-v1`.

In `stock-editor-color-control-local`, backing out of Hair Color without
changing a swatch rendered the Color menu with its stock model. The process
closed with status zero and preserved all three hashes. The script waited
for a My Features image after its first Back and therefore issued only one
Back. The corrected `stock-editor-color-two-back-control-local` replay also
returned to My Features, closed normally and preserved the three hashes.

Two edited replays reproduced the crash after only one Back. The heap trace
identified the original XMsg CompleteIO call from the avatar finalizer at
`0x81965810` and verified the invalid pointer passed to `RtlFreeHeap`.
The request trace followed the same overlapped structure through three
operations in `stock-editor-completion-owner-local/xenia.log`:

1. Frame 606. Stock GetAssets submitted F2/600006 with overlap
   `0x4E98D944`.
2. Frame 628. Avatar Editor passed that overlap to XMsg Cancel with
   `wait=1`. The current export uses an event wait for requests without a
   recognized owner. That fallback cannot wait for an eventless avatar job.
3. Frame 677. The original F2 finalizer entered CompleteIO with the same
   overlap. CompleteIO atomically read the context from `overlap+8`
   and handed `0x006F006E` to the allocator's free path.

The avatar owner now reserves the active request during a cancel, verifies
the overlap's original packet association and executes the pinned native
Cancel on the original guest caller. The native routine claims the Task and
implements the requested wait. Original CompleteIO still publishes status,
releases caller backing and retires the packet. Nothing holds the backing
past that existing publication boundary. An overlapping avatar submission
cannot replace the cancellation's request while native Cancel holds it.

The cancellation build entered the original Cancel with `wait=1`, left
both pickers and reached Save and Exit. It closed normally. The stock
settings writer updated the GPD and corresponding signed Header and left
Account unchanged. Independent verification matched the map digest and all
four GPD blocks. A cold relaunch reopened Hair Color with the newly saved
black swatch marked as selected and rendered black hair on the stock model.
The recorded Account, Header and GPD hashes stayed identical across that
reopen. Dashboard, Guide and in-game rendering of the saved appearance
remain open.

All five direct suites passed against the cancellation build. The base,
network, kernel, VFS and UI runs passed 31,369, 11,204, 285,076, 10,834 and
4,863 assertions respectively. Their individual executable hashes and
JUnit reports are recorded in
`direct-hdd-suites-avatar-cancel-candidate-r2/summary.json`.

Stock Save and Exit still reports `0x80070005` in the asset path. Follow the
two original opens separately. The earlier profile lookup opened and mounted
the profile, then tried to close through `0x81686D58`. Its Control0, Control2
and Control1 returned `0xC0000010`. That was before the authenticated asset
FE open was delivered. In the later FE worker, the second raw open and STFS
mount returned success, then AvatarAssets creation on the resulting profile
alias returned `0xC0000022`. The writable workspace must attach to this
second raw File and carry through its matching close. The first mount's
controls and dismount do not witness the asset callback's close. See
`stock-editor-native-cancel-save-local/result.json`,
`stock-editor-post-save-hair-color-local/hair-color.png`, and
`stock-native-save-candidate/stock-save-signed-blocks.json`.

### Stock cache request ownership

The current stock replay separates two publication boundaries. The first
settings write at `0x81982858` commits the edited GPD and signed Header.
The cache updater then calls the original local-profile getter again. Its
return at `0x81982038` owns the 64-bit XUID at its stack `+0x50` for the
cache request. The cache writer therefore needs the newly committed profile
epoch. The first settings writer's before image and the raw File used by the
preliminary lookup cannot back this request.

| Boundary | Live guest owner | Required storage join |
| --- | --- | --- |
| Selection and open | The new XUID flows into F3's `0x819817E8` open, then the matched FE/20001 producer and worker. | Recheck the selected profile and device generation against that request. Prepare the existing canonical writer and reserve the updated Header and member tree on the original raw-open I/O carrier. No second GPD write belongs to this step. |
| Raw File to member mount | `0x81682860` calls raw open at `0x81682914` and mount at `0x81682A08`. Their live frames are siblings. The mount assigns `CreatePacket+0x18` from the retained raw handle. | Carry the exact source, File and workspace through the existing StfsCreate output publication. The original open alone does not establish the mount or its write permission. |
| Asset work | The working mount is visible by the alias returned to `0x8198204C`. The original updater owns its asset opens, writes, pruning and ordinary member handles. | Keep the stage bound to that mount. Existing File lifetime, space admission, cancellation, and recovery rules apply before publication. |
| Final close and publication | F3 calls FE/20003 at the end of the asset operation. The FE worker enters the native context close through `0x81682F9C`. | Join the same backing, STFS context and latest staged members to the original allocation, signer, Header write and flush. Those facts precede durable publication and release of the workspace. |
| Failure and return | The F3 updater restores its earlier asset-operation result at `0x8198207C`. The native context close also proceeds after its E60 flush result. | Preserve real step outcomes and carry the verified publication failure to the original F3 completion when a later native return would discard it. Never infer durable success from the final dismount. |

The stock diagnostic now checks separate backchains for raw open, mount and
dismount. The mount previously reused the raw-open call site and compared its
backing against a different frame's stack slot. The mount's own
`0x816808C8` entry and authenticated `0x81680A44` packet setup bind the
result to the recorded raw File. This correction is observational. The
component workspace and publisher still require the complete stock owner
before they can grant a write.

The isolated diagnostic build reproduced a successful FE open and verified
the writable STFS mount against its exact raw File. The subsequent
`AvatarAssets` directory create was refused with `0xC0000022`, and its
F3 wrapper returned `0x80070005`. The unchanged appearance and Account,
Header and GPD hashes survived the run. See
`stock-editor-mount-ancestry-unchanged-save-local/result.json`.
An initial cold replay of the same build returned `0x80070002` before the
FE open. That earlier failure is recorded separately in
`stock-editor-mount-ancestry-local/result.json`.

A repeat on the warm profile followed the directory-create refusal into
the wrapper's cleanup call at `0x819818BC`. The cleanup returned 2.
The trace observed neither a matched FE/20003 delivery nor a matching
asset-mount dismount, so it establishes no per-request rollback. The F3
manifest result stayed `0x80070005`. The writable workspace will need
verified retirement on this failure path as well as on successful save.
See `stock-editor-mount-ancestry-cleanup-local/result.json`.

## Reader and allocation contracts

Canonical member Entries publish authenticated native size, allocation, and
FAT times. A retained ordinary reader uses its actual descriptor. Same-inode
successors may advance its admitted metadata; atomic replacement preserves
the old descriptor's immutable read epoch. Neither case reopens by pathname.
Read blocks are verified against that admitted epoch before bytes are exposed.
Namespace closure prevents new opens; physical source retirement also fails
existing descriptor operations. Ordinary canonical writes and Flush cannot
bypass the native managed publication path.

Allocation-size requests may truncate files. They participate in the same
XFile I/O generation and persistent-effect tracking as length/time changes.
Pre-effect validation failures remain clean; failures after a real mutation
remain visible to the package checkpoint even after a later successful Flush.

This I/O ledger also serves ordinary `XamContentFlush` through
`ContentManager::FlushContent`, independently of the native SAVE owner. A host
handle-table census misses XFiles retained by queued I/O after their last
handle closes, including deferred overwrite effects at final destruction.
The ledger supplies that host lifetime/durability translation. It registers
eligible Files, records actual mutations and joins them only on a requested
flush; it adds no polling, hashing pass or background thread. Its runtime cost
still needs measurement before packaging. Immutable read-only Devices are a
possible earlier exclusion; read-only handles on writable Devices must retain
their FIFO/dependency tracking.

## Stock avatar cache participant and close ownership

The stock F3 manifest update opens the profile's raw file on its own FE
request after the appearance settings write. The shared publication
transaction can admit that original open directly. It reserves the signed
Header and asset workspace while retaining the already committed settings.
It requires the original working allocation before it will publish the
cache. A withdrawn request cannot reserve a model mutation.

The installed-System whole-epoch fixture passed 1,767 assertions across its
branches, including the cache-only branch. That branch starts at the raw
open, retries a namespace collision with the same file, then publishes and
reopens the asset after dismount. It checks that the Account, GPD, picture
and existing save bytes survive the transaction. The source, build and
JUnit result are recorded in
`native-runtime/build/hdd-avatar-cache-publication-20261211-v2.json` and
`hdd-gate/ordinary-signed-profile-20261211-v1/cache-publication-component.UWd9St/catch.xml`.
The fixture's issuer is synthetic. Stock guest write and publication still
require the matching live F3 and FE request.

In the stock replay, the original mount succeeded, directory creation
returned `0xC0000022`, and the failure-cleanup call returned Win32 2 before
FE received a close. The 17559 export at `0x816EEB78` sends FE message
`0x20003` from `0x816EEBE4`. The startup plan had redirected that entire
export to the host closer. The native profile cache is mounted by the
kernel's STFS path, so it has no host ContentManager package to close.

The checked export now retains its guest body. A ContentManager-owned mount
closes through its retained package and the original completion policy.
The avatar engine's installed asset pack also requires its owning cleanup
Task and retained device. A root outside ContentManager ownership continues
through the original PPC and FE dispatch with the same arguments.

The stock editor replay on the warm signed profile reached the original
FE close worker. It dismounted the same raw file and device with status
zero, returned zero from the cleanup call and exited normally. Account,
Header and GPD hashes matched before and after. Earlier in that same replay,
the `AvatarAssets` directory open still returned `0xC0000022`, and Save and
Exit returned `0x80070005`. The final controls also returned
`0xC0000010` before the successful dismount. This receipt establishes
cleanup of the actual mount on the failure path. The working cache and
its final allocation and publication remain open. See
`hdd-gate/ordinary-signed-profile-20261211-v1/stock-editor-native-content-close-local/result.json`
and `native-runtime/build/hdd-avatar-native-content-close-20261211-v2.json`.

The base, network, kernel, VFS and UI executables from that Release build
passed directly. Their respective totals were 31,369, 11,204, 285,078,
10,834 and 4,863 assertions. The focused kernel run passed another 2,119
assertions across the whole-epoch and caller-namespace cases. It checked
that a removed SYSTEM root cannot close the TITLE package with the same
name. The isolated runs preserved their JUnit reports at
`hdd-gate/ordinary-signed-profile-20261211-v1/direct-hdd-suites-native-content-close-20261211-v2/summary.json`
and `hdd-gate/ordinary-signed-profile-20261211-v1/native-content-close-focused.WIUtMK/catch.xml`.

## Validation still required

The component fixtures exercise genuine folder I/O, kernel member mounting,
publication and retained File lifetimes with synthetic profiles. Their fixed
native issuers do not prove original guest PPC ingress. Required validation
includes both descriptor branches, intermediate and final save/restart,
unchanged retained readers, created rows, cancellation, source removal,
insufficient space, interrupted publication and post-Done recovery.

The complete native SAVE owner remains unregistered until its producer,
source, database, I/O, completion and teardown contracts are integrated and
validated together. Generic/imported native maps, unsupported cold creation
and the separate PEC family retain truthful prerequisite/refusal status.
This work does not establish avatar rendering, media playback or full gate
completion.
