# Project Overview

This project aims to replace Windows 11 File Explorer and eventually evolve into a complete desktop environment for Linux.

# Project Conventions

## Architecture

- Maintain a platform-independent core, using abstraction and class hierarchies for platform-specific implementations.
- Follow established architectural patterns and coding conventions.
- Prioritize modularity, maintainability, extensibility, and code reuse.
- Avoid unnecessary complexity and dependencies.

## Error Handling

- Never fail silently. Log errors, exceptions, and relevant diagnostic information.
- Catch exceptions only where they can be meaningfully handled or recovered from.
- Propagate unhandled exceptions up the call stack, preserving their context and stack traces.
- Handle user-facing errors at the appropriate UI boundary, where an informative error dialog can be displayed.

## UI Controls and Widgets

- Follow the established class model and inheritance hierarchy of existing widgets.
- Reuse existing controls, styles, and shared functionality wherever possible.
- Maintain a consistent appearance and behavior, following the project's current design language.
- Follow the UX and dialog guidelines in `docs/design/` (e.g., `docs/design/dialogs.md`).
- Consider accessibility, responsiveness, and usability.

## Development Principles

- Address root causes rather than introducing temporary workarounds.
- Consider cross-platform compatibility when implementing or modifying functionality.
- Maintain a clear separation of concerns.

