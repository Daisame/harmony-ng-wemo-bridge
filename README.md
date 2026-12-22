# wemo-bridge

A plugin for [Harmony-NG](https://github.com/iranl/harmony-ng) that shows each Hub activity to Amazon Echo
as a WeMo switch on the local network. No Home Assistant, skill or server is needed.

- "Turn on <activity>" starts it. "Turn off <activity>" powers off, only if that activity is the running one.
- Discovery: SSDP on UDP 1900. One HTTP port per activity, from 12340; an activity keeps its port.
- Optional name prefix: put one line in `/data/harmony/plugin-data/wemo-bridge/prefix` (for example `lounge-`) and every switch is named `lounge-<activity>`. Up to 32 characters, no quotes, angle brackets, ampersand or backslash; read again every 10 seconds; no file means no prefix. It keeps two Hubs on one Echo apart.
- Talks to the Hub's API on 127.0.0.1, so it holds no password or token.
- Anyone on the same network can use the switches: WeMo has no authentication.

Build and test: `./build.sh`. Install: upload the archive in `dist/` on the Hub's Plugins page
(the Hub requires authentication to be on).

Tried on Harmony-NG 3.0.0 with an Echo (4th gen). `test/probe.py <hub-ip>` asks the network for the
switches the way an Echo does (give the address of this computer as a second argument to pick the network card the question leaves from).
