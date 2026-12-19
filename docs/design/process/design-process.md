# Design process

**Status:** Agreed
**Review:** [Dec 12 agreement](https://github.com/xbmc/team/issues/145#issuecomment-7689877960), wording feedback through Dec 19
**Author:** keithah
**Affected areas:** xbmc/xbmc
**Related issues:** xbmc/team#144, xbmc/team#145

## Summary

We need a lightweight way to agree on significant technical changes
before they land. The goal is earlier communication and shared
direction, not bureaucracy or permission to write code.

Agreement on a design is separate from approval of its implementation.

## Why

AI has changed how quickly we can produce code, but not how quickly
we can understand, review and maintain it. Earlier discussion should
reduce wasted effort and make development more collaborative.

## What it touches

xbmc/xbmc only, for now. Other repositories we maintain, including
official binary add-ons, keep their own rules. Community add-on
repositories are excluded.

## What breaks

Significant changes require design agreement before merging.
Development and experimentation can continue independently.

## Process

### When

Discuss major changes early with the affected maintainers, including
in the relevant Slack channel. Record the direction and rationale in
a public design PR so everyone can review it.

A design is required for major features, architectural changes,
breaking changes, significant API changes and work across subsystems
that is hard to isolate or undo. This covers Tier D in the
[merge policy](https://github.com/xbmc/xbmc/pull/31204).

A scanner redesign or a JSON-RPC change that breaks clients needs a
design. An isolated bug fix found during that work can go in its own
PR. A large refactor that preserves behavior and architecture usually
doesn't need a design just because it moves many lines.

Plan before implementation where possible. Any team member can
request a design doc at any point, explaining why. Development
can continue. If the author disagrees, merging waits only once a
second team member supports the request. If it is still disputed,
a team poll decides. A disputed request without a second supporter
does not by itself block merging; other review requirements still apply.

### The document

- Open a markdown PR in `docs/design/<name>.md`, labeled `Design`,
  using the [template](../design-template.md).
- Larger designs can use `docs/design/<name>/README.md`, with
  separate files for individual stages linked from the summary.
- Project process and policy designs live in `docs/design/process/`.
- The summary must be human-written, leading with intent, breakage
  and open questions. Explain why the change matters and who it affects.
  Authors must be able to explain any AI-assisted work.
- Keep it short. It doesn't need to be fully fleshed out, and you
  can propose something you never build.

### Labels

- `Design` (new): every PR that adds or changes a doc under
  `docs/design/`. It is how people, and the weekly digest, find
  design docs among other PRs.
- `RFC` (existing): on a design PR while feedback is open. The merge
  bot refuses to merge a PR that carries it, so removing it is the
  visible step that records the decision once the applicable agreement
  requirements have been met (or the design has been Parked or Not pursued).
- `Don't merge` (existing): on proof-of-concept draft PRs, which
  exist for test builds and feedback and are not meant to land as
  they are. The merge bot enforces this one too.

The status of a design (Agreed, Parked and so on) is recorded in
the doc, not in labels.

### Agreement

- Design docs are public. Everyone can participate, but formal
  approvals, blocking objections and votes are from team members.
- Allow at least seven days for feedback, including a weekend.
  Longer where warranted.
- Notify affected code owners or people who regularly work in
  those areas, including relevant Slack channels.
- Agreement requires positive responses from two other team
  members, at least one familiar with the affected areas, and
  no unresolved objections.
- Objections should explain the concern. Alternatives are
  encouraged. Unresolved disagreements go to a team poll.
- A team poll is open to all team members for seven days and
  needs at least five votes, with a simple majority of votes
  cast. On a tie, the proposal does not go ahead. If fewer than five
  members vote, no decision is made; raise it at the next team meeting
  to agree on a way forward or rerun the poll. Silence is not approval.
- Design PRs are merged under these rules, not under the review
  tiers of the merge policy.
- Once agreed, merge the doc. Agreement covers the direction
  of the entire series and does not expire simply because time
  has passed.
- Material scope changes require renewed agreement. New technical
  findings may also warrant reopening the design. Administrative
  status and link updates do not require renewed agreement.
- Designs that don't proceed are merged as **Parked** (not now)
  or **Not pursued** (decided against), with a reason. Revised
  designs can go through agreement again.

Once it supports this, kodi-review posts a weekly digest
highlighting missing feedback, unresolved objections and designs
awaiting merge.

Proposed designs without meaningful progress for two weeks go on
the next team meeting agenda, even if discussion is ongoing.

### Proof of concept and public feedback

Highly encouraged, not normally required:

- Develop on a feature branch in your fork.
- Open a draft PR labeled `Don't merge` to generate test builds.
- Gather feedback and discuss how the implementation should land
  in smaller PRs, including architectural prerequisites.
- Reviewers may request a proof of concept, particularly for
  major refactors.
- Once the direction is agreed, share it on the forum, especially
  when test builds are available.

This is how RetroPlayer, PVR, the music library rework and other
major features developed. We should make sharing experimental
builds and gathering public feedback easier.

### Keeping it current

Update the design doc and its status as work progresses.
Each implementation PR links back to it and explains the change
well enough to review on its own.

When the work ships, mark the design Done and archive it in place.
Keep links and decision history intact. At DevCon, review stale
designs and update their status with the authors.

Agreement on direction does not replace normal implementation
review or authorize otherwise unacceptable breakage.

## Options and trade-offs

- Tracking tickets are lightweight but less structured.
- GitHub Discussions lack convenient inline review.
- Markdown PRs provide inline discussion and a permanent record.
- A steering committee could provide oversight but introduces
  organizational overhead.

## Could it be isolated?

This process can be adopted independently of the merge policy.

We don't need a permanent steering committee or formal roadmap.
Individual designs should consider whether functionality could
be isolated as an add-on, optional feature or behind a core API.

## Merge plan

1. Merge the agreed process and [template](../design-template.md) after
   checking wording feedback through Dec 19.

2. Add `docs/design/README.md`.
3. Add the Design label and update the PR template.
4. Implement the weekly kodi-review digest.
5. Enable experimental build and forum-sharing workflows.
6. Review the process in January.

## Proof of concept

Use this document itself as the first design doc.

## History

- 2026-12-10: Initial proposal, following xbmc/team#144 and
  xbmc/team#145.
- 2026-12-11: Clarified document layout, agreement, poll quorum and escalation.
- 2026-12-12: Clarified design triggers, early discussion and archiving.
  [Video](https://youtu.be/zFRIF-k-DIk) · [Transcript](https://gist.github.com/keithah/999791a1804fcd9e1c30e7256bf57881)

---

## Appendix: PR template addition

```markdown
## Design doc

Does this change need a design doc, or do you need to
update your existing design doc?

See the [guidelines](https://github.com/xbmc/xbmc/blob/master/docs/design/README.md)
and [template](https://github.com/xbmc/xbmc/blob/master/docs/design/design-template.md).

- [ ] No design doc required.
- [ ] New design doc required.
- [ ] Existing design doc reviewed and updated if necessary.

**Design doc:** <!-- Link if applicable. -->
```
