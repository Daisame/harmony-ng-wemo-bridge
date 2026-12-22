/* wemod: shows each Harmony-NG activity to Alexa as a WeMo switch on the LAN.
 * Turn on starts the activity. Turn off powers off, only if that activity is the running one.
 * Single thread, no libraries. Talks to the Hub's own API on 127.0.0.1 (always admin there).
 * Prefix: if the file "prefix" (one line, beside the ports file) exists, its text goes in front of every
 * switch name, e.g. "lounge-" gives "lounge-Watch TV". It is read again at each refresh.
 * Test overrides (environment): WEMO_API_PORT, WEMO_PORT_BASE, WEMO_SSDP_PORT, WEMO_STATE, WEMO_IP */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define MAX_DEV 16
#define MAX_PENDING 64
#define REFRESH_MS 10000
#define GROUP "239.255.255.250"
#define BODY_MAX 131072

struct dev { char id[32], name[160], serial[20]; int port, fd; };
struct pending { long long due; struct sockaddr_in to; int dev; char st[48]; };

static struct dev devs[MAX_DEV];
static int ndev;
static struct pending pend[MAX_PENDING];
static int npend;
static int api_port = 8089, port_base = 12340, ssdp_port = 1900;
static const char *state_file = "/data/harmony/plugin-data/wemo-bridge/ports";
static char my_ip[INET_ADDRSTRLEN];
static char resp_buf[BODY_MAX];

static long long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void set_timeout(int fd, int sec) {
    struct timeval tv = { sec, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

static void send_all(int fd, const char *p, size_t n) {
    while (n > 0) {
        ssize_t w = send(fd, p, n, 0);
        if (w <= 0) return;
        p += w; n -= (size_t)w;
    }
}

/* ---- Hub API ---- */

/* Returns the response body (in resp_buf) on HTTP 200, else NULL. */
static char *api(const char *method, const char *path, const char *body) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return NULL;
    set_timeout(fd, 3);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(api_port) };
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) { close(fd); return NULL; }
    char req[512];
    int n = snprintf(req, sizeof(req),
                     "%s %s HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n"
                     "Content-Type: application/json\r\nContent-Length: %zu\r\n\r\n%s",
                     method, path, body ? strlen(body) : 0, body ? body : "");
    send_all(fd, req, (size_t)n);
    size_t len = 0;
    ssize_t r;
    while (len < sizeof(resp_buf) - 1 && (r = recv(fd, resp_buf + len, sizeof(resp_buf) - 1 - len, 0)) > 0)
        len += (size_t)r;
    close(fd);
    resp_buf[len] = 0;
    if (strncmp(resp_buf, "HTTP/1.", 7) != 0 || strncmp(resp_buf + 8, " 200", 4) != 0) return NULL;
    char *b = strstr(resp_buf, "\r\n\r\n");
    return b ? b + 4 : NULL;
}

/* ---- minimal JSON reading ---- */

static const char *ws(const char *p) {
    while (*p && isspace((unsigned char)*p)) p++;
    return p;
}

/* p is at an opening quote; copies the text (out may be NULL), returns past the closing quote */
static const char *jstr(const char *p, char *out, size_t cap) {
    size_t n = 0;
    if (*p != '"') return NULL;
    for (p++; *p && *p != '"'; p++) {
        char enc[3];
        int k = 1;
        enc[0] = *p;
        if (*p == '\\' && p[1]) {
            enc[0] = *++p;
            if (enc[0] == 'n' || enc[0] == 't' || enc[0] == 'r') enc[0] = ' ';
            else if (enc[0] == 'u' && strlen(p) > 4) {
                unsigned u = 0;
                sscanf(p + 1, "%4x", &u);
                p += 4;
                if (u < 0x80) enc[0] = (char)u;
                else if (u < 0x800) {
                    enc[0] = (char)(0xC0 | (u >> 6));
                    enc[1] = (char)(0x80 | (u & 0x3F));
                    k = 2;
                } else {
                    enc[0] = (char)(0xE0 | (u >> 12));
                    enc[1] = (char)(0x80 | ((u >> 6) & 0x3F));
                    enc[2] = (char)(0x80 | (u & 0x3F));
                    k = 3;
                }
            }
        }
        if (out && n + (size_t)k < cap) { memcpy(out + n, enc, (size_t)k); n += (size_t)k; }
    }
    if (out && cap) out[n] = 0;
    return *p == '"' ? p + 1 : NULL;
}

