# Metro 17559 avatar lifecycle

The [Metro reference corpus](sources/decomp-maps-assets/decoded_metro/reference/00_INDEX.txt) indexes the installed avatar modules, imports, IPC, and original asset keys. The dispatch facts below were checked against the independently decoded installed 17559 XAM image at `0x815F0000`, SHA-256 `f9e44cd6f4b04875ddc5a3b8fd519785ba2b0488b1c4622f818b740ba4064313`. This matters for switch arms, which can be absent from the generated call-edge listing. The extracted executables, asset payloads and disposable profiles stay in the local research fixtures.

## Creation and resource ownership

| Boundary | Contract recovered from 17559 |
| --- | --- |
| Wizard sign-in request and completion | `createprofile.xex` passes the four XUIDs at request `+0x30`, flags at `+0x50`, and the overlap at `+0x08` to `XamUserLogon` (`0x20B`) at `0x90103540`. The continuation at `0x90103544` converts any nonnegative return to `0x8000000A` so the wizard waits for the asynchronous result. The wizard has a separate four-slot offline restore at `0x901031D8` with flags `0x63` and no overlap. Its event-4 handler at `0x90104F88` only calls the MiniCreator branch at `0x9010505C` when the scene's mode at `+0x10C` is 5. These are separate stages of the wizard. |
| Sign-in worker slot scan | The table installed by the adapters collection constructor at `0x81672C98` resolves the worker call at `0x8199CC78` to `XamTaskShouldExit` (`0x1B3`). The continuation enters the slot scan on zero, or sets `0x800703E3` and takes native cleanup on nonzero. The scan uses `XamProfileFindAccount` (`0x235`) at `0x8199CCF0` for a requested slot with no existing entry and `XamUserGetIndexFromXUID` (`0x211`) at `0x8199CD14` for the other path. The native completion adapter tail-calls `XMsgCompleteIORequest` (`0x1F5`). |
| Profile wizard to MiniCreator | `createprofile.xex` queries `XamPackageManagerGetFileSize` (`0x648`) at `0x901066B0` with `Guide.AvatarMiniCreator.xex`. It enters `XamShowAvatarMiniCreatorUI` (`0x6A4`) at `0x901066C4` only for a nonzero result. `0x648` reads the original package manager at `0x81AAC110` and returns the indexed byte count or zero. A zero result takes the alternate create-profile path with flags 6. The MiniCreator wrapper saves the initiating user and options as two DWORDs. After the app-2 UI admission call it submits `FE/0x21018` with eight bytes. The `XamUserGetXUID` call in this wrapper precedes the admission check. The wrapper has no branch on that XUID call's return value. |
| Sender to modal loader | `XMsgSystemProcessCall` copies the packet from the caller's stack into request-owned storage at `0x816A3080`. Native UI dispatch at `0x816C77C8` selects index `0x17` from table `0x815F9B68` for `0x21018`. Entry `0x816C7A58` selects `Guide.AvatarMiniCreator.xex`, preserves the initiating user from packet offset zero, and passes the eight-byte packet to `0x816CDD58`. The same switch selects `createprofile.xex` and a `0x88`-byte packet for `FE/0x2100E`. The shared loader allocates and copies the payload at `0x816CDDD4` and `0x816CDDEC`, gives the copy to the UI owner at `0x816CDEE8`, and has separate failure cleanup and result paths. A successful sender return proves queue admission. The module's start, UI focus, and final disposition require their own receipts. |
| Modal task to module start | `0x816BD1F0` stores the initiating user at descriptor `+0x40`. The UI owner's task callback `0x816CD988` starts the allocated descriptor with its retained copy and frees that copy after the start call. The start routine at `0x816BCEB0` copies descriptor `+0x40` into start argument `+0x0C` and dispatches `0x80000004` at `0x816BCED8`. That copy and user lineage define the host integration boundary. |
| Registration and modal input | The MiniCreator registers dispatcher `0x90102000` with app `0xFF`, resource slot `16`. Its `0x80000004` start takes the scalar user from start argument `+0x0C`. The constructor stores it at object `+0x58`. Scene setup uses it to enable system input and navigate to `AvatarMiniCreator.xur`. The `0x80000005` stop destroys the retained instance and clears its singleton. |
| Presets and persistence | The embedded `avatarmc` archive contains twelve full-body preview PNGs, twelve small preview PNGs, twelve `0x3E8`-byte `avatar_metadataNN.bin` presets, and the MiniCreator and updating scenes. Selection loads the chosen preset, writes the participating user's XUID at manifest offset `0x380`, and calls `XamAvatarSetManifest` (`0x5E4`) at `0x90103930`. The MiniCreator calls `XamUserProfileSync` (`0x21F`) at `0x901040B4`. The Editor does the same from its own save path at `0x920C27D0`. Check the signed GPD and rendered consumer separately after restart. Preview PNGs prove preset UI coverage. |
| Editor and 3D assets | Editor launch is the separate `0x7DB` title handoff. The Editor imports avatar initialization, manifest reads, asset sizing and output, mip generation, animation, and asset enumeration. These use the installed files and the resident F2/F3 services. A successful save must settle the signed profile and native writable avatar cache before dismount. |
| Dashboard 3D consumer | The installed `dash.xex` imports `XamAvatarGetManifestLocalUser` (`0x5DE`), `XamAvatarGetAssetsResultSize`/`XamAvatarGetAssets` (`0x5E0`/`0x5E1`), `XamAvatarGenerateMipMaps` (`0x5E2`), and `XamAvatarLoadAnimation` (`0x5E7`). Those calls provide independent runtime checks of the same profile's model, texture and animation data. |

The tracked [avatar IPC index](sources/decomp-maps-assets/decoded_metro/reference/02_AVATAR_COMMAND_TABLE.txt), [MiniCreator imports](sources/decomp-maps-assets/decoded_metro/reference/imports/Guide.AvatarMiniCreator.xex.txt), and [Editor imports](sources/decomp-maps-assets/decoded_metro/reference/imports/AvatarEditor.xex.txt) provide stable starting points for these paths. `NativeSystemUiPublicProfiles` records the MiniCreator wrapper identity. The whole caller-to-modal lifecycle still needs runtime qualification, including same-user completion, cancellation, and releasing input to its parent.

Thirteen retained wizard logs bind both `648` and `6A4` directly to the
resident XAM. The SYSTEM import provider already claims `XamShow…UI`
imports, so the wizard can enter the original `6A4` wrapper even with the
generic host route disabled. The private V28 wizard now observes the installed
file size, UI admission, FE sender return, actual module load and scene
dispatch separately. It records manifest write, profile sync and destructor
returns if reached. Shared SYSTEM virtual addresses are accepted for child
observations only after the corresponding module load receipt. The decoded
call sites matched nine branches and the three installed input hashes.
The retained import bindings do not establish that the picker opened or
that it saved a preset.

The mapped Dashboard code also calls `XamAvatarGetManifestsByXuid` (`0x5DF`)
at `0x928CB6E8`. Its caller validates one to sixteen XUIDs and both guest
outputs. The original XAM wrapper at `0x816749C0` writes the caller index and
count, copies the XUID list, and retains the two output pointers in a
`0x90`-byte F3 packet. The raw wrapper sends `0x600003`, as does the separate
eight-byte local-user wrapper. Both call the same transport, which stores the
message unchanged at `0x816A2D58`. The mapped resident F3 switch sends
`0x600003` to `0x81982518`, which interprets the second word as a single
manifest output address. Its separate `0x600004` case reads the batch output
pointers at packet offsets `0x88` and `0x8C`, then writes a four-byte status
and a 1,000-byte manifest per returned row. The two formats therefore cannot
share the local-user buffer policy. The runtime dispatch and any alternate
route for the Dashboard call still need an observed receipt before enabling
`0x5DF`.

### Doritos Crash Course consumer

The retained game loader log identifies title `58410A71`, media `261A2859`,
and package version 0.0.0.2. Its nine avatar imports all have original-caller
bindings in the staged V28 plan. The code ranges, lengths and hashes for
initialization, shutdown, local and signed-out metadata, asset sizing and
loading, random metadata and animation matched the 17559 XAM image. The
game's local read uses `5DE`; the retained import table has neither `5DF`
nor `5E2`. After the native sign-in notification bridge recovered the game's
user refresh, the sealed package reached offline Single Player and entered
USA 1, Safety First. The race HUD showed Player1. The virtual controller
moved the player forward and triggered a jump, both captured in
`doritos-native-course-full-qa`.

The player's orange hair, blue shirt and pants differ from the same profile's
saved brown hair and blue dress in Avatar Editor. The 1,000-byte
`63E80044` setting matches the post-Editor snapshot byte for byte and was
unchanged across the course run. A cold start reached the same course and
rendered a different character, this time in a pink shirt.

The cold trace in `doritos-native-course-cold-manifest-qa` pinpoints an
ordering gap. Stock F3 copied a 1,000-byte setting to the game's
`5DE` buffer at frame 2855. The next sign-in notification was mirrored
at frame 3013. Doritos reissued `5DE` immediately while host roster
admission was still closed. The wrapper queued the request successfully,
but `CaptureProfileSettingsRead` returned busy for the explicit XUID
read and F3 finished with `0x8007065B` at frame 3014. The saved setting
was intact on disk across both runs.

The stock cache publisher makes the new scalar roster visible before it
broadcasts `0xA`. Host settings also require the selected profile's data
ownership. The bridge now captures the selected roster's identity at the
native broadcast. The corresponding profile publication keeps the stock
mask until the profile map and ordinary reads are available. The title
listener receives that payload after settlement releases the profile
metadata lock. Old roster snapshots cannot apply to a new selection,
even when their numeric epochs match. The foreground check still
applies when the event reaches TITLE.

A private AppImage exercised this ordering in
`doritos-native-course-ready-signin-qa`. XAM broadcast at frame 3378,
the host map and ordinary reads became available at frame 3394, and
the game's `5DE` request followed. The stock F3 worker still reported
`0x8007065B` at frame 3396, this time after ordinary admission opened.
The game remained playable and showed a different character again.

A bounded settings-reader trace in
`doritos-native-course-settings-refusal-capture-qa` located the second
refusal in `ReplayBeforeLoad`, after obtaining the mounted profile's
Account. The settings provider now tries the exact signed-in model's
published dashboard and requested title snapshots. It validates those
file tokens together with the Account and checks the model version
before using the captured bytes. Signed-out profiles and files without
a current model baseline continue through recovery and a fresh load.

The next packaged run, `doritos-native-course-settings-snapshot-qa`,
recorded full 1,000-byte copies and successful stock F3 worker returns
at frames 2926 and 3038. The second completion followed the delayed
native sign-in notification. That run returned to the title prompt
without a recorded native hide receipt. The harness stopped before
entering a course, so the successful reads establish the settings
handoff only.

The cold replay `doritos-native-course-settings-snapshot-cold-qa` used
the same private AppImage. It recorded the native picker hiding at
frame 3142 and reached USA 1, Safety First from the offline Single
Player menu. The Player1 race HUD, forward movement and jump were
captured. The blue dress and strappy sandals visible during the jump
match the saved Avatar Editor outfit. The game's warmer shading leaves
exact hair color unverified. Both stock F3 copies and successful
completions are recorded at frames 3019 and 3140. The 1,000-byte
appearance setting had the same SHA-256 before and after the run, and
the emulator exited normally. See `gameplay-appearance-observation.json`
in the replay directory for the package hash and frame references.

The game calls `5DE` at `0x825EF018` and expects pending completion
when it supplies an overlap. The native worker at `0x81982518` resolves
the slot's current XUID and calls `0x819823C0`. That helper explicitly
requests `FFFE07D1:63E80044` through `0x816B16A8` and copies a validated
`0x3E8`-byte binary setting at `0x819824C0`. An early error skips the
copy. For host admission, the cache publisher selects the roster at
`0x816DC814`, then `PublishNativeRosterProtocol` makes it eligible for
ordinary read projection and `SettleRoster` settles the selected
Account and profile map. Those are distinct transitions. A traced
wrapper return of zero verifies queue admission only.

The December 12 integrated candidate saved a dark-brown hair swatch and
restored it in a cold Editor process on the same profile. In the subsequent
Crash Course run, the profile picker completed and the Player1 avatar entered
a timed Safety First race. The outfit and sandals matched; the race avatar's
skin appeared lighter and its hair looked blonde. The saved manifest and
Account remained intact. The appearance comparison fails on this evidence.
The private race build and both screenshots are identified in
`integrated-checkpoint-20261212-pg60UN/doritos-player1-appearance-comparison.json`.

The private roster trace captured slot 0 twice, before and after reselecting
Player1. Both original `5DE` completions returned success and contained the
correct XUID and the exact 1,000 bytes from the cold-reopened dashboard
setting. Both corresponding `5E1` requests used the same buffer and digest.
For this run the roster and title-side manifest handoff passed. The next
unverified boundary is the native asset result and the game's use of its
material data. See the full digest and caller frames in
`integrated-checkpoint-20261212-pg60UN/doritos-verified-roster-manifest-handoff.json`.

The next private probe captured original `5E1` completion before the overlap
status was published. Avatar Editor and both Crash Course requests matched
the saved manifest, coordinate value 4, options 0, component mask `0x1FFF`
and flags 0. The full `0xED000`-byte GPU output was identical in all three
captures. The `0x3787C`-byte CPU results retained 28 and 33 differing bytes
after normalizing addresses into the two output ranges. In the 71 observed
`0x60`-byte CPU records, every changed word was at record `+0x0C`. The other
record words matched exactly. The meaning of the changed word and the sparse
differences outside that table still need consumer evidence.

The Editor closed normally with the saved appearance visible. This Crash
Course comparison captured both asset outputs before the picker stalled.
It therefore establishes the original asset output boundary independently
of an in-race visual result. Title-side mip generation, texture bindings and
material shader inputs are the next boundaries to compare. See
`integrated-checkpoint-20261212-pg60UN/avatar-native-output-comparison-20261212/asset-output-comparison.json`.

The paired draw diagnostic then reached a timed Safety First race with
Player1. It recorded 38 distinct draws referring to the GPU allocation
returned by the second F2 completion, after Player1's picker closed.
All six geometry groups from the cold Editor matched the race draws
by index count and vertex-buffer offset within the generated asset.
The two matched 1,269-index groups also used identical values for
eight nonzero pixel-shader color constants. The corresponding
microcode consumes those values alongside the material textures.
The raced model retained the saved outfit and hairstyle. The lighter
skin and blonde-looking hair remained visible. The race draw bindings
used different pixel shaders and base-level textures for the groups
where the Editor bound additional mip levels. The comparison narrows
the difference to the drawing path and leaves the cause open. Both
guest processes exited normally and preserved the Account and saved
appearance. See
`integrated-checkpoint-20261212-pg60UN/avatar-draw-consumer-comparison-20261212/paired-draw-comparison.json`.

