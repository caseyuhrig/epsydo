# Dialog Conventions

Theme-independent UX guidelines for confirmation and modal dialogs in `epsydo`.

## Confirmation Dialogs

Confirmation dialogs must clearly communicate the action and its consequences.

![Non-destructive removal dialog reference](images/dialog-non-destructive-removal.png)

*Figure 1 — Non-destructive removal dialog (illustrative reference).*

### Design Rules

- **Neutral buttons for non-destructive actions:** Buttons MUST use neutral backgrounds for non-destructive actions (such as removing a shortcut, unpinning a sidebar link, or clearing a filter).
- **Red buttons only for destructive data operations:** Red buttons MUST be reserved for destructive operations that delete or overwrite actual user data (e.g., deleting files or folders).
- **Safe default keyboard focus:** `Cancel` SHOULD receive default keyboard focus when confirming deletion or removal, so an accidental `Enter` or rapid click cannot confirm unexpectedly.
- **Action-specific labels:** Button labels MUST describe the action being performed (e.g., `Remove`, `Delete`, `Rename`, `Scan`) rather than generic `OK` / `Yes`.
- **Distinguish references from data:** Removing references (links, pins, favorites, shortcuts) MUST be distinguished from deleting actual files or folders, both in copy (`Remove` vs `Delete`) and in button styling (neutral vs red).

### Button Semantics

| Label | Button Style | Meaning |
| --- | --- | --- |
| **Remove** (and other non-destructive actions) | Neutral (`ModalConfirmStyle::Neutral`, default) | Non-destructive removal or standard confirmation |
| **Delete** | Danger / Red (`ModalConfirmStyle::Tone` with `ModalTone::Danger`, opt-in exception) | Destructive data operation (recycling or permanently deleting files/folders) |

### Keyboard Focus & Navigation

- When `ModalDefaultButton::Cancel` is set, **Cancel** receives initial keyboard focus with a clear focus border, and pressing `Enter` or `Space` cancels the dialog.
- `Tab`, `Left`, and `Right` move keyboard focus between `Cancel` and the action button.
- `Escape` always dismisses/cancels the dialog.