static const char *jskip(const char *p) {
    p = ws(p);
    if (*p == '"') return jstr(p, NULL, 0);
    if (*p == '{' || *p == '[') {
        int depth = 0;
        while (*p) {
            if (*p == '"') { p = jstr(p, NULL, 0); if (!p) return NULL; continue; }
            if (*p == '{' || *p == '[') depth++;
            else if (*p == '}' || *p == ']') { if (--depth == 0) return p + 1; }
            p++;
        }
        return NULL;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']') p++;
    return p;
}

/* p is at '{'; returns a pointer to the value of a direct member, or NULL */
static const char *jmember(const char *p, const char *key) {
    p = ws(p);
    if (*p != '{') return NULL;
    p = ws(p + 1);
    while (*p == '"') {
        char k[48];
        p = jstr(p, k, sizeof(k));
        if (!p) return NULL;
        p = ws(p);
        if (*p != ':') return NULL;
        p = ws(p + 1);
        if (strcmp(k, key) == 0) return p;
        p = jskip(p);
        if (!p) return NULL;
        p = ws(p);
        if (*p == ',') p = ws(p + 1);
    }
    return NULL;
}

static int jtext(const char *obj, const char *key, char *out, size_t cap) {
    const char *v = jmember(obj, key);
    if (!v) return 0;
    if (*v == '"') return jstr(v, out, cap) != NULL;
    size_t n = 0;
    while (*v && (isdigit((unsigned char)*v) || *v == '-') && n + 1 < cap) out[n++] = *v++;
    out[n] = 0;
    return n > 0;
}

/* ---- name prefix: set per Hub, so two Hubs on one Echo account stay apart ---- */

static char prefix[33];

/* Reads the first line of "prefix" next to the ports file: at most 32 printable characters,
 * none of which is a quote, angle bracket or ampersand. A missing or empty file means no prefix. */
static void load_prefix(void) {
    char path[512], line[128] = "";
    const char *slash = strrchr(state_file, '/');
    snprintf(path, sizeof(path), "%.*s/prefix", slash ? (int)(slash - state_file) : 0, state_file);
    if (!slash) snprintf(path, sizeof(path), "prefix");
    FILE *f = fopen(path, "r");
    prefix[0] = 0;
    if (!f) return;
    if (fgets(line, sizeof(line), f)) {
        size_t n = 0;
        for (const char *c = line; *c && *c != '\n' && *c != '\r' && n < sizeof(prefix) - 1; c++)
            if ((unsigned char)*c >= 32 && (unsigned char)*c < 127 && !strchr("\"<>&\\", *c)) prefix[n++] = *c;
        prefix[n] = 0;
    }
    fclose(f);
}

/* Reads the activity list. Returns the count, or -1 if the Hub could not be read. */
static int read_activities(struct dev *out) {
    char *body = api("GET", "/api/activities", NULL);
    if (!body) return -1;
    const char *a = jmember(body, "activities");
    if (!a || *a != '[') return -1;
    int n = 0;
    load_prefix();
    const char *p = ws(a + 1);
    while (*p == '{' && n < MAX_DEV) {
        struct dev d;
        char raw[96];
        memset(&d, 0, sizeof(d));
        d.fd = -1;
        if (jtext(p, "id", d.id, sizeof(d.id)) && jtext(p, "name", raw, sizeof(raw)) &&
            raw[0] && strcmp(d.id, "-1") != 0 && !strpbrk(d.id, "\"\\ ")) {
            snprintf(d.name, sizeof(d.name), "%s%s", prefix, raw);
            out[n++] = d;
        }
        p = jskip(p);
        if (!p) return -1;
        p = ws(p);
        if (*p == ',') p = ws(p + 1);
    }
    return n;
}

