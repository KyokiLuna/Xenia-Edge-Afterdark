# Native sign-in lifecycle source update — 2026-11-26

This source update addresses the shared sign-in request, profile-data handoff
and cleanup lifecycle. It does not replace the published AppImage or finish
the combined HDD gate. Full executable and native validation are recorded below
only after they run.

## Observed problem and implemented boundary

The previous Doritos Crash Course run displayed the native sign-in error
presentation. Its original request returned `0x80151000`; a later `20B` request
with flags `0x63` and no overlap was rejected before entry. Its caller was not
proven from the shared virtual address in that run. Matching module analysis
subsequently recovered the actual no-wait offline-restore contract. The
supervisor later received a termination signal. The user did not close that window, and its
actual sender remains unestablished; it is not a normal-exit acceptance result.

The implementation uses the matching installed 17559 module bodies and mapped
queue/restore contracts. It keeps the original service error and enables the
actual recovery request, rather than manufacturing Live sign-in success.

- Exact SYSTEM restore producers retain their actual module, import domain,
  caller frame and input/output provenance through their genuine own-return.
  The recovered no-wait request family remains restricted to those producers.
- Native asynchronous copy/queue admission retains request identity without
  opening a stale profile transaction. The genuinely selected serial callback
  prepares against the then-current roster and validated source generations.
- Current-user scalar queries read one actual selected immutable roster. They
  do not wait for a broad profile metadata lock or invent online account state.
- Logical profile-data handoff waits for actual callback return, following and
  writer use closure, borrowed reads and source dependencies. New reads use an
  already-issued fixed current ticket; old immutable readers retain their own
  holders. Task/free, service, presentation and storage cleanup remain separate.
- Per-acquisition mount receipts prevent delayed old cleanup from decrementing
  or detaching a replacement mount. Account pause ownership is released once,
  preserving successor exclusion through an A-to-B-to-A transition.
- Actual whole-kernel stop captures the complete reachable work ownership
  graph before retirement, restores entered scopes in reverse entry order,
  then revokes nested thread/module/resource holders outside guest locks.
  This does not fabricate a native callback return, completion or free.

The host fallback uses the shared services. Its legacy local-logon route still
reports Busy while genuine physical cleanup is pending. Copies, canceled work,
retained readers and real conflicting writers are distinguished explicitly.

## Validation

The full Linux Release build and all seven direct runs passed for the same
source/configuration/products. The 174 allowlisted installed-system inputs
were preserved. These tests do not establish native UI or game acceptance.

| Direct run | Cases | Assertions |
| --- | ---: | ---: |
| base | 334 | 28711 |
| net | 125 | 11212 |
| kernel | 1509 | 113602 |
| vfs | 136 | 9736 |
| ui | 124 | 4863 |
| cpu-focused | 5 | 130 |
| kernel-installed | 240 | 43766 |

The tested source manifest is `5d402bf3f9042c09e246b6d753b9f3c5c2ca52f772bb60dbb5e000762efb0675`.
The Linux ELF is `f71c18991cda7bfdddc071436dc0a51b6ffb5b37d1639d722e710cdb75824b8c`.
The generated version header retains the actual build base
`2418ae0aa308cb718d80bc6713a6ae2b078424d4`; a later source-backup commit
must not be described as that embedded compilation identity.

Thirteen focused cases were added for exact no-wait wire handling, current
wake/control behavior, historical callback genealogy, mount generations,
profile-data handoff, current scalar metadata and escaped/diamond/cycle stop
ownership. Existing case names/order and stronger producer fixtures remain
preserved. Runtime acceptance must cover offline restore after the real error,
Guide close/reopen and input return, cancellation, continuation and normal exit.

## Bootstrap caller follow-up and remaining settlement

The first integrated V152 run did not execute the original initializer.
Candidate selection incorrectly required an original guest caller before the
existing authenticated SYSTEM continuation fallback could run. V153 restores
selection of the current bootstrap/host-facade Job without an original caller;
actual SYSTEM process, host-body Task birth/source, exact arguments, Expected
and native own-return checks remain required. Copied guest requests still
require their exact original caller. No input/readiness guard is relaxed.

The V153 build and all seven direct runs passed. Its actual Doritos run reaches
real initializer entry, native publication, profile-data handoff/current source
3, all 2,047 final-readiness predicates and all 16,383 prepared-barrier
predicates. Final producer settlement, Open/aligned state, game input and Guide
visibility remain unaccepted. The physical-controller check did not advance the
title, and Guide stayed invisible.