The six captured pixel shaders implement two material equations. Expanding
their Xenos instructions through the material output, before vertex tint and
scene lighting, gave the same equation for each corresponding Editor and
race shader. The expansion accounts for register swizzles and instruction
co-issue. It compares the algebra over symbolic texture samples and color
constants. Floating-point rounding and texture coordinates are outside
that comparison.

For each Editor draw and its first matching race draw, all color constants
read by that equation matched. The texture slots used at the same cut
pointed to identical offsets in the returned avatar GPU allocation. Their
fetch words matched after masking the relocated base address and the
explicit mip storage and level-range fields. Both 1,269-index groups also
matched the mip fields. Other groups sometimes had additional Editor mip
levels. The comparison covers the declared bindings of the first draw
in each pair. The shaders use different downstream lighting equations and the
captured `c4.rgb` values were approximately 0.55 in the Editor and 0.024 in
the race. The two receipts are `native-material-equivalence.json` and
`base-fetch-equivalence.json` under
`integrated-checkpoint-20261212-pg60UN/avatar-material-and-lighting-20261212`.

The private Vulkan replay displayed the RGB at that material boundary
in the cold Editor and a timed Safety First race. All six cuts executed
in their respective surfaces. The dominant hair RGB was `(96, 68, 22)`
in the Editor and `(95, 67, 22)` in the race. Two exposed skin regions
gave `(141, 87, 31)` and `(141, 86, 31)` respectively. The maximum
dominant-channel difference was one in all three comparisons. Both
processes exited normally and preserved the same Account, saved manifest
and 174 installed System files.

This verifies the saved palette in gameplay before tint and lighting.
The earlier lighter result occurs after the material boundary, where
the race uses its own shading and presentation. Exact retail lighting
remains unverified. The probe was isolated from the production shaders.
See `runtime-material-color-comparison.json` and both run receipts in
the same evidence directory.

Two cold picker replays with the same private diagnostic and profile
isolated a separate intermittent failure. The first moved the current
read owner to source 4, entered prepared render idle and received the
native hide. The second published source 4 and reached the same original
final-readiness predicates. Its current read owner stayed at source 3
and the render gate remained in HiddenRefresh until teardown. Its
profile publication reported committed maps and available writers.
The first unverified transition is the fixed read ticket and data
handoff between publication and render closure. See
`integrated-checkpoint-20261212-pg60UN/doritos-prepared-consumer-probe-20261212/picker-only-results.json`.

A follow-up diagnostic captured a second wait with source 4's fixed
read handoff complete. It held the same admitted native frame iteration
at `0x816CD6E8` from frame 3400 through frame 4053. The iteration still
owned its read scope and had yet to reach the normal `0x816CD920`
retirement boundary. The picker timed out. That replay places its wait
after the profile handoff and inside render ownership. See
`integrated-checkpoint-20261212-pg60UN/doritos-prepared-handoff-probe-20261212/handoff-vs-render-result.json`.

The installed XAM function body shows that both Query outcomes converge
on the same frame retirement cut. A nonzero return at `0x816CD70C` allows
the call to the original draw body at `0x816CCF00`. A zero return skips
that call and still runs the state-machine work before `0x816CD920`. The
intermittent wait can therefore involve a native frame with a read scope
even after the last GPU publication.

A private build sampled matched native instructions on the actual frame
context. All three cold picker runs received the native hide and exited
cleanly. In run two, a live `0x816CD6E8` iteration on the operation's
read pool temporarily prevented data handoff. The iteration retired and
the handoff completed two frames later. Together with the prior stalled
run, this demonstrates that this render iteration can delay either
data handoff or final closure depending on which read pool it holds.
The three passing trials leave the stalled instruction unobserved.
See `integrated-checkpoint-20261212-pg60UN/doritos-render-return-trace-20261212/render-return-results.json`
and `native-frame-target-map.json` beside it.

The lower-overhead scheduler probe reproduced the picker stall. Guest
thread 8 repeatedly parked on synchronization event `0x010002D8`
while frame work 206577 still held an operation read scope. The return
address was `0x9011559C` in the installed `signin.xex`. The mapped
body passes the sign-in object's lock at offset `0x50` to
`ExAcquireReadWriteLockExclusive` and releases the same lock at
`0x90115700`. With the frame parked, the profile handoff kept waiting
for its read scope to drain.

The shared kernel release code decremented the reader count on the
exclusive handoff path when the count was zero and only writers were
queued. The resulting `UINT32_MAX` skipped the writer event signal.
The correction decrements the count only on a shared release. The
dispatcher regression reproduced the wrapped count and missed event
with the original archive, then passed both the writer-only handoff and
the reader-group-to-writer handoff with the corrected archive. The
focused kernel lifecycle run passed 157 cases with 18,692 assertions.
See `integrated-checkpoint-20261212-pg60UN/erwlock-writer-handoff-20261212/root-cause.json`.

The corrected Release executable completed an isolated Crash Course
replay. It settled Player1's roster, received the original native picker
hide at frame 3023, entered a timed Safety First race, handled movement
and jump input, and exited normally. The manifest and Account matched
their before-images, and all 174 installed System files passed their
preservation checks. The in-game skin and hair still appeared lighter
than the cold Editor model. This runtime pass covers the sign-in and
playable race path. Appearance fidelity remains open. See
`integrated-checkpoint-20261212-pg60UN/erwlock-writer-handoff-20261212/doritos-gameplay/acceptance.json`.