/* The Hub counts an activity as running only some seconds after it is asked to start or stop,
 * and the Echo asks for the state at once. So while the Hub is switching, answer with what was
 * last asked for. wanted is an activity id, or "-1" for off. */
static char wanted[32];
static long long wanted_at;
#define SETTLE_MS 5000          /* always trust the request this long */
#define SWITCH_MAX_MS 120000    /* and this long at most while the Hub says it is busy */

static void want(const char *id) {
    snprintf(wanted, sizeof(wanted), "%s", id);
    wanted_at = now_ms();
}

/* 1 on, 0 off, -1 the Hub could not be read */
static int running(const char *id) {
    char *body = api("GET", "/api/activity", NULL);
    char cur[32];
    if (!body || !jtext(body, "activity", cur, sizeof(cur))) return -1;
    if (wanted[0]) {
        const char *busy = jmember(body, "busy"), *queued = jmember(body, "queued");
        int switching = (busy && !strncmp(busy, "true", 4)) || (queued && *queued == '"');
        long long age = now_ms() - wanted_at;
        if (age < SETTLE_MS || (switching && age < SWITCH_MAX_MS)) return strcmp(wanted, id) == 0;
        wanted[0] = 0;
    }
    return strcmp(cur, id) == 0;
}

/* ---- ports: an activity keeps its port, because Alexa remembers address and port ---- */

/* The saved port of an activity; a new activity gets the lowest free one, which is saved. */
static int port_for(const char *id) {
    char used[256] = {0};
    char k[32];
    int p;
    FILE *f = fopen(state_file, "r");
    if (f) {
        while (fscanf(f, "%31s %d", k, &p) == 2) {
            if (strcmp(k, id) == 0) { fclose(f); return p; }
            if (p >= port_base && p < port_base + 256) used[p - port_base] = 1;
        }
        fclose(f);
    }
    for (int i = 0; i < ndev; i++)
        if (devs[i].port >= port_base && devs[i].port < port_base + 256) used[devs[i].port - port_base] = 1;
    for (int i = 0; i < 256; i++)
        if (!used[i]) {
            f = fopen(state_file, "a");
            if (f) { fprintf(f, "%s %d\n", id, port_base + i); fclose(f); }
            return port_base + i;
        }
    return 0;
}

static int listen_on(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port) };
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(fd, 8) < 0) { close(fd); return -1; }
    return fd;
}

static unsigned fnv(const char *s, unsigned h) {
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    return h;
}

static void refresh(const char *hub_id) {
    struct dev next[MAX_DEV];
    int n = read_activities(next);
    if (n < 0) return;                       /* keep what we have */
    int same = n == ndev;
    for (int i = 0; same && i < n; i++)
        same = !strcmp(next[i].id, devs[i].id) && !strcmp(next[i].name, devs[i].name) && devs[i].fd >= 0;
    if (same) return;
    for (int i = 0; i < ndev; i++)
        if (devs[i].fd >= 0) close(devs[i].fd);
    ndev = 0;
    npend = 0;
    for (int i = 0; i < n; i++) {
        struct dev d = next[i];
        d.port = port_for(d.id);
        snprintf(d.serial, sizeof(d.serial), "%08x%06x", fnv(d.id, fnv(hub_id, 2166136261u)),
                 fnv(d.id, 2166136261u) & 0xffffffu);
        d.fd = d.port ? listen_on(d.port) : -1;
        if (d.fd < 0) printf("cannot listen for \"%s\" on port %d\n", d.name, d.port);
        else printf("switch \"%s\" (activity %s) on port %d\n", d.name, d.id, d.port);
        devs[ndev++] = d;
    }
}

/* ---- WeMo HTTP ---- */

