# G30 post-sign diagnostic 003

- Exact 002 clone; only proof bindings changed.
- Default behavior is CLOSED.
- Uses the same external root-gate schema.
- At most four read-only calls, in order: XML first, PID, foreground, IME.
- No later calls if a password field or foreign sensitive UI is found.
- No input, export, signing, or SSH actions.
- This directory does not provide actual authorization.
