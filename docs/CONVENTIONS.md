# Conventions

> **When to read this:** before writing any C++, QML or commit message in this repo.

## C++ (engine, app, cli)

Based on the author's personal game-dev C++ style, adapted to a non-Unreal codebase.

- **Standard:** C++23, MSVC `/W4 /permissive- /Zc:preprocessor`. Treat new warnings as bugs.
- **Namespace:** everything first-party lives in `namespace unsignedhx`. The namespace plays the role of the project prefix.
- **Naming:** types, functions, members and parameters are PascalCase. Bools start with `b` (`bEnabled`). Out-params start with `Out`. No `m_`/Hungarian prefixes (ADR-0007: the pre-restructure `m_logFile` was the only instance). Event handlers are `On<Thing><PastTense>`.
- **Files:** one primary type per file, named after the type. **Feature-first folders** with mirrored `Public/<Feature>/X.h` and `Private/<Feature>/X.cpp` under `engine/`. No top-level `Utils/` or `Interfaces/` catch-alls.
- **Includes:** full path from the repo root: `#include "engine/Public/Core/Logger.h"`.
- **Docs:** `/** ... */` on every class (summary line, prose paragraph, `@note`/`@warning`/`@see`/`@todo`), every public function (`@param` for each parameter, `@return` when non-obvious) and every member. Inline `//` comments explain *why*, never *what*.
- **Class layout:** constructor/destructor, lifecycle, public API grouped with `// --- Section ---`, then private: owned objects, then plain state, then handles/subscriptions last.
- **Errors:** no exceptions across APIs. Fallible functions return `Result<T>` (`std::expected<T, Error>`) and build errors with `MakeError(ErrorCode::X, "...")`. Put guard clauses with early return at the top. Third-party code that throws (nlohmann) is wrapped locally.
- **Logging:** `YTM_LOG(LogCategory, Level, "fmt {}", Arg)` through a subsystem category from `engine/Public/Core/LogCategories.h`. Add a new category instead of reusing `LogCore`. Never log secrets.
- **Switches:** cover every enumerator explicitly with no `default:`, so the compiler flags new enumerators.
- **Function size:** prefer one cohesive function over many one-line helpers. Split when logic is reused or an async boundary forces it.
- **Honest stubs:** unimplemented work is a `// TODO:` or `@todo` with an actionable instruction. Never invent behaviour that wasn't asked for.
- **Paths and folders:** never `path::string()` (it throws on Windows for a character outside the ANSI code page) and never a range-for over `directory_iterator` (`operator++` throws even with an error_code). Use `FsNoThrow::ToUtf8` and `FsNoThrow::ForEachEntry` (ADR-0234).
- **Threads:** no blocking I/O on the GUI or audio threads. Background work goes through `TaskPool` and must honour the `stop_token`. A class that owns a `TaskPool` declares it as its **last data member**: members are destroyed in reverse order and the pool joins in its destructor, so anything declared after it is gone while queued work may still read it (`EngineLayout` test for `Engine::Impl`, ADR-0235). A mutex that a GUI-thread getter takes is never held across disk or network I/O; serialise writers with a second mutex instead (ADR-0235).
- **Single-threaded first, then parallelise where it pays.** Build each feature correct and simple on one thread (one worker task) first, with tests. Then profile, and parallelise only the hot spots where a measured win exists: index building, library sync fan-out, prefetch/decode-ahead, parser batches. Record the before/after numbers in `docs/PERFORMANCE.md`. Threads that exist for correctness from day one: the GUI thread (must never block), the real-time audio thread, and TaskPool for I/O. Every shared structure documents its locking rule in its class doc comment.

## QML (app/qml)

- Components are PascalCase files, one per file, under feature folders (`player/`, `pages/`, `lyrics/` …).
- Every colour, size, radius and duration comes from the `Theme` singleton. No literals in components (they would break user themes).
- No business logic in QML beyond view state. Call bridge methods.
- Give interactive items `Accessible.name`.

## Commits and branches

- Conventional Commits: `feat|fix|refactor|docs|test|build|chore|perf|security(scope): summary`. Scopes: `engine/core`, `engine/stream`, `app/ui`, `jam/server`, …
- One commit per finished and tested task. Branch `phase/NN-name`, merged to `main` at the milestone after the security pass (`docs/SECURITY.md`).
- `main` must always build and pass `ctest`.
