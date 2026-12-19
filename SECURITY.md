# Security and safety

## Report a problem
Write to **info@ecoframes.gr**, or use "Report a vulnerability" on GitHub. Say which version, what you saw and how to
repeat it. We aim to answer within 7 days. Please give us time to fix a problem before you publish it.

## Know this before you connect the hub to a network
The firmware is under development and was made for a closed network at a venue.

- **Changes over the network need a PIN** of 6 to 12 digits. Set it in `control.ini` on the microSD card
  ([storage](docs/storage.md), [control API](docs/control-api.md#authentication)). Without a PIN the network can read the
  hub's state and log, but change nothing. The touchscreen and the laptop's USB cable need no PIN.
- **`CONFIG_HUB_CTL_LAN_OPEN=y` switches the PIN off:** then anyone on the same network can change the show and read every
  profile. It is off by default. Use it only on a network where you trust everyone.
- **Nothing is encrypted:** HTTP, the smartphone streams and their announcements are plain. A PIN sent over HTTP can be read
  by others on the same network.
- **Do not connect the hub to the internet** and do not forward its ports.
- Auracast broadcasts are public unless the profile sets a broadcast code.
- The firmware does not use secure boot or flash encryption.

## Safety
The boards are release candidates, not yet delivered, not certified. Do not use this firmware where a fault can hurt
someone: it is not an alarm or an evacuation system.
