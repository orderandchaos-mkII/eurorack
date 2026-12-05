---
name: module-research
description: Coordinate research-first Eurorack module and plugin development following the eurorack-js research standard. Use when researching, specifying, implementing, or auditing any built-in or external plugin module in this repository.
---

# Eurorack Module Research & Queue Processor

## Workflow

Follow this gated workflow for every new built-in module (`src/modules/`) or external plugin module (`plugins/<pack>/`):

1. **Read context first**: read `AGENTS.md`, `docs/creating-modules.md`, `research/README.md`, and `research/module-queue.md`.
2. **Select target**: pick the requested `{moduleId}` or the first low-risk `candidate` in `research/module-queue.md`.
3. **Enforce strict gates**:
   - Move `candidate` → `researching` before gathering sources.
   - Research primary hardware/acoustic/DSP sources and write `research/modules/{moduleId}.md`.
   - Move `researching` → `spec-ready` **only** once citations, panel contract, voltage contract, DSP plan, assumptions/contradictions, and test targets are complete.
   - Never start C++ DSP or UI code before `spec-ready`.
   - Move `spec-ready` → `implementing`, add the `Implementation Plan` section to `research/modules/{moduleId}.md`, write focused tests in `tests/eurorack_tests.cpp` alongside the implementation, and build/test across 44.1 / 48 / 96 kHz.
   - Record measured results in a dated `## DSP Audit (YYYY-MM-DD)` section in `research/modules/{moduleId}.md`.
   - Move `implementing` → `done` only after `./bin/build`, `./bin/test -V`, `qmllint`, and visual QA pass with zero warnings.

## Subagent Roles (when delegating)

- **Coordinator**: owns queue status transitions, integration, final validation, and user summary.
- **Research subagent**: gathers primary hardware/acoustics/DSP citations, drafts `research/modules/{moduleId}.md`, documents contradictions/assumptions, and proposes measurable test targets.
- **Implementation subagent**: starts only after `spec-ready`; implements C++ DSP + `ModuleDefinition` (in `src/modules/` or `plugins/<pack>/`) and focused tests.
- **Validation/review subagent**: audits voltage safety, sample-rate invariance, RT-thread safety (no heap allocations in `process()`), panel fit within proportional HP bounds, and test coverage.

## Repository Reference

Read [references/eurorack-module-queue.md](references/eurorack-module-queue.md) for the exact research gate checklist, implementation plan checklist, and C++/Qt validation commands.
