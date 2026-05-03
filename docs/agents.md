# Agents Usage & Workflow

This project defines 5 agents in `.opencode/agents/` — one orchestrator and four subagents — that collaborate to fulfill software engineering requests.

## Agent Roster

| Agent | Model | Role |
|---|---|---|
| orchestrator | glm-5.1 | Workflow coordinator; delegates to subagents |
| architect | kimi-k2.6 | Implementation planning, test debugging, documentation |
| developer | deepseek-v4-flash | Code and test implementation |
| reviewer | deepseek-v4-pro | Plan and implementation review |
| tester | qwen3.6-plus | Test execution and log capture |

## Workflow

```
User → orchestrator
           ├─ Step 1: architect  →  implementation-plan.md, iteration-N.md
           ├─ Step 2: reviewer   →  architect-findings.md
           ├─ Step 3: architect  →  (revise plan)
           └─ For each iteration:
                ├─ developer     →  source code, tests
                ├─ reviewer      →  iteration-N.findings.md
                ├─ developer     →  (fix issues)
                ├─ tester        →  iteration-N.log
                └─ [if fails]
                     ├─ architect → (root cause)
                     └─ developer → (fix)
```

1. The orchestrator receives requirements and delegates to the **architect** to create `implementation-plan.md` and `iteration-N.md`.
2. The **reviewer** checks the plan; the architect revises if needed.
3. For each iteration (strictly sequential):
   - **developer** implements code and tests per the iteration plan
   - **reviewer** reviews the implementation, producing findings
   - **developer** fixes any issues found
   - **tester** runs tests and saves output to `iteration-N.log`
   - If tests fail, the **architect** diagnoses root causes and the **developer** fixes them
4. After all iterations, the **architect** creates or updates documentation (`README.md`, `decisions.md`).

## Key Rules

- Iterations are processed **strictly sequentially** — iteration N must fully complete before iteration N+1 starts.
- Only the orchestrator delegates work; subagents never invoke each other.
- Each agent writes only its designated output files (see table below).
- After each phase, the orchestrator asks the user for permission before continuing.

## Files Produced

| Agent | Files |
|---|---|
| architect | `implementation-plan.md`, `iteration-N.md`, `README.md`, `decisions.md` |
| reviewer | `architect-findings.md`, `iteration-N.findings.md` |
| developer | Source code and test files (as specified by the iteration plan) |
| tester | `iteration-N.log` |
