---
description: Single-owner rules for the documentation set, and what each document may not become.
applyTo: 'docs/**/*.md, AGENTS.md, README.md'
---

# Editing the documentation

The [ownership table in AGENTS.md](../../AGENTS.md#information-ownership) is the index: every subject has exactly
one owning document, and GitHub issues and releases own work, status, discussion, follow-up and release history.

## Rules

- **Move information to its owner; link rather than duplicate.** Duplicated volatile detail is how two documents
  come to disagree, and an agent reading the wrong one cannot tell.
- **Describe current behavior and constraints, not how they evolved.** The one exception is the next release's
  plan, `docs/v-<version>.md`, which tracks that release's work until it ships; its user-facing changes then become
  the GitHub release notes, and the next release's plan replaces it.
- **Source owns exact APIs, enums, signatures and file lists.** Documents name files and stable symbols so a reader
  can route; they do not restate a signature the compiler already checks.
- Unfinished ideas, alternatives, open questions, validation transcripts and rejected designs do not belong in the
  documentation set.

## Where this lives

Each document ends with a **Where this lives** section naming, by file and stable symbol, the source that implements
it. When you move or rename a file, update every document that names it: `tools/lint_repo.ps1` fails on a `src/`
path that no longer exists, a link that does not resolve, a `#heading` anchor that is not a heading, and a document
with no owner row.

## Before adding a new document

Prefer a section in the existing owner. A new document needs a row in the AGENTS.md ownership table stating what it
owns, without overlapping an existing row; if you cannot state the boundary in one line, the content belongs in an
existing document.

## Check

`pwsh -File tools/lint_repo.ps1` - a few seconds, and the only thing standing between this set and quiet rot.
