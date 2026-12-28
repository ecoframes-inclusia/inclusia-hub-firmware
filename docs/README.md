# Documents

| File | What |
|---|---|
| [control-api.md](control-api.md) | the hub's control API: HTTP with JSON on the network, one line per message on the USB serial cable |
| [show-profile.md](show-profile.md) | the show profile: an INI file that says which film version goes to which channel, broadcast and smartphone stream |
| [multicast.md](multicast.md) | the smartphone streams: RTP, SDP and SAP, direct copies, captions, stereo, reports from smartphones |
| [link-protocol.md](link-protocol.md) | the control link between the hub, the transmitters and the panel |
| [storage.md](storage.md) | the hub's microSD card: folders, settings files, journal |
| [hardware/wiring.md](hardware/wiring.md) | how to wire the boards of the Inclusia Hub development prototype |

## How to read them
The documents and the code comments were written during development, for the people who worked on it. So you will meet:

- **ADR-nnnn:** a decision record. These are not published yet; the text beside the number says what was decided.
- **Names of files that are not here:** for example `docs/ui.md`, `docs/p4-enc.md`, runbooks and `api_sim` (a simulator
  of the control API).
- **Short names** such as `p4-mcast`, `p4-ctl`, `screen` or `hubctl`: the parts of the project, each with its own area of the code.
- **"the bench", "the kit":** our test table with the boards of the Inclusia Hub development prototype, and a set of such boards. Dates are the days of a test or a change.
- **Headsets, earbuds, hearing aids, cochlear implants, braille displays:** what the system is designed for. It was used so far with smartphones
  over Wi-Fi and one Auracast speaker.
- **Commit ids and branch names:** they belong to the development repository and lead nowhere here.

A feature that is "off by default" or "bench only" is still in development.
