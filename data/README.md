# Data

This directory holds **sanitised** CAN traces and signal definitions used by the
replay tool and the demo.

Rules for anything committed here (the repository is public):

- Only data recorded by the author on their own vehicle, or data from openly
  licensed sources (state the source and licence next to the file).
- Remove VINs, GPS positions and any personally identifiable information.
- **No OEM firmware, ECU memory dumps or proprietary DBC files.** These are
  third-party intellectual property and must never be committed. Keep raw
  material in `data/private/` (git-ignored).
