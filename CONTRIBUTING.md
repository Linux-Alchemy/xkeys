# Contributing to xkeys

`xkeys` uses pull requests and Architecture Decision Records
([docs/decisions/](docs/decisions/)) to record design decisions, implementation,
validation, and hands-on acceptance.

## Working agreement

- `master` holds accepted, runnable history. Keep all feature and fix work on a
  dedicated branch.
- Use one branch per agreed phase or task (for example,
  `phase/7-recovery-and-packaging`, `fix/editor-focus`, or `docs/v1-walkthrough`).
- Use canonical domain and architecture terms from [GLOSSARY.md](GLOSSARY.md).
- Run the full quality contract in
  [docs/development-baseline.md](docs/development-baseline.md) (`dev` build + CTest,
  `format-check`, `clang-tidy`, `qml-check`, `asan` build + CTest, and `git diff --check`)
  plus any task-specific test labels.
- Record the engineering gate with exact commands, actual results, and known
  limitations, alongside an independent architectural/security audit. Record hands-on
  hardware/UI acceptance separately with observations and the maintainer's decision.
- Keep local plans, logs, personal profiles, hardware captures, credentials, and build
  outputs out of commits. Use standalone public descriptions and sanitized evidence in
  pull requests. (A local root `/PLAN.md`, if present, is private and ignored by Git.)
- Prepare the branch for local review first. Obtain the maintainer's authorization
  before pushing a branch, opening a pull request, or merging into `master`.
- Land review fixes on the same branch and pull request. Obtain explicit authorization
  before force-pushing.

## Typical flow

1. Start an agreed branch from current `master`.
2. Make the scoped changes and run the full quality contract.
3. Review the diff and verify no private or build artifacts are tracked or staged.
4. Once authorized, push the branch and open a pull request using the repository
   template.
5. Complete the maintainer's hands-on verification. The maintainer decides whether to
   merge, request changes, or close the pull request.
