![Kodi Logo](resources/banner_slim.png)

# Contributing to Kodi Home Theater
Looking to **contribute code** to Kodi Home Theater? Great! You landed on the right place and we appreciate you for taking the time. Can't code for your life? No shame in that. There's a lot more to the Kodi project than just code. Check out **[other ways](../README.md#how-to-contribute)** to contribute.

First, a few words of caution: Kodi's huge codebase spans over 15 years of development, hundreds of volunteer developers from all walks of life and countless, sleepless hours. Please remember that somewhere in between your first *WTH?* and before you start ranting or splitting hairs.

Also, always keep in mind that for many of us English is not our native language. What might come across as discourteous is probably an unintended side effect of the language barrier. Usage of emoticons is highly encouraged. They are great to convey, er, emotions and state of mind.

## Getting Started
Before you start coding we advise you to build Kodi's master branch. This will save you and us precious time by making sure a proper build environment is set up and all dependencies are met. For your convenience, **[build guides](README.md)** are available for most common platforms. A **[git guide](GIT-FU.md)** is also available, streamlined to Kodi's development workflow. Unless you're a *git ninja*, please read it carefully.  
If you are a *git ninja*, we feel happy and sad for you at the same time. Your soul might be lost to the dark side already but worry not, we have cookies!

## Reviews
Reviews are a great way to get familiar with the codebase. If you would like to start with reviewing just use **[this handy github filter](https://github.com/xbmc/xbmc/pulls?q=is%3Apr+is%3Aopen+review%3Anone)** to see PRs that are in need of one (we have plenty!).

## Pull request submission guidelines
* **Create topic branches**. Never, ever open a pull request from your master branch. **Ever!**
* **Code against master branch**. Unless release-specific, all Kodi development occurs in the `master` branch. If it needs backporting it can be done after it hits master.
* **One topic branch per change**. Found something that needs fixing but is unrelated to the current work? Create a new topic branch and open another *pull request*.
* **Use a coherent commit history**. Make sure each individual commit in your *pull request* is meaningful and organized in logical chunks. Tidy up and squash commits before submitting.
* **Be descriptive, but concise**. *Commits* follow the **[commit message rules](#commit-messages)** below. The *pull request* should have a useful title that summarizes the change, and its description should only contain information relevant to the change.
* **Draft PR**. If your work requires further development, and you wish to ask the opinion of other developers on how to proceed, you can publish your PR as Draft.

## Commit messages
Kodi follows **[Conventional Commits](https://www.conventionalcommits.org)**. A commit message names the kind of change (*type*) and the area of the code it touches (*scope*) in its first line, the *header*:

```
<type>(<scope>): <subject>

<body>

<footers>
```

* **Type**. One of:
  * `feat`: a new feature or user-visible behaviour
  * `fix`: a bug fix
  * `perf`: makes something faster or use less memory
  * `refactor`: changes code without changing its behaviour, including static analysis cleanups (clang-tidy, cppcheck)
  * `style`: formatting only (clang-format, whitespace)
  * `docs`: documentation only, including Doxygen
  * `test`: tests only
  * `build`: build system, dependencies and packaging
  * `ci`: CI configuration
  * `revert`: reverts an earlier commit, named in the body (`This reverts commit <sha>.`)
  * `chore`: anything else that touches no product code, e.g. release bumps or translation updates
* **Scope**. The area of the code, from the list in **[`conventionalcommit.json`](../conventionalcommit.json)**, e.g. `videoplayer`, `guilib`, `pvr`, `python`, `android` or `depends`. Scopes name areas, not classes: a change to `CVideoDatabase` is `database/video`. A change that spans two areas names both, most specific first: `feat(python,peripherals): ...`. A change that belongs to no single area leaves the scope out: `refactor: ...`. If an area is missing from the list, add it in your *pull request*.
* **Subject**. In the imperative mood, starting in lowercase, without a period at the end. The whole header has at most 72 characters.
* **Body**. After an empty line: why the change is needed, and anything a reviewer needs that the diff doesn't show.
* **Breaking changes**. A change that skins, add-ons or users must adapt to adds `!` after the scope, and a `BREAKING CHANGE:` footer that explains what breaks and how to adapt.
* **Wiki updates**. A change that makes a page of the **[wiki](https://kodi.wiki)** outdated, such as a new setting, a changed skinning or add-on feature, or an API change listed for the release, adds a `Wiki:` footer that names the page and what changes on it: `Wiki: Settings/Player/Language, the new setting`. What is documented in the code with Doxygen needs no footer.
* **Footers**. After an empty line, e.g. `Fixes: #12345` for an issue the commit fixes, `Refs: #12345` for a related one, `Co-authored-by: Name <email>` for another author.

Examples:

```
fix(videoplayer): video seek freeze during 1.6x tempo
feat(python,peripherals): add xbmc.getCecAdapterNames()
build(depends): bump OpenSSL to 3.5.10
refactor(database/video): list the four video types through one listing
feat(windowing/wayland): use viewports for surface scaling
```

### Checking your commit messages
The `commit-msg` hook in **[`.githooks/`](../.githooks/)** checks each message against `conventionalcommit.json` when you commit, and tells you what to fix. Enable it once in your clone:

```
git config core.hooksPath .githooks
```

It needs nothing but *bash*, *awk* and *grep*, which every *git* installation has (on Windows, *Git for Windows* brings them). Note that `core.hooksPath` replaces `.git/hooks/`, so move any hooks of your own from there to `.githooks/` in your clone. Commits *git* writes itself, such as merges and `fixup!` commits, are not checked. To fix the message of a commit you already made, use `git commit --amend`, or `git rebase -i` for older commits (see the **[git guide](GIT-FU.md)**).

Popular IDEs should be able to pick up `conventionalcommit.json` or `commitlint.config.mjs` and suggest the types and scopes while you write the message, either out of the box or with a plugin.

## Pull request merge guidelines
* **First rule, be patient, be kind, rewind**. We're all volunteers with busy lives but usually very responsive in cataloging *pull requests* and pinging the relevant maintainer(s). Although not valid for the whole codebase, specific components of Kodi have a set of [maintainers/code owners](https://github.com/xbmc/xbmc/blob/master/.github/CODEOWNERS) whose review will be automatically requested when you open a pull request.
* **Jenkins code formatting requests**. Always apply code style formatting requests from Jenkins. If not, please provide a valid reason why you do not apply them.
* **Jenkins CI builds**. It is mandatory to have green status on all Jenkins building platforms. The "No-Jenkins" label can be set by maintainers to avoid having the CI build the PR code (and waste build resources) when the contribution is still a work-in-progress or if it's known in advance that it won't build.
* **Reviewing time**. Be patient. In general terms we're talking weeks, not days, but the active team is small and things can stack up, even with everyone doing their best. If your PR has been standing for too long without a review, feel free to let us know.
* **Review tiers**. Every *pull request* to master gets a tier from A (trivial) to D (high impact), which decides how many approvals it needs and how long it stays open for review. The exception is a *pull request* that only changes design docs, which follows the **[design process](design/process/design-process.md)** instead. Propose a tier in the description and a team member will set the label. If you're unsure, pick C. See the **[tier table](design/process/merge-policy.md#merge-and-review-tiers)** for what each tier covers.
* **Reviewing process**. The approvals needed before getting the green light to merge depend on the tier. Please take into account that expertise is spread thinly across areas of Kodi. This makes getting reviews of some changes even harder. Kodi is tangled and what looks perfect to you may have unwanted side effects, so approval by several members is sometimes required. In any case, this is always helpful, in particular for huge additions/refactors that may cause regressions. Therefore, it's always possible that your code will require more love (i.e. changes) before being ready to merge, so arm yourself with relaxing herbal teas.
* **Test builds**. When reasonable, providing test builds to test your changes can speed up the review process, especially if you consider that some users or team members cannot build Kodi for testing. If you are a member of Team Kodi, we remind you that there are Jenkins helpers that can build and upload code onto the mirrors where users can access it for test purposes. If you are not part of the team, you can make a request for test builds.

## Coding guidelines
* **Follow our [code guidelines](CODE_GUIDELINES.md)**. New code should follow those guidelines even if existing code doesn't. If you're up to it, improve existing code and submit it in separate commits.
* **Document the code**. When changes are made to the code, its functionality may be clear to the author, but other developers who read the block of code (even after several years) can easily have a hard time understanding it. Providing documentation saves time for everyone.
* **Separate code from cosmetics**. Don't mix code and unrelated cosmetic changes in the same commit. It's already hard to review code without added noise. Of course, deleting a **few** trailing spaces does not warrant a separate commit. Use your judgement. Also, note that the PR build job expects each individual commit to be formatted according to the [`.clang-format`](https://github.com/xbmc/xbmc/blob/master/.clang-format) rules, so if your change touches existing code that needs reformatting to satisfy the current rules, then those would be considered related cosmetic changes that should be included in the same commit.
* **Test your changes**. Kodi's **[continuous integration system](http://jenkins.kodi.tv/)** builds every PR automatically. Nonetheless, you're expected to test the code on your development platform.

## Updating your PR
Making a *pull request* adhere to the standards above can be difficult. If the maintainers notice anything that they'd like changed, they'll ask you to edit your *pull request* before it gets merged. **There's no need to open a new *pull request*, just edit the existing one**. If you're not sure how to do that, our **[git guide](GIT-FU.md)** provides a step by step guide. If you're still not sure, ask us for guidance. We're all fairly proficient with *git* and happy to be of assistance.

<a href="https://github.com/xbmc/xbmc"><img src="https://forthebadge.com/images/badges/made-with-c-plus-plus.svg" height="25"></a>
<a href="https://github.com/xbmc/xbmc"><img src="https://forthebadge.com/images/badges/contains-technical-debt.svg" height="25"></a>

