# Contributing

Thank you for helping. EcoFrames non-profit organisation runs this project for accessible film screenings. It is under
development, so please read the note at the top of the [README](README.md) first.

- **Questions, bugs, ideas:** open an issue. Name the project (for example `fw-p4-hub`), the variants you built, the
  board and its chip revision, and add the log.
- **Changes:** open a pull request with one topic. Run `python tools/test_host.py` first and say which firmware you built.
- **Security problems:** not in a public issue; see [SECURITY.md](SECURITY.md).

## Rules
- English in code, comments and documents.
- C follows `.clang-format`; warnings are errors. Logic that needs no hardware goes into plain C with a host test.
- Audio code: memory is allocated at start-up, nothing writes to flash during a show, Bluetooth callbacks only post a message.
- Interfaces in `docs/` grow by additions; a change that breaks old devices needs a discussion first.
- New source files start with the two SPDX lines (copy them from a file beside it).
- No files you may not share: film clips, voices, music, datasheets, keys, passwords. No personal data.

## Licence of your contribution
You keep your copyright. Your contribution comes under the licence of the files you change (code Apache-2.0, documents
CC BY-SA 4.0), and you confirm the [Developer Certificate of Origin 1.1](https://developercertificate.org/) with a
sign-off in each commit:

```
git commit -s -m "router: fix the gain of a pair"
```

This adds the line `Signed-off-by: Your Name <you@example.org>`.

Be kind: [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md).
