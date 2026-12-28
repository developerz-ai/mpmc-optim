---
paths: ["docs/**", "**/*.md"]
---
# Docs rules
- Doc rules: `CLAUDE.md`. Vocabulary: `docs/idea/01-vision.md`.
- The code is the truth for what it does, the doc for why. A doc that contradicts `include/` is a bug in the doc.
- A number without a source: label it target or hypothesis, or remove it.
- Check with `bun scripts/check-docs.ts` and `bun scripts/check-snippets.ts <file>`.
