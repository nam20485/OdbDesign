---
name: odf-project-setup-advanced-memory
description: Run the project-setup dynamic workflow through /orchestrate-dynamic-workflow for the advanced_memory repo, with the app-plan docs (Advanced Memory .NET dev plan, index.html) supplied at invocation time.
disable-model-invocation: true
---

/orchestrate-dynamic-workflow
  - $workflow_name = `project-setup`,
  - $context = {
      repo_name = "advanced_memory",
      app_plan_docs = [ the plan-doc paths supplied with this invocation ]
    }

`app_plan_docs` must be real, readable file paths: the Advanced Memory .NET dev
plan and index.html for the advanced_memory repo. They are not committed in this
repo. Set them from the words following the skill name in the invocation prompt
(e.g. `/odf-project-setup-advanced-memory <dev-plan-path> <index-html-path>`).
If no paths were supplied, ask the user for them before orchestrating. Never
pass placeholder text or editor file-reference tokens; a terminal harness does
not expand them.
