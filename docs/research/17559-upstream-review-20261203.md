# HDD gate upstream review, December 3, 2026

Upstream `edge` was checked at [`45810b1115`](https://github.com/has207/xenia-edge/commit/45810b1115c2886518d20265ebb87371d9fa8dad), following the previous review of `948ccbb86c`. The two histories share `b112994238`. The remote side has 124 commits after that ancestor, including replacements for the three commits on the old side. The host thread/APC and alertable-wait replacements match the previously reviewed patches. The debugger, pause and savestate removal was revised and remains deferred with that group. This review preceded R11 runtime qualification.

| Upstream change | Decision | Reason and required evidence |
| --- | --- | --- |
| [ZArchive modified time](https://github.com/has207/xenia-edge/commit/4f8b8adf5392855b4e7f3074d2a50907069f1961) | Deferred | It assigns host archive metadata to guest entries after a separate pathname lookup. A port should establish time from the same admitted archive and retain a predictable fallback when metadata is unavailable. An HDD content or installed-resource failure has not been tied to this change. |
| [Shared CA bundle locations](https://github.com/has207/xenia-edge/commit/265558c2e62c80c2dd451e64f3ee8b797684fdae) | Deferred | The patch centralizes path strings for a host download consumer. R11's wx curl downloader still needs packaged TLS trust and dependency validation. Guest HTTPS is a later service change. |
| [CPU fault handling](https://github.com/has207/xenia-edge/commit/0eca97ae17), [pooled native Task scheduling](https://github.com/has207/xenia-edge/commit/810fceeb2e), GPU vblank, resolve, writeback and trace fixes | Deferred | These alter shared CPU, scheduler, audio or rendering assumptions relevant to native Guide, media and profile work. Review them in the ordered CPU/XMA/GPU fidelity pass with matching producer and teardown tests. A performance improvement for BO1 remains unmeasured. |
| [Nostr signaling](https://github.com/has207/xenia-edge/commit/cb28901dcd), [ICE game transport](https://github.com/has207/xenia-edge/commit/76bbb496a5), [UPnP mappings](https://github.com/has207/xenia-edge/commit/4111d88de6) and session discovery | Deferred | The inspected room code sends game data through `juice_send` and configures STUN. Metadata signaling is eligible for the Live gate. Direct-only behavior still needs selected-candidate verification, relay candidate policy, tested failure reporting and validation that port forwarding stays optional. |
| [Automatic LAN friendship](https://github.com/has207/xenia-edge/commit/a8d3070374) | Excluded | Afterdark requires a shared code, a request, explicit acceptance, blocking and durable mutual friendship. LAN discovery alone cannot establish a friendship. |
| [Live-enabled new profiles](https://github.com/has207/xenia-edge/commit/796ccba81b43d0e806388aeac193bf23df2f1f80) and [dashboard offline suppression](https://github.com/has207/xenia-edge/commit/d5aa249ebb0f7c4c710bb3bad8ca96d17e5338d0) | Excluded | The first changes ordinary local profile creation. The second hardcodes a disconnected DASH logon response and suppresses its connection-change notification. Afterdark's local profile creation and eventual dashboard network test and tile population use separate service contracts. |
| [Friends window](https://github.com/has207/xenia-edge/commit/aff10a8b9d), presence, invitations and stats | Deferred | Review useful service behavior when the native Guide friends list and consent model exist. The host friends window cannot replace the requested native surface. |
| CI retry and per-platform publishing | Deferred | Review against Afterdark's release checksums, staged dependency closure and separate stable gate releases. |

The changed-path comparison found ZArchive timestamps in VFS. It found no new native Avatar Editor, content installer or stock console playback implementation in this range. Review the live upstream head again before closing the gate.

## Follow-up at `84cebe4e04`

The next remote check and GitHub comparison found three commits, all in GPU
code, after `45810b1115`. The ordered renderer fidelity review will cover
[Vulkan MSAA sample positions](https://github.com/has207/xenia-edge/commit/f4ab5f9227906b0b61e86d2df4c22d3e907d522e),
[render-target ownership and scissor bounds](https://github.com/has207/xenia-edge/commit/9f4e129f38f5f93f33d2934a0cd94c0aa3dc80a7),
and [unwritten alpha scaling](https://github.com/has207/xenia-edge/commit/84cebe4e0436f621012b4d50b5b549fe7202f6d8).
All three are deferred pending validation of backend behavior, range
ownership and the coordinated shader ABI. The delta contains no storage,
input, native media or packaging changes. Reproduction evidence is under
`upstream-edge-increment-84cebe4-v1`.

## December 10 follow-up

The public `edge` ref points to [`5a7caa9672`](https://github.com/has207/xenia-edge/commit/5a7caa9672e59a03edc2091f0820d740e6988a5e), 74 commits after the previous tip. The changed-path review found no changes under VFS, the content and avatar exports, or the packaging workflows in this interval.

| Upstream change | Disposition |
| --- | --- |
| [XStorageEnumerate](https://github.com/has207/xenia-edge/commit/a6bd0c72259b4babbaf0dd5f56ea37aed07b5592) | Excluded from the HDD gate. This is an XLiveBase request that returns an empty server-side enumeration. The local folder-backed storage catalog is a separate producer. |
| [XamAlloc out-of-memory result](https://github.com/has207/xenia-edge/commit/057c0b54e989a058cc15ad9ab1b29c56dfacd0eb) | Deferred. The Afterdark fallback still returns success after a null heap allocation in this path. The native SYSTEM consumer uses the stock XAM entry. Verify the paired host allocator paths and their caller-visible failure result before integrating the correction. |
| [Per-process thread IDs](https://github.com/has207/xenia-edge/commit/40c07f869be77bd2b246ab9fa865f70935798aac) | Deferred. The changes affect native callback and process teardown identity. Test them with the fork’s retained SYSTEM and TITLE ownership. |
| [Texture ownership over native resolves](https://github.com/has207/xenia-edge/commit/830e3acf7b3c) and [pipeline waits for vertex memexport](https://github.com/has207/xenia-edge/commit/022ce9e0567e3e21cc1ae44eb1d25570e7b9e32c) | Deferred to the ordered GPU review. Resolve handling may bear on stock video, and memexport waits bear on BO1. Neither has been tested against those Afterdark scenarios. |

Other Live, matchmaking and networking changes remain for the Live gate. The renderer, CPU, patch handling, and debug UI changes receive their own review with real consumers. No upstream patch was integrated in this pass.