static void reply_xml(int fd, const char *xml) {
    char head[256];
    int n = snprintf(head, sizeof(head),
                     "HTTP/1.1 200 OK\r\nCONTENT-LENGTH: %zu\r\nCONTENT-TYPE: text/xml\r\n"
                     "SERVER: Unspecified, UPnP/1.0, Unspecified\r\nCONNECTION: close\r\n\r\n", strlen(xml));
    send_all(fd, head, (size_t)n);
    send_all(fd, xml, strlen(xml));
}

static void escape(const char *in, char *out, size_t cap) {
    size_t n = 0;
    for (; *in && n + 7 < cap; in++) {
        const char *r = *in == '&' ? "&amp;" : *in == '<' ? "&lt;" : *in == '>' ? "&gt;" : NULL;
        if (r) { strcpy(out + n, r); n += strlen(r); }
        else out[n++] = *in;
    }
    out[n] = 0;
}

static void soap(int fd, const char *verb, const char *what, const char *val) {
    char x[1200];
    snprintf(x, sizeof(x),
             "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
             "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body>"
             "<u:%s%sResponse xmlns:u=\"urn:Belkin:service:basicevent:1\"><%s>%s</%s>"
             "</u:%s%sResponse></s:Body></s:Envelope>", verb, what, what, val, what, verb, what);
    reply_xml(fd, x);
}

#define ARG(name, dir) "<argumentList><argument><retval/><name>" name "</name><relatedStateVariable>" name \
                       "</relatedStateVariable><direction>" dir "</direction></argument></argumentList>"

static void serve(const struct dev *d) {
    int fd = accept(d->fd, NULL, NULL);
    if (fd < 0) return;
    set_timeout(fd, 2);
    char buf[4096];
    size_t len = 0;
    while (len < sizeof(buf) - 1) {          /* headers, then Content-Length bytes */
        ssize_t r = recv(fd, buf + len, sizeof(buf) - 1 - len, 0);
        if (r <= 0) break;
        len += (size_t)r;
        buf[len] = 0;
        char *end = strstr(buf, "\r\n\r\n");
        if (end) {
            char *cl = strcasestr(buf, "content-length:");
            size_t want = cl && cl < end ? (size_t)strtoul(cl + 15, NULL, 10) : 0;
            if (len >= (size_t)(end + 4 - buf) + want) break;
        }
    }
    buf[len] = 0;

    char name[600], x[2048];
    escape(d->name, name, sizeof(name));
    if (!strncmp(buf, "GET /setup.xml", 14)) {
        snprintf(x, sizeof(x),
                 "<?xml version=\"1.0\"?><root><specVersion><major>1</major><minor>0</minor></specVersion><device>"
                 "<deviceType>urn:Belkin:device:controllee:1</deviceType><friendlyName>%s</friendlyName>"
                 "<manufacturer>Belkin International Inc.</manufacturer><modelName>Emulated Socket</modelName>"
                 "<modelNumber>3.1415</modelNumber><serialNumber>%s</serialNumber><UDN>uuid:Socket-1_0-%s</UDN>"
                 "<serviceList><service><serviceType>urn:Belkin:service:basicevent:1</serviceType>"
                 "<serviceId>urn:Belkin:serviceId:basicevent1</serviceId><controlURL>/upnp/control/basicevent1</controlURL>"
                 "<eventSubURL>/upnp/event/basicevent1</eventSubURL><SCPDURL>/eventservice.xml</SCPDURL></service>"
                 "</serviceList></device></root>", name, d->serial, d->serial);
        reply_xml(fd, x);
    } else if (strstr(buf, "/eventservice.xml") && !strncmp(buf, "GET ", 4)) {
        reply_xml(fd, "<scpd xmlns=\"urn:Belkin:service-1-0\"><actionList>"
                      "<action><name>SetBinaryState</name>" ARG("BinaryState", "in") "</action>"
                      "<action><name>GetBinaryState</name>" ARG("BinaryState", "out") "</action>"
                      "</actionList><serviceStateTable><stateVariable sendEvents=\"yes\"><name>BinaryState</name>"
                      "<dataType>Boolean</dataType><defaultValue>0</defaultValue></stateVariable>"
                      "</serviceStateTable></scpd>");
    } else if (!strncmp(buf, "POST /upnp/control/basicevent1", 30)) {
        if (strcasestr(buf, "#GetBinaryState")) {
            int on = running(d->id);
            if (on >= 0) soap(fd, "Get", "BinaryState", on ? "1" : "0");
        } else if (strcasestr(buf, "#SetBinaryState")) {
            if (strstr(buf, "<BinaryState>1</BinaryState>")) {
                char body[64];
                snprintf(body, sizeof(body), "{\"activity\":\"%s\"}", d->id);
                int ok = api("POST", "/api/activity-start", body) != NULL;
                printf("on  \"%s\": %s\n", d->name, ok ? "started" : "Hub refused");
                if (ok) want(d->id);
                if (ok) soap(fd, "Set", "BinaryState", "1");
            } else if (strstr(buf, "<BinaryState>0</BinaryState>")) {
                int on = running(d->id);
                int ok = on == 0 || (on == 1 && api("POST", "/api/poweroff", "{}") != NULL);
                printf("off \"%s\": %s\n", d->name, !ok ? "Hub refused" : on ? "powered off" : "was not running");
                if (ok && on) want("-1");
                if (ok) soap(fd, "Set", "BinaryState", "0");
            }
        } else if (strcasestr(buf, "#GetFriendlyName")) {
            soap(fd, "Get", "FriendlyName", name);
        }
    }
    close(fd);
}

