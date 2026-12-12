# Merge and review policy

**Status:** Proposed
**Author:** keithah
**Affected areas:** Project-wide
**Related issues:** xbmc/team#144, xbmc/team#145
**Related design:** [Design process (RFC #31203)](https://github.com/xbmc/xbmc/pull/31203)

## Summary

We need a review process proportionate to the risk of each change,
with shared responsibility for what gets merged.

The announce-and-merge practice would change, with clearer
requirements for reviews, compatibility and resolving disagreements.
The proposed tiers, thresholds and exceptions remain open for discussion.

## Why

Increasing PR volume has put pressure on reviewers and made it harder
for the team to understand and maintain changes. We need to balance
development speed, review capacity and stability without turning
a hobby into an unpaid job.

## What it touches

xbmc/xbmc only, for now. Other repositories we maintain keep
their own rules. Release branches remain subject to the release manager's rules.

## What breaks

- Announce-and-merge, common in practice although CONTRIBUTING.md
  asks for one approval, is replaced by risk-based review.
- Tiers A and B relax that written one-approval rule for trivial
  and low-risk changes.
- Authors need to meet the applicable review requirements.
- Breaking changes require explicit communication and agreement.
- The temporary 1,000-line moratorium is replaced by size guidance.

## Open questions

1. Should any PRs merge without a second person's approval?
2. Are the proposed tiers, thresholds and wait times appropriate?
3. How should wait times apply to an agreed PR series?
4. What constitutes an active code owner?
5. How should we handle areas with limited review capacity?
6. Are the proposed poll mechanics and escalation process sufficient?
7. How much breakage is acceptable on master during alpha?
8. Should API/ABI version bumps be batched per alpha?
9. Should we introduce a rotating PR triage volunteer?

## Proposed policy

### Merge and review tiers

| Tier | Scope | Requirements |
| --- | --- | --- |
| A | Typos, comments, translations, nonfunctional documentation other than design docs | Green CI |
| B | Small, isolated, low-risk changes outside sensitive areas, generally 50 substantive lines or fewer | Notify affected maintainers; 48 hours without concerns, or one approval |
| C (default) | Everything else, including any change in a sensitive area | One approval from a knowledgeable reviewer; open 72 hours for 500 or more substantive lines |
| D | Breaking or API changes, changes of 2,000 or more substantive lines, and other high-impact or complex changes | Two approvals, including relevant expertise; at least seven days |
| Release | Release branches | Release manager's rules |

All tiers require green CI or an explanation of known flaky failures.

Sensitive areas include playback, networking, filesystems, UPnP,
security, threading, startup/shutdown, databases, settings, skins,
public interfaces, build/CI and platform code the author cannot test.

The author proposes the tier. Any team member can ask for a higher
one, explaining why. If the author disagrees, a second team member
must support the request before the higher tier applies. If still
disputed, the team decides as for any other disagreement. Existing
review requirements and substantive technical objections still apply.

Design docs follow the design process, not these tiers. Administrative
status and link updates to an agreed design are Tier A; material changes
to its direction require renewed design agreement.

Design agreement satisfies the architectural discussion window for
an entire series. Individual PRs still require appropriate technical
review and any applicable wait times. Splitting work should not be
penalized through unnecessary delays.

### Size guidance

| Substantive changes | Expectation |
| --- | --- |
| Under 500 lines | Normal review |
| 500–999 | Consider splitting |
| 1,000–1,999 | Explain why it belongs together |
| 2,000–5,000 | Strong expectation of splitting |
| Over 5,000 | Exceptional; discuss with the team first |

Count substantive additions and deletions consistently for tiers,
size guidance and labels. Consider generated code, translations,
mechanical changes, file moves and dependency updates separately;
their exclusion from the size count does not exempt them from
review based on risk.

Size is a signal, not an automatic measure of risk.

This replaces the temporary 1,000-line moratorium if adopted.
Until then the moratorium stays in place.

### Labels

- `Type: *` (existing): every PR gets one. It says what kind of
  change this is, which is the first input to its tier.
- `Type: Breaking change` and `API change: *` (existing): mark the
  PRs that the breaking-change rules below apply to, so affected
  maintainers can find them.
- `Tier: A` to `Tier: D` (new): the review bar the PR is held to.
  The author proposes a tier in the PR description. A team member
  or kodi-review sets the label, because outside contributors
  cannot. A label makes the tier filterable and makes a
  disagreement about it visible.
- `Size: S` (under 500 lines), `Size: M` (500–999), `Size: L`
  (1,000–1,999), `Size: XL` (2,000–5,000) and `Size: XXL` (over
  5,000) (new): the bands of the size guidance, set by kodi-review
  from the substantive line count so reviewers can see the size of
  a PR before opening it.
- `Don't merge` (existing): set while a substantive objection is
  open. The merge bot refuses to merge a PR that carries it.

### Code owners and reviewers

CODEOWNERS should reflect active, willing maintainers, not historical
ownership.

- Maintain it through PRs and periodically review it.
- Encourage multiple owners where possible.
- Prefer approval from a code owner or someone who regularly works
  in the affected area.
- Ownership means responsibility and expertise, not exclusive control.
- kodi-review should target review requests, explaining which parts
  need each person's attention.
- Incidental changes shouldn't automatically request a review,
  but small, sensitive changes must not be overlooked.

An area having only one active maintainer should not make
contributing impossible.

### Merging and disagreements

- Authors may merge their own PRs once the requirements are met.
  This is open question 1.
- Approval means sharing responsibility for the change.
- A heads-up is not an approval. If someone asks you to wait,
  discuss their concern before merging.
- Substantive objections from team members pause merging and must
  explain the concern. Alternatives are encouraged.
- Discuss concerns on the PR. If unresolved, the team decides
  through a meeting or poll. The release manager decides
  release-specific matters.
- Polls are open to all team members for seven days and need at
  least five votes, with a simple majority of votes cast. On a tie,
  the change under dispute does not go ahead. If fewer than five members
  vote, no decision is made; raise it at the next team meeting to agree
  on a way forward or rerun the poll. Silence is not approval.
- Record decisions on GitHub, not just Slack.
- A poll can resolve direction or policy disagreements, but cannot
  replace competent technical review.
- PRs lacking required feedback after seven days can be escalated
  to the team for review or an explicit exception.

Silence should neither grant automatic approval nor leave work
indefinitely abandoned. This applies equally to team members
and outside contributors.

### Breaking changes and reverts

- State what breaks, why, and who benefits at the top of the PR.
- Notify affected maintainers directly, including relevant
  Slack channels.
- Significant compatibility changes require explicit agreement.
- Identify and discuss expected intermediate breakage when
  planning a series.
- Master during alpha need not meet release standards, but avoid
  unnecessary disruption to developers and testers.
- Coordinate API/ABI version bumps with affected maintainers and
  the release manager. Consider batching bumps per alpha without
  misrepresenting compatibility.
- Unexpected regressions should be fixed or reverted promptly.
- Prefer a partial revert when the problem is understood; a full
  revert when the extent of breakage is unclear.
- Reverts should receive a quick approval, a clear title
  (`Revert #N`) and an explanation.
- Urgent recovery may require an exception, with retrospective
  review.

### Ground rules

- Every PR gets a Type label.
- A person approves and merges, not a bot.
- You own your AI-assisted work and must be able to explain it.
- Critique the code, not the person. Keep feedback on the PR.
- Keep associated design docs current.

### Tooling

kodi-review should assist with:

- Risk classification and design-doc requirements.
- Targeted reviewer requests.
- API/ABI and compatibility checks.
- Outstanding review requirements.
- Stalled PRs and unanswered contributor PRs.

AGENTS.md should reflect our agreed architectural and coding
expectations.

Tooling assists people; it doesn't replace their judgment.

## Options and trade-offs

- **No self-merging:** encourages shared responsibility but can
  introduce delays, particularly in areas with few maintainers.
- **Approval everywhere:** simple to enforce but potentially
  unnecessary for trivial changes.
- **Hard size limits:** clear but do not distinguish mechanical
  changes from complex architectural work.
- **Risk-based review:** requires judgment but better reflects
  the actual impact of a change.

## Could it be isolated?

Design agreement is handled separately by the design-process proposal.
Review requirements apply to individual implementation PRs.

A full AI-use policy remains a separate discussion.

## Merge plan

1. Discuss at the Dec 12 meeting. Feedback stays open until Dec 19.
   Adopt only after at least two other team members respond positively,
   at least one with relevant expertise, and no objections remain unresolved
   (including resolution by a valid team poll). Allow at least seven days
   including a weekend. If positive responses are missing, seek them or
   escalate to the team. Dec 19 is not automatic approval.
2. Replace the temporary moratorium on adoption.
3. Update CONTRIBUTING.md, AGENTS.md and the PR template.
4. Review CODEOWNERS and establish an ongoing maintenance process.
5. Update kodi-review and configure Type, tier and size labels.
6. Review the results in January, including review times,
   approval rates, regressions and unanswered PRs.

## Proof of concept

Trial the policy and adjust based on actual experience rather
than treating the initial thresholds as permanent.

## History

- 2026-12-10: Initial proposal, following xbmc/team#144 and
  xbmc/team#145.
- 2026-12-11: Clarified tier thresholds, agreement, poll quorum and escalation.

---

## Appendix A: PR template additions

```markdown
## Breaking changes

<!-- What breaks, why, who benefits, and who has been notified?
     State "None" if not applicable. -->

## Review

**Proposed tier:** A / B / C / D / Release

<!-- For large changes, explain why this PR belongs together
     or link to the agreed merge plan. -->
```