Review identified an exact source-custody omission: startup adopts a separate
initial-read event producer, but finalization cannot find that producer after
current-source handoff. That is a source-proved blocker if reached; the trace
does not distinguish it from earlier hidden-paint/wake joins. The complete
initial/cancel/retry/supersession/retirement correction is being developed.
The real mandatory post-publication wake remains required.

Resident memory also continued growing. With about 8.8 GiB initially available,
the owned process reached about 7.8 GiB RSS and the unchanged 1.5 GiB RAM guard
stopped the run. There was no external supervisor signal, normal WM close or
known actual guest exit status. A manual tool-order observation bounds stopped
query state before a later 290.67-second window capture; the first sampled
under-floor RAM value is at 331.04 seconds. This is not a per-row timestamp join
or proof of a stop initiator.

A separate source review finds an unbounded terminal-work queue with a
Bootstrap-only live-host drain and at least 17 KiB of inline draw bookkeeping
per Work, including neutral observations. Those are concrete lifetime/storage
conditions; actual live queue counts and the heap/GPU share of RSS remain
unmeasured. Further runtime retries are paused while the complete settlement
and resource-retirement contract is reviewed. No AppImage is accepted.

## V156 producer custody and host lifetime validation

The exact initial-read producer now survives current-source replacement and
finishes its real ledger obligation once. Cancellation, passive queues,
descendants, slot reuse and actual-stop resource release keep their own duties.

Returned Work records hand off host custody only after producer-local copies
are released. Existing Bootstrap and Kernel Dispatch reapers respect that cut;
only terminal roots are dropped outside locks. Active/native-free/read/service
cleanup is unchanged. Existing CPU-stop join turns cover dispatch shutdown.
Optional capture allocation failure preserves the queue and native result.
Render history is allocated only for real render Work and copied once into the
immutable frame guard. Actual-stop graph capture uses exact-pointer dedup.
These are host ABI/resource-lifetime requirements, not substitute console APIs.

V155's compile-only missing scheduler friendship is preserved as a failed
build. V156 adds that private access declaration; its complete build and all
seven direct runs pass. Four further cases cover initial producer custody,
real disposition/allocation failure, actual Kernel Dispatch, and real image
journal/history lifetime; the existing retirement graph case now covers a
2,048-node shared graph and capture failure. All inherited cases remain.
Queued callback cancellation is source-proved but not independently observed
in the deterministic queue fixture; finished-program shutdown remains required.

In the first actual V156 Doritos run, source 3 reaches Open/aligned with the
initial Job cleared. RSS holds near 1.05 GB through more than eight minutes,
instead of the earlier continuing growth. Normal owned window close exits 0,
with the leader reaped, no remaining process and no forced signal. A later
profile-selection attempt leaves queued-original Job 4 at OldPaused; its
initializer has entered and returned, but C838 publication is unobserved.
The user's report does not establish which late picker path was used. The
cached first-title sign-in diagnostic must not be assigned to that late action.

A second run captures the native Guide before opening the picker and also
exits 0 normally. The default virtual pad is slot 1; B does not visibly close
the Guide in that bounded run. Escape opens the existing host menu. Primary
physical-controller close/reopen, Xbox Home, dashboard/game continuation and
full profile/avatar consumption remain unaccepted. Guide visibility, memory
and clean exit are observed improvements, not a complete input/gameplay pass.

The replacement AppImage is being prepared with native UI as default and a
fallback launcher. It is not yet packaged or accepted. The user requested
release priority with 15% weekly usage remaining; broader 86-file HDD draft
work is preserved locally and inactive. No new checkpoint is claimed here.

## Upstream accounting