/* ---- SSDP discovery ---- */

static int ssdp_open(void) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0), one = 1;
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(ssdp_port) };
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0) { close(fd); return -1; }
    return fd;
}

/* The first interface that is up and not loopback. Asked from the kernel: the Hub's API
 * answers 127.0.0.1 as its address when it is asked over 127.0.0.1. */
static int lan_ip(int fd, char *out, size_t cap) {
    struct ifreq list[16];
    struct ifconf c = { .ifc_len = sizeof(list) };
    c.ifc_req = list;
    if (ioctl(fd, SIOCGIFCONF, &c) < 0) return 0;
    for (int i = 0; i < (int)(c.ifc_len / sizeof(list[0])); i++) {
        struct in_addr a = ((struct sockaddr_in *)&list[i].ifr_addr)->sin_addr;
        struct ifreq f = list[i];
        if (ioctl(fd, SIOCGIFFLAGS, &f) < 0 || !(f.ifr_flags & IFF_UP) || (f.ifr_flags & IFF_LOOPBACK)) continue;
        return inet_ntop(AF_INET, &a, out, cap) != NULL;
    }
    return 0;
}

static void ssdp_join(int fd) {
    struct ip_mreq m;
    m.imr_multiaddr.s_addr = inet_addr(GROUP);
    m.imr_interface.s_addr = inet_addr(my_ip);
    static int join_failed;              /* log a failure once, not every refresh */
    int bad = setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof(m)) < 0 && errno != EADDRINUSE;
    if (bad && !join_failed) perror("join multicast group");
    join_failed = bad;
}

static void ssdp_read(int fd) {
    static const char *targets[] = { "urn:Belkin:device:**", "urn:Belkin:service:basicevent:1",
                                     "upnp:rootdevice", "ssdp:all" };
    char buf[1536];
    struct sockaddr_in from;
    socklen_t fl = sizeof(from);
    ssize_t n = recvfrom(fd, buf, sizeof(buf) - 1, 0, (struct sockaddr *)&from, &fl);
    if (n <= 0) return;
    buf[n] = 0;
    if (strncmp(buf, "M-SEARCH", 8) || !strcasestr(buf, "\"ssdp:discover\"")) return;
    char *st = strcasestr(buf, "\nST:");
    if (!st) return;
    st += 4;
    while (*st == ' ') st++;
    const char *hit = NULL;
    for (int i = 0; i < 4; i++)
        if (!strncasecmp(st, targets[i], strlen(targets[i]))) hit = targets[i];
    if (!hit) return;
    char *mx = strcasestr(buf, "\nMX:");
    int spread = mx ? atoi(mx + 4) * 1000 : 0;
    if (spread > 3000 || spread < 0) spread = 3000;
    for (int i = 0; i < ndev && npend < MAX_PENDING; i++) {
        if (devs[i].fd < 0) continue;
        struct pending *p = &pend[npend++];
        p->due = now_ms() + (spread ? rand() % spread : 0);
        p->to = from;
        p->dev = i;
        snprintf(p->st, sizeof(p->st), "%s", hit);
    }
}

