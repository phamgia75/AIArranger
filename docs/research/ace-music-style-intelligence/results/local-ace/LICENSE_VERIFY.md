# L0 — ACE Music v1 Flash licence re-check (local, byte-exact)

Date: 2026-12-15, on the Owner's Mac (local Claude Code session). Brief: `LOCAL_ACE_BRIEF.md` §3.

## File
| Item | Value |
|---|---|
| Source | `https://huggingface.co/ACE-Music/ACE-Music-V1-Flash/resolve/24af681c6be59f85cca8213a898de2e0b854ea04/LICENSE` (raw, `curl`), and again through `hf download` at the same revision: byte-identical (`cmp`) |
| Size | **14,145 bytes** (matches the HF API size quoted in the audit §1.3) |
| SHA-256 | `a1a67b8bb86ac2b13a203a5029acf119c79b72f6e7c8715d848d5fe1316a4f16` |
| Title | "ACE Music v1 Flash Community License Agreement" |
| Licensor | TimeDomain, Inc. (the audit did not name the licensor) |
| Exhibit A date | "Last revised: 2026-12-08" (same as the audit) |

The audit's "~25,000 characters" estimate (§1.2) was the summariser's error; the 14,145-byte size was right.

## Comparison with PHASE0_ACE_MUSIC_AUDIT.md §6.2
Method: every quoted fragment of §6.2 searched in the pinned text with whitespace normalised (script, then read by hand).
18 of 22 extracted fragments match verbatim. The other 4 are extraction artefacts: the audit's own caveat sentence
(not a quote), §2 paraphrased with "perform/display", and two quotes the audit shortened with "…" or cut at a comma
(§1 "Model Derivative" (c), §3 attribution link). Their full text agrees with the audit's meaning.

| Clause | Audit §6.2 | Pinned text | Difference |
|---|---|---|---|
| §4.2 revenue / affiliates | quoted | verbatim match | Pinned text adds: "Crossing the threshold is not a breach of this Agreement, and if Annual Revenue falls below the threshold again, this Section 4 applies to you again." Not in the audit; does not change the hold. |
| §4.3 music-generation services | quoted, exceptions (a)-(c) | verbatim match | none |
| §5.3 no training on outputs | quoted | verbatim match | none |
| §3 attribution | NOTICE + "ACE Music" link + derivative card | match | NOTICE text in full: "… Copyright © 2026 TimeDomain, Inc. All Rights Reserved." §3 items 1-4 apply when distributing "other than solely through a Hosted Service"; the attribution link applies to distribution and Hosted Services alike, with detailed placement rules (GUI screen where music is made or played, legibility, CLI help/version output and docs, download/listing page). "You do not have to add the link to individual Outputs." |
| §1.5 Model Derivative | (c) quoted, cut | match | Full (c) ends "…including by distillation or by training on Outputs, so that it performs like the Materials. **Outputs are not Model Derivatives.**" |

Clauses present in the pinned text and not summarised in the audit (relevant to a later legal read):
- **Scope:** the Agreement does not cover services the Licensor runs itself (acemusic.ai) or their Outputs.
- **§6.4:** suing over the Materials or Outputs ends all licences on the filing date.
- **§6.5:** the licensee indemnifies the Licensor against third-party claims from use of the Licensed Works or Outputs.
- **§7:** "AS IS", no warranty incl. non-infringement; liability excluded.
- **§8:** sections 6.1, 6.4, 6.5, 7, 8, 9 survive termination.
- Non-binding encouragement to label generated audio as AI-generated.

## Verdict
**COMMERCIAL HOLD** — unchanged. The byte-exact text confirms the four reasons in the audit (§4.2 affiliate revenue,
§4.3 music-generation service, §5.3 no training on outputs incl. scores, mandatory attribution). The new items (§6.5
indemnity, §6.4 litigation termination, no warranty of non-infringement while training data is undisclosed) add risk;
none removes any. Only the Owner can change this verdict.