Upstream was refreshed through
[`948ccbb86c`](https://github.com/has207/xenia-edge/commit/948ccbb86cfe5caa730a9f9ef458ee9565262b2c).
Four commits since the preceding `40bce17077` review are deferred together:
forced guest fibers, debugger/pause/savestate removal, host thread/APC removal
and host alertable-wait removal. Afterdark already defaults to guest fibers;
that does not establish equivalence of the entire removal.

Their scheduler, timer, I/O, backend instrumentation and teardown consumers
require a coherent CPU/XMA review after the meaningful HDD test AppImage/source
sync, before gate closure or Live work. Host alertable-wait removal must not be
mistaken for permission to discard guest APC/wait semantics. Useful diagnostic
code must remain preserved behind disabled paths under the fork's policy.
These decisions are deferrals for adaptation and validation, not a claim that
the upstream implementations perform worse.

## Current signed Dashboard and Guide replay

On the December 11 Linux Release candidate, the stock 17559 Dashboard
reached Home with the retained local signed profile. One isolated
controller Guide press was assigned to slot 0. The native Guide accepted
the request and reported visible. Its 852×480 draw batches and Vulkan
copies completed, but the completed images were withdrawn before
presentation. The last captured window still showed Dashboard Home. The
process exited normally and the Account, Header and GPD hashes matched.

The identity job remained in hidden refresh. The latest readiness samples
had completed the render refresh but still showed an outstanding type
`0xB` image-provider read. That provider had an issued output record, with
no completed output for the current source. The next cut is the actual
tile request's output and the enclosing native Query's completion. Keep
the existing publication gate while tracing that join. This replay
stopped before testing close, reopen, OSK or title continuation.

See `hdd-gate/ordinary-signed-profile-20261211-v1/dashboard-native-guide-close-reopen-local/result.json`,
`xenia.log` and `last-frame.png` in the same directory. The build receipt
is `native-runtime/build/hdd-avatar-native-content-close-20261211-v2.json`.

The follow-up on the same ELF and signed fixture used targeted tile call
traces. The stock tile request returned pending. The original Query later
observed success and used the returned tile address and encoded size.
The Guide became visible, closed, reopened and closed again, with native
visibility notifications in the order 1, 0, 1, 0. Both Guide captures
contained the stock menu, and the dashboard painted again after each close.
The process exited normally and all three profile file hashes matched.
The two runs had different publication outcomes on the same build. The
early signed-in startup and image-provider handoff still need repeatable
acceptance. See
`hdd-gate/ordinary-signed-profile-20261211-v1/dashboard-native-guide-tile-provider-local/result.json`.

The next replay traced the native FB producer on the same build. The
`B0030` tile request returned pending. An initial file candidate returned
`0x80070002`, then the stock provider read its fallback file into the
caller buffer and returned success. The original Query read a terminal
extended result of zero and published the buffer URI. The identity owner
still reported a type `0xB` output with no completed source, and the Guide
remained hidden. In the earlier passing run, the identity job had already
opened before this tile request began.

The current output acknowledgment comes from the host tile service. The
traced request used the stock FB handler and its direct file read, so that
acknowledgment never covered it. The native join must carry the original
request, actual completed read and final FB status through the matching
Query and buffer epoch. An intermediate file miss cannot settle the tile
request. See
`hdd-gate/ordinary-signed-profile-20261211-v1/dashboard-native-guide-tile-producer-local/native-tile-ownership.json`.

The next Release replay registered the original FB request, but the file
helper ran without either of the two read observations. The PPC lowering
now matches those interior cuts by exact address and instruction word. The
runtime guard still checks the loaded original body, saved caller, stack,
FB dispatch, and buffer epoch. It reads the requested capacity from the
caller's size field and takes the actual byte count from the separate
ReadFile output slot.

On the resulting Linux Release ELF `9034bb995ebb6861f6ccbd4abf794de3a6b4b1065e7be43614e8551875fbfc55`,
the signed-in Dashboard replay recorded a 975-byte type 11 stock tile
while the identity job was still hidden. The same Guide session published
an image, showed the stock menu twice, and restored Dashboard Home on each
close. Native visibility was 1, 0, 1, 0. The process exited normally and
the Account, Header and GPD hashes matched. This run exercised the Dashboard
regression with the isolated controller. Title continuation, OSK, fresh
profiles and the packaged AppImage have separate acceptance cases.
See `hdd-gate/ordinary-signed-profile-20261211-v1/dashboard-native-guide-tile-receipt-v6-local/result.json`
and `native-runtime/build/hdd-native-guide-tile-receipt-20261211-v6.json`.

## Remaining acceptance

Native sign-in/Guide and profile/avatar game consumption remain unaccepted
until the current executable is exercised. Complete SAVE/GPD/container flush
publication, native profile creation/repair, stock 3D avatars, two-device and
media runtime acceptance still belong to the combined HDD gate. The supplied
XNA title update and XMA/GPU/CPU fidelity review remain required before closure.
The 2011 Optional Media Update is now available for the native AAC test.
Its `LIVE` package reports title `FFFE07DF`, content type `00000002` and
SHA-256 `5d256dcc633fae7ae6c6b3d4dc53ed0a6c72226fdc0a4b67c8fcb0e82376e895`.
The 381,934-byte ZIP has SHA-256
`268fa24767b64d0b3230f164f11fe600acbb54a4b457cd967602678165753400` and
contains package bytes identical to the supplied local copy. These pins name
the exact third-party mirror copy supplied for emulator testing.
The STFS root hash and 96 accessed blocks verified, including the original
`CodecPack02.xex` and `AAC.XEX` members. The private Release test verified
managed installation, cold restart and matching installed bytes. The first
native codec queries exposed a SYSTEM mount namespace mismatch. The detached
fix reused the caller's DOS namespace for mount, load and close, and all 54
fixture assertions passed. Actual H.264/AAC playback and seeking in the
dashboard player remain pending.
[Optional Media Update archive](https://digiex.net/attachments/optional-media-update-12-12-2011-zip.7794/)
MangoHud stays disabled; macOS execution remains unverified.

### Doritos Crash Course with a remembered local profile

The exact V86 package issued the stock sign-in request after the game's
slot-0 A press. The first visibility event arrived before the presentation
plane was bound. Later, the game received 852×480 native XUI frames and
Vulkan retired their submissions, including source 1 and source 128.
The presentation layer created image versions with a plane authority and
then withdrew them before publication. The title screen remained visible.

The same run advanced the occupied-profile startup job as far as
`kHiddenRefresh`. Its final-readiness trace recorded
`evaluated=0x07` and `predicate_true=0x03`. The protocol returned and
profile maps committed. The first false predicate was
`host_duties.writers_available`. That milestone follows the selected
row's durable title-entry effects in `ProfileManager::SettleRoster`.
The follow-up private AppImage captured the unchanged slot-0 profile's
`ProfileGpdWriter::Submit` returning `operation_not_supported` before a
durable intent or namespace contention was observed. A second trace
confirmed that canonical Header admission refused the title-history
transaction, including the initial title entry before controller input.
The QA fixture had copied a signed Header into separately initialized
storage. Its certificate belongs to the original QA console and differs
from the replay console's certificate. The refusal applies to this
fixture. A valid signed-profile control must retain the managed-volume
identity and its original console identity.

The fixture manifest, V86 launch record, native receipts and captures are
under `doritos-supplied-avatar-fixture-20261212-6qhrje_3/v86-private-avatar-run-ocr-fixed`.
The writer refusal and preserved-source receipt are in the same fixture's
`title-effect-runtime-margin-run` directory. The canonical Header
admission trace is in `title-effect-canonical-runtime-margin-run`.

The first matching-console control used the original isolated signed
profile, console and managed volume from the V86 Editor test. The same
private binary recorded Doritos in play history and created
`58410A71.gpd`. The signed Header and Dashboard GPD advanced together.
The profile Account, game package and all 174 installed System files
matched their starting bytes. The game reached its title screen, while
the controller script misread the button glyph and issued no input.
This run establishes the title-history storage result. Its screenshots
and before/after hashes are in `title-effect-matching-console-run`.

The corrected controller replay waited for the visible title-screen
prompt and issued A. The native XUI picker became visible with Player1
highlighted on HDD. All 11 final-readiness predicates passed and the
presentation backend published native images. No title-history writer
refusal was observed. The private process exited normally and preserved
the Account, installed System and game bytes. See
`matching-console-verified-controller-run` for the image, controller
receipt and presentation event.

The next run selected the highlighted Player1 row. The picker closed
and Doritos displayed its title prompt for the remainder of the
20-second observation. The native `0x224` logon call returned zero.
The replay issued no further A press, so it establishes picker
selection and return to the title screen. Game continuation and
rendering the saved avatar remain open. See
`matching-console-profile-selection-run`.

The continuation replay issued a third A when the title prompt was visible
in the capture. SYSTEM received that press at frame 3135 while the picker
still owned input. The native `0x224/0x120424` logon then entered at frame
3142. Its protocol return and actual overlap completion were both zero.
The selected slot retained the same local profile, and the trace records
all eleven host readiness predicates passing at frame 3160. The last
sampled prepared Query had retired its Source and still saw
`want_final_barrier` false at its own observation. The trace has no
prepared-Query receipt after the host requested the final barrier. The
native visibility sequence recorded only its opening event. A game
activation and the final prepared barrier both remain unproved. The game
package, profile Account and installed System remained intact. See
`matching-console-title-continuation-run`.

Doritos's decoded `intro/title_continue` script returns immediately after
opening the stock picker. A subsequent title-owned A must call the game's
local-user predicate before it can advance. The title's native user query
returned local sign-in state 1 for slot 0 in this run. That scalar alone
does not establish the game's per-device predicate or gameplay. See
`native-dcc-signin-consumer-contract-readonly-v1/report.json`.

### Outgoing event producer across profile data handoff

The ownership-confirmed replay stayed on the same signed QA fixture.
The native overlap returned zero, the final Source retired and all
fourteen prepared-Query predicates passed. The SYSTEM bootstrap then
reported `identity-step` failure and stopped before a native hide
or title input return. The guest itself exited normally when closed.
This moves the reproduced failure beyond the render barrier.

The old producer's lifetime previously depended on locating its Job.
Early profile-data handoff replaces `current_read_owner`. A completed
outgoing Job also has no entry in the retirement list. Its successor
still owes the old producer's finish after the final paint barrier.
The successor now captures the exact producer custody when it captures
the outgoing source. Normal finalization and superseded-Job retirement
can spend that custody even after the outgoing Job has left the read
projection. The bridge verifies the source and origin, records the
single finish, and retains unrelated queued event and reader ownership.

See `matching-console-ownership-confirmed-run` for the failure trace.

The candidate passed 37 listener cases with 7,718 assertions and six
wake cases with 198 assertions. Its first AppImage replay stopped in
bootstrap alignment before the picker, without a terminal join-stage
receipt. The follow-up private AppImage added a bounded receipt for
refusals at that join. In that run the native logon settled, the stock
clear Set and Query executed, and native visibility changed to zero at
frame 3057. A subsequent controller A reached the actual Doritos splash
sign-in branch and reopened the picker at frame 3269. This verifies
the input handoff on that replay and leaves the game's local-user
decision, playable course and saved-avatar rendering open.

Doritos's title-side loop reads unfiltered notifications at
`0x828875A0`. Event `0xA` sets the refresh flag before it visits the
four user entries. The separate NULL-ID filtered poll gives no evidence
of that refresh. The 17559 native queue checks the ID output at
`0x816A8678`.

See `profile-final-join-observer-doritos-run` for the successful handoff
and the controller checklist for gameplay and restart acceptance.

### Stock sign-in notification bridge

The isolated `doritos-native-title-notification-qa` replay caught stock
XAM calling `XNotifyBroadcast` at `0x816A93C8` with ID `0xA` and DWORD
`1` at frames 2733 and 2913. The producer returns to `0x816E2EBC`.
The latter event follows the stock cache-dispatch point at `0x816DC814`,
where Afterdark publishes the matching scalar roster. The stock
producer builds the mask from four native rows at `0x816D8720` or
`0x816D8770`. It can supply zero when no row qualifies.

In that replay the TITLE listener consumed the picker visibility
broadcasts. Its unfiltered notification branch did not see a sign-in
change after startup. Fresh A after the real hide at frame 2929 opened
the picker again at frame 3289.

The bridge now reserves both events at the same verified native
listener unlock and forwards the original payload to the current
TITLE HLE listeners after release. Only `0x9` changes the UI projection,
input admission or host presentation. Native listeners already receive
both broadcasts in XAM. A sign-in change cannot dispatch after its
foreground title retires.

The Release overlay passed all seven notification cases and 37
identity-listener cases. In `doritos-native-title-notification-bridge-qa`,
Doritos ran a fresh four-slot query after each of the stock broadcasts.
Slot zero returned local sign-in and the other three returned unsigned.
The next A after picker close advanced through the title's save dialog
to the Single Player menu. The harness was terminated before selecting a
course. The raw trace, menu capture and seal recovery are retained.

## December 12 prepared-render handoff

The exact rebuilt AppImage `c8d533b6fd24667d7461e229b2eb634061e949fa529e39ab7e41a57e02152e89`
reproduced a stalled Crash Course picker on the HDD used in the cold Editor
test. The prepared render Query at frame 2983 reported that the previous
source had retired. The identity coordinator recorded all eleven final
readiness conditions at frame 2985. The native renderer issued no further
prepared Query and the picker reported no hide notification. The profile
Account, manifest, and all 174 installed System fixtures were preserved.

An earlier private race run passed when a later Query parked the renderer
before the native hide. A separate private asset probe reproduced the stall
after its last source-retired Query at frame 3330. The bootstrap set the
readiness latch later in the same emulated frame. The two private traces and
their event order are in
`integrated-checkpoint-20261212-pg60UN/avatar-native-output-comparison-20261212/final-query-drift.json`.
The exact AppImage result is in
`integrated-checkpoint-20261212-pg60UN/doritos-verified-ordinary-frame-package/acceptance.json`.

The render owner now closes admission for an idle ordinary picker after the
exact roster handoff, completed hidden frame, and closed identity work. It
uses the same lock as the native Query and retains actual transport retirement,
presenter paint drain and roster settlement before restoring visible pixels.
The private replay recorded the idle admission state, received the original
hide notification, entered a timed Safety First race, and exited normally.
The saved appearance still rendered lighter in the game. The paired replay
and exact package control are recorded in
`integrated-checkpoint-20261212-pg60UN/doritos-prepared-idle-20261212/paired-render-handoff.json`.
