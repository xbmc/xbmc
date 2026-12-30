# Merge and review policy

**Status:** Agreed
**Review:** [Dec 12 agreement](https://github.com/xbmc/team/issues/145#issuecomment-7689877960), wording feedback through Dec 19
**Author:** keithah
**Affected areas:** xbmc/xbmc
**Related issues:** xbmc/team#144, xbmc/team#145
**Related design:** [Design process (RFC #31203)](https://github.com/xbmc/xbmc/pull/31203)

## Summary

On Dec 12 we ended the 1,000-line merge moratorium and agreed on
review tiers based on risk.
PRs held during the pause can merge once they meet their tier's rules.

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
- A, B and the C code-owner exception allow merging without another
  person’s approval where CONTRIBUTING.md currently asks for one.
- Breaking changes require explicit communication and agreement.

## Review policy

### Merge and review tiers

| Tier | Scope | Requirements |
| --- | --- | --- |
| A | Typos, comments, translations and routine documentation | Merge immediately with green CI. |
| B | Small, isolated, low-risk changes outside sensitive areas | Notify affected maintainers. Merge immediately with one approval. Without approval, wait 7 days. Affected code owners may merge their own changes after 48 hours without approval. |
| C (default) | Other changes, including sensitive work below D | Wait at least 7 days and obtain one knowledgeable approval. An affected code owner may self-merge after 14 days without approval. |
| D | Breaking changes, major features, significant API or architectural changes and other high-impact work | Require an agreed design, two other team members' approvals including relevant expertise, and at least 14 days. |
| Release | Release branches | Follow the release manager's rules. |

Give reviewers the full waiting period with a stable revision.
For new and existing PRs, count from the later of the PR opening
and the last push to its branch. Every push restarts the wait,
including rebases, force-pushes and fixes prompted by bots.
This rule changes only the timing. Approval requirements stay the same.
Draft time counts. Marking a PR ready for review does not reset the clock.

For example, if you push a fix on day six of a Tier C review, wait
at least seven more days from that push, even with approval.

Early approval doesn't shorten C or D. Allow one weekend for C and two for D.
All tiers require green CI or an explanation of known flaky failures.
An approval comes from another team member. CI and bot reviews do
not count. Unresolved objections and requests for more time pause merging,
including under the owner exceptions.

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

### Choosing a tier

Consider who is affected, what could break and how easily the change
can be undone. A one-line ABI bump that breaks skins is D. So is
replacing a library and dropping capabilities. A large code move
that preserves behavior and architecture is typically C. Line counts
do not determine the tier.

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
- `Don't merge` (existing): set while a substantive objection is
  open. The merge bot refuses to merge a PR that carries it.

### Code owners and reviewers

CODEOWNERS should reflect active, willing maintainers, not historical
ownership.

- Keep matches specific. Review them periodically, let owners step
  down and identify backups through PRs.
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

- Announce the intended merge date on the PR so reviewers can ask
  for more time. Update the date if a push moves it back.
  Authors with merge access may self-merge once their
  tier's requirements are met. Only owners of the affected area can
  use the B and C owner exceptions.

- Approval means sharing responsibility for the change.
- A heads-up is not an approval. If someone asks you to wait,
  discuss their concern before merging.
- Substantive objections from team members pause merging and must
  explain the concern. Alternatives are encouraged.
- Explain the technical impact respectfully. Authors should answer
  each concern and explain why they declined any requested changes.
- Discuss on the PR first. For deadlocks, use an informal team Slack
  poll (yes, no, escalate). Bring escalations to the monthly team
  meeting and hold a formal team poll if needed. The release manager
  decides release-specific matters.

- Formal polls are open to all team members for seven days and need at
  least five votes, with a simple majority of votes cast. On a tie,
  the change under dispute does not go ahead. If fewer than five members
  vote, no decision is made; raise it at the next team meeting to agree
  on a way forward or rerun the poll. Silence is not approval.
- Record decisions on GitHub, not just Slack.
- A poll can resolve direction or policy disagreements, but cannot
  replace competent technical review.
- After seven days without needed feedback, ask the team to find a
  reviewer. Escalating a stalled PR does not waive its requirements.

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
- **Restarting after every push** gives volunteers time to review the
  latest revision without having to decide which changes are substantial.
  Even a rebase that leaves the diff unchanged costs another full wait.

## Could it be isolated?

Design agreement is handled separately by the design-process proposal.
Review requirements apply to individual implementation PRs.

A full AI-use policy remains a separate discussion.

## Merge plan

1. Merge the agreed policy after checking wording feedback through Dec 19.
2. Communicate the tier rules to authors of PRs held during the pause.

3. Update CONTRIBUTING.md, AGENTS.md and the PR template.
4. Review CODEOWNERS and establish an ongoing maintenance process.
5. Update kodi-review and configure Type and tier labels.
6. Review the results in January, including review times,
   approval rates, regressions and unanswered PRs.

## Proof of concept

Trial the policy and adjust based on actual experience rather
than treating the initial review windows as permanent.

## History

- 2026-12-10: Initial proposal, following xbmc/team#144 and
  xbmc/team#145.
- 2026-12-11: Clarified tier thresholds, agreement, poll quorum and escalation.
- 2026-12-12: Ended the moratorium and agreed on risk-based review tiers.
  [Video](https://youtu.be/zFRIF-k-DIk) · [Transcript](https://gist.github.com/keithah/999791a1804fcd9e1c30e7256bf57881)
- 2026-12-30: Proposed restarting merge waits after every push.

---

## Appendix A: PR template additions

```markdown
## Breaking changes

<!-- What breaks, why, who benefits, and who has been notified?
     State "None" if not applicable. -->

## Review

**Proposed tier:** A / B / C / D / Release

<!-- Explain the risk, link any required design and name affected owners. -->
```
