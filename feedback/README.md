# feedback/

Numbered design notes: one file per decision, proposal, or rejected idea, in the
order they were written. The convention follows the other members of the fidx
family — a `feedback/NNNN-slug.md` file with front-matter and a fixed section
shape, so a reader can tell at a glance what was decided, on what evidence, and
what is still open.

```text
---
id: "0001"
title: "..."
status: done            # proposal | in-progress | done | rejected
priority: P1 | P2 | P3
area: [wire-format, docs, tools, perf, ...]
created: YYYY-MM-DD
updated: YYYY-MM-DD
target_gain: "..."
compat: "..."
---
```

Sections: **Summary**, **Architecture / Flow**, **Code targets**, **Verification
gates**, **Decision log**. A rejected proposal keeps the same file and flips
`status` to `rejected` with the measurement that killed it in the decision log —
deleting it would lose the reason.

| #                                  | Title                                | Status |
| ---------------------------------- | ------------------------------------ | ------ |
| [0001](0001-format-explorer-fe.md) | Client-side format explorer frontend | done   |
