# wemo-bridge

A plugin for [Harmony-NG](https://github.com/Harmony-NG/harmony-ng) that shows each Hub activity to an
Amazon Echo as a WeMo switch on your local network. Say "Alexa, turn on Watch TV", or put the switch in
an Alexa routine. No Home Assistant, no Alexa skill, no cloud service of your own: the Echo's built-in
smart home hub finds the switches and calls them on your LAN. (Alexa's speech recognition still runs in
Amazon's cloud; only the control leg is local.)

- **On** starts the activity. **Off** powers everything off, but only if that activity is the one
  running; for another activity, off does nothing. So one routine can both start and, by turning the same
  switch off, stop an activity, and a routine that turns off all your switches works as "everything off".
- **Discovery:** SSDP on UDP 1900. One HTTP port per activity, from 12340 (an activity keeps its port;
  Alexa remembers address and port, so the switches stay put after a restart).
- **Names:** the switch is named like the activity. Optional name prefix: put one line in
  `/data/harmony/plugin-data/wemo-bridge/prefix` (for example `lounge-`) and every switch is named
  `lounge-<activity>`. Up to 32 characters, no quote, angle bracket, ampersand or backslash; it is read
  again every 10 seconds; no file means no prefix. It keeps two Hubs on one Echo account apart.
- It talks to the Hub's API on `127.0.0.1`, so it holds no password or token. The one file it writes is a
  small port list in the plugin's data folder, only when it meets a new activity.
- **Anyone on the same network can use the switches: WeMo has no authentication.** Keep the Hub off
  networks you do not trust.

## Install

Upload `wemo-bridge-<version>.tar.gz` on the Hub's **Plugins** page (the Hub needs authentication turned
on to accept an upload). Then ask Alexa to discover devices. Each activity appears as a switch.

If the Echo finds nothing, check that the Hub and the Echo are on the same subnet and that your access
point passes multicast and broadcast between wired and Wi-Fi devices (some stop doing it after a long
uptime; restarting the access point fixed it for the author).

## Tested

Harmony Hub with Harmony-NG 3.0.0 (Linux 2.6.31, MIPS) and an Echo (4th gen) acting as the smart home
hub: discovery, on and off from voice and from routines, an activity that is still starting (the Echo
asks for the state at once; the plugin answers with the state last asked for until the Hub settles),
restart of the Hub (no rediscovery). **Not tested** on Harmony-NG 4.x (the binary is static, built with
the `v4` toolchain of the Harmony-NG plugins repository), with the `v4-time64` build, or with other Echo
models. An Echo needs its built-in smart home hub; the older cylindrical Echo Plus has one too.

Matter would be the modern route and needs IPv6 on the Hub (Harmony-NG 4.x); this plugin uses the older
WeMo protocol, which needs neither IPv6 nor a kernel update and works on 3.x. Whether Amazon keeps
supporting WeMo discovery on future Echo software is outside our control.

## Build and test

`./build.sh` runs the tests on this machine (with address and undefined-behaviour checks), then builds
`dist/wemo-bridge-<version>.tar.gz` for the Hub. It needs the Bootlin toolchain
`mips32--uclibc--stable-2017.05` unpacked in `toolchain/` (checksum in `build.sh`). The tests start the
plugin against a pretend Hub API and talk to it the way an Echo does.
`test/probe.py <hub-ip> [<this-computer-ip>]` asks the network for the switches the way an Echo does and
prints what the given Hub answers (the second argument picks the network card the question leaves from).

## License

MIT, see `LICENSE`.
