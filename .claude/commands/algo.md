---
description: Design, build and attack a queue algorithm or a protocol change
argument-hint: <algorithm, variant or protocol change>
---
# /algo
Subject: $ARGUMENTS

1. `architect` agent: is it worth building, against which alternative, at what cost per operation. "No" ends here.
2. `lockfree-engineer` agent: slot state table and every ordering with its edge, then the code behind the existing seams.
3. `verifier` agent, given the code and the invariants but not the reasoning: find an interleaving that breaks one.
4. Fix and repeat step 3 with a fresh `verifier` until a round finds nothing. A round that resolves nothing: stop and report.
5. Done when "Definition of done" in `CLAUDE.md` holds for every ordering, and `03-algorithms.md` and `05-memory-model.md` in `docs/idea/` describe what was built.
