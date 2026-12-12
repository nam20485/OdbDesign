# Agent-Customization Linter — Options Brief

**Date:** 2026-11-21
**Status:** Decision brief — awaiting selection; nothing installed (Fort Knox: vet before install)
**Scope:** choosing linters/scanners for agent customizations (MCP servers/configs, skills, AGENTS.md/QWEN.md/CLAUDE.md-style rules and memory files), as part of the mechanical permissive-license gate.
**Data provenance:** GitHub REST API + npm registry, queried 2026-11-21. Feature claims from each project's README; unverified claims are marked.

---

## 1. Selection criteria

A candidate must clear ALL of:

1. **Permissive license** (the candidate must pass the gate we're building): SPDX `Apache-2.0`, `MIT`, `BSD-*`, `ISC`. Copyleft (`GPL*`, `LGPL*`, `AGPL*`), `Other`, or absent = FAIL. Dual `MIT OR Apache-2.0` = PASS.
2. **Maintenance**: substantive push within ~90 days; not archived. (Young/single-maintainer projects are flagged as risk, not auto-rejected.)
3. **Fit**: must scan at least MCP configs; bonus for skills directories, AGENTS.md-family rules/memory files.
4. **User BOLO priorities:** 🟣 **VirusTotal** integration and 🔵 **OWASP** framework mapping are actively sought and flagged per candidate.
5. **Operation:** offline/static preferred (Fort Knox); network-coupled engines flagged as a con.

---

## 2. Verified facts (GitHub API + npm, 2026-11-21)

| Project | License | Gate | Stars | Last push | Activity |
|---|---|---|---:|---|---|
| [cisco-ai-defense/mcp-scanner](https://github.com/cisco-ai-defense/mcp-scanner) | Apache-2.0 | ✅ | 1,124 | 2026-11-19 | very active |
| [agent-sh/agnix](https://github.com/agent-sh/agnix) | Apache-2.0 (npm: MIT OR Apache-2.0) | ✅ | 493 | 2026-11-21 | very active (v0.61.0) |
| [apisec-inc/mcp-audit](https://github.com/apisec-inc/mcp-audit) | MIT | ✅ | 168 | 2026-08-18 | moderate (3 mo) |
| [aira-security/mcp-armor](https://github.com/aira-security/mcp-armor) | Apache-2.0 | ✅ | 124 | 2026-03-27 | **dormant ~8 mo** |
| [samilozturk/agentlint](https://github.com/samilozturk/agentlint) | MIT | ✅ | 33 | 2026-04-08 | dormant ~7 mo |
| [YawLabs/ctxlint](https://github.com/YawLabs/ctxlint) | MIT | ✅ | 12 | 2026-11-16 | active (47k dl/wk) |
| [zhupanov/agent-lint](https://github.com/zhupanov/agent-lint) | MIT | ✅ | 7 | 2026-11-11 | active |
| [adudley78/credenzo](https://github.com/adudley78/credenzo) | Apache-2.0 | ✅ | 6 | 2026-11-21 | active (renamed from mcp-audit) |
| [pfrederiksen/mcpsec](https://github.com/pfrederiksen/mcpsec) | Apache-2.0 | ✅ | 4 | 2026-11-04 | active |
| [mcplint/mcplint](https://github.com/mcplint/mcplint) | Apache-2.0 | ✅ | 2 | 2026-03-07 | **dormant ~9 mo** |
| `agentlinter` (npm — the one found first) | claims MIT | ⚠️ | — | **2026-02-08, v0.3.3, 9 mo dead** | AVOID (§5) |
| `agent-config-linter` (npm) | MIT | ✅ | — | v0.1.1, created+last-push same day 2026-07-27 | AVOID (§5) |

---

## 3. Layer A — security scanners (MCP + agent files)

### 3.1 Credenzo — *recommended primary*
**Coverage fit: the exact surfaces you named.** Auto-discovers MCP configs across 11 clients (Claude Desktop/Code, Cursor, VS Code, Windsurf, Copilot CLI, Codex, Gemini CLI, OpenCode, …); **agent-file scanner covers skills in every agent's skills directory including the shared `.agents/skills`**, CLAUDE.md/AGENTS.md memory files (flags instructions that exfiltrate env/`.env`/keys, edit machine-wide agent config, change model base URLs, or disable approvals).

- 🟣 VT: **no** (uses OSV.dev CVE lookup + Sigstore SLSA provenance + SHA-256 pinning instead)
- 🔵 OWASP: partial/implicit (poisoning patterns validated against published Invariant/CrowdStrike/CyberArk PoCs; no formal Top-10 mapping table)
- **Pros:** Apache-2.0; offline, zero telemetry; tool-poisoning detection with a published 22-server benchmark; **rug-pull detection via stateful SHA-256 config pinning + a committable lock** (git-reviewable — matches our lockfile culture); typosquatting distance check; cross-server toxic-flow pairs (file-read+network, secrets+network…); CycloneDX SBOM; pushed today.
- **Cons:** 6 stars, single-maintainer — **bus-factor/quality risk**, mitigated only by vetting; small community means less adversarial testing of the scanner itself.
- **Complexity:** low-medium — local CLI, static-first, opt-in live connect.

### 3.2 Cisco mcp-scanner — *heavyweight alternate* 🟣
- 🟣 VT: **YES — VirusTotal hash lookups for binaries bundled with MCP servers** + PyPI-package download into a Docker sandbox with behavioral analysis; YARA rules (custom rules supported); LLM-based analysis; Cisco AI Defense inspect API (optional).
- 🔵 OWASP: not formally mapped (engine-driven rather than framework-mapped)
- **Pros:** Apache-2.0; 1.1k stars; Cisco-backed; multi-engine depth (YARA/LLM/VT/pip-audit CVE integration); CLI or REST; static/offline JSON mode for CI.
- **Cons:** highest complexity of the field — multi-engine, service-coupled options, Python dependency chain; best engines need Cisco/cloud egress (Fort Knox con); heavy for a pre-commit/CI gate.
- **Complexity:** high. Best as a periodic deep-scan lane, not the always-on gate.

### 3.3 MCPSec — *OWASP-native alternate* 🔵
- 🔵 OWASP: **YES — explicit full OWASP MCP Top-10 (2025 beta) coverage table** (MCP01–MCP10, each with implemented evidence)
- 🟣 VT: no
- **Pros:** Apache-2.0; baseline drift detection (approved-baseline vs current); multi-client inventory + shadow-server policy; **SARIF output** (would feed our GitHub code-scanning surface directly); never executes servers during scan; OCSF JSON/Splunk outputs.
- **Cons:** 4 stars, single-maintainer; config-focused (source analysis is "conservative lexical"); less skills/AGENTS.md coverage than Credenzo.
- **Complexity:** low-medium.

### 3.4 Watch-list (do not install now)
- **mcplint** — Apache-2.0, "clang-tidy for MCP", rules mapped to **CWE + OWASP Top-10 + OWASP MCP** IDs 🔵, SARIF, CI-fails with evidence — but dormant ~9 mo. Revisit if it revives.
- **mcp-armor** — solid checklist (poisoning, rug-pull, cross-server shadowing) but dormant ~8 mo.
- **apisec-inc/mcp-audit** — MIT, 168⭐, narrow niche: shell-injection sinks in MCP server *source* ("Prompt In, Shell Out"). Useful complement if we ever vendor MCP server code; 3-month-quiet.

---

## 4. Layer B — hygiene/context linters (structure, staleness, references)

### 4.1 agnix — *recommended primary*
- **Pros:** Apache-2.0 (dual MIT OR Apache-2.0 on npm); **758 rules**; validates SKILL.md, CLAUDE.md/AGENTS.md (+local/override), `.claude/settings.json`, plugin.json, `*.mcp.json`, Copilot/Cursor rules; auto-fix; JSON output; real-time; very active (v0.61.0, pushed today); largest community in this layer.
- **Cons:** quality/hygiene focus — not a security scanner (pairs with Layer A); rule breadth needs tuning to avoid noise.
- **Complexity:** low (`npx agnix .`).

### 4.2 ctxlint — *alternate / MCP-config specialist*
- **Pros:** MIT; 47k downloads/wk; 16 AI tools + 8 MCP clients; catches **hardcoded API keys/Bearer tokens in git-tracked MCP configs**, broken command paths (incl. Windows `cmd /c` wrappers), deprecated SSE transport, wrong env-var syntax per client, cross-client consistency; CLI + CI + pre-commit + MCP-server modes; active.
- **Cons:** 12 stars (small org); config-lint focus — less SKILL.md/rules depth than agnix.
- **Complexity:** low.

### 4.3 agent-lint — *watch*
- Rust, MIT, ~300 rules (68 skills rules, 31 agents rules, 14 MCP rules), `agent-lint.toml` config, GitHub Action, active (2026-11-11) — but 7 stars and I haven't verified rule quality. Promising third option; vet alongside the primaries if desired.

---

## 5. AVOID (with reasons)

| Tool | Reason |
|---|---|
| **`agentlinter` (npm)** | The one you found: marketing-grade Vercel site, repo effectively dead (last publish 2026-02-08, failing workflows since ~May). Pattern matches a **supply-chain lure** (shiny front + abandoned code + `npx`-installable). Do not execute; if it ever ran locally, treat any install as an incident. |
| `agent-config-linter` | v0.1.1 created and last-published the *same day* (2026-07-27); one-day project regardless of how reasonable the rule list reads. |
| agent-audit-kit | License `Other` → **fails the permissive gate on its face**; 0 stars. (Its OWASP Agentic Top-10 angle is otherwise interesting.) |

---

## 6. The gap nobody fills: license-checking the customizations themselves

None of the candidates resolves an MCP server (`npx pkg` / `pipx` / docker image) or a skill dependency to **its SPDX license**. That remains a thin house layer, our `check_*.py` style:

1. Parse MCP configs (`.zcode/config.json`, `.mcp.json`, `.cursor/mcp.json`, …) + skills manifests → dependency set (package names + versions).
2. Resolve: `npm view <pkg> license` / PyPI JSON API / `gh api repos/{repo}/license` → SPDX id.
3. Gate against the same allowlist as the dependency gate (Apache-2.0/MIT/BSD/ISC); unclassified = block.
4. Compose with Credenzo's committable lock: one reviewable artifact pins *what runs* + *what license it carries*.

(Dependency-side, the mechanical gate is already half-built: `dependency-review` supports `allow-licenses`/`deny-licenses` natively for everything GitHub's dependency graph sees — npm, pip, and GitHub Actions; vcpkg needs the house classifier over `installed/<triplet>/share/*/copyright`, which `generate-third-party-notices.sh` already collects.)

---

## 7. Recommendation

| Layer | Primary | Alternate | Why |
|---|---|---|---|
| **Security** | **Credenzo** | Cisco mcp-scanner (deep-scan lane), MCPSec (OWASP-native SARIF) | Only tool covering *all* our named surfaces (MCP 11 clients + `.agents/skills` + AGENTS.md/CLAUDE.md exfiltration rules); offline; committable rug-pull lock fits our git-review culture. VT-class depth, when wanted, comes from a periodic **Cisco** lane rather than the always-on gate. |
| **Hygiene** | **agnix** | ctxlint (MCP-config secrets/consistency focus) | Farthest along (758 rules, very active, permissive) for keeping agent instruction files non-stale, non-contradictory, reference-valid. |
| **Licenses of customizations** | **house layer** (§6) | — | Nobody does it; small, composes with the lock. |

**BOLO summary:** 🟣 VirusTotal → **Cisco mcp-scanner** is the only VT-integrated option (recommend as scheduled deep-scan, not the gate). 🔵 OWASP → **MCPSec** (full MCP Top-10 mapping + SARIF) with **mcplint** (CWE+OWASP-mapped rules) as the dormant-but-worth-watching option; Credenzo/agnix are evidence-based but not framework-mapped.

**Pre-install gate (Fort Knox):** before anything is wired in, sandbox-vet the chosen primaries on this machine against *our real* configs: run in a disposable container, review the dependency tree it pulls, confirm zero telemetry claims behaviorally (egress watch), and check the published benchmarks reproduce. Credenzo's single-maintainer status makes this non-optional.

**Open items:** (a) vetting pass on Credenzo + agnix (and optionally MCPSec); (b) decide Cisco deep-scan cadence (weekly? on MCP-config change?); (c) whether the house license layer lives user-wide (with the skills canonical-source model) or per-repo.