See
`ordinary-signed-profile-20261211-v1/cold-package-native-task-worker-v28/game-avatar-contract.json`
for the exact static receipts and the
[native sign-in replay](17559-native-signin-lifecycle-20261126.md#doritos-crash-course-with-a-remembered-local-profile)
for the current runtime result.

### Dashboard Social with the same signed profile

The same private AppImage opened Social twice through Dashboard Home and
RB. `dashboard-social-current-profile-qa` and
`dashboard-social-local-owner-and-guide-qa` both showed Player1's native
account header and gamer picture. The four Social controls and offline
message were visible, but no Me tile or avatar appeared. Guide opened
over the second settled Social page and B returned to it. Both guest
processes closed with exit zero. The sealed System and profile bytes
matched before and after the second run.

The original Dashboard publisher at `0x927BDBB0` passed the selected
local XUID, sign-in state 1 and change bit 1 during startup. The original
Lua `GetSignedInUser` bridge returned success from ordinal `0x227`. A
probe placed only at `0x92901674`, the native state-1 branch, ran eleven
times, including three calls while entering Social at frame 121.
The two monitored manifest wrapper returns and stock F3 were unobserved
in this run. The account label now has independent proof from the
actual Dashboard owner and bridge. A signed-out owner cannot explain
those reads, and the retained receipts do not establish Me construction.

The supplied Dashboard's Lua method tables bind scene `Create` to
`0x92911C48` and `GetCurrentUserAvatarMetadata` to `0x927DCC38`.
The Me slot creates `social#MeAvatarSlotScene.xur`, present in the
embedded `socxzp` archive. The corresponding metadata call reads the
Dashboard's own cache through `0x9225C158` and `0x9225B718`. It can return
pending from that cache before any manifest import is involved. The
cache's explicit-XUID profile-read helper requests six settings at
`0x9225ADE4` and `0x9225AE28`, including `63E80044`. A scene-creation
failure, a pending/failed cache read and no attempted Me construction
have different observable boundaries. The current receipts narrow the
follow-up to those boundaries without changing local or Live state.

The next cold run, `dashboard-social-scene-and-settings-qa`, used the
same signed profile and AppImage. The original Dashboard cache worker
received `0x7A` on the size query and zero on the fill call at frame
0. Ten calls to the shared Lua scene factory returned zero before the
Social capture. Those return values do not identify individual scene
resources. The settled Social page still lacked Me. No call to the
probed Lua avatar-cache consumer was recorded through frame 805.
The profile and System seal matched after normal close. The observed
settings calls qualify the initial cache submission and fill. They do
not establish which slot provider ran or whether it consumed the cache.

The focused `[dashboard_avatar_cache]` test calls the actual ordinal
`0x219` in the original register and stack layout, with a signed-in
offline XUID, all six setting IDs in stock order, and the Dashboard
title ID. It verifies the size negotiation and the fourth result row's
length and pointer at the original consumer's offsets. Its profile
contains a known 1,000-byte `63E80044`; the returned bytes match
exactly. The case passed 61 assertions and the broader
`[read_provider]` run passed 14 cases and 907 assertions on the same
test build. This qualifies the ABI fixture independently of the
unreached Social consumer.

The synchronous factory witness recorded the exact resource leaf
`meavatarslotscene.xur` and a successful return on frame 27 in
`dashboard-social-synchronous-factory-qa`. The earlier delayed read
of guest scene-name pointers yielded no identity and could not rule out
creation. The witness is a private diagnostic and does not change the
factory, renderer or shipping executable.

The matching coroutine trace in `dashboard-social-profile-coroutine-qa`
places the fault after scene creation. `MeSlotScene.UpdatePanel` asks
`Xbox.User.GetProfileInfo` for `GamercardCred` before consulting the
avatar cache. The original XAM request for `10040006` completed through
the native overlap. The published row had source 0 and type 255 because
the authenticated profile's dashboard database lacked the score. The
stock Lua result builder skips unprovided setting rows, then the Me
update concatenates the absent score with the Gamerscore icon. The
original avatar-cache call was unobserved.

The profile recipe now writes the score for a fresh local profile.
The repair writer recovers a missing score from the existing
dashboard title summaries and journals it with other metadata repairs.
The shared rule retains existing records and invalidates no avatar,
Account or title history. The profile settings ABI continues to report
actual absence for settings it does not own.

The repaired AppImage rendered Player1's saved avatar in the Me slot in
`dashboard-social-gamerscore-repair-qa`. The completed local profile
read published the score as an integer and the stock cache accessor
returned zero. The native size, asset, mip and animation calls also
returned zero. The isolated profile acquired one new setting,
`10040006 = 0`. Every existing GPD record byte, including the
1,000-byte avatar manifest, matched the original. The native package
member and block-hash check passed against the updated header.

A second cold process using the same AppImage and profile repeated
the visible Me slot and native avatar render in
`dashboard-social-gamerscore-repair-cold-qa`. Both processes exited
normally, the Account and all 174 System files were preserved, and the
second run left the repaired header and GPD unchanged. This verifies
the Social tile and durable local repair with the pictured profile.
The separate Social-to-Editor action and other acceptance paths
retain their own requirements.

All five direct Release suites passed for the production overlay
before the Gamerscore repair. The isolated results cover 476 base, 126 networking,
2,140 kernel, 243 VFS and 131 UI cases. The source, products and
JUnit reports are recorded in
`native-settings-snapshot-standard-direct/direct-results.json`.

### Installed preset and render assets

The supplied decrypted Metro [asset map](sources/decomp-maps-assets/decoded_metro/reference/assets.tsv)
matches the extracted `avatarmc` archive. A read-only verification matched
all twelve `0x3E8` appearance blobs, twelve 64 by 64 tiles, and twelve
150 by 300 full-body preview PNGs to their listed sizes and SHA-256 hashes.
The original body GUID at manifest offset `0x120` identifies six presets of
each body type.
`StockAvatarPresets::Capture` reads the paired manifest and tile from the
installed `Guide.AvatarMiniCreator.xex` through the System manifest and
validates the whole set before exposing it to profile creation. The stock
MiniCreator draws the original full-body PNGs as previews. The live Dashboard,
Editor and game models use the separate avatar engine path.

Both indexed TOCs in installed package `FFFE07DF00000002` also match the
asset map. The matching XAM executable resolves three pointers at
`0x81A97478` through `0x81A97480` to `\System??\AvatarAssetPack`,
`AvatarAssetPack.toc`, and `AvatarAssetPackLegacyV1.toc`. During F2 setup,
`0x8196B754` opens the selected installed package as user `0xFF` with flags
`0x43`. `0x8196B7E0` opens the primary TOC, then a version comparison at
`0x8196B834` can take the additional legacy TOC open at `0x8196B870`.
`NativeAvatarService::TryOpenAssetPack` binds the original open to the active
F2 Task and the indexed, read-only source generation. Its close recognizes
the matching cleanup Task and retains the exact mounted device. The preset
reader and the F2 mount have separate lifetimes. The V13 keyboard retry log
also records successful guest opens of the primary TOC during Dashboard
startup. This runtime evidence covers access to the indexed resource.

The matching Editor and Dashboard use the assets in this order: `0x5E0`
sizes the buffers, `0x5E1` fills the CPU/GPU data, and `0x5E2` passes that
CPU result with a separate writable mip range to `F2/0x600007`. The Editor
calls `0x5E2` at `0x92141668` and the Dashboard at `0x92759038`. The native
worker writes texture bytes and patches the source texture descriptors in
place. It uses the caller's original texture callbacks and F2 scratch space.
The current shim reports success without those writes. The bridge needs to
preserve the allocation identities from `0x5E1`, borrow only the relevant
callback and buffer ranges for `0x5E2`, and keep them through native
completion or cancellation. The `avatar-native-mips-v1` verifier reran
against the supplied decoded modules and matched the retained code hashes.
The new `metro-avatar-stock-asset-receipt.json` records the resource hashes,
body GUID classification and the original open/dispatch words.

### Model publication and cancellation in both Metro consumers

The decrypted Dashboard and Avatar Editor use the same object fields for
this lifecycle. In both modules, the `5E1` call passes the CPU result at
object `+0x1C` and the GPU asset allocation at `+0x24`. The optional mip
tail at `+0x28` is the same GPU allocation plus a separate aligned offset.
The title can publish the base model immediately when it has no mip tail.
When it has a tail, a nonnegative `5E2` start enters a separate pending
phase at object `+0x30`. The consumer waits for overlap `+0x50` to leave
`0x3E5` and reads the extended result at overlap `+0x18`. A negative start
or extended result is recorded at object `+0x70`. A successful completion
publishes the original CPU result at object `+0x18`. A visible model from the
current success stub therefore establishes base rendering only.

| Native boundary | Avatar Editor | Dashboard |
| --- | --- | --- |
| GPU-tail assignment and base-asset call | `0x92141204`, `0x92141220` | `0x92758BD4`, `0x92758BF0` |
| Mip start and completion check | `0x92141668`, `0x92141398` | `0x92759038`, `0x92758D68` |
| Cancel pending mip and base overlaps | `0x9213C96C`, `0x9213C984` | `0x927542BC`, `0x927542D4` |
| Nonwaiting cancel | `0x9213D69C` | `0x92755024` |
| Destructor's waiting cancel followed by CPU and GPU frees | `0x9213D5AC`, `0x9213D5F4`, `0x9213D608` | `0x92754F6C`, `0x92754FB4`, `0x92754FC8` |

Afterdark now routes imported `1F8` through the Avatar service when it owns
the exact pending request. The map establishes why that ownership must
include `5E2` before enabling the native worker. Both callers can cancel
without waiting and later destroy the same job with a waiting cancel.
The native route needs the actual live `5E1` result and GPU allocation
identity, the original callback table, and the producer's completion and
retirement. A cold Editor smoke test can verify the saved appearance and
base model before this work. Native mip acceptance additionally requires
generated output and descriptor updates observed by the renderer, and both
cancellation paths. Doritos Crash Course requires its own guest receipt.

The original allocation, submit, poll and destructor bodies also establish
the job identity for both stock consumers. The allocator and `5E1` submit
carry the object in `r31`. The later poll moves the same incoming object to
`r30` and submits `5E2` from there. The two original overlaps are at object
`+0x34` and `+0x50`. Each destructor performs the original waiting cancel
before freeing the CPU allocation and physical GPU parent.

The retained Editor run joined the actual `5E1` completion to its later
`5E2` request using the same request, object and CPU result. The base GPU
output was `0xED000` bytes and the requested mip tail was `0x64000` bytes.
The `0x404000` bytes between them fall outside both observed extents. A
single encompassing borrow would therefore cover memory unrelated to the
mip request. The verifier checked both decoded title paths and rejected
reused job coordinates, a swapped overlap, overlapping output and a
wrapped GPU tail. The run used the existing stub and recorded no mip writes.
See `ordinary-signed-profile-20261211-v1/cold-package-native-task-worker-v28/mip-render-job-contract.json`.

The staged mip buffer checks use the active title, engine session,
render-job and physical allocation generations. They check the current job
fields against the genuine base completion and validate the copied
`F2/0x600007` packet. The resulting CPU descriptor, base GPU, mip tail and
overlap spans can be borrowed separately. Four direct cases passed 147
assertions, including refusal of same-address reuse, a pending or failed
base request, an altered packet and out-of-bounds or overlapping buffers.
The fixture uses the observed Editor coordinates with test generations. The
source is staged under `ordinary-signed-profile-20261211-v1/mip-render-job-admission-v29`.
The native owner still needs to supply those generations and retain the
separate ranges through the real worker, completion and cancellation.

The follow-up candidate tracks one original job from allocation to base
request, native result, mip admission and retirement. A late base completion
or destructor from a preceding job cannot affect a replacement at the same
address. Retiring a job closes admission while the already-issued Request
retains its own native completion and cancellation obligations. The direct
suite passed six cases and 180 assertions. The original GPU allocation
return and destructor entry are now pinned in both modules. The return
provides the GPU base in `r3` and requested bytes in `r22`, while the same
job in `r31` already holds the CPU result at `+0x20`. The receipts and
candidate live under `ordinary-signed-profile-20261211-v1/mip-render-job-lifetime-v30`.
The live hooks and worker remain unbound.

The V31 candidate connects those hooks to the original `5E2` wrapper and
`F2/0x600007` worker at `0x81964E20`. The allocator observes the pinned
title's physical allocation without pinning its pages. That observation
expires on release, replacement or decommit through an alias. Admission
rechecks it while borrowing the separate base and mip ranges. The original
request owns the queue, worker, cancellation and overlap publication.

Eleven Linux translation units passed syntax checks. Two direct tests
passed 24 assertions using real guest physical allocations. They cover
checked borrowing, release, reuse at the same address, parent decommit
and Memory teardown. See
`ordinary-signed-profile-20261211-v1/native-avatar-mips-v31`.

The V32 composition preserves the native `230` and `234` Account routes
and all 73 existing startup role records while adding the original
`5E2` route. It also preserves existing Memory member offsets for the
isolated relink. Seven direct tests passed 200 assertions across the
joined call table and the mip buffers and job lifetime. See
`ordinary-signed-profile-20261211-v1/native-avatar-profile-combined-v32/composition.json`.
A matching title run still needs to verify native mip writes, descriptor
consumption and cleanup under real cancellation.

The decoded XAM follows `0x81964E54` into the worker body that walks
`0x2C`-byte texture records. Its writer at `0x81978C90` publishes the byte
count at record `+0x10`, slice stride at `+0x18`, mip count at `+0x1C` and
mip base at `+0x28`. The Editor at `0x9214D680` and Dashboard at
`0x92752E40` each load that base, add the slice offset and pass the result
to their original texture setup call. Both renderers also pass the original
mip count.

The opt-in receipt observer uses pinned instructions in the private
diagnostic build. Its verifier requires an original title submission,
a sampled byte change inside the submitted tail, native success, publication
for the same overlap, and a renderer read from that texture record. Its
parser passed one positive and ten rejection fixtures per title. The
fixtures validate the verifier. The isolated Editor run uses a copied
signed QA profile and the read-only System source. See
`native-avatar-profile-combined-v32/runtime-proof/static-sites.json` and
`pinned-avatar-mip-runtime-v33` in the same evidence directory.

The submission receipt comes from the original title's branch instruction.
By the time the delegated XAM body starts, the emulator has installed its
`BCBCBCBC` return sentinel. The retained Editor trace shows that same
sentinel during native cancellation at `0x816A2828`. It records the
destructor's waiting path, but predates the new native mip worker.

The cancellation verifier pairs the original pending overlap and copied
packet with XAM's abort completion store, the native Cancel return and the
title's call to free that same physical parent. It supports both waiting and
nonwaiting cancellation on the same job. Both title fixtures passed both
Native Cancel modes and rejected 42 invalid traces total, including an
already completed overlap, the wrong packet and a premature free. Actual
mip cancellation still requires a stock runtime receipt.

The local verifier checked 42 instruction words and 20 branch targets in the
two decrypted images, including six edges also present in the Ghidra call
maps. It reads the supplied inputs in place. See
`ordinary-signed-profile-20261211-v1/metro-avatar-render-consumers-v14.json`
and its adjacent `verify-metro-avatar-render-consumers.py`.
[Editor call map](sources/decomp-maps-assets/decoded_metro/reference/ghidra/b0c342082476_AvatarEditor.xex.calls.tsv)
[Dashboard call map](sources/decomp-maps-assets/decoded_metro/reference/ghidra/e335652273df_dash.xex.calls.tsv)

The isolated live Editor run verified native mip generation on the combined
build. The XAM worker changed the sampled bytes at `0xFC1BA000` and published
a 16,384-byte texture span with six levels. The stock Editor loaded the same
descriptor and output address before normal close. See
`pinned-avatar-mip-runtime-v33-live/stock-mip-render-result.json` in the same
evidence directory. Dashboard and active cancellation still require their
own runtime receipts.

The fresh profile run opened the original device selector and onscreen
keyboard. Profile creation then entered the compatibility producer and
failed during package publication with status `1167`. The mapped 17559
wizard makes its local `230` call at `0x9010B0EC` with a non-null `r7` for
its embedded payment-information buffer. The V32 native delegate refused
this input before invoking XAM. The original wrapper at `0x816DC468` copies
`0x8F0` bytes from the buffer before scheduling the Task.

The V36 candidate borrows that exact optional range through the original
synchronous copy. The original Task packet owns the copy afterward. Passport
tokens and online provisioning retain their existing scope. The revised
Linux executable linked and has a fresh wizard replay. See
`native-wizard-payment-v36/stock-wizard-opaque-buffer-contract.json`.

The longer V36 replay reached the original XAM scheduler. The stock wrapper
loads `0xFFFFFFFF816DC2B0` into `r3` with `lis`/`addi` before calling
Schedule. The creator's ownership check compared the entire register to a
zero-extended address, so the task ran without the private package it needed.
V37 uses the existing native DWORD comparison across the creation, write,
and result boundaries. The replay captured that exact callback register and
the original `230` call returned zero. The raw open, STFS mount, and Account
open and write proceeded. The `234` result then returned `0x80070001` and
the profile remained unpublished. See `native-wizard-registers-v37` for the
guest trace, compiled candidate, and verified scheduler instruction window.

The same 17559 XAM code enters a control scope at `0x81680EA4` and calls the
Header signer at `0x81680F3C`. The signer independently enters and leaves a
scope on the same mounted device at `0x8167C678` and `0x8167C7EC`. The
outer operation still owns descriptor association and the raw Flush after
that return. V39 preserves the two scopes in the provisional mount and
requires the actual Flush, dismount, and raw close before publication. The
focused Release fixture passed 93 assertions, including rejected writes
outside the Header scope and rejection of a premature association or
Flush. See `native-wizard-control-scopes-v39` for the original calls and
matching fixture. Stock wizard publication and cold reopen require runtime
receipts from that build.

The V39 wizard reached `C628` and the Header writer returned `0x80070057`.
The E60 allocation change marks `0x59` metadata bytes dirty. C628 adds the
`0x344` prefix and overwrites exactly `0x39D` bytes, ending at the volume
descriptor. V40 retains the earlier metadata and alignment outside that
signed write, then authenticates the entire Header through the existing
checkpoint validator. The focused mount and kernel-export fixtures passed
97 and 239 assertions. They exercise the short write inside the signer,
the later descriptor association and Flush, and the difference between a
guest dismount and host teardown.

The V40 wizard confirmed the original `0x39D` write and returned success
from descriptor association, Flush, dismount and raw close. The recovery
journal and on-disk check found a committed Header, Account, dashboard GPD
and stock appearance. The wizard's `234` status was `0x8007048F`, leaving
same-session profile discovery and sign-in unverified. See
`native-wizard-header-prefix-v40` for the guest trace and focused fixtures.

V41 traced the same path through successful durable commit and native VFS
publication. The first ordinary Account snapshot then returned `EBUSY`.
A review also found that the source registry used mutation write readiness
as a condition for physical availability. A device query made during the
prepared journal could mark the attached device unavailable to a later
publication. V42 treats write readiness separately from physical attachment.
The export fixture samples the source between the native Flush and close and
checks that new writers stay excluded while the existing attachment survives.
It passed 249 assertions on Linux. The first V42 wizard replay reached the
native keyboard focus with a blank keyboard panel and ended before submitting
a name. Its result is independent of the storage fixture.
See `native-wizard-publication-evidence-v41/first-visible-account-blocker.json`
for the exact observed boundary.

The V43 replay used the V42 binary and reached the original Account read.
The snapshot failed while taking the global namespace lock for an alias
lookup after the exact profile mount had already been published. V44 uses
the registered Device retained in the profile mount row. VFS marks that
Device retiring before withdrawal or replacement, and the existing Account
reader checks the retained storage and its generation before reading or
publishing bytes. This removes the repeated alias lookup from the lease
capture while keeping the namespace and snapshot guards on actual cache
publication. The secondary-device regression passed 98 Linux assertions,
including acquiring the exact retained lease while an unrelated thread held
the namespace lock, reopening the same origin, and signing out after
removal. The first stock V44 replay ended at the Guide row before reaching
the device selector. V45 replays the same executable and waits for the
selected Guide row to settle before activation.

V45 reached the Account cache publication that follows the authenticated
read. That publication returned `EBUSY`. V46 defers namespace preparation
to the guarded commit. If another owner holds the namespace lock, the
publisher releases its storage and profile guards, lets the existing owner
finish, and revalidates the same Account token. It uses the same handoff as
ordinary GPD publication. Active target entries and changed Account bytes
remain conflicts. The secondary-device fixture exercised real contention
and passed 103 assertions. The first V46 wizard replay stopped at the blank
keyboard panel before testing this handoff. V47 repeats the production
binary with fewer guest diagnostic probes.

V47 completed the stock creation wizard. The original `230` and `234`
calls returned zero. After a normal exit, the new XUID's canonical Header,
Account, dashboard GPD and stock appearance still matched the package
receipt. The automatic `20B` sign-in then entered the native roster
transaction and remained pending. Its `0x8199C838` worker opened the new
profile's raw package and reached the mounted `Account` open, which returned
`C0000043`. The trace distinguishes this read from the successful write
performed earlier by the creator. The next boundary is the verified
Account open across the guest worker and host I/O carrier.
`native-wizard-account-cache-recheck-v47/successful-native-creation-and-pending-signin.json`
records both results and the matching original XAM call windows.

### Native Account handoff into sign-in

The stock XAM worker opens an existing mounted `Account` through the
`0x81686C28` call and `0x8171C094` return, with access `0x80100080`. The
worker enters the original roster transaction before publishing the selected
user. The existing host I/O carrier needs the exact account and mount
owners captured at that boundary because it does not run the guest worker's
native read scope. The V52 candidate transfers one read-only open for the
authenticated snapshot retained by the same operation. The mount, source,
service, and roster outcome remain checked at open admission. An unrelated
path or an operation published as canceled cannot consume that authority.

V56 ran the exact V52 ELF on a fresh isolated HDD. The stock 17559 wizard
returned zero from `230` and `234`. The mounted Account open at
`0x8171C094` and the slot worker return at `0x8199CCF4` both returned zero.
The original `20B` attempt committed the new XUID, completed its native
settlement, and returned to an ordinary roster. The installed MiniCreator
loaded and its initial scene dispatch returned zero. The retained frame was
still painting the modal, so preset selection and saving need their own
runtime evidence. The V56 wizard receipt records the canonical Header,
Account, signed dashboard GPD and stock appearance after normal exit.

V53 used the same ELF and an existing disposable profile. Dashboard's
`20A` query returned the remembered XUID and all six profile members
matched after exit. A separate roster operation was still pending in that
trace. The remembered boot has no mounted Account open receipt. V55's
blank keyboard run had a visible input scope and no `vk.xex` load, while
V56 recorded successful storage preparation, image load and navigation.
The cause of the intermittent blank keyboard remains open.

V57 reproduced the blank keyboard with cuts on the storage and profile
enumeration returns. The device enumerator and its first read succeeded.
After the selection, the `0x231` profile inventory query returned Win32
`0x65B` at `0x90108384`, and the name scene returned `0x8007065B` at
`0x901088BC` before it called the keyboard loader. The query returns
copies of authenticated profile metadata, so V58 takes that snapshot
under the profile mutex. It keeps the existing retiring-profile,
physical-device and ambiguous-XUID checks. Guest handle creation and
result publication still use their original ownership rules.

The same contention fixture refused the profile inventory query on
V52 while a different thread held the namespace lock. V58 returned
identical rows under that contention. Both selected inventory and
guest ABI cases passed, with 123 assertions. This establishes the
namespace-contention failure in the fixture. V57 records the shared
Win32 failure code, which leaves the exact rejection branch unverified.

A fresh V58 AppImage run used the same package launcher and an ordinary
folder-backed copy of the installed System. The profile inventory query
returned zero, the keyboard loaded, and the stock wizard committed the
profile. The Account lookup and sign-in completed, MiniCreator entered
its original scene dispatch, and Afterdark exited normally. The change
and its contention regression are in the working tree. The repeated
post-creation flow and actual preset selection still have separate
acceptance requirements.

The next run of that V58 package froze after the successful Account
lookup. Its live host stacks and the exact packaged executable show two
guest threads waiting in reverse lock order. The image instruction
callback held the global critical region and waited for the profile
identity mutex. The stock tile reader held that mutex and waited for
the global critical region while validating the DWORD at stack offset
`+0x50`, the byte count returned by the native read. Symbol addresses
from the same executable locate both blocked calls at those sites.

V60 takes the global critical region before the identity mutex on both
tile read cuts, matching the image entry, return and instruction callbacks.
The request still checks its dispatch and provider version. The byte
count and publication still require the same live allocation and epoch.
The change affects host lock ordering and preserves the original guest
read and completion.

Two isolated runs of the V60 AppImage created and signed in a new local
profile, completed the native tile read that previously blocked, and
rendered the stock MiniCreator picker. The picker displayed twelve
presets and a 3D preview. Both runs exited normally. The second run moved
focus right and selected the visible female preset. The original
`0x5E4` call returned `0x80070005` at `0x90103934`. The nearby
`ProfileAssetCache…_profile:\AvatarAssets` open returned
`STATUS_ACCESS_DENIED`. The native cache request had a selected writer
and delivered open/close messages, but no raw open or writable mount was
recorded. The first observation ended before checking the signed profile
after exit. Subsequent checks verified that the selected female manifest
was committed despite the public error. The settings write and the
avatar cache request have separate outcomes.

A third fresh V60 run reproduced the same refusal with the stock mount
returns recorded. Before the selection, the tile reader opened the
profile backing file through `0x81680554`. During the failed save, the
content worker returned zero at `0x81682918`, `0x816859FC` and
`0x81687C70` without a corresponding raw-file open. The next observed
I/O failure was the mounted `AvatarAssets` member operation. In the
17559 image, `0x81680128` can reuse an existing context found by
`0x8167C0E0` after checking its type and flags. The caller branches
around new mount creation at `0x816829D8` when an existing context is
returned. Two later runs reached the native existing-context output
store at `0x816802D8` under the actual avatar-cache FE dispatch. A live
host observation recorded the native context, its device body, the
original raw handle and a reference count of two. The original
directory create reached VFS as a create request with access
`0x00100001` and returned `STATUS_ACCESS_DENIED`. The current host code
attaches the workspace only through the fresh raw open. The guest
close removes its alias and can return while another context reference
remains. The original close body flushes the writable context before
the reference decrement and only dismounts at zero or when explicitly
forced. The failing save trace records a logical close with no native
dismount. It does not prove the disposition of a successful save.

The existing-context path needs to hand the active request's workspace
to the same authenticated mounted member, joining the exact backing
object and the current signed header and member view. Its publication
must use the original flush and close results. The retained context and
its other readers remain valid after a logical close. Cancellation must
retire the request's workspace without weakening the mounted namespace
or leaving a pending profile writer.

All four selected runs wrote the exact stock `avatar_metadata01.bin`
appearance after substituting the new profile's XUID at offset `0x380`.
The signed Account stayed byte-identical, and the asset-cache directory
was absent in all four profiles. A separate launch of the same V60
AppImage loaded the selected profile in the installed Avatar Editor.
`0x5DE` and `0x5E1` returned zero. Entering the features and hairstyle
screens rendered the same dark hair and blue dress while the next
screen was loading. Closing without saving preserved the signed Header,
Account and GPD. The screenshot establishes the model during that
transition. Hairstyle controls and cache publication remain open.

The VFS regression uses the observed create disposition and access mask
on a canonical profile mount with its reader still held. With no cache
workspace, the create correctly returns access denied and leaves the
namespace and disk unchanged. The focused VFS case passed 115
assertions. The rebuilt VFS suite passed 243 cases and 10,840 assertions.

The reuse candidate records the existing context at the original
`0x816802D8` store. The original directory creation then attaches the
workspace to that exact mounted member on the file I/O carrier. The
backing handle and XAM request ancestry still have to match. The
workspace can use the mounted metadata object only when it agrees
with the independently authenticated live header and member census.
The original flush and publication receipts still govern completion.
The `0x81681148` return path can establish a logical close while the
raw handle remains live. A failed uncommitted workspace restores the
canonical entries without retiring the mounted reader or deleting its
original files.

The two focused VFS cases passed 222 assertions. They cover identical
and changed canonical revisions, create refusal without a workspace,
rollback of staged entries and withdrawals, and a reader that survives
rollback. The full rebuilt VFS suite passed 243 cases and 10,895
assertions.

The private V62 AppImage still returned `STATUS_ACCESS_DENIED` from the
original `AvatarAssets` directory create. A second replay of the same
image captured the reused mount and entered the file I/O attachment
path. Parent admission succeeded. The incumbent policy metadata failed
the comparison against the newly validated signed revision, and the
mount's final workspace eligibility check refused attachment. The
guest manifest call returned `0x80070005` and the asset cache was
absent after normal close.

A fresh replay compared the installed profile policy, exact retained
mount and authenticated disk revision at the failed attachment. The
policy and mount held distinct view objects for the same old Header
inode and bytes. The current Header had a new inode and digest, and
`FFFE07D1.gpd` had a new inode and write time. The census order and
remaining member identities agreed. The mount had a root, was writable
and had no workspace. This rules out a pointer-only mismatch or a
device-selection failure. The earlier ordinary settings publication
advances the profile model and its flat storage projection, leaving
the live raw backend and canonical mounted member on their old epoch.

The mapped XAM flush routine holds the guest critical section at
`context + 0x1C`. Before the guest signer, it compares the Control 3
descriptor against the cached descriptor at `context + 0x3B1`. In the
emulator, Close also joins the raw backend to the issued Header, and
Control 0 captures the cached guest Header as its before-image. Both
checks require the actual signed revision. A fix therefore needs to
carry the settings publication through the guest context, raw backend
and mounted member together. Leaving the old readers on their retained
descriptors is valid. Widening the workspace admission check would leave
the raw backend and guest context stale on the subsequent native Close.

The exact comparison and original return are in
`packaged-native-minicreator-reused-mount-v62-revision-proof/native-task-creation-private/cache-open-host.log`
and the adjacent `xenia.log` and `result.json`, under the private
evidence root. The run closed normally and MiniCreator save remained
failed.

An independent replay found the stock `0xFB` app initialized in the
resident table at `0x81AA0DD4`. Its dispatch entry `0x81906808` matched
the decoded 17559 image. Following its object vtable and switch table
resolves `0x000B000D` to `0x81908430`. That handler looks up the native
user, walks the `0x28`-byte setting records, calls the native update at
`0x81912580`, and emits the profile setting and avatar notifications.
The dashboard update branch invokes `0x819077D8` after an actual change.
The original `0x21A` wrapper invokes this app with a `0x14`-byte message.
The current startup plan instead bridges the resident wrapper to the
ordinary host export, whose journal produced the newer signed pair in
the failing replay.

This supplies a console-owned path to qualify before implementing a
host refresh of guest caches. The startup plan validator currently
requires the `0x21A` bridge as part of the Avatar provider family, so
removing only the plan entry invalidates the family. The guest write
at `0x81912580` and its subsequent Save and notify sequence still need
runtime qualification against the existing native publication owner.
The resident-table capture and matching static call chain are in
`packaged-native-minicreator-reused-mount-v62-native-boundary/stock-settings-route.json`
and its adjacent proof script and native task log.

The private V63 control reuses the validated plan and preserves the
resident `0x21A` body via its existing `preserve_guest_body` policy. It
changes only the bridge policy in the private Release build. The first
run mounted a verified fixture System tree read-only at the new root.
It reached profile creation and the MiniCreator open request, then
returned `0x8007139F` at the F3 ingress before the scene loaded or the
settings request ran. It therefore provides no result for the original
settings service.

The copied-System replay reached MiniCreator and invoked original
`0xFB / 0x000B000D`. Its original writable open of
`\System??\xgiuser…:\FFFE07D1.gpd` returned `0xC0000022` at
`0x8171C094` on the `0x81923830 → 0x819240BC → 0x819287C8` chain.
The updater returned `0x80070005` and the wrapper returned Win32
`0x65B`. The F3 request stopped before opening the asset cache. Normal
close preserved the signed Header, Account, GPD and original stock
appearance byte for byte. This qualifies the original dispatch and
identifies the next boundary. The existing native profile writer
observes other FB messages but has no `0x000B000D` request schema or
owned GPD-open path. Extend the shared writer from this actual caller
and its verified lifecycle, including failure and cancellation, before
activating this routing for production.

See `stock-settings-mini-creator-v63-writable-system/native-task-creation-private/xenia.log`
and `stock-settings-mini-creator-v63-writable-system/unchanged-signed-profile.json`
under the private evidence root. This was an isolated AppDir control.

The shared native SAVE request reader now recognizes `0x000B000D`. The
observed `0x21A` wrapper assembles its `0x14`-byte descriptor at
`r1 + 0x50`, with title, user, row count and row pointer at offsets
`+04`, `+08`, `+0C` and `+10`. The caller's first DWORD remains opaque.
The reader retains complete `0x28`-byte rows and separate owned payloads
for the ranges actually consumed by `0x819154C8`. That serializer uses
the type encoded in the key at row offset `+10`. It clamps the byte
count at `+20` to the key length, rounding a Unicode request down to an
even length before clamping. Scalar rows do not borrow the pointer
field at `+24`. The common request comparison and retention budget
include the nested data. Capturing this wire format grants no writer,
transaction or completion authority.

The changed request and owner objects compile and link into the private
Linux Release application. Both focused request cases pass all 22
assertions. They cover owned inline and nested bytes, native byte-range
selection, invalid count or slot, and inaccessible input. The combined
kernel test overlay encountered duplicate symbols in an older archive.
The focused cases were run in a standalone Catch executable using the
same compiled request object. The build and test receipts are under
`native-settings-request-abi-v64` in the private evidence root.

The mapped batch has one DB use. `0x81908430` retains the user from
`0x8190E310` and releases it with `0x819114B8`. `0x81912580` looks up
the database, enters the writable stream, applies the setting records,
then releases DB uses through `0x8190F1C0`. The `r23` change count gates
the original post-edit call at `0x81912758`. Its callee `0x8190EDF0`
has a conditional PEC flush and an in-place FE flush at `0x8190EE48`.
The earlier `0x819077D8` updates profile scheduling state. Its return
does not establish durable storage. A dashboard-only batch follows the
branch that skips the additional title record at `0x819126D8`.

Before promoting the path, join the exact getter and the batch's real
cached DB/File use to the shared publication owner. Seal at the original
in-place FE checkpoint, with the genuine raw/member and model epochs.
On a failed open or a no-change branch, retire only the request and
resources proved idle by the original returns. The F3 asset-cache request
can then use the resulting context through its separate open/close
receipt. Live profile sync and this local settings operation are
independent. The production `0x21A` routing remains as before while
this ownership path is being qualified.

The settings source observer joins the original F3 `0x21A` pre-call at
`0x816B19D4` to the shared FB dispatch capsule. The handler at
`0x81908430` calls the getter on the receiver's array at `+0x34` and
returns the same profile reference through its original release. The
observer acquires the writer through the existing roster authority after
the real getter returns. At the setter, it joins the normalized title,
the same profile pointer, and the copied setting bytes. It compares the
batch again before accepting the setter frame. The original synchronous
wrapper return retires an idle observation once the inner frame and
native reference have returned, without starting the old SAVE reaper.

This scope supplies the selected-source handoff. It does not issue a
writable open, change a native result or turn the current settings
bridge off. The private V65 AppDir enables these exact observations
while preserving the native wrapper for the control.

The first control reached the original settings failure and returned
through the wrapper, but issued no qualified source receipt. The original
wrapper calls its validator at `0x816B19A0` before the message send. At the
send instruction, that earlier call has changed the live LR. The original
F3 return point is the LR saved in the wrapper's prologue, separate from
the live producer LR. The observer now uses the saved value for the public
caller while retaining the actual producer frame for XMsg provenance.

The corrected V66 AppDir linked and booted twice with the same payload
and isolated store. The first run sent three native Done shortcuts without
a creation or sign-in receipt. The second run used desktop typing on the
visible native keyboard, which still displayed `Player1` after the
attempt. Both exited normally before reaching the settings request, and
the store contained no new Account. These are onboarding failures within
the replay, so the corrected settings ownership path still needs a
runtime receipt. The exact runs are preserved in
`stock-settings-mini-creator-v66-owned-source/native-task-creation-private`
and `native-task-creation-private-2` in the same fixture directory.

### Cold Avatar Editor and the remembered local roster

The V66 direct Editor replay bypassed the new-profile keyboard by reusing
the disposable V63 profile at its original enrolled HDD location. Save
reached the original `FB/B000D` receiver. The receiver returned
`0x80070490` before the settings setter and the record stayed unchanged.
In the supplied Metro XAM, the call at `0x819084A0` takes the slot from
descriptor `+8`. A null result at `0x819084A4` takes the exact
`0x80070490` branch. The host had the remembered slot-0 profile, while
native startup repeatedly refused to refresh its Account cache under
namespace contention. The earlier MiniCreator reached a different
boundary, where the native slot existed and the Settings DB open failed.

The updated bootstrap authenticates the paused Account from disk and
compares its identity, path, filesystem, file ID and bytes with the
original selected snapshot. It reuses the existing cache entry only for
this exact match. A changed Account follows the ordinary cache refresh.
The native entry still validates the new token before adopting the rows.
Four focused roster cases passed with 804 assertions. The bootstrap
case holds the namespace on another thread during preparation and checks
both real publication and cancellation after it releases the namespace.

V68 reached native roster job creation on the first attempt. In the
direct Editor run, the original getter at `0x819084A4` still returned
null. The job remained in `DrainingOld` with the SYSTEM renderer idle.
Opening the original Guide in a second run advanced the same bootstrap
through native publication and final alignment. The old-frame drain
therefore still depends on demand from SYSTEM UI when the title starts
directly. In the aligned Save replay, the driver waited for the native
Guide menu to finish drawing before pressing B. The Editor returned to
its main menu. After a real Hair Color edit, `0x819084A4` returned the
native profile and the observer joined both the selected source and the
settings setter. The writable `xgiuser` open of `FFFE07D1.gpd` returned
`0xC0000022`, and the setter returned `0x80070005` at `0x819084E0`.
The wrapper reported `0x65B`. The observer did not qualify full request
retirement. The signed profile stayed byte-identical and the process
closed normally. The installed fixture was verified and returned to its
original research location.

The settings path needs the exact native DB/File custody and original
flush join, including failure and no-change returns. The separate cold
entry needs a safe way to finish native alignment when the SYSTEM
renderer is idle. The Guide replay supplies an experimental control for
the settings path. Runtime evidence is under
`stock-editor-v66-settings-source`, `stock-editor-v68-boot-roster`, and
`stock-editor-v68-aligned-save`. The component result is under
`native-settings-boot-roster-v68/build`.

### Stock settings database failure and request retirement

The Editor's `81912580` setter uses the shared title DB path. Its holder
is at stack `+0x54`. `81911D48` returns the selected DB with its original
critical section acquired. `81928750` opens the stream if the DB needs
one and returns through `81912618`. Both the normal release at
`819126B4` and the error cleanup at `8191273C` refer to that same holder.
The original `8190F238` cut follows the real critical-section leave.

The private V69 replay joined GetDB, TryAcquire, stream failure, Ensure,
unlock and the setter/body returns. The nested FB callback remained
unjoined. Its body returned the original access error, then FB completed
the internal overlap before returning to the provider at `816A2A24`.
The return matcher now checks the already recorded provider invocation,
selected request, thread, stack and exact callback fact at that original
instruction. It can recognize the return after ordinary dispatch
authority has ended. It supplies a retirement decision only.

The V70 replay opened and closed Guide to align the remembered profile,
edited Hair Color and pressed Save and Exit. The DB open still returned
`0xC0000022`. The trace recorded the original lock, its release, all
four request returns and host retirement. The signed Account, GPD and
Header matched before and after normal close. The pinned Metro sites
and code words are in `native-settings-db-scope-v69/metro-db-sites.json`.
The replay receipt is under `stock-editor-v70-db-return`.

The next publication boundary needs the source's managed GPD policy at
the original stream open, then the native setting edit and the genuine
`8190EDF0` flush. Private probes performed the failed-open return check.
The default settings routing and full editor save remain unqualified.

### Managed database open from the stock settings writer

The settings stream's `819237F8` routine calls the stock `8171BF40`
wrapper, which reaches `NtCreateFile` at `8171C090`. The original caller
owns the selected profile reference and the database lock. The verified
source, current DB use, native stream, namespace device and managed leaf
travel with the original I/O operation. On that same host I/O call,
Afterdark can register the selected profile's GPD policy and open a
validated committed view. Native writes still require a separate staged
edit tied to that actual File.

The V71 control reached Save and retained the same access-denied result
before opening the managed File. The mapped BF40 instruction at
`8171C01C` always stores `ObDosDevices` in the object attributes. This
also applies to the companion BF40 picture call. The separate BA28 copy
wrapper evaluates the process and leading path separator. The V72
control narrowed the remaining refusal to the attributes/import check.
Xenia's loader has rewritten the original D2 import words by this point.
The admitted thunk uses the resident root's `xboxkrnl` D2 import entry,
its `sc2`/`blr` bytes and the actual kernel `NtCreateFile` entry.

Two V73 replays successfully opened `FFFE07D1.gpd` through the managed
File. Original Ensure returned zero and the observer verified the File's
retained source and the native table/index. The setter returned
`0x80070057` at `81912678`, before the setting could commit. A follow-up
with the same executable caught that error at `819286F8` and `8191620C`
as it propagated from the setting sync-counter read. The pinned setter
exemption table does not contain the avatar appearance key `63E80044`.
The offline editor therefore reads the namespace-3 bookkeeping record
with ID `0000000200000000`. The signed test GPD has seven ordinary settings
and lacks both reserved bookkeeping records. The guest closed normally,
retired the request and left the signed profile unchanged in both runs.

### Local sync records in the dashboard GPD

The mapped 17559 XAM profile setup routine `81910800` calls `819155C0`
for Settings and `8191FE58` for Titles. Both prepare the 24-byte record
`0000000200000000` with a big-endian counter of 1 and sixteen zero bytes
when the record is absent. The missing-list branch in `819249D0` permits
an absent `0000000100000000` record. `81925EF8` persists the list after an
edit. The counter is required for the appearance setting even while
editing offline.

Fresh local dashboard profiles now initialize both counters. Existing
local profiles with verified installed System resources can fill missing
counters through the same signed GPD and Header transaction used for
local metadata repair. Repair preserves existing counters and skips a
missing counter when its namespace already has a nonempty sync list.
That history requires separate recovery to avoid reusing sequence values.

The mapped instruction and binary identity record is in
`native-dashboard-sync-data-v74/stock-dashboard-sync-initialization.json`.
The earlier open and read evidence is in `stock-editor-v73-resident-d2`
and `stock-editor-v73-sync-record`.

The V74 private AppDir replay repaired the signed disposable profile. The
dashboard GPD and Header changed, the Account and all seven existing GPD
records retained their exact bytes, and the only new records were the two
mapped counters. The original appearance setter's counter read returned
zero at `819286F8`. The next observed return, `8191620C`, carried
`0x80070005`. The setter retired, the appearance was unchanged, and Kernel
rundown reported retained STFS backing with process exit 1. Staged
mutations, their signed flush, and backing release remain acceptance items.
The mapped interval between the two return sites reaches the database
upsert at `81925AC0` to increment the sync counter. The appearance upsert
at `81916254` is downstream of that operation. The exact failing file
operation inside the upsert remains unverified.
The byte comparison and original return cuts are in
`stock-editor-v74-sync-repair/sync-repair-delta.json`.

The focused Linux kernel executable passed four cases and 1,068 assertions
covering fresh profiles with verified installed resources, local counter
repair across reopen, preserved sync history, and legacy picture-key repair.
Its build and test receipts are under `native-dashboard-sync-data-v74/build`.

### Settings writes before the signed Header flush

A replay on the repaired disposable profile located the access denial on
the 24-byte in-place sync-counter write. The original stream reached offset
`0x38DA` successfully. `NtWriteFile` returned `0xC0000022` at `81722324`,
and the stream returned the resulting `0x80070005` to the upsert. The
appearance write and the setter's post-edit FE flush did not run. The
Account, GPD, signed Header and full installed System seal matched before
and after. The replay again reached Kernel shutdown with retained STFS
backing. A control that opened and closed Guide without editing also exited
with status 1, but stopped earlier in native bootstrap/callback rundown.
The two exit observations establish distinct failing cuts. The paired
receipts are in `stock-editor-v74-stage-write-contract/write-and-close-controls.json`.

The native `B000D` settings batch reaches the GPD before FE flush uses the
retained Header backing.
The shared parent stage now admits the signed Header and GPD together on
the first actual GPD operation when a bound settings-only request has no
other output members. Picture requests still reach this reservation through
their first managed picture open. The reservation happens inside the
existing File I/O path before any stage is created.

The V75 Linux kernel fixture passed both first-I/O cases with 178
assertions. An admitted resize reserved the GPD and Header before staging.
A competing publication of the same GPD prevented both the joint
reservation and stage creation. Both cases preserved the committed profile
bytes. See `native-settings-gpd-first-v75/gpd-first-tests-result.json`.
The wider parent-publication regression passed the whole-epoch and
Header-first cases. The picture-path competition fixture failed while
creating its competing CM flush reservation. The earlier untouched kernel
executable reproduced the same setup failure. Both XML reports are under
`native-settings-gpd-first-v75`.

One `81912580` batch owns the database lock across its `81916158` rows.
Each changed row can perform a counter update, setting upsert and sync-list
update. The batch releases the actual DB holder before `8190EDF0` sends
FE `20018`. A settings-only batch needs the terminal publication at that
real flush. The picture path instead uses FE `20018` as an intermediate
flush and retains the same owner for its later close. Retire a no-change
batch after the original returns and only release artifacts whose actual
state allows it. A failed row can coexist with earlier changed rows, so the
setter result alone does not determine whether the native flush ran. The
stage admission change does not activate the new settings route.
The pinned routines and instruction slices are in
`stock-editor-v74-stage-write-contract/settings-batch-metro-17559.json`.

### Native appearance save and cold reopen

The Settings batch now shares row ownership with the picture-key path. Its
original descriptor and DB lock identify the same retained GPD File across
the three upserts. The settings-only FE `20018` flush uses the terminal
epoch of the existing signed publication. The V76 private AppDir enabled
these cuts against the pinned 17559 code.

The original counter, appearance and list writes succeeded. The signed
Header write, association and raw flush all returned zero. The persisted
appearance changed, the signed GPD and Header validated, and the Account
was byte-identical. A cold stock Editor replay rendered the saved black
hair and showed the checkmark on its swatch. Both processes exited zero.
The cold replay preserved the written tuple. Receipts are in
`stock-editor-v76-signed-batch/signed-appearance-publication.json` and
`stock-editor-v76-cold-appearance/restart-proof.json`.

The same Save and Exit still failed its later asset work. The settings
request was retained at its outer return and the following `AvatarAssets`
open returned `0xC0000043`. The asset close then returned `0x80070020` to
the stock Editor. The appearance and the asset update therefore have
separate outcomes. The Settings native route remains under private replay
until its terminal reservation and the dependent asset operation retire.

The V77 repeat selected the original brown swatch and validated the
changed signed tuple without changing the Account. The raw flush returned
`0xC0000043` despite the durable bytes, so the live cache join remains a
separate condition. On wrapper return the database use, row, FE context,
producer and control end were all observed. The FE worker retirement was
missing from that receipt. The process exited normally. See
`stock-editor-v77-signed-rundown/signed-settings-cache-refusal.json`.

V78 captures the FE worker's own `blr` at `81683038` with its restored
original frame. The Settings request retired at wrapper return in two
replays on the same executable. Each saved a distinct hair color, returned
success from the subsequent asset update and validated the signed
`AvatarAssets` directory and unchanged Account. Both processes exited
zero. The first harness read an incomplete trace line while it was being
written. The final log and signed profile verify that run, and the second
harness waits for a complete line. The signed receipts are in
`stock-editor-v78-worker-return/signed-save-and-assets-proof.json` and
`stock-editor-v78-worker-return-repeat/signed-repeat-proof.json`.
The same V78 executable also rendered the saved brown hair in a cold
process. The selected swatch had its checkmark, the signed profile tuple
matched the last save, and normal exit returned zero. See
`stock-editor-v78-cold-appearance/restart-proof.json`.

The installed plan still bridges the public `21A` settings entry. The
private runtime used the stock entry for the original Avatar F3 call at
`81982858`, reached through vtable slot `0x78`. The pinned XAM also has five
direct branch-and-link candidates for the same settings entry. Production
integration must account for those callers and other real producers.
Their instruction windows are in
`native-settings-worker-return-v78/stock-21a-callers.json`.

### Selective settings routing in the source build

The bridge reserves the authenticated extent of the `21A` export and
translates its original body. The PPC entry checks the saved LR before
calling the selector. The selector verifies the original synchronous F3
frame, the live settings owner and the mapped caller instructions. The
other entry paths invoke the existing host export with the incoming
arguments. The settings producer, DB transitions and original FE worker
return feed the same signed publication owner used by the private replay.
The stock return and the host export each retain their own result.

The first isolated replay using the source routing build opened the
native Guide, aligned the copied profile and returned control to the
Editor. It reached the features menu but did not reach Save. The native
avatar service rejected the F2 texture job `600007`. This application
contained the historical service but lacked the PPC render-job cuts
needed to admit that request. The profile tuple and installed System seal
were unchanged, and the process exited normally. See
`stock-editor-v79-selective-settings/stock-editor-avatar-cache-namespace-v9-local/result.json`
and `stock-editor-v79-selective-settings/retained-state.json`.

The bridge and avatar contract suites passed 22 cases with 1,402
assertions and 34 cases with 1,139 assertions, respectively. The new
bridge case invokes the host fallback through the direct entry, an
ordinary linked caller and a tail caller. It verifies the original
translated bytes and refusal of an interior entry. The isolated
routing executable and logs are in
`native-settings-release-routing-v79/build`.

Restoring the four PPC render-job cuts alone left the same failure. The
guest trace placed the refusal at the `600007` Start call in
`816A2CF0` with caller LR `81674D18`. The replay used the release
emitter's current inline `HooksFunction` table. That table omitted both
the `81674CC0` ingress that admits the request before Start and the
`81964E20` native worker. The historical service, public wrapper,
consumer cuts and backend entry/return hooks have to be paired. See
`stock-editor-v79-with-native-mips` in the local evidence.

The next replay included the complete mip provider. The stock `5E2`
call returned zero and the controller reached Save and Exit. The
original F3 call entered the stock settings body at `816B1968`, then
the profile GPD open returned `0xC0000022`. The stock wrapper returned
`0x65B`. The profile hashes were unchanged after normal exit.

The compiler filter for the save hooks had used the dependent-module
import provider. The native startup loads the root XAM with its original
kernel imports and attaches its domain afterward. Use the same base,
extent and cached code digest that authenticates the root at startup.
The source tree now carries the complete native mip provider, including
the paired public wrapper, backend visits and physical-allocation
witness. The settings replay uses the production startup plan.

The first V80 launch was refused before entering the guest because the
copied AppRun still pinned the historical plan digest. Rebinding that
isolated launcher to the production plan preserved the digest check.
The rebuilt candidate then completed the settings request and subsequent
asset publication. A second run explicitly selected the black swatch.
The stock settings and asset calls both returned zero, the settings owner
retired, and the signed Header, GPD and native cache verified. The
appearance changed and the Account bytes stayed identical. See
`stock-editor-v80-change-swatch/signed-save-proof.json`.

The changed-appearance run exited with status 1 after saving. The
foreground graphics wait ended with native frames still outstanding.
The late service stop check at `NativeSystemUiService` source line 3957
then observed one active XMsg hook and refused teardown. The trace does
not identify that hook. The preceding save and a subsequent cold reopen
both exited zero. The cold Editor rendered black hair, selected the
matching checkbox, and preserved the complete saved tuple. See
`stock-editor-v80-cold-settings/restart-proof.json`. This uses the
production plan and current avatar provider code with linked historical
profile fixtures. Clean release build, Dashboard/game consumers, active
mip cancellation and changed-appearance shutdown still need acceptance.

### Retiring the manager's draw input

All three retained V80 Editor runs reported a foreground graphics drain
timeout, including the two with exit status zero. Every Source serial
observed in the logs had a matching retirement, and the stock empty Set
reported no pending Source. The pinned XAM code distinguishes the draw
Query at `816CD70C` from the two clear polls at `816C9A38` and
`816C9A68`. The clear helper issues an all-zero Set between its polls,
then cleans up the list. The former transport retained a CPU snapshot
after the last clear poll, which had already completed its Set.

Only an admitted draw Query now leaves a snapshot. The authenticated
draw Set can claim it from the same manager thread and stack, and the
existing `816CD920` iteration boundary releases an unused snapshot.
Clear polls still report availability. Actual Sources still retire
through the existing GPU result and fence checks.

The isolated V81 run opened and closed Guide, changed the signed profile
from black to brown hair, completed both stock save calls and exited
zero. It recorded neither the foreground graphics timeout nor the late
XMsg stop failure. The change is in the working source and the standard
Linux Release build was resumed incrementally for that revision. See
`v81-foreground-render-reservations/source-and-v80-control.json` and
`stock-editor-v81-retire-render-input/signed-save-proof.json` in the
local evidence. This replay used the production startup plan and linked
historical profile fixtures.

An independent V81 cold reopen displayed the saved brown swatch and
preserved the signed profile. The graphics drain completed. The initial
XMsg stop predicate sampled one active host observation and stopped the
process with exit status 1. Both the earlier late check and this initial
check can encounter an XMsg observation while native workers are still
runnable. See `stock-editor-v81-cold-render-input/restart-proof.json`.

The V82 service joins active XMsg host observations at both CPU-stop
checks under the existing invocation deadline. The last hook signals
the existing stop progression after its terminal handoff returns. The
late check takes a fresh view of outstanding capture ownership under
the same mutex. A live capture remains retained through the real CPU
join. This preserves the original distinction between a returned host
observer and native Task completion.

The V82 cold replay rendered the same brown-haired avatar, matched the
signed profile tuple byte for byte, and exited zero after graphics and
SYSTEM teardown. Its focused concurrent rundown test compiled and is
queued with the standard Release suite. See
`stock-editor-v82-xmsg-hook-rundown/cold-close-proof.json`.

The same V82 executable subsequently changed the brown swatch to black,
retired the original settings request, returned success from the asset
publication and exited zero. The signed manifest changed and the Account
and installed System matched their pre-run bytes. See
`stock-editor-v82-save-and-exit/signed-save-proof.json`. A fresh process
using that same executable and plan rendered the saved black hair with
the matching checkmark, preserved the signed tuple and exited zero.
See `stock-editor-v82-saved-restart/save-restart-close-proof.json`.

The V60 production objects also passed the direct inventory and guest
enumerator ABI cases with 123 assertions. These cases cover profile rows,
device identity and guest result publication.

V56's first two Editor automation passes rendered the signed profile's
3D model. Their controller writer used a different button table from the
virtual controller. The planned Right command reached the title as Start
in both passes, so the subsequent spinner does not establish an Editor
navigation defect. The aligned driver uses the same encoder at both ends
and checks the delivered button transcript. The corrected run changed a
hair-color swatch in the stock Editor and observed Save and Exit publish
the signed GPD and dismount the cache. A separate cold Editor launch
showed the saved swatch. The signed Header and GPD were identical before
and after that cold reopen, and the original Account digest was unchanged
across both runs. This covers the male stock profile and a color edit.

An independent run opened, closed and reopened the native Guide on that
profile before the edit. It reached the media blade. The full Settings
to GamerProfile to Editor handoff still needs a `7DB` receipt.

The private V56 AppImage binds the exact tested ELF and SDL payload, startup
plan, icon resources and matching source tree. The first packaging attempt
failed its ELF allocated-section comparison after stripping. The private
image uses byte-for-byte copies of the tested payloads. Its companion
launcher passed fresh native, fresh fallback, and copied 17559 dashboard
startup. The copied legacy fixture retained its original Account payloads.
The first startup attempts were refused by the inherited 21 GiB launcher
preflight. The retest passed after verified archival of historic research
ELFs and reclamation of one exact failed-run fixture copy. Startup smoke
coverage does not include the complete packaged Editor and Guide lifecycle.

The exact AppImage also created a fresh profile and completed native
sign-in through its companion launcher. Its mounted Account open and
the original slot worker both returned zero. The MiniCreator sender
returned success and the SystemExt file resolved, but the run produced
no matching module-start or scene-dispatch receipt. The guest scheduler
reported a frame stall. The test sent a normal close request and then
terminated the unresponsive process after its timeout. The persisted
Account, signed GPD and Header remained readable. This case used a
read-only bind of the installed System fixture into the packaged state,
so ordinary folder-backed installation and the load/exit boundary need
an exact comparison.

The ordinary folder-backed comparison copied and verified the same
installed System files. It committed a profile and opened the mounted
Account successfully. The original worker found the Account, but the
roster remained pending before native settlement and the frame watchdog
reported a stall. The process again required termination after the
normal-close wait expired. This reproduction rules out requiring the
read-only fixture bind to hit a post-creation stall. Both packaged runs
preserve the signed Account, Header and dashboard GPD. Their first
unproved transitions differ, so neither trace establishes a single
cause for the packaged failure.

On a cold launch from the ordinary folder-backed fixture, the packaged
Dashboard reopened the same persisted profile. The Guide opened, closed
and reopened. Between the two opens, the controller moved Dashboard
focus from Open Tray to the featured tile. The second close returned
to Dashboard Home and Afterdark exited normally. The first automation
pass expected that Right would switch dashboard tabs. The captured
frames show the actual tile navigation and the corrected run checks that
behavior. This acceptance covers the dashboard Guide interaction.

### First-profile creation with the V82 source plan

The stock wizard calls `XamProfileCreate` (0x230) from `0x9010B0EC`
and checks the creation result through `XamProfileGetCreationStatus`
(0x234) at `0x9010B100`. An additional status path at `0x9010B128`
tail-branches to the same thunk, so it has no return at `0x9010B12C`.
The decoded instructions and both module digests are recorded in
`source-plan-native-onboarding-v82/metro-create-call-boundaries.json`.
The original XAM wrapper schedules its worker at `0x816DC56C` and the
status wrapper queries the Task at `0x816D78C8`. Their return addresses
are `0x816DC570` and `0x816D78CC`. Confirming these original wrapper
returns separately from the wizard call sites distinguishes the native
task path from a host creation result.

The V82 private AppDir with the production plan reached Dashboard,
opened Guide, selected HDD and opened the stock keyboard on empty storage.
After the controller submitted the name, the wizard received `0x80070015`
from 0x230. No Account or signed Header was published. The process exited
zero and all 174 sealed files in the isolated System fixture matched.
The ELF contains historical creation-worker objects. The production plan
used by that run omits the paired deferred 0x230/0x234 entries. The source
checkout and this overlay executable have separate build identities.
See `source-plan-native-onboarding-v82/native-task-creation-private-local/result.json`.

A second run kept that ELF and added only the two byte-verified deferred
entries to the private plan. The original XAM scheduler and the wizard's
0x230 call returned zero. The first 0x234 read returned `0x8000000A`
(pending) and the original Task status query later returned `0x80070057`.
The fixture still had no published Account or signed Header, and the
process closed normally. This establishes why the first run stopped at
0x230 and moves the next check into the original creation worker. The
recorded task result by itself does not identify which storage operation
produced the error. See
`paired-plan-native-onboarding-v82/native-task-creation-private-local/result.json`.

The storage replay verified each return probe against its PowerPC
branch-and-link instruction first. The original fresh-path preparation,
raw open, header reads and console-identity query returned success.
The first recorded failure was `StfsCreateDevice` (xboxkrnl 0x259) at
`0x816871BC`, with `0xC000000D`. The creation worker then returned
`0x80070057`. The earlier raw reads are consistent with ordinary file
backing. The `InitialProfileStfsMount::RawFile` provisional backing
refuses reads. The prior working creator's x64 emitter object references
`NativeProfileCreationWorker::GuardEntry`. The replacement emitter
object used to qualify the later avatar rendering has no such reference.
Without that entry, the worker has no private package operation for the
raw-open cut to join. The status task is still live and reports the
ordinary storage failure. The source integration must keep the worker
entry, raw and Account admission, terminal storage publication and
status retirement together with the paired plan. See
`paired-plan-profile-storage-v82/native-task-creation-private-local/result.json`
and its sibling `storage-boundaries.json`.

The standard Linux Release build completed independently. Its fresh wizard
run used the production plan and reached the compatibility creation
provider. The stock caller received success from both 0x230 and 0x234.
The provider wrote Account, the dashboard GPD and stock tiles under the
new XUID directory. Its `0x148` sidecar did not establish a signed
profile Header. The original sign-in worker then found the package
attributes, received `0x80070003` at the Account open and returned
`FILE_NOT_FOUND` at the slot lookup. The wizard did not enter MiniCreator.
The process exited normally and all 174 sealed System files matched.
See `standard-release-native-onboarding-v82/fresh-profile-and-native-signin.json`.

The candidate for the normal source build carries the paired plan and
restores the original worker entry, source-bound raw and Account opens,
verified publication and status cleanup as one change. Native Account
publication validates the envelope against the request admitted for the
same storage transaction. The Linux C++ syntax checks passed for the
affected translation units. The AArch64 emitter and the new runtime path
still need build and runtime evidence.

### Direct Release test environment

The initial V82 base executable run had one failure in the real
two-filesystem format-authority case. The sandbox created `/dev/shm` as
a directory on the same device as `/dev`. The case requires
`/dev/shm` itself to be a mounted filesystem root. A repeat used a
separate tmpfs for that path and recorded distinct device identities for
`/dev/shm`, `/dev` and `/tmp`. The exact same base executable passed
all 37 focused assertions and all 32,024 full-suite assertions with
that mount layout. The original result and repeat remain under
`v82-standard-release/direct/base` and `v82-direct-base-real-shm`.

The initial full kernel run reached the harness's six-minute deadline
while still executing tests. Its JUnit report was empty. The network,
VFS and UI executables returned zero. The repeat kernel run used the
900-second limit and the corrected mount layout. The unchanged V82 kernel
executable finished in 540 seconds with one failure in 286,289 assertions.
The catalog test omitted the registered `0x5E2` Avatar mip-map ordinal.
The checkout's expected list now includes `0x5E2`. This correction still
needs the rebuilt kernel executable. See `v82-direct-kernel-retry/result.json`
and `v83-standard-release/test-source-followup.json`.

The installed-profile and codec run completed with 23,474 assertions
and nine failures. Each test case, failed expression and failure type
matches the December 10 installed-profile result recorded in
[`17559-hdd-system-contracts.md`](17559-hdd-system-contracts.md).
They cover pending profile ownership, PNG admission, the native save
checkpoint and roster settlement. This comparison establishes the
baseline for the new creation route. All nine failures remain open
for gate acceptance. The source candidate with the paired plan is now
in the checkout. Its standard Release rebuild started, with direct
tests queued against the resulting binaries.

One installed failure has a fixture mismatch at the model load boundary.
The alternate model claims a new source generation and the test then
passes it loads captured for the old one. The production loader validates
that generation before accepting the bytes. The isolated fixture candidate
checks the rejection, reloads through the new generation and still tests
whether the existing file owner refuses the foreign read. Its syntax check
passed. See `native-save-baseline-review-v83/generation-fixture-contract.json`.

Section-by-section replays on the exact V82 kernel executable distinguish
four checkpoint outcomes. The invalid `SetTimes` and out-of-range zero-byte
write sections both refused to create the next packet after invalidating the
bound before snapshot. The cancel section constructed a valid packet before
cancelling, then failed to report a pre-backend refusal when it tried to use
the packet. The second producer on a retained, promoted File returned
`0xC0000043`. The edit-close, semantic-loss and incorrect-offset sections
passed. A source follow-up closes byte admission at the actual cancel cut
before releasing the pending model slot. It updates the invalidated-binding
fixtures to assert packet refusal and preserves their restart checks. The
second producer completed the actual staged write, then its standalone
journal preparation returned `EBUSY` before intent publication. The debugger
traced it through `ProfileIntentOwner::AcquireTarget` to the directory lock.
The prior standalone transaction still retained its store and target lock
after the actual cache handoff. The follow-up releases that standalone store
at the existing cache-ready cut. The durable journal remains on disk, and
the typed Header and canonical allocation paths retain their existing owner
lifetimes. The competing package-flush fixture separately returned `EACCES`
inside `ReserveContentIo`. The debugger observed the structural package
claim refused by the signed-in `Account` leaf reservation. The fixture now
checks that refusal and places a real competing reservation on the exact
Header leaf before attempting the native PNG open. This covers the intended
conflict without relaxing the Account fence. The pending model and restart
checks remain in the fixture.
See `v82-native-save-section-diagnosis/result.json`,
`v82-retained-file-second-save`, `v82-repeat-save-target-lease`,
`v82-flush-signed-account-cut`, and
`native-save-ownership-followup-v83/candidate.patch`. The follow-up is
staged separately from the ongoing V83 build.

### V83 System and package inputs

The onboarding replay uses the sealed System tree as an ordinary installed
tree in a disposable HDD. `RefreshInstalledSystemSource` registers the
read-only SystemExt content root separately from the writable HDD. The stock
package service verifies that registration against the actual partition and
opens `system.manifest` through the retained partition. The previous V82
run recorded 121 distinct successful guest opens matching files in the sealed
System tree, including `system.manifest` and the Editor and MiniCreator
resource archives. See
`standard-release-native-onboarding-v82/installed-system-resource-access.json`.
Those opens establish resource access for that executable. The MiniCreator
execution and profile acceptance still have their own results. The harness now
starts at the successful application link, while the test binaries build.
The direct suite and replay share the disposable System fixture lock, so the
suite cannot run while the replay has the tree mounted under its HDD.

`v83-checkpoint-static/static-package.json` records the prepared launcher,
fallback launcher, nine Afterdark icon sizes, verified local packaging tools
and current plan. The staging directory contains no executable or guest
System binaries. The package will need the matched executable and its own
runtime acceptance. `v83-standard-release/source-inputs-before-link.json`
records changed and untracked input hashes, the submodule revisions, and the
CMake build configuration observed before link.

The V83 Release executable linked and its private AppDir resolved all
dependencies with the checkout masked, including bundled SDL. In the live
replay, the installed System and native HDD picker were available. The stock
keyboard submitted the name. Original `0x230` returned zero and the first
`0x234` reported pending. The native worker opened the provisional Account
and obtained the STFS allocation descriptor. Its first Header signer return
at `0x81680F40` was `0x80070057`. The Task reported `0x80070001` and did not
publish a profile. The emulator exited zero and all 174 System files matched.
See `standard-release-native-onboarding-v83` and
`v83-standard-release/application-link-receipt.json`.

The checkout's provisional STFS implementation had retained a single
control bracket and accepted only a full signed Header write. The mapped
17559 operation nests the signer inside allocation and can write the shorter
signed `0x39D` prefix. Both corrections were already exercised on the
historical V40 path. The staged follow-up restores them together and keeps
the current Account envelope and device identity checks. Its focused
fixtures exercise nested scope ordering, both signed write sizes, invalid
size and offset, and the original subsequent association and Flush. The
initial STFS sources pass Linux syntax checks. See
`v83-native-initial-stfs-followup/candidate.patch`.

### V84 creation and sign-in source integration

The V83 checkout also lacked earlier, separately verified changes after
the signer. The storage registry again tied physical attachment to new
write admission during an existing transaction. Account publication again
looked up a registered profile alias under the global namespace lock and
could abandon the same validated account on namespace contention. Native
sign-in lacked the one-use read authority for its exact staged roster row
and mounted Account file. The V84 change restores these contracts together
with the initial STFS and save-ownership fixes. It keeps a busy disk
discoverable, refuses new writes until the volume allows them, and carries
the authorized Account bytes through the original file-open request.

The exact V42 device-observation fixture, V44/V46 namespace-contention
checks, and V52 Account handoff were checked against the current checkout
before integration. The existing profile inventory lock order and the V60
tile-reader lock order were already present. The aggregate patch preserves
the newer roster, avatar-cache and file-open routing. The source receipt in
`v84-standard-release/integrated.json` records all 18 changed paths and
their hashes. The V83 runtime failure is retained as a control and its
redundant direct run was superseded by the V84 suite.

The V84 Linux Release ELF `d28f325fc1b2520165f1036f4df4210bb451f5f0a4459713a6ba04a85be2deaa`
reached Dashboard on an empty HDD. The stock Guide opened Create Profile,
selected the HDD, and submitted Player1 through the native keyboard.
Original `0x230` returned success, the asynchronous worker signed the
Header, and the Dashboard signed in the same new XUID. MiniCreator loaded
and rendered its preset picker. The controller selected the adjacent
female preset and the original `0x5E4` caller received zero at `0x90103934`.
The scene stopped, its destructor ran, and the emulator closed normally.
The isolated System fixture's seal still matched all 174 files.

The original diagnostic waited for `0x21F` in addition to the manifest
call and reported the preset unconfirmed. The 17559 map places the manifest
call at `0x90103930` in the selection handler and the profile sync call at
`0x901040B4` in a separate function starting at `0x901040A0`. The raw run
contains no observed return at that sync site. Independent post-exit
inspection verified the new native Header and GPD with their file table
and block hashes. The stored 1000-byte manifest matched
`avatar_metadata01.bin` from the supplied Metro archive byte for byte
after insertion of the new XUID at offset `0x380`. The Account hash was
unchanged. The Header and folder agreed on an empty `AvatarAssets` cache,
which is valid for this stock preset. See the raw
`standard-release-native-onboarding-v84/native-task-creation-private-local/result.json`
and the separate `v84-private-package/linked-native-qualification.json`.

The first five V84 Release executables passed directly on Linux. Catch2
reported 476 base, 126 networking, 2,126 kernel, 243 VFS, and 131 UI
test cases with zero failures and errors. The sandbox used a private
`/dev/shm` and kept the installed fixture on the project filesystem.
See `v84-standard-release/direct-results.json` and its five JUnit files.

The private V84 AppImage SHA-256
`9dc874474ec245e79b2110bf38e38d1c686321410b9bc57d78259c3caf58b8da`
passed the fresh-state fallback launcher smoke test. `Start fallback.sh`
launched the bundled executable with `native_system_ui=false` and the
selected disposable root. The host displayed its No Profiles Found dialog,
returned to the Afterdark library after dismissal, and closed with exit
zero. The test used AppImage's extract-and-run support. See
`v84-private-package/fallback/acceptance.json` and its launch receipt.

The same AppImage also passed fresh native onboarding in a separate
disposable HDD. The stock Guide, storage selector and keyboard created
and signed into the new profile. MiniCreator saved the second stock
preset. After normal close, the Header and GPD passed the native block
and membership verifier, and the stored appearance matched the exact
Metro preset with its new XUID. The legacy diagnostic still waited for
the separate profile sync return. The original successful manifest call
and independent disk verification are recorded in
`v84-private-package/packaged-native-acceptance.json`.

A cold launch of that exact AppImage selected the persisted XUID and
opened the installed Avatar Editor. The stock manifest, asset, mip and
animation calls returned zero. Selecting the Hairstyles tile rendered
the saved dark hair and navy dress. The Editor exited zero. All signed
profile members verified by the disk checker and all 174 System files
matched their pre-launch values. See
`v84-private-package/cold-editor/acceptance.json` and the accompanying
`cold-rendered-avatar.png`. This run exercised a direct launch of the
installed Editor.

The exact AppImage then booted the stock Dashboard using that same
profile. The native Guide opened, closed back to Dashboard, and reopened.
Guide Settings → Profile → Edit Profile → Avatar reached the genuine
GamerProfile `0x646` return at `0x9010D194` with status zero. The
`0x7DB` receipt recorded the launch data copy, accepted replacement
request and return zero. Avatar Editor rendered its menu and the saved
model in the same emulator process. The asset and mip returns succeeded,
the process exited normally, and the signed profile and all 174 installed
System files verified after close. Evidence is in
`v84-private-package/dashboard-editor-rb/acceptance.json` and its native
replay directory.

The same run reached Social with RB. The stock page showed Player1,
Friends, Activity Feed, Avatar Store and Sign In or Out. The Me tile was
absent in the captured local sign-in state. The mapped Lua contract makes
local sign-in eligible and gates the tile on the Dashboard's own selected
user and provider refresh. The capture alone leaves that failing boundary
open. See the same run's `dashboard-social.png` and the
[mapped Social owner audit](17559-profile-lifecycle-comparison-20261125.md#v138-accepted-envelopes-and-actual-consumer-results).
The direct Social action and in-game rendering still require separate
qualification.

### V84 packaged edit and profile sync

The same AppImage opened the persisted Player1 profile in the stock Editor.
A controller selected Hair Color, changed the active swatch from black
to brown, and pressed Save and Exit once. The original `0x5E4` returned
zero, the native settings request retired, and avatar cache publication
returned zero. The new Header and GPD passed the native block and
membership checks. Account bytes and the stored body type matched their
pre-edit values.

The next process loaded that signed profile with the same AppImage.
The Editor rendered brown hair and selected the saved brown swatch with
its checkmark. The screenshot visibly reads Page 3 of 5. The original
screen checker misread that label, while swatch position, pixel color,
signed bytes, render return codes and normal exit all checked out in a
separate receipt. See `v84-private-package/editor-edit-proof/local-save-proof.json`
and `v84-private-package/editor-edit-restart/local-save-and-reload-proof.json`.

The V84 AppImage left the full Save and Exit path incomplete. The Editor call
at `0x920C27D0` reached the unresolved `0x21F` thunk `0x92310AE4`.
The post-call register still contained the incoming mask value 1. The
pinned Editor compares against pending 997, then converts a positive
nonpending value to a failing HRESULT. This is a separate failure from
the settings and cache writes that reached disk.

The matching 17559 export `0x816B1A20` sends the 4-byte user mask to
FB `0xB0004` through original `XMsgStartIORequest`. The wrapper
distinguishes completion with null overlap from an accepted asynchronous
start. The pinned dispatcher at `0x8190B0E0` enters the sync owner,
checks Task cancellation and iterates the four selected slots via
`0x8190E510`. Each selected loaded profile is retained through its
original sync worker and then released. The profile save code recognizes
the producer and mask.
The byte hashes and matching call edges are recorded in
`v84-private-package/avatar-profile-sync-17559-contract.json`.

The new `0x21F` binding delegates both the user mask and optional overlap
to the pinned 124-byte XAM caller. The original Start request owns the
descriptor and Task. The caller reads the resulting Task status from TLS
for a synchronous request and returns pending for an accepted asynchronous
request. The `FB/0xB0004` path uses the same per-profile worker as periodic
sync, with both mode flags set. The binding holds the native profile owner
during the original call and requires the original Task transport. Profile
sync can run independently of the graphics and input transport.

The exact V85 and V86 AppImages both edited a stock hair swatch and invoked
Save and Exit. The native caller returned `997` to the Editor. The same
overlap address entered `FB/0xB0004`, the original worker returned zero,
and the original completion reached `0x816A2634` immediately after its
terminal status store. The Editor then requested a Dashboard launch in
the same process. The signed Header and GPD changed, the Account and body
type matched, and all 174 installed System files verified on normal exit.
The V85 transcript checker had read the link register as the guest PC.
The corrected checker used the pinned instructions, native caller return,
Task and overlap lineage, and original completion branch. See
`v84-private-package/editor-edit-v85-sync/qualified-save.json` and
`v84-private-package/editor-edit-v86-sync/acceptance.json`.

A new process from the exact V86 AppImage opened Hair Color for the same
signed profile. The saved brown swatch at column 1, row 0 had its selection
checkmark on Page 3 of 5, and the animated model used the edited hair.
Manifest, asset, mip and animation calls returned zero. The signed profile
and System seal matched after normal close. See
`v84-private-package/editor-reopen-v86-sync/acceptance.json` and
`native-task-creation-private-local/hair-swatch-before.png` within that run.

The V86 fresh-controller replay opened Dashboard Guide, the stock device
picker and the profile-name keyboard on empty isolated storage. Three
virtual Start presses did not visibly close the keyboard. No Account or
native creation receipt was produced. The System seal matched after normal
close. This run stops at the keyboard-to-wizard transition. See
`v86-profile-sync/fresh-native/packaged-native-acceptance.json`.
The input bridge sampled Guide, A and D-pad Down in that run, with no Start
bit (`0x0010`) in the stock-facing state samples. V84's successful replay
recorded that bit before creation. The failed replay therefore leaves
delivery of the Start edge unproved, before any profile write or sync.

The supplied 17559 `vk.xex` and Metro call map identify the consumers for
the next replay. The keyboard reads its initiating user from `+0x48` and
polls `XamInputGetKeystrokeHudEx` with `0x20000000` at `0x917DEF74`.
Successful strokes go to `XuiProcessInput` at `0x917DEF84`, with at most
ten per callback. The stock `0x5814` Start key can be remapped by the
scene mode at `0x917DD214`; its separate dispatch enters `0x917DD888`.
The native completion reads the request's overlap from `+0x74`, calls
`XMsgCompleteIORequest` at `0x917DEECC`, and releases this user's system
app input at `0x917DEEEC`. Those boundaries can distinguish a missed host
sample, a consumed native stroke, and completion of the name request.
The module hash, instruction checks and input-state counts are in
`v86-profile-sync/native-keyboard-route-17559.json`.

The matching MiniCreator caller at `0x901040B4` passes the user mask from
its owner at `+0x2C` and the owner's overlap at `+0x08`. A return of `997`
becomes `0x8000000A` and leaves the scene waiting. The fresh replay checks
the original FB worker and terminal overlap stores for that asynchronous
path. A signed preset write remains separate evidence from sync completion.
See `v86-profile-sync/minicreator-native-sync-contract.json`.

Desktop Return also left the same keyboard open on a separate empty HDD.
A third replay moved the native highlight with the controller through keys
and the Space control. Its navigation never reached Done and it sent no
confirmation on that control. These replays establish that the controller
can move the keyboard focus. They leave actual Done activation and the
subsequent creation transaction unverified on this AppImage. See the
`fresh-native-desktop-confirm` and `fresh-native-controller-done` results
under `v86-profile-sync`.

### Xbox Home from a signed stock Avatar Editor

The standard V82 executable launched the installed Editor from a disposable,
already initialized HDD, rendered the saved avatar and opened its native
Guide with Xbox Home highlighted. The input harness issued A. The last
captured frame still showed the selected row, and the record contained no
confirmation or `XamLoaderRebootToDash` call. The raw controller trace recorded
the Guide press and release. It did not record an A press, so this run stops
at delivery of the Home activation. The process exited zero, and all 174
sealed System files and three profile members matched. Evidence is in
`standard-release-native-home-editor-v82-owned-hdd`, including the two Guide
captures and `sealed-after.json`.

The next replay held A for 750 ms and recorded it at native slot 0. The
mapped HUD sites returned `1` from `XamLoaderShouldConfirmReboot` at
`0x913E62EC` and `0` from `XamShowMessageBox` at `0x913E6378`. The captured
stock Xbox Home confirmation displayed both choices and highlighted No. The
original automation crop cut off No below y=650, so its timeout did not
reflect a guest failure. The corrected crop recognizes No as focused on the
confirmation and rejects the regular Guide frame. See
`standard-release-native-home-editor-v82-owned-hdd-hud-input` for the HUD
returns and capture.

The corrected replay canceled first and returned to the original Editor's
Guide. It reopened the same native prompt and selected Yes. The callback
issued `XamLoaderRebootToDash` for slot 0 with reason and flags zero, then
returned at `0x913E6298`. The same emulator process retired the Editor and
launched the installed `flash/dash.xex` with `boot_to_dashboard=false`.
Dashboard Home rendered and its Guide opened and closed. Exit was zero.
The three tracked profile members and all 174 System files matched. See
`standard-release-native-home-editor-v82-owned-hdd-confirmation` for the
screenshots, controller trace, native returns and seal.

The same isolated binary repeated the cancel/confirm and Guide sequence with
`boot_to_dashboard=true`. It again recorded the slot-0 request, in-process
Dashboard relaunch, restored input and exit zero. The System and profile
seals matched. See `standard-release-native-home-editor-v82-owned-hdd-boot-preference`.
Game-initiated Home, another initiating slot and a subsequent
Dashboard-to-game launch remain open. The prior Doritos and Rotastic QA
packages point to external storage. No copy of either known package leaf was
found in the checked internal project, Documents, Downloads or Afterdark data
roots. Existing profile and library records cannot supply the game executable.

## Current runtime evidence

The V10 Release ELF `a15193d6387d91110c792ecffe4aaec588cbb61ae611b800499fdb2978832cab` completed a stock Editor hair-color change and Save and Exit on a disposable signed profile. The saved GPD matched the native member receipts and the cache was published and dismounted. Three cold runs showed the saved swatch and closed directly from the picker with exit zero. The signed Dashboard Guide opened and closed twice, with an early stock tile read before presentation. Those results establish the tested signed-profile path. Fresh creation, MiniCreator selection and cancellation, both body types, and the game consumer remain unverified on V10.

Both V10 fresh-creation replays stopped at the host's `No Profiles Found` dialog, before guest startup. The first sent Escape and the second sent a click toward `Not now`. Those input receipts establish attempted dismissal. Frontend initialization holds the main lifecycle worker until the modal returns. The updated frontend leaves first-profile onboarding to the installed Dashboard when native UI and that dashboard are selected. Host onboarding remains available when starting the game library or using the fallback UI.

The SYSTEM import provider now binds `0x648` to resident XAM alongside its other native package queries. It uses the existing index and preserves the original zero result for unavailable files. The Dashboard TITLE import also references `0x648`. The change covers the owned SYSTEM path used by the create-profile child, with the separate TITLE call path and in-wizard guest result still to be qualified.

The V11 Release ELF `1060e1e81d26e93232fc5948134c149d13d1439b218e3bfb509f93a724ab6bd5` reached Dashboard Home directly on empty storage, opened the Guide, selected Create Profile, chose the native Hard Drive, and opened the stock profile-name keyboard. The attempted desktop typing left `Player1` selected. The separate controller run submitted the default name through the native Done action. The real `0x230` producer and `0x234` consumer completed, and the profile's Account, dashboard GPD, two gamer pictures and avatar preview remained on the selected HDD after normal close.

The controller run reached the original `0x20B` sign-in call with flags `0x24` and an overlap. The call returned zero. The roster entered the native transaction phase, then stayed pending and unsigned through the observation window. The matching native roster publication, same-user sign-in, MiniCreator entry and cold profile reopen remain unverified. This runtime result identifies the sign-in settlement step before the static `0x648` MiniCreator dependency.

The V11 cold replay reached the original XEX loader and returned `C0000225`
before guest startup. The storage trace and exact-binary debugger run put the
refusal in `ManagedFileRegistry::Protects` while opening the installed
`dash.xex` for a read mapping. Its backed-up Account, GPD and tile hashes all
matched after the failed launch. A second replay kept the recursive read-only
System mount and removed the redundant dedicated read-only bind. It still
failed, leaving the writable test store's separate mount edge in the trace.

The V12 storage change proves Linux in-place bind ancestry during directory
identity capture. It compares both retained mount IDs, their parent
relationship, and their filesystem coordinates. The comparison still uses
physical pins for known aliases and conservatively refuses an unresolved
redirected mount. Actual mount IDs, installed source admission, and write and
format checks retain their existing ownership. See the [kernel mountinfo field
definitions](https://docs.kernel.org/filesystems/proc.html#proc-pid-mountinfo-information-about-mounts).

The guarded V12 build passed all 25 assertions in the Linux mount fixture.
That fixture maps an installed file through an in-place bind, retains the
protected Account through a real alias, and refuses an unrelated redirected
mount with unresolved ancestry. All five V12 executables passed their direct
runs with 31,369 base, 11,204 network, 285,255 kernel, 10,834 VFS and 4,863 UI
assertions. V12 also booted the same cold Dashboard and
listed `Player1` on Hard Drive at its native sign-in screen. The replay's
Home-screen recognizer timed out because the stock Dashboard started on its
sign-in carousel. The saved frame establishes discovery, the five profile
member hashes matched, and the process exited zero. Selecting the profile
and settling sign-in are separate checks.

The separate V12 fresh wizard replay committed and discovered the profile on
HDD. The deployed original worker at `0x8199C838` ran on its scheduled guest
thread. It returned from the initial setup call at `0x8199CC38` with `r3=0`.
The next mapped boundary is the native Task exit check. Its return at
`0x8199CC7C` either enters the four-slot scan (`r3=0`) or goes to the worker's
failure cleanup at `0x8199D9CC`. The first replay only probed the initial
setup and later publication and completion. It establishes native worker
entry and successful setup. The Task exit result, exact waiting operation
and terminal result remain unknown. Neither publication nor completion was
observed, and the wizard stayed pending through a normal emulator close.

The follow-up replay with a verified OSK frame reached the expected stock
adapter (`0x81A9AFD4`). `XamTaskShouldExit` returned zero, and the worker
entered the slot scan. The native `XamProfileFindAccount` returned `2`
(`FILE_NOT_FOUND`) at `0x8199CCF4` even though the new Account was on the
disposable HDD. The original worker had opened the primary partition and
looked up the expected XUID path. This identifies the first recorded failure
inside native sign-in. Account lookup can reject a device entry during
enumeration, content attribute validation, timestamp comparison or Account
open. The trace with probes inside the lookup then showed successful device
enumeration, `FILE_NOT_FOUND` from `XamContentGetAttributesInternal` at
`0x816DBAC8`, end of enumeration, and no Account-open call. The same failure
was passed back to the caller and the follow-up Task exit check returned zero.
The wizard remained pending and the emulator closed normally. One earlier
replay stayed on the OSK after a single controller Start press and gave no
sign-in evidence.

The mapped `FE/0x2001A` attributes path dispatches at `0x81687DF0` to
`0x81684688`. It queries `NtQueryFullAttributesFile` for the package through
the guest HDD namespace at `0x81684738`. The targeted replay captured the
query's `STATUS_NO_SUCH_FILE` (`0xC000000F`), its conversion to Win32 `2`,
and the FE handler's `0x80070002` return. The kernel returns that status when
the mounted entry lookup finds no entry. Initial profile creation writes
`Account`, GPD, tiles and the legacy aggregate header and loads the host
account through the shared Content service. This publication takes place
outside the mounted `HostPathDevice` entry tree. The package was present on
disk under the expected XUID while the mounted tree still missed it. The
disposable profile has a `0x148` sidecar, so a successful lookup still needs
the separate package-file/Account-open qualification. The storage contract for
that next step is recorded in the [stock profile Account mount findings](17559-hdd-system-contracts.md#stock-profile-account-mount-after-avatar-save).

`RefreshManagedContentView` is a device remount operation. It refuses open
files and retained descendant devices by design, so it cannot stand in for
routine package publication. The live Content directory needs the committed
new entry under the existing source generation and managed-file authority.
Bind the native package view to that same identity, then qualify immediate
lookup, real Account open, cancellation and restart with existing handles.

The live-publication candidate retains the package claim from initial storage
commit through namespace publication. It prepares only the new package branch
and joins it to the existing mounted Content tree. Existing entries, open
Files, the volume and mount remain in place. The profile creation result can
report a post-commit publication error while retaining the fact that the
package was written durably. The separate native package-file qualification
still requires the original Account open and completion. The guarded V13
Release build completed with the Git index preserved. The focused mounted
publication case passed all 26 assertions, including immediate visibility,
reading a retained sibling File, and rejecting duplicate creation. The
case uses folder-backed save data to isolate the common publication path.
Two further V13 cases passed 7,501 assertions with the pinned installed System.
They exercise stock local profile creation, both body-type preset families,
restart persistence, save isolation, and explicit secondary-device creation.
The tagged profile run also selected related save tests and reported nine
assertion failures across four test groups covering pending profile ownership,
PNG admission, native checkpoint I/O and roster settlement. Those failures are
recorded separately from the two exact creation cases. A retained earlier
component reproduces nine failures in the same four groups. Seven unique
failed expressions match, and the roster group differs. Its production
composition differs from V13, so the comparison cannot attribute that
difference to the publication change. The five default Release test
executables pass directly with 31,369 base, 11,204 network, 285,281 kernel,
10,834 VFS and 4,863 UI assertions.
The first V13 Metro replay passed through the stock HDD selector and then
stayed on a blank system modal. The log had no `vk.dll` load, the name
keyboard remained unconfirmed, and no Account was created. Normal exit
succeeded. That replay leaves the V13 Account handoff untested.

The mapped `CreateProfile` keyboard path enters scene setup from
`0x90108720`. Its cold loader checks for SYSTEM process type 2, calls
`XexLoadImage` for `vk.xex` at `0x9010B63C` with flags `0x40000008` and the
native system version, and resolves ordinals 1 through 4. Scene setup calls
the loaded keyboard's ordinal 3 to create the child scene, then calls
`XuiSceneNavigateForward` at `0x9010BA64`. The retry logs these original
return sites to distinguish a missing name-scene entry, a module-load or
export failure, and a scene navigation failure. The pinned instruction
receipt is `metro-profile-name-keyboard-handoff-v13.json`.

The second V13 replay reached the native SYSTEM loader, resolved the keyboard
exports, and opened the visible stock name keyboard. Controller submission
durably wrote the Account and aggregate header for the new XUID. Mounted
publication then returned Win32 `1167` (`DEVICE_NOT_CONNECTED`). The original
sign-in worker did not enter. The following debugger-instrumented attempt
loaded `CreateProfile.dll` and remained blank before the verified keyboard
call chain. It wrote no new Account and exited normally, so it yielded no
evidence about which post-commit check refused publication. See
`native-onboarding-v13-live-package-retry-local/native-account-and-keyboard-stage-receipt.json`
and `native-onboarding-v13-live-package-mount-cut-local/result.json`.

The next native call is the original Account mount. At `0x816DBAF0`, XAM
invokes its `FE/0x23004` wrapper with the selected device, XUID and Account
output pointer. The wrapper reports its own result at `0x816DB068`. The
raw-package path calls `NtQueryFullAttributesFile` at `0x816E058C`; when
the file-only argument is set, stock XAM rejects a directory even after a
successful attribute query. The prior signed-profile control passed this
file check and the actual Account decryption. A fresh profile needs its own
live package, Account read and sign-in receipts.

The later V13 replay passed the native keyboard and creation stages. The
original sign-in worker queried the exact new XUID and succeeded at
`0x8168473C` and `0x816DBAC8`. It proceeded to the Account mount. The raw
attributes query at `0x816E0590` returned zero, and the original
`FE/0x23004` service returned `0x80070003` at `0x816DB068`. The worker
returned `2` from `XamProfileFindAccount`. The XUID leaf was a directory
containing the Account, GPD and tiles, with a separate `0x148` aggregate
header. The observed statuses match the original file-only rejection at
`0x816E05A4` and `0x816E05A8`. The branch operands were outside the probe.
Sign-in and MiniCreator did not complete. The app exited zero. The optional
host branch observer detached on a guest JIT signal before that sequence,
so it did not classify the earlier intermittent Win32 `1167` refusal.
The verified guest-stage receipt is in
`native-onboarding-v13-live-package-mount-cut-local-2/native-account-and-keyboard-stage-receipt.json`.

### Storage preparation before the keyboard

A subsequent blank-modal replay reached the name scene and returned
`0x8007065B` from its storage preparation helper at `0x901088BC`.
This is the return from `0x901081E8`. The caller branches around the
keyboard when the result is negative. The decoded helper first uses its
retained selected-device record if one exists. Without one, it creates a
device enumerator at `0x90108248`, enumerates at `0x90108288`, then either
requests a device choice or takes the storage-message path. Both the
enumerator and message-box paths can return an error. The exact producer of
`0x8007065B` was outside that replay's trace.

An isolated follow-up captured successful enumerator creation and enumeration
on the initial scene, followed by the device choice. The next scene used the
retained selection, returned zero from its storage preparation, loaded the
stock keyboard and navigated to it. After name submission, the host observer
reached `content_manager.cc:3340` with the HDD mount and registered volume
present. This line is after the manager's source checks even though GDB
assigned it the preceding source breakpoint. Printing the optimized state
exhausted the 1.5 GiB available-memory guard before the publication return.
The emulation and debugger processes both ended. This attempt establishes
keyboard entry and the call into mounted publication. The source of the
intermittent Win32 `1167` still needs an actual failing return capture.
See `metro-native-create-storage-before-keyboard-v13.json`.

`check-native-fresh-account-stages.py` in the evidence bundle joins the
executable and storage root identities, then checks the attributes and raw
open returns on the same guest worker and caller stack. The V12 control
records `C000000F` / `80070002` / `2` and zero Account open receipts. This
keeps a successful package lookup separate from the later Account result.

The archived Metro manifest table contains six presets for each body. All
twelve raw manifests have an empty XUID field. The V11 and V12 fresh profiles
each had a valid `63E80044` binary setting in the dashboard GPD after close.
Its 1,000-byte payload matched preset 00 after the expected XUID and reserved
field normalization. Each profile's `avtr_64.png` matched the same preset's
stock preview byte for byte. This establishes that profile creation associates
the correct stock appearance and preview with its new XUID on disk. It leaves
MiniCreator selection, Dashboard model rendering and game rendering open.

Private receipts are in `ordinary-signed-profile-20261211-v1` under the HDD evidence root. `metro-avatar-request-and-resources-v10.json` records both switch arms and the verified archive-member counts. Runtime receipts are `listener-rundown-v10-qa.jsonl`, `stock-editor-listener-rundown-v10-local/signed-cache-epoch.json`, the three `stock-editor-listener-rundown-v10-cold-color-local*/result.json` files, and `dashboard-guide-v10-passive-stall-local/result.json`.
V12 receipts are `native-onboarding-v12-cold-local/cold-profile-visual-receipt.json`,
`native-onboarding-v12-worker-local/result.json`, and
`native-onboarding-v12-worker-local/xenia.log`. The static vtable proof is in
`metro-wizard-native-task-exit-contract-v12.json`. The exact manifest and stock
preview comparison is in `metro-stock-avatar-creation-preset-proof-v12.json`.
The follow-ups are in `native-onboarding-v12-metro-worker-verified-osk-local`,
`native-onboarding-v12-metro-account-storage-local`, and
`native-onboarding-v12-metro-account-query-local`.
The source map for the sign-in split is
the [mapped XAM call table](sources/decomp-maps-assets/decoded_metro/reference/ghidra/342c8fdca6d4__flash_xam.xex.calls.tsv)
and the verified decoded bytes covering `0x8199C838` through the worker's return.
