---
name: odf-project-setup-advanced-memory
description: Run the project-setup dynamic workflow through /orchestrate-dynamic-workflow for the advanced_memory repo, using the Advanced Memory .NET dev plan and index.html as app-plan docs.
disable-model-invocation: true
---

/orchestrate-dynamic-workflow
  - $workflow_name = `project-setup`,
  - $context = {
      repo_name = "advanced_memory",
      app_plan_docs = [ #file:Advanced Memory .NET - Dev Plan.md , #file:index.html  ]
    }