static void ssdp_flush(int fd) {
    long long t = now_ms();
    for (int i = 0; i < npend; ) {
        if (pend[i].due > t) { i++; continue; }
        const struct dev *d = &devs[pend[i].dev];
        char r[768];
        int n = snprintf(r, sizeof(r),
                         "HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age=86400\r\nEXT:\r\n"
                         "LOCATION: http://%s:%d/setup.xml\r\nOPT: \"http://schemas.upnp.org/upnp/1/0/\"; ns=01\r\n"
                         "01-NLS: %s\r\nSERVER: Unspecified, UPnP/1.0, Unspecified\r\nST: %s\r\n"
                         "USN: uuid:Socket-1_0-%s::%s\r\n\r\n",
                         my_ip, d->port, d->serial, pend[i].st, d->serial, pend[i].st);
        sendto(fd, r, (size_t)n, 0, (struct sockaddr *)&pend[i].to, sizeof(pend[i].to));
        pend[i] = pend[--npend];
    }
}

static int env_int(const char *k, int dflt) {
    const char *v = getenv(k);
    return v && atoi(v) > 0 ? atoi(v) : dflt;
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);
    api_port = env_int("WEMO_API_PORT", api_port);
    port_base = env_int("WEMO_PORT_BASE", port_base);
    ssdp_port = env_int("WEMO_SSDP_PORT", ssdp_port);
    if (getenv("WEMO_STATE")) state_file = getenv("WEMO_STATE");
    else {
        mkdir("/data/harmony/plugin-data", 0755);
        mkdir("/data/harmony/plugin-data/wemo-bridge", 0755);
    }
    srand((unsigned)time(NULL) ^ (unsigned)getpid());

    int sfd = ssdp_open();
    if (sfd < 0) { perror("SSDP socket"); return 1; }

    char hub_id[64] = "";
    long long next = 0;
    for (;;) {
        if (now_ms() >= next) {
            char *b = api("GET", "/api/status", NULL);
            char ip[INET_ADDRSTRLEN] = "";
            if (b) jtext(b, "hub_id", hub_id, sizeof(hub_id));
            if (getenv("WEMO_IP")) snprintf(ip, sizeof(ip), "%s", getenv("WEMO_IP"));
            else lan_ip(sfd, ip, sizeof(ip));
            if (ip[0] && strcmp(ip, my_ip)) {
                snprintf(my_ip, sizeof(my_ip), "%s", ip);
                printf("LAN address %s\n", my_ip);
            }
            if (my_ip[0]) {
                ssdp_join(sfd);              /* again each time: a no-op unless it was lost */
                refresh(hub_id);
            }
            next = now_ms() + (my_ip[0] ? REFRESH_MS : 2000);
        }

        struct pollfd p[MAX_DEV + 1];
        p[0].fd = sfd;
        p[0].events = POLLIN;
        p[0].revents = 0;
        for (int i = 0; i < ndev; i++) { p[i + 1].fd = devs[i].fd; p[i + 1].events = POLLIN; p[i + 1].revents = 0; }
        long long wake = next;
        for (int i = 0; i < npend; i++)
            if (pend[i].due < wake) wake = pend[i].due;
        long long wait = wake - now_ms();
        if (poll(p, (nfds_t)ndev + 1, wait > 0 ? (int)wait : 0) > 0) {
            if (p[0].revents & POLLIN) ssdp_read(sfd);
            for (int i = 0; i < ndev; i++)
                if (p[i + 1].revents & POLLIN) serve(&devs[i]);
        }
        ssdp_flush(sfd);
    }
}
