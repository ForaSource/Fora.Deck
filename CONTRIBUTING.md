# Contributing to Fora.Deck

You can help by reporting a problem, improving a guide, translating the interface or submitting a focused patch.
For a suspected vulnerability, follow the [security policy](SECURITY.md) before sharing any details publicly.

## Report a bug or suggest a change

Search [existing issues](https://github.com/ForaSource/Fora.Deck/issues) first. If you find a match, add any
new reproduction steps there. Otherwise, [open an issue](https://github.com/ForaSource/Fora.Deck/issues/new).

For a bug, include the following details.

- Give the Fora.Deck version, OS, package type and, on Linux, the desktop and X11 or Wayland session.
- List the shortest steps that reproduce the problem, what you expected and what happened instead.
- Mention relevant settings or plugins. For a startup problem, say whether [safe mode](docs/plugins.md#safe-mode) helped.
- Use sample data and redact screenshots and logs. Keep tokens, personal paths, browser sessions and profile backups private.

For a feature request, describe the task you want to complete and where the current workflow gets in the way.
Discuss changes to profile storage, plugin interfaces or platform support before starting a large patch.

## Prepare a patch

1. Fork the repository if you need write access. Create a short, descriptive branch from the latest `main`,
   such as `import-diagnostics`.
2. Read the [guide for the area](docs/README.md) you are changing. For code, follow the
   [build instructions](docs/building.md) and check the [architecture](docs/architecture.md).
3. Keep the patch focused. Preserve existing profiles and public interfaces, and explain any compatibility impact.
   Update the relevant guide alongside changes to visible behavior.

Fora.Deck uses C++23, Qt Widgets and CMake. Keep backend logic in `src/` independent of the UI in `desktop/`.
Follow nearby code and the [formatting configuration](.clang-format). Use `snake_case` for new functions and
variables and `CamelCase` for classes. Keep public guides in English.

## Verify the change

| Change | What to check |
| --- | --- |
| Documentation | Preview the Markdown, follow relative links and anchors, and compare commands and UI labels with their sources. |
| C++ | Build the affected targets, run the relevant [CTest checks](docs/testing.md#existing-automated-checks) and check changed files with the [CI formatter](.github/workflows/clang-format.yml). Include a regression test for a bug fix when practical. |
| Desktop UI | Try the affected workflow in English and Russian, with light and dark themes. Check keyboard navigation and narrow windows. |
| Profile or package handling | Use disposable profiles and follow the relevant [manual checks](docs/testing.md). Keep your everyday catalog separate. |

Review the diff and run `git diff --check` before committing. Exclude build outputs, local settings and private data.

## Open a pull request

Target `main`. Use a short commit subject such as `fix: preserve selection after import`.
Explain the problem and the change, link related issues and list the checks you ran, including the platforms
you tested and any gaps. For visible changes, include a screenshot with sample data when useful.
See [continuous integration](docs/ci.md) for the automated checks and where to find their logs.
