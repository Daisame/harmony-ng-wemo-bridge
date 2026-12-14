#!/usr/bin/env python3
"""Read-only: ask the LAN for WeMo switches as an Echo does; show what the given Hub answers.
Usage: probe.py <hub-ip> [<this-computer-ip>]  (the second one picks the network card the question leaves from)"""
import re, socket, sys, urllib.request

hub = sys.argv[1]
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton(sys.argv[2] if len(sys.argv) > 2 else "0.0.0.0"))
s.settimeout(4)
s.sendto(b'M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: "ssdp:discover"\r\nMX: 2\r\n'
         b'ST: urn:Belkin:device:**\r\n\r\n', ("239.255.255.250", 1900))
urls = set()
try:
    while True:
        data, addr = s.recvfrom(2048)
        if addr[0] == hub:
            urls.add(re.search(r"LOCATION: (\S+)", data.decode()).group(1))
except socket.timeout:
    pass
print(f"{len(urls)} switch(es) announced by {hub}")
for u in sorted(urls):
    x = urllib.request.urlopen(u, timeout=5).read().decode()
    print(" ", u, "->", re.search(r"<friendlyName>(.*?)</friendlyName>", x).group(1))
