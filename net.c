/* net.c — networking (Edition 8 V1); see net.h.

   Layers, bottom up:
     Ethernet  frames between cards on the same network (e1000.c sends
               and receives them);
     ARP       "who has IP address x?": finds the card (MAC address) for
               an address on our network; answers kept in a small cache;
     IPv4      packets between any two addresses on the internet; ones for
               elsewhere go to the router;
     ICMP      ping: "echo request" out, "echo reply" back;
     UDP/DHCP  just enough UDP for DHCP, which gives us an address, the
               router's and the name server's when we start;
     TCP       (Ed8 V3) connections out (never in): pieces numbered,
               acknowledged and sent again if lost; 'fetch' uses them for
               web pages, and programs through system calls;
     DNS       (Ed8 V2) names to addresses: "example.com" -> 93.184.215.14,
               asked of the name server over UDP, remembered for as long
               as the answer says.

   The firewall: an incoming packet is only let in if it answers something
   we asked for (a reply to our ping, a DHCP answer to our request, a DNS
   answer from the server we asked, to the port we asked from, with our
   question's random number, ARP addressed to us). Everything else is dropped and counted ('firewall').
   A protected thread, "network", looks at the card 100 times a second. */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "net.h"
#include "e1000.h"
#include "console.h"
#include "string.h"
#include "thread.h"
#include "timer.h"
#include "keyboard.h"
#include "security.h"
#include "hardening.h"
#include "pmm.h"
#include "fs.h"

/* ---------- Byte order (the network's is big-endian) ---------- */
static uint16_t be16(uint16_t v) { return (uint16_t)(v << 8 | v >> 8); }
static uint32_t be32(uint32_t v) { return v << 24 | (v & 0xFF00) << 8 | (v >> 8 & 0xFF00) | v >> 24; }

/* ---------- Packet layouts ---------- */
struct eth  { uint8_t dst[6], src[6]; uint16_t type; } __attribute__((packed));
struct arp  { uint16_t htype, ptype; uint8_t hlen, plen; uint16_t oper; uint8_t sha[6]; uint32_t spa; uint8_t tha[6]; uint32_t tpa; } __attribute__((packed));
struct ipv4 { uint8_t ver_ihl, tos; uint16_t len, id, frag; uint8_t ttl, proto; uint16_t csum; uint32_t src, dst; } __attribute__((packed));
struct icmp { uint8_t type, code; uint16_t csum, id, seq; } __attribute__((packed));
struct udp  { uint16_t sport, dport, len, csum; } __attribute__((packed));
struct dhcp {
    uint8_t op, htype, hlen, hops; uint32_t xid; uint16_t secs, flags;
    uint32_t ciaddr, yiaddr, siaddr, giaddr; uint8_t chaddr[16], sname[64], file[128];
    uint32_t magic; uint8_t options[312];
} __attribute__((packed));

#define ETH_IP  0x0800
#define ETH_ARP 0x0806
#define PROTO_ICMP 1
#define PROTO_TCP  6
#define PROTO_UDP  17

/* ---------- Our settings (host byte order) ---------- */
static bool    have_card;
static uint8_t my_mac[6];
static volatile uint32_t my_ip, my_mask, my_gw, my_dns, dhcp_server, lease;
static volatile bool configured;
static uint32_t lease_at;                      /* tick the lease began */

/* Counters */
static uint32_t frames_in, frames_out, bytes_in, bytes_out;
static uint32_t dropped, dropped_icmp, dropped_udp, dropped_tcp, dropped_other;
#define DROPLOG 12
static struct { uint32_t tick, src; uint8_t proto; uint16_t port; } droplog[DROPLOG];
static int droplog_next, droplog_count;

static void ip_text(uint32_t ip, char *out) {   /* "192.168.64.5" */
    size_t n = 0;
    for (int i = 3; i >= 0; i--) {
        uint32_t b = ip >> (8 * i) & 0xFF;
        if (b >= 100) out[n++] = (char)('0' + b / 100);
        if (b >= 10) out[n++] = (char)('0' + b / 10 % 10);
        out[n++] = (char)('0' + b % 10);
        if (i) out[n++] = '.';
    }
    out[n] = '\0';
}
static void print_ip(uint32_t ip) { char t[16]; ip_text(ip, t); kprint(t); }

static bool parse_ip(const char *s, uint32_t *out) {
    uint32_t ip = 0;
    for (int part = 0; part < 4; part++) {
        if (*s < '0' || *s > '9') return false;
        uint32_t v = 0;
        while (*s >= '0' && *s <= '9') { v = v * 10 + (uint32_t)(*s++ - '0'); if (v > 255) return false; }
        ip = ip << 8 | v;
        if (part < 3) { if (*s != '.') return false; s++; }
    }
    if (*s && *s != ' ') return false;
    *out = ip;
    return true;
}

static uint16_t checksum(const void *data, size_t len, uint32_t sum) {
    const uint8_t *p = data;
    for (size_t i = 0; i + 1 < len; i += 2) sum += (uint32_t)p[i] << 8 | p[i + 1];
    if (len & 1) sum += (uint32_t)p[len - 1] << 8;
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return be16((uint16_t)~sum);
}

static void drop(uint32_t src, uint8_t proto, uint16_t port) {
    dropped++;
    if (proto == PROTO_ICMP) dropped_icmp++;
    else if (proto == PROTO_UDP) dropped_udp++;
    else if (proto == PROTO_TCP) dropped_tcp++;
    else dropped_other++;
    droplog[droplog_next].tick = timer_ticks();
    droplog[droplog_next].src = src;
    droplog[droplog_next].proto = proto;
    droplog[droplog_next].port = port;
    droplog_next = (droplog_next + 1) % DROPLOG;
    if (droplog_count < DROPLOG) droplog_count++;
}

/* ---------- Sending ---------- */
static uint8_t frame_out[1514];
static struct mutex out_lock = MUTEX_INIT;

static bool eth_send(const uint8_t dst[6], uint16_t type, const void *payload, size_t len) {
    if (len > 1500) return false;
    mutex_lock(&out_lock);
    struct eth *e = (struct eth *)frame_out;
    memcpy(e->dst, dst, 6);
    memcpy(e->src, my_mac, 6);
    e->type = be16(type);
    memcpy(frame_out + sizeof *e, payload, len);
    bool ok = e1000_send(frame_out, sizeof *e + len);
    if (ok) { frames_out++; bytes_out += (uint32_t)(sizeof *e + len); }
    mutex_unlock(&out_lock);
    return ok;
}

static const uint8_t broadcast_mac[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

/* ---------- ARP ---------- */
#define ARP_MAX 16
static struct { uint32_t ip; uint8_t mac[6]; uint32_t tick; } arp_cache[ARP_MAX];
static int arp_wait_obj;

static bool arp_lookup(uint32_t ip, uint8_t mac[6]) {
    for (int i = 0; i < ARP_MAX; i++)
        if (arp_cache[i].ip == ip && timer_ticks() - arp_cache[i].tick < 300 * TIMER_HZ) { memcpy(mac, arp_cache[i].mac, 6); return true; }
    return false;
}
static void arp_learn(uint32_t ip, const uint8_t mac[6]) {
    int slot = 0;
    for (int i = 0; i < ARP_MAX; i++) {
        if (arp_cache[i].ip == ip) { slot = i; break; }
        if (arp_cache[i].tick < arp_cache[slot].tick) slot = i;
    }
    arp_cache[slot].ip = ip;
    memcpy(arp_cache[slot].mac, mac, 6);
    arp_cache[slot].tick = timer_ticks();
    thread_wake(&arp_wait_obj);
}
static void arp_send(uint16_t oper, const uint8_t tha[6], uint32_t tpa) {
    struct arp a = { be16(1), be16(ETH_IP), 6, 4, be16(oper), {0}, be32(my_ip), {0}, be32(tpa) };
    memcpy(a.sha, my_mac, 6);
    memcpy(a.tha, tha, 6);
    eth_send(oper == 1 ? broadcast_mac : tha, ETH_ARP, &a, sizeof a);
}
/* The card for ip on our network: asks (up to 3 times, a second each). */
static bool arp_resolve(uint32_t ip, uint8_t mac[6]) {
    static const uint8_t zero[6] = { 0 };
    for (int attempt = 0; attempt < 3; attempt++) {
        if (arp_lookup(ip, mac)) return true;
        arp_send(1, zero, ip);
        uint32_t end = timer_ticks() + TIMER_HZ;
        while ((int32_t)(timer_ticks() - end) < 0) {
            if (arp_lookup(ip, mac)) return true;
            uint64_t f = irq_save();
            thread_wait(&arp_wait_obj, 5);
            irq_restore(f);
        }
    }
    return arp_lookup(ip, mac);
}

/* ---------- IPv4 ---------- */
static uint16_t ip_id;
static bool ip_send(uint32_t dst, uint8_t proto, const void *payload, size_t len) {
    if (len > 1480) return false;
    uint8_t mac[6];
    if (dst == 0xFFFFFFFF) memcpy(mac, broadcast_mac, 6);
    else {
        uint32_t hop = ((dst & my_mask) == (my_ip & my_mask)) ? dst : my_gw;
        if (!hop || !arp_resolve(hop, mac)) return false;
    }
    uint8_t pkt[1500];
    struct ipv4 *h = (struct ipv4 *)pkt;
    h->ver_ihl = 0x45; h->tos = 0;
    h->len = be16((uint16_t)(sizeof *h + len));
    h->id = be16(ip_id++); h->frag = be16(0x4000);   /* don't fragment */
    h->ttl = 64; h->proto = proto; h->csum = 0;
    h->src = be32(my_ip); h->dst = be32(dst);
    h->csum = checksum(h, sizeof *h, 0);
    memcpy(pkt + sizeof *h, payload, len);
    return eth_send(mac, ETH_IP, pkt, sizeof *h + len);
}

/* ---------- Ping ---------- */
#define PING_ID 0xC05E                              /* "Crimson OS" */
static volatile bool ping_waiting, ping_got;
static volatile uint32_t ping_dst, ping_got_tick;
static volatile uint16_t ping_seq;
static int ping_wait_obj;

static bool ping_send(uint32_t dst, uint16_t seq) {
    uint8_t m[sizeof(struct icmp) + 32];
    struct icmp *c = (struct icmp *)m;
    c->type = 8; c->code = 0; c->csum = 0; c->id = be16(PING_ID); c->seq = be16(seq);
    for (int i = 0; i < 32; i++) m[sizeof *c + i] = (uint8_t)('a' + i % 26);
    c->csum = checksum(m, sizeof m, 0);
    ping_dst = dst; ping_seq = seq; ping_got = false; ping_waiting = true;
    return ip_send(dst, PROTO_ICMP, m, sizeof m);
}

/* ---------- DHCP ---------- */
enum { D_IDLE, D_DISCOVER, D_REQUEST, D_BOUND };
static volatile int dhcp_state = D_IDLE;
static uint32_t dhcp_xid, dhcp_offer, dhcp_next_try, dhcp_wait;

static void dhcp_send(uint8_t type) {
    uint8_t pkt[sizeof(struct udp) + sizeof(struct dhcp)];
    memset(pkt, 0, sizeof pkt);
    struct udp *u = (struct udp *)pkt;
    struct dhcp *d = (struct dhcp *)(pkt + sizeof *u);
    d->op = 1; d->htype = 1; d->hlen = 6;
    d->xid = be32(dhcp_xid);
    d->flags = be16(0x8000);                        /* answer by broadcast: we have no address yet */
    memcpy(d->chaddr, my_mac, 6);
    d->magic = be32(0x63825363);
    uint8_t *o = d->options;
    *o++ = 53; *o++ = 1; *o++ = type;               /* message type */
    if (type == 3) {                                /* REQUEST: the address offered, from that server */
        *o++ = 50; *o++ = 4; uint32_t v = be32(dhcp_offer); memcpy(o, &v, 4); o += 4;
        *o++ = 54; *o++ = 4; v = be32(dhcp_server); memcpy(o, &v, 4); o += 4;
    }
    *o++ = 55; *o++ = 3; *o++ = 1; *o++ = 3; *o++ = 6;   /* please tell us: mask, router, name server */
    *o++ = 12; *o++ = 7; memcpy(o, "crimson", 7); o += 7; /* our name */
    *o++ = 255;
    size_t dlen = (size_t)(o - (uint8_t *)d);
    if (dlen < 300) dlen = 300;
    u->sport = be16(68); u->dport = be16(67);
    u->len = be16((uint16_t)(sizeof *u + dlen)); u->csum = 0;   /* (UDP checksum is optional over IPv4) */
    uint32_t saved = my_ip;
    my_ip = 0;                                      /* sent from 0.0.0.0 */
    ip_send(0xFFFFFFFF, PROTO_UDP, pkt, sizeof *u + dlen);
    my_ip = saved;
}

static void dhcp_start(void) {
    dhcp_xid = (uint32_t)random64();
    dhcp_state = D_DISCOVER;
    dhcp_wait = 2 * TIMER_HZ;
    dhcp_next_try = timer_ticks() + dhcp_wait;
    dhcp_send(1);
}

/* An answer from a DHCP server (already checked to be for our xid). */
static void dhcp_receive(const struct dhcp *d, size_t len) {
    uint8_t type = 0;
    uint32_t mask = 0, router = 0, dns = 0, server = 0, lease_s = 3600;
    const uint8_t *o = d->options, *end = (const uint8_t *)d + len;
    while (o < end && *o != 255) {
        if (*o == 0) { o++; continue; }
        if (o + 2 > end || o + 2 + o[1] > end) break;
        uint8_t code = o[0], n = o[1];
        const uint8_t *v = o + 2;
        uint32_t x = n >= 4 ? (uint32_t)v[0] << 24 | (uint32_t)v[1] << 16 | (uint32_t)v[2] << 8 | v[3] : 0;
        if (code == 53 && n >= 1) type = v[0];
        if (code == 1) mask = x;
        if (code == 3) router = x;
        if (code == 6) dns = x;
        if (code == 54) server = x;
        if (code == 51) lease_s = x;
        o += 2 + n;
    }
    if (type == 2 && dhcp_state == D_DISCOVER) {    /* OFFER: ask for it */
        dhcp_offer = be32(d->yiaddr);
        dhcp_server = server;
        dhcp_state = D_REQUEST;
        dhcp_wait = 2 * TIMER_HZ;
        dhcp_next_try = timer_ticks() + dhcp_wait;
        dhcp_send(3);
    } else if (type == 5 && dhcp_state == D_REQUEST) {   /* ACK: it's ours */
        my_ip = be32(d->yiaddr); my_mask = mask ? mask : 0xFFFFFF00; my_gw = router; my_dns = dns;
        lease = lease_s < 60 ? 60 : lease_s;
        lease_at = timer_ticks();
        dhcp_state = D_BOUND;
        configured = true;
        char what[80] = "got address ", t[16];
        ip_text(my_ip, t);
        size_t k = strlen(what); memcpy(what + k, t, strlen(t) + 1);
        security_log("network", what, true);
    } else if (type == 6) {                          /* NAK: start again */
        configured = false;
        dhcp_start();
    }
}

static void dhcp_tick(void) {
    uint32_t now = timer_ticks();
    if (dhcp_state == D_BOUND) {                     /* renew halfway through the lease */
        if (now - lease_at >= lease / 2 * TIMER_HZ) dhcp_start();
        return;
    }
    if ((dhcp_state == D_DISCOVER || dhcp_state == D_REQUEST) && (int32_t)(now - dhcp_next_try) >= 0) {
        if (dhcp_wait < 30 * TIMER_HZ) dhcp_wait *= 2;   /* no answer: try again, waiting longer */
        dhcp_next_try = now + dhcp_wait;
        dhcp_state = D_DISCOVER;
        dhcp_send(1);
    }
}

/* ---------- DNS (Ed8 V2) ----------
   A question goes to the name server from a random port with a random
   16-bit number; only an answer from that server, to that port, with that
   number, is let in. Answers are remembered for as long as they say (at
   most an hour). */
#define DNS_CACHE 24
static struct { char name[64]; uint32_t ip; uint32_t until; } dns_cache[DNS_CACHE];
static struct mutex dns_lock = MUTEX_INIT;
static volatile bool dns_waiting, dns_got;
static volatile uint16_t dns_id, dns_port;
static volatile uint32_t dns_server_asked;
static uint8_t dns_answer[512];
static volatile size_t dns_answer_len;
static int dns_wait_obj;

static char lower_c(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

/* letters, digits, '-' and dots; parts of 1..63; 253 in all */
static bool good_name(const char *s) {
    size_t n = strlen(s), part = 0;
    if (!n || n > 253 || s[0] == '.' || s[n - 1] == '.') return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '.') { if (!part) return false; part = 0; continue; }
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-')) return false;
        if (++part > 63) return false;
    }
    return true;
}

static bool cache_get(const char *name, uint32_t *ip, uint32_t *left) {
    for (int i = 0; i < DNS_CACHE; i++) {
        if (!dns_cache[i].ip || (int32_t)(dns_cache[i].until - timer_ticks()) <= 0) continue;
        bool same = true;
        for (size_t k = 0; same && (dns_cache[i].name[k] || name[k]); k++) same = lower_c(dns_cache[i].name[k]) == lower_c(name[k]);
        if (same) { *ip = dns_cache[i].ip; if (left) *left = (dns_cache[i].until - timer_ticks()) / TIMER_HZ; return true; }
    }
    return false;
}

static void cache_put(const char *name, uint32_t ip, uint32_t ttl) {
    if (strlen(name) >= sizeof dns_cache[0].name || ttl == 0) return;
    if (ttl > 3600) ttl = 3600;
    int slot = 0;
    for (int i = 0; i < DNS_CACHE; i++) if ((int32_t)(dns_cache[i].until - dns_cache[slot].until) < 0) slot = i;   /* the stalest */
    memcpy(dns_cache[slot].name, name, strlen(name) + 1);
    dns_cache[slot].ip = ip;
    dns_cache[slot].until = timer_ticks() + ttl * TIMER_HZ;
}

/* Skips a (possibly compressed) name at p; NULL if it runs off the end. */
static const uint8_t *skip_name(const uint8_t *p, const uint8_t *end) {
    while (p < end) {
        if (*p == 0) return p + 1;
        if ((*p & 0xC0) == 0xC0) return p + 2 <= end ? p + 2 : NULL;
        p += 1 + *p;
    }
    return NULL;
}

/* name -> addresses (up to max); how many. 0: none; sets *why. */
static int dns_ask(const char *name, uint32_t *out, int max, uint32_t *ttl_out, const char **why) {
    uint32_t server = my_dns ? my_dns : 0x01010101;    /* (1.1.1.1 if DHCP gave none) */
    uint8_t q[300];
    size_t n = 0;
    uint16_t id = (uint16_t)random64();
    q[n++] = (uint8_t)(id >> 8); q[n++] = (uint8_t)id;
    q[n++] = 0x01; q[n++] = 0x00;                       /* a standard question; please look it up fully */
    q[n++] = 0; q[n++] = 1; q[n++] = 0; q[n++] = 0; q[n++] = 0; q[n++] = 0; q[n++] = 0; q[n++] = 0;
    for (const char *s = name; *s; ) {                  /* "www.example.com" -> 3www7example3com0 */
        const char *dot = s;
        while (*dot && *dot != '.') dot++;
        q[n++] = (uint8_t)(dot - s);
        while (s < dot) q[n++] = (uint8_t)lower_c(*s++);
        if (*s == '.') s++;
    }
    q[n++] = 0;
    q[n++] = 0; q[n++] = 1;                             /* type A: an IPv4 address */
    q[n++] = 0; q[n++] = 1;                             /* class IN: the internet */

    uint8_t pkt[sizeof(struct udp) + sizeof q];
    struct udp *u = (struct udp *)pkt;
    for (int attempt = 0; attempt < 3; attempt++) {
        uint16_t port = (uint16_t)(49152 + random64() % 16384);
        u->sport = be16(port); u->dport = be16(53);
        u->len = be16((uint16_t)(sizeof *u + n)); u->csum = 0;
        memcpy(pkt + sizeof *u, q, n);
        dns_id = id; dns_port = port; dns_server_asked = server; dns_got = false; dns_waiting = true;
        if (!ip_send(server, PROTO_UDP, pkt, sizeof *u + n)) { dns_waiting = false; *why = "can't reach the name server"; return 0; }
        uint32_t end = timer_ticks() + 2 * TIMER_HZ;
        while (!dns_got && (int32_t)(timer_ticks() - end) < 0) {
            uint64_t f = irq_save();
            if (!dns_got) thread_wait(&dns_wait_obj, 5);
            irq_restore(f);
        }
        dns_waiting = false;
        if (dns_got) break;
        id = (uint16_t)random64();
        q[0] = (uint8_t)(id >> 8); q[1] = (uint8_t)id;
    }
    if (!dns_got) { *why = "the name server didn't answer"; return 0; }

    const uint8_t *a = dns_answer, *end = dns_answer + dns_answer_len;
    if (dns_answer_len < 12 || !(a[2] & 0x80)) { *why = "a damaged answer"; return 0; }
    int rcode = a[3] & 0x0F;
    if (rcode == 3) { *why = "there's no such name"; return 0; }
    if (rcode) { *why = "the name server couldn't answer"; return 0; }
    int qd = a[4] << 8 | a[5], an = a[6] << 8 | a[7];
    const uint8_t *p = a + 12;
    for (int i = 0; i < qd && p; i++) { p = skip_name(p, end); if (p) p += 4; }
    int got = 0;
    uint32_t ttl_min = 3600;
    for (int i = 0; i < an && p && p < end; i++) {
        p = skip_name(p, end);
        if (!p || p + 10 > end) break;
        uint16_t type = (uint16_t)(p[0] << 8 | p[1]), cls = (uint16_t)(p[2] << 8 | p[3]);
        uint32_t ttl = (uint32_t)p[4] << 24 | (uint32_t)p[5] << 16 | (uint32_t)p[6] << 8 | p[7];
        uint16_t rdlen = (uint16_t)(p[8] << 8 | p[9]);
        p += 10;
        if (p + rdlen > end) break;
        if (type == 1 && cls == 1 && rdlen == 4 && got < max) {   /* an address (others, like aliases, are passed over) */
            out[got++] = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
            if (ttl < ttl_min) ttl_min = ttl;
        }
        p += rdlen;
    }
    if (!got) { *why = "the name has no IPv4 address"; return 0; }
    *ttl_out = ttl_min;
    return got;
}

/* For everyone (ping now, connections later): a name, or "1.2.3.4". */
bool net_resolve(const char *name, uint32_t *ip, const char **why) {
    if (parse_ip(name, ip)) return true;
    if (!good_name(name)) { *why = "that isn't a name or an address"; return false; }
    if (!configured) { *why = "there's no network address yet"; return false; }
    mutex_lock(&dns_lock);
    bool ok = cache_get(name, ip, NULL);
    if (!ok) {
        uint32_t ips[8], ttl;
        int n = dns_ask(name, ips, 8, &ttl, why);
        if (n) { *ip = ips[0]; cache_put(name, ips[0], ttl); ok = true; }
    }
    mutex_unlock(&dns_lock);
    return ok;
}


/* ---------- TCP (Ed8 V3) ----------
   Connections out only: Crimson OS never listens, so nothing can connect
   in. A connection is a "control block" here: where it goes, what's been
   sent and acknowledged (so lost pieces are sent again), and a buffer of
   what came in, in order. The firewall lets a TCP packet in only if it
   belongs to one of these. Each one belongs to a program (or the kernel,
   for 'fetch'); a program's are closed when it ends. */
#define TCP_MAX   16
#define TCP_RX    (32 * 1024)
#define TCP_TX    (16 * 1024)
#define TCP_MSS   1460
#define TCP_SYN 0x02
#define TCP_RST 0x04
#define TCP_PSH 0x08
#define TCP_ACK 0x10
#define TCP_FIN 0x01

struct tcp_hdr { uint16_t sport, dport; uint32_t seq, ack; uint8_t off, flags; uint16_t win, csum, urg; } __attribute__((packed));

enum { TC_FREE, TC_SYN_SENT, TC_EST, TC_FIN_WAIT1, TC_FIN_WAIT2, TC_CLOSE_WAIT, TC_LAST_ACK, TC_CLOSED };
struct tcb {
    int      state, owner, err;           /* owner: a program's thread, or 0 for the kernel */
    uint32_t rip; uint16_t rport, lport;
    uint8_t  mac[6];                       /* the next hop's card, found when connecting */
    uint32_t iss, snd_una, snd_nxt, snd_wnd, rcv_nxt;
    uint8_t *rx; size_t rx_head, rx_len;   /* came in, not yet read (a ring) */
    uint8_t *tx; size_t tx_len;            /* to send: [0, tx_len) starts at snd_una */
    bool     fin_rcvd, close_wanted, fin_sent;
    uint32_t rto, rto_at; int retries;
    uint32_t bytes_in, bytes_out;
    uint32_t mem_rx, mem_tx;               /* their pages */
};
static struct tcb tcbs[TCP_MAX];
static struct mutex tcp_lock = MUTEX_INIT;
static uint16_t next_port;

static uint16_t tcp_checksum(const struct tcb *t, const uint8_t *seg, size_t len, bool out) {
    uint32_t src = out ? my_ip : t->rip, dst = out ? t->rip : my_ip;
    uint32_t sum = (src >> 16) + (src & 0xFFFF) + (dst >> 16) + (dst & 0xFFFF) + PROTO_TCP + (uint32_t)len;
    return checksum(seg, len, sum);
}

/* One segment out, straight to the card we found when connecting. */
static void tcp_emit(struct tcb *t, uint8_t flags, uint32_t seq, const uint8_t *data, size_t len) {
    uint8_t pkt[sizeof(struct ipv4) + sizeof(struct tcp_hdr) + TCP_MSS];
    struct ipv4 *h = (struct ipv4 *)pkt;
    struct tcp_hdr *s = (struct tcp_hdr *)(pkt + sizeof *h);
    size_t free_rx = TCP_RX - t->rx_len;
    s->sport = be16(t->lport); s->dport = be16(t->rport);
    s->seq = be32(seq); s->ack = be32((flags & TCP_ACK) ? t->rcv_nxt : 0);
    s->off = (sizeof *s / 4) << 4; s->flags = flags;
    s->win = be16((uint16_t)(free_rx > 65535 ? 65535 : free_rx));
    s->csum = 0; s->urg = 0;
    if (len) memcpy(pkt + sizeof *h + sizeof *s, data, len);
    s->csum = tcp_checksum(t, (uint8_t *)s, sizeof *s + len, true);
    h->ver_ihl = 0x45; h->tos = 0;
    h->len = be16((uint16_t)(sizeof *h + sizeof *s + len));
    h->id = be16(ip_id++); h->frag = be16(0x4000);
    h->ttl = 64; h->proto = PROTO_TCP; h->csum = 0;
    h->src = be32(my_ip); h->dst = be32(t->rip);
    h->csum = checksum(h, sizeof *h, 0);
    eth_send(t->mac, ETH_IP, pkt, sizeof *h + sizeof *s + len);
}

/* Sends what may be sent now (within the other side's window), and our FIN
   once everything's out. Called with tcp_lock held. */
static void tcp_output(struct tcb *t) {
    if (t->state != TC_EST && t->state != TC_CLOSE_WAIT && t->state != TC_FIN_WAIT1 && t->state != TC_LAST_ACK) return;
    uint32_t wnd = t->snd_wnd < 8 * TCP_MSS ? t->snd_wnd : 8 * TCP_MSS;
    if (wnd == 0) wnd = 1;                                   /* (a little probe if they're full) */
    for (;;) {
        size_t sent = t->snd_nxt - t->snd_una;               /* (minus our FIN, if counted) */
        if (t->fin_sent && sent) sent--;
        if (sent >= t->tx_len || sent >= wnd) break;
        size_t n = t->tx_len - sent;
        if (n > TCP_MSS) n = TCP_MSS;
        if (n > wnd - sent) n = wnd - sent;
        tcp_emit(t, TCP_ACK | TCP_PSH, t->snd_nxt, t->tx + sent, n);
        t->snd_nxt += (uint32_t)n;
        t->bytes_out += (uint32_t)n;
        if (!t->rto_at) t->rto_at = timer_ticks() + t->rto;
    }
    if (t->close_wanted && !t->fin_sent && t->snd_nxt - t->snd_una == t->tx_len) {
        tcp_emit(t, TCP_FIN | TCP_ACK, t->snd_nxt, NULL, 0);
        t->snd_nxt++;
        t->fin_sent = true;
        t->state = t->state == TC_CLOSE_WAIT ? TC_LAST_ACK : TC_FIN_WAIT1;
        if (!t->rto_at) t->rto_at = timer_ticks() + t->rto;
    }
}

static void tcp_free(struct tcb *t) {
    if (t->mem_rx) pmm_free_pages(t->mem_rx, TCP_RX / PAGE_SIZE);
    if (t->mem_tx) pmm_free_pages(t->mem_tx, TCP_TX / PAGE_SIZE);
    memset(t, 0, sizeof *t);
}

static void tcp_wake(struct tcb *t) { thread_wake(t); }

/* A TCP segment came in (from the network thread). False: not ours. */
static bool tcp_input(uint32_t src, const uint8_t *seg, size_t len) {
    if (len < sizeof(struct tcp_hdr)) return true;
    const struct tcp_hdr *s = (const struct tcp_hdr *)seg;
    uint16_t sport = be16(s->sport), dport = be16(s->dport);
    mutex_lock(&tcp_lock);
    struct tcb *t = NULL;
    for (int i = 0; i < TCP_MAX; i++)
        if (tcbs[i].state != TC_FREE && tcbs[i].rip == src && tcbs[i].rport == sport && tcbs[i].lport == dport) t = &tcbs[i];
    if (!t) { mutex_unlock(&tcp_lock); return false; }      /* nobody here asked for it */
    size_t off = (size_t)(s->off >> 4) * 4;
    if (off < sizeof *s || off > len || tcp_checksum(t, seg, len, false) != 0) { mutex_unlock(&tcp_lock); return true; }
    uint32_t seq = be32(s->seq), ack = be32(s->ack);
    uint8_t fl = s->flags;
    const uint8_t *data = seg + off;
    size_t dlen = len - off;

    if (fl & TCP_RST) { t->err = t->state == TC_SYN_SENT ? -30 : -32; t->state = TC_CLOSED; tcp_wake(t); mutex_unlock(&tcp_lock); return true; }
    if (t->state == TC_SYN_SENT) {
        if ((fl & (TCP_SYN | TCP_ACK)) == (TCP_SYN | TCP_ACK) && ack == t->iss + 1) {
            t->rcv_nxt = seq + 1;
            t->snd_una = ack;
            t->snd_wnd = be16(s->win);
            t->state = TC_EST;
            t->rto_at = 0; t->retries = 0;
            tcp_emit(t, TCP_ACK, t->snd_nxt, NULL, 0);
            tcp_output(t);
            tcp_wake(t);
        }
        mutex_unlock(&tcp_lock);
        return true;
    }
    if (fl & TCP_ACK) {                                     /* what they now have */
        uint32_t acked = ack - t->snd_una;
        if (acked && acked <= t->snd_nxt - t->snd_una) {
            size_t data_acked = acked;
            if (t->fin_sent && ack == t->snd_nxt) data_acked--;   /* (our FIN counts as one) */
            if (data_acked > t->tx_len) data_acked = t->tx_len;
            memmove(t->tx, t->tx + data_acked, t->tx_len - data_acked);
            t->tx_len -= data_acked;
            t->snd_una = ack;
            t->retries = 0;
            t->rto = TIMER_HZ;
            t->rto_at = t->snd_una == t->snd_nxt ? 0 : timer_ticks() + t->rto;
            if (t->fin_sent && ack == t->snd_nxt) {             /* our FIN arrived */
                if (t->state == TC_FIN_WAIT1) t->state = t->fin_rcvd ? TC_CLOSED : TC_FIN_WAIT2;
                else if (t->state == TC_LAST_ACK) t->state = TC_CLOSED;
            }
            tcp_wake(t);
        }
        t->snd_wnd = be16(s->win);
    }
    if (dlen || (fl & TCP_FIN)) {
        if (seq == t->rcv_nxt && !t->fin_rcvd) {               /* the next piece, in order */
            size_t room = TCP_RX - t->rx_len, n = dlen < room ? dlen : room;
            for (size_t k = 0; k < n; k++) t->rx[(t->rx_head + t->rx_len + k) % TCP_RX] = data[k];
            t->rx_len += n;
            t->rcv_nxt += (uint32_t)n;
            t->bytes_in += (uint32_t)n;
            if ((fl & TCP_FIN) && n == dlen) {
                t->rcv_nxt++;
                t->fin_rcvd = true;
                if (t->state == TC_EST) t->state = TC_CLOSE_WAIT;
                else if (t->state == TC_FIN_WAIT2) t->state = TC_CLOSED;
                else if (t->state == TC_FIN_WAIT1) t->state = TC_CLOSED;
            }
            tcp_wake(t);
        }
        tcp_emit(t, TCP_ACK, t->snd_nxt, NULL, 0);             /* (out of order: says again what we need) */
    }
    tcp_output(t);
    mutex_unlock(&tcp_lock);
    return true;
}

/* Every tick (network thread): send again what wasn't acknowledged in time. */
static void tcp_tick(void) {
    mutex_lock(&tcp_lock);
    uint32_t now = timer_ticks();
    for (int i = 0; i < TCP_MAX; i++) {
        struct tcb *t = &tcbs[i];
        if (t->state == TC_FREE || t->state == TC_CLOSED || !t->rto_at || (int32_t)(now - t->rto_at) < 0) continue;
        if (++t->retries > 6) { t->err = t->state == TC_SYN_SENT ? -31 : -31; t->state = TC_CLOSED; tcp_wake(t); continue; }
        t->rto = t->rto * 2 > 8 * TIMER_HZ ? 8 * TIMER_HZ : t->rto * 2;
        t->rto_at = now + t->rto;
        if (t->state == TC_SYN_SENT) { tcp_emit(t, TCP_SYN, t->iss, NULL, 0); continue; }
        t->snd_nxt = t->snd_una;                                 /* go back and send it all again */
        if (t->fin_sent) { t->fin_sent = false; if (t->state == TC_FIN_WAIT1) t->state = TC_EST; if (t->state == TC_LAST_ACK) t->state = TC_CLOSE_WAIT; }
        tcp_output(t);
    }
    mutex_unlock(&tcp_lock);
}

/* ---------- Using connections ---------- */
int net_connect(uint32_t ip, uint16_t port, int owner) {
    if (!configured) return -33;
    uint8_t mac[6];
    uint32_t hop = ((ip & my_mask) == (my_ip & my_mask)) ? ip : my_gw;
    if (!hop || !arp_resolve(hop, mac)) return -30;
    mutex_lock(&tcp_lock);
    int h = -1;
    for (int i = 0; i < TCP_MAX; i++) if (tcbs[i].state == TC_FREE) { h = i; break; }
    if (h < 0) { mutex_unlock(&tcp_lock); return -35; }
    struct tcb *t = &tcbs[h];
    memset(t, 0, sizeof *t);
    t->mem_rx = pmm_alloc_pages(TCP_RX / PAGE_SIZE);
    t->mem_tx = pmm_alloc_pages(TCP_TX / PAGE_SIZE);
    if (!t->mem_rx || !t->mem_tx) { tcp_free(t); mutex_unlock(&tcp_lock); return -35; }
    t->rx = (uint8_t *)(uintptr_t)t->mem_rx;
    t->tx = (uint8_t *)(uintptr_t)t->mem_tx;
    t->owner = owner;
    t->rip = ip; t->rport = port;
    if (!next_port) next_port = (uint16_t)(49152 + random64() % 10000);
    t->lport = next_port++;
    if (next_port < 49152) next_port = 49152;
    memcpy(t->mac, mac, 6);
    t->iss = (uint32_t)random64();
    t->snd_una = t->iss; t->snd_nxt = t->iss + 1;
    t->rto = TIMER_HZ; t->rto_at = timer_ticks() + t->rto;
    t->state = TC_SYN_SENT;
    tcp_emit(t, TCP_SYN, t->iss, NULL, 0);
    /* Wait for the answer (up to about a minute, with the tries above). */
    while (t->state == TC_SYN_SENT) {
        mutex_unlock(&tcp_lock);
        uint64_t f = irq_save();
        if (t->state == TC_SYN_SENT) thread_wait(t, TIMER_HZ / 4);
        irq_restore(f);
        mutex_lock(&tcp_lock);
    }
    int r = h;
    if (t->state != TC_EST) { r = t->err ? t->err : -30; tcp_free(t); }
    mutex_unlock(&tcp_lock);
    return r;
}

static struct tcb *mine(int h, int owner) {
    if (h < 0 || h >= TCP_MAX || tcbs[h].state == TC_FREE || tcbs[h].owner != owner) return NULL;
    return &tcbs[h];
}

/* Queues len bytes (waits for room). How many, or a negative error. */
long net_send(int h, const void *data, size_t len, int owner) {
    const uint8_t *d = data;
    size_t done = 0;
    mutex_lock(&tcp_lock);
    struct tcb *t = mine(h, owner);
    if (!t) { mutex_unlock(&tcp_lock); return -1; }
    while (done < len) {
        if (t->state != TC_EST && t->state != TC_CLOSE_WAIT) { long e = t->err ? t->err : -32; mutex_unlock(&tcp_lock); return done ? (long)done : e; }
        size_t room = TCP_TX - t->tx_len, n = len - done < room ? len - done : room;
        if (n) {
            memcpy(t->tx + t->tx_len, d + done, n);
            t->tx_len += n;
            done += n;
            tcp_output(t);
            continue;
        }
        mutex_unlock(&tcp_lock);
        uint64_t f = irq_save();
        thread_wait(t, TIMER_HZ / 4);
        irq_restore(f);
        mutex_lock(&tcp_lock);
        if (!mine(h, owner)) { mutex_unlock(&tcp_lock); return -1; }
    }
    mutex_unlock(&tcp_lock);
    return (long)done;
}

/* Up to max bytes that came in, waiting up to wait_ms for some. 0 = the
   other side closed (and everything was read); -31 = nothing in time. */
long net_recv(int h, void *buf, size_t max, uint32_t wait_ms, int owner) {
    uint8_t *b = buf;
    uint32_t end = timer_ticks() + (wait_ms * TIMER_HZ + 999) / 1000;
    mutex_lock(&tcp_lock);
    struct tcb *t = mine(h, owner);
    if (!t) { mutex_unlock(&tcp_lock); return -1; }
    while (!t->rx_len) {
        if (t->fin_rcvd || t->state == TC_CLOSED) { long e = t->err; mutex_unlock(&tcp_lock); return e ? e : 0; }
        if ((int32_t)(timer_ticks() - end) >= 0) { mutex_unlock(&tcp_lock); return -31; }
        mutex_unlock(&tcp_lock);
        uint64_t f = irq_save();
        thread_wait(t, 2);
        irq_restore(f);
        mutex_lock(&tcp_lock);
        if (!mine(h, owner)) { mutex_unlock(&tcp_lock); return -1; }
    }
    size_t n = t->rx_len < max ? t->rx_len : max;
    bool was_full = TCP_RX - t->rx_len < TCP_MSS;
    for (size_t k = 0; k < n; k++) b[k] = t->rx[(t->rx_head + k) % TCP_RX];
    t->rx_head = (t->rx_head + n) % TCP_RX;
    t->rx_len -= n;
    if (was_full && t->state != TC_CLOSED) tcp_emit(t, TCP_ACK, t->snd_nxt, NULL, 0);   /* "there's room again" */
    mutex_unlock(&tcp_lock);
    return (long)n;
}

/* Says goodbye (sends what's left, then FIN) and lets it go. */
void net_close(int h, int owner) {
    mutex_lock(&tcp_lock);
    struct tcb *t = mine(h, owner);
    if (!t) { mutex_unlock(&tcp_lock); return; }
    t->close_wanted = true;
    tcp_output(t);
    /* Give the goodbye a moment, then forget it either way. */
    uint32_t end = timer_ticks() + 2 * TIMER_HZ;
    while (t->state != TC_CLOSED && (int32_t)(timer_ticks() - end) < 0) {
        mutex_unlock(&tcp_lock);
        uint64_t f = irq_save();
        thread_wait(t, 5);
        irq_restore(f);
        mutex_lock(&tcp_lock);
    }
    if (t->state != TC_CLOSED) tcp_emit(t, TCP_RST | TCP_ACK, t->snd_nxt, NULL, 0);
    tcp_free(t);
    mutex_unlock(&tcp_lock);
}

/* A program ended: its connections go (with a reset). */
void net_release_owner(int owner) {
    if (!owner) return;
    mutex_lock(&tcp_lock);
    for (int i = 0; i < TCP_MAX; i++) {
        struct tcb *t = &tcbs[i];
        if (t->state == TC_FREE || t->owner != owner) continue;
        if (t->state != TC_CLOSED && t->state != TC_SYN_SENT) tcp_emit(t, TCP_RST | TCP_ACK, t->snd_nxt, NULL, 0);
        tcp_free(t);
    }
    mutex_unlock(&tcp_lock);
}

int net_connections_of(int owner, uint32_t *bytes_in, uint32_t *bytes_out) {
    int n = 0;
    *bytes_in = *bytes_out = 0;
    mutex_lock(&tcp_lock);
    for (int i = 0; i < TCP_MAX; i++)
        if (tcbs[i].state != TC_FREE && tcbs[i].owner == owner) { n++; *bytes_in += tcbs[i].bytes_in; *bytes_out += tcbs[i].bytes_out; }
    mutex_unlock(&tcp_lock);
    return n;
}

const char *net_error_text(long e) {
    switch (e) {
        case -30: return "the other side refused, or couldn't be reached";
        case -31: return "no answer in time";
        case -32: return "the connection was broken off";
        case -33: return "there's no network address yet";
        case -34: return "that name wasn't found";
        case -35: return "too many connections are open";
        case -36: return "Crimson OS refused (no network permission)";
    }
    return "something went wrong";
}

/* ---------- Receiving, and the firewall ---------- */
static void receive_ip(const uint8_t *p, size_t len) {
    if (len < sizeof(struct ipv4)) return;
    const struct ipv4 *h = (const struct ipv4 *)p;
    size_t hl = (size_t)(h->ver_ihl & 0x0F) * 4;
    if ((h->ver_ihl >> 4) != 4 || hl < 20 || hl > len || checksum(h, hl, 0) != 0) return;   /* damaged */
    size_t total = be16(h->len);
    if (total < hl || total > len) return;
    uint32_t src = be32(h->src), dst = be32(h->dst);
    const uint8_t *body = p + hl;
    size_t blen = total - hl;
    bool for_us = dst == my_ip || dst == 0xFFFFFFFF || (my_ip && dst == (my_ip | ~my_mask));
    if (!for_us && !(dhcp_state != D_IDLE && h->proto == PROTO_UDP)) return;   /* not ours at all */

    if (h->proto == PROTO_ICMP && blen >= sizeof(struct icmp)) {
        const struct icmp *c = (const struct icmp *)body;
        if (c->type == 0 && be16(c->id) == PING_ID && ping_waiting && src == ping_dst && be16(c->seq) == ping_seq) {
            ping_got_tick = timer_ticks();             /* a reply to our ping: let it in */
            ping_got = true;
            ping_waiting = false;
            thread_wake(&ping_wait_obj);
            return;
        }
        drop(src, PROTO_ICMP, 0);                      /* (including other people's pings) */
        return;
    }
    if (h->proto == PROTO_UDP && blen >= sizeof(struct udp)) {
        const struct udp *u = (const struct udp *)body;
        uint16_t dport = be16(u->dport), sport = be16(u->sport);
        if (dport == 68 && sport == 67 && dhcp_state != D_IDLE && dhcp_state != D_BOUND &&
            blen >= sizeof *u + 240) {
            const struct dhcp *d = (const struct dhcp *)(body + sizeof *u);
            if (d->op == 2 && be32(d->xid) == dhcp_xid && be32(d->magic) == 0x63825363) {
                dhcp_receive(d, blen - sizeof *u);     /* the answer to our DHCP question */
                return;
            }
        }
        if (dns_waiting && src == dns_server_asked && sport == 53 && dport == dns_port &&
            blen - sizeof *u >= 12 && blen - sizeof *u <= sizeof dns_answer) {
            const uint8_t *m = body + sizeof *u;
            if ((uint16_t)(m[0] << 8 | m[1]) == dns_id) {   /* the answer to our question */
                memcpy(dns_answer, m, blen - sizeof *u);
                dns_answer_len = blen - sizeof *u;
                dns_got = true;
                dns_waiting = false;
                thread_wake(&dns_wait_obj);
                return;
            }
        }
        drop(src, PROTO_UDP, dport);
        return;
    }
    if (h->proto == PROTO_TCP && blen >= 4) {
        if (for_us && dst == my_ip && tcp_input(src, body, blen)) return;   /* part of a connection we opened */
        drop(src, PROTO_TCP, (uint16_t)(body[2] << 8 | body[3]));      /* anything else: nobody gets in */
        return;
    }
    drop(src, h->proto, 0);
}

static void receive_arp(const uint8_t *p, size_t len) {
    if (len < sizeof(struct arp)) return;
    const struct arp *a = (const struct arp *)p;
    if (be16(a->htype) != 1 || be16(a->ptype) != ETH_IP || a->hlen != 6 || a->plen != 4) return;
    uint32_t tpa = be32(a->tpa), spa = be32(a->spa);
    if (!my_ip || tpa != my_ip) return;                /* not about us */
    arp_learn(spa, a->sha);                            /* whoever asks us, or answers us */
    if (be16(a->oper) == 1) arp_send(2, a->sha, spa);  /* "who has my address?" -> "I do" */
}

static uint8_t frame_in[2048];

static void network_thread(void *arg) {
    (void)arg;
    thread_protect();
    thread_set_name("network");
    dhcp_start();
    for (;;) {
        size_t n;
        for (int k = 0; k < 32 && (n = e1000_receive(frame_in, sizeof frame_in)) > 0; k++) {
            frames_in++;
            bytes_in += (uint32_t)n;
            if (n < sizeof(struct eth)) continue;
            const struct eth *e = (const struct eth *)frame_in;
            uint16_t type = be16(e->type);
            if (type == ETH_IP) receive_ip(frame_in + sizeof *e, n - sizeof *e);
            else if (type == ETH_ARP) receive_arp(frame_in + sizeof *e, n - sizeof *e);
        }
        dhcp_tick();
        tcp_tick();
        thread_sleep_ticks(1);
    }
}

void net_init(void) {
    if (!e1000_init()) return;
    have_card = true;
    e1000_mac(my_mac);
    kprint("Network card ready (Intel e1000); asking for an address.\n");
    thread_create("network", network_thread, NULL);
}

/* ---------- Commands ---------- */
static void print_mac(const uint8_t m[6]) {
    static const char hex[] = "0123456789ABCDEF";
    for (int i = 0; i < 6; i++) { kputc(hex[m[i] >> 4]); kputc(hex[m[i] & 15]); if (i < 5) kputc(':'); }
}

void cmd_net(const char *args) {
    (void)args;
    if (!have_card) {
        kprint("No network card found. Crimson OS knows the Intel e1000 (in UTM: Network ->\n"
               "Emulated Network Card -> Intel Gigabit Ethernet (e1000), mode Shared Network).\n");
        return;
    }
    kprint("Card:        Intel e1000, address "); print_mac(my_mac);
    kprint(e1000_link_up() ? "  (cable connected)\n" : "  (no link)\n");
    if (!configured) {
        kprint("Address:     none yet (asking DHCP");
        kprint(dhcp_state == D_REQUEST ? ": got an offer)\n" : ")\n");
    } else {
        kprint("Address:     "); print_ip(my_ip); kprint("  mask "); print_ip(my_mask); kputc('\n');
        kprint("Router:      "); print_ip(my_gw); kputc('\n');
        kprint("Name server: "); print_ip(my_dns); kputc('\n');
        uint32_t left = lease - (timer_ticks() - lease_at) / TIMER_HZ;
        kprint("Lease:       "); kprint_dec(left / 60); kprint(" min left, from "); print_ip(dhcp_server); kputc('\n');
    }
    kprint("Traffic:     "); kprint_dec(frames_in); kprint(" packets in ("); kprint_dec(bytes_in / 1024);
    kprint(" KB), "); kprint_dec(frames_out); kprint(" out ("); kprint_dec(bytes_out / 1024); kprint(" KB)\n");
    kprint("Firewall:    on; "); kprint_dec(dropped); kprint(" unasked-for packets blocked ('firewall' for more)\n");
}

void cmd_firewall(const char *args) {
    (void)args;
    kprint("The firewall lets a packet in only if it answers something Crimson OS asked\n"
           "for: replies to our pings, DHCP answers to our requests, DNS answers that match\n"
           "our question exactly, packets of connections Crimson OS opened itself, and ARP\n"
           "about us. Nothing else can reach Crimson OS: no one can connect in, or ping it.\n\n");
    kprint("Blocked so far: "); kprint_dec(dropped);
    kprint("  (ping/ICMP "); kprint_dec(dropped_icmp); kprint(", UDP "); kprint_dec(dropped_udp);
    kprint(", TCP "); kprint_dec(dropped_tcp); kprint(", other "); kprint_dec(dropped_other); kprint(")\n");
    if (!droplog_count) return;
    kprint("Most recent:\n");
    for (int k = 0; k < droplog_count; k++) {
        int i = (droplog_next - 1 - k + DROPLOG) % DROPLOG;
        uint32_t s = droplog[i].tick / TIMER_HZ;
        kprint("  "); kprint_dec(s / 60); kputc(':'); if (s % 60 < 10) kputc('0'); kprint_dec(s % 60);
        kprint("  from "); print_ip(droplog[i].src);
        uint8_t p = droplog[i].proto;
        kprint(p == PROTO_ICMP ? "  ICMP (ping)" : p == PROTO_UDP ? "  UDP port " : p == PROTO_TCP ? "  TCP port " : "  other");
        if (p == PROTO_UDP || p == PROTO_TCP) kprint_dec(droplog[i].port);
        kputc('\n');
    }
}

void cmd_dhcp(const char *args) {
    (void)args;
    if (!have_card) { kprint("No network card.\n"); return; }
    configured = false;
    dhcp_start();
    kprint("Asking DHCP for an address");
    for (int i = 0; i < 100 && !configured; i++) {     /* up to 10 seconds */
        thread_sleep_ticks(10);
        if (i % 10 == 9) kputc('.');
    }
    if (configured) { kprint(" got "); print_ip(my_ip); kprint(".\n"); }
    else kprint(" no answer yet (it keeps trying in the background).\n");
}

static bool ctrl_c(void) {
    if (!kbd_key_waiting()) return false;
    char c = kbd_getkey();
    return c == KEY_CTRL('c') || c == KEY_CLOSE;
}

void cmd_ping(const char *args) {
    while (*args == ' ') args++;
    uint32_t dst;
    char name[256];
    size_t nl = 0;
    while (args[nl] && args[nl] != ' ' && nl < sizeof name - 1) { name[nl] = args[nl]; nl++; }
    name[nl] = '\0';
    if (!nl) { kprint("usage: ping <name or address> [count]   e.g. ping example.com, ping 1.1.1.1\n"); return; }
    if (!have_card) { kprint("No network card.\n"); return; }
    const char *why = "";
    if (!net_resolve(name, &dst, &why)) { kprint("Can't ping "); kprint(name); kprint(": "); kprint(why); kprint(".\n"); return; }
    uint32_t literal;
    if (!parse_ip(name, &literal)) { kprint(name); kprint(" is "); print_ip(dst); kprint(".\n"); }
    const char *c = args;
    while (*c && *c != ' ') c++;
    while (*c == ' ') c++;
    int count = 4;
    if (*c >= '0' && *c <= '9') { count = 0; while (*c >= '0' && *c <= '9') count = count * 10 + (*c++ - '0'); }
    if (count < 1) count = 1;
    if (count > 100) count = 100;
    if (!configured) { kprint("No address yet ('net' shows why; 'dhcp' asks again).\n"); return; }

    int got = 0;
    uint32_t best = 0xFFFFFFFF, worst = 0, sum = 0;
    for (int i = 0; i < count; i++) {
        uint32_t sent = timer_ticks();
        if (!ping_send(dst, (uint16_t)(i + 1))) {
            kprint("Couldn't send: no answer from the router (");
            print_ip(my_gw); kprint(") or the address on our network.\n");
            break;
        }
        uint32_t end = sent + 2 * TIMER_HZ;
        while (!ping_got && (int32_t)(timer_ticks() - end) < 0) {
            uint64_t f = irq_save();
            if (!ping_got) thread_wait(&ping_wait_obj, 5);
            irq_restore(f);
        }
        if (ping_got) {
            uint32_t ms = (ping_got_tick - sent) * (1000 / TIMER_HZ);
            got++;
            sum += ms;
            if (ms < best) best = ms;
            if (ms > worst) worst = ms;
            kprint("Reply from "); print_ip(dst); kprint(": ");
            if (ms) { kprint_dec(ms); kprint(" ms\n"); } else kprint("under 10 ms\n");
        } else {
            ping_waiting = false;
            kprint("No reply from "); print_ip(dst); kprint(" (2 s)\n");
        }
        if (ctrl_c()) { kprint("^C\n"); count = i + 1; break; }
        if (i + 1 < count) {                           /* a second apart */
            uint32_t next = sent + TIMER_HZ;
            while ((int32_t)(timer_ticks() - next) < 0) thread_sleep_ticks(2);
        }
    }
    kprint_dec((uint32_t)got); kprint(" of "); kprint_dec((uint32_t)count); kprint(" answered");
    if (got) { kprint(", "); kprint_dec(sum / (uint32_t)got); kprint(" ms on average"); }
    kprint(".\n");
}

void cmd_lookup(const char *args) {
    while (*args == ' ') args++;
    if (!*args) { kprint("usage: lookup <name>   e.g. lookup example.com\n"); return; }
    if (!have_card) { kprint("No network card.\n"); return; }
    if (!good_name(args)) { kprint("That isn't a name (letters, digits, - and dots).\n"); return; }
    if (!configured) { kprint("No address yet ('net' shows why).\n"); return; }
    uint32_t ip, left;
    mutex_lock(&dns_lock);
    if (cache_get(args, &ip, &left)) {
        mutex_unlock(&dns_lock);
        kprint(args); kprint(" is "); print_ip(ip);
        kprint("  (remembered; good for "); kprint_dec(left); kprint(" s more)\n");
        return;
    }
    uint32_t ips[8], ttl;
    const char *why = "";
    uint32_t start = timer_ticks();
    int n = dns_ask(args, ips, 8, &ttl, &why);
    if (n) cache_put(args, ips[0], ttl);
    mutex_unlock(&dns_lock);
    if (!n) { kprint("Can't look up "); kprint(args); kprint(": "); kprint(why); kprint(".\n"); return; }
    kprint(args); kprint(n == 1 ? " is " : " has these addresses: ");
    for (int i = 0; i < n; i++) { if (i) kprint(", "); print_ip(ips[i]); }
    kprint("\n(asked "); print_ip(my_dns ? my_dns : 0x01010101); kprint(", answered in ");
    kprint_dec((timer_ticks() - start) * (1000 / TIMER_HZ)); kprint(" ms; good for ");
    kprint_dec(ttl > 3600 ? 3600 : ttl); kprint(" s)\n");
}

/* ---------- fetch: web pages over plain HTTP (Ed8 V3) ---------- */
#define PAGE_MAX (1024 * 1024)

struct url { char host[256]; uint16_t port; char path[512]; bool https; };

static bool parse_url(const char *s, struct url *u) {
    memset(u, 0, sizeof *u);
    u->port = 80;
    if (strncmp(s, "https://", 8) == 0) { u->https = true; u->port = 443; s += 8; }
    else if (strncmp(s, "http://", 7) == 0) s += 7;
    size_t n = 0;
    while (*s && *s != '/' && *s != ':' && *s != ' ' && n < sizeof u->host - 1) u->host[n++] = *s++;
    u->host[n] = '\0';
    if (!n) return false;
    if (*s == ':') {
        s++;
        uint32_t p = 0;
        while (*s >= '0' && *s <= '9') p = p * 10 + (uint32_t)(*s++ - '0');
        if (!p || p > 65535) return false;
        u->port = (uint16_t)p;
    }
    n = 0;
    if (*s != '/') u->path[n++] = '/';
    while (*s && *s != ' ' && n < sizeof u->path - 1) u->path[n++] = *s++;
    u->path[n] = '\0';
    return true;
}

static char lc(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }
static bool starts_ci(const char *s, const char *p) { while (*p) if (lc(*s++) != lc(*p++)) return false; return true; }

/* The value of header `name` in the headers [h, end), copied into out. */
static bool header(const char *h, const char *end, const char *name, char *out, size_t max) {
    size_t nl = strlen(name);
    for (const char *p = h; p < end; ) {
        const char *e = p;
        while (e < end && *e != '\n') e++;
        if ((size_t)(e - p) > nl && starts_ci(p, name) && p[nl] == ':') {
            const char *v = p + nl + 1;
            while (v < e && *v == ' ') v++;
            size_t n = 0;
            while (v < e && *v != '\r' && n < max - 1) out[n++] = *v++;
            out[n] = '\0';
            return true;
        }
        p = e + 1;
    }
    return false;
}

/* Gets the page: *page (pmm pages, PAGE_MAX) holds the whole answer,
   headers and all. Returns its length, or a negative error. */
static long http_get(const struct url *u, char *page, uint32_t *ip_used) {
    const char *why = "";
    uint32_t ip;
    if (!net_resolve(u->host, &ip, &why)) { kprint("Can't find "); kprint(u->host); kprint(": "); kprint(why); kprint(".\n"); return -34; }
    *ip_used = ip;
    int h = net_connect(ip, u->port, 0);
    if (h < 0) return h;
    char req[1024];
    size_t n = 0;
    const char *parts[] = { "GET ", u->path, " HTTP/1.0\r\nHost: ", u->host,
                            "\r\nUser-Agent: CrimsonOS/8 (fetch)\r\nAccept: text/html, text/plain, */*\r\nConnection: close\r\n\r\n" };
    for (size_t i = 0; i < sizeof parts / sizeof parts[0]; i++)
        for (const char *p = parts[i]; *p && n < sizeof req - 1; p++) req[n++] = *p;
    long r = net_send(h, req, n, 0);
    if (r < 0) { net_close(h, 0); return r; }
    long total = 0;
    for (;;) {
        if (total >= PAGE_MAX - 1) break;
        long got = net_recv(h, page + total, (size_t)(PAGE_MAX - 1 - total), 15000, 0);
        if (got == 0) break;                               /* they closed: that's all */
        if (got < 0) { if (!total) { net_close(h, 0); return got; } break; }
        total += got;
        if (ctrl_c()) { kprint("^C\n"); break; }
    }
    net_close(h, 0);
    page[total] = '\0';
    return total;
}

/* Prints HTML as plain text: tags dropped (block ones become new lines),
   scripts and styles skipped, &amp; and friends turned back into
   characters, runs of spaces made one. At most `lines` lines. */
static void print_html(const char *s, const char *end, int lines) {
    int col = 0, shown = 0, blank = 1;
    bool space = false;
    while (s < end && shown < lines) {
        if (*s == '<') {
            const char *t = s + 1;
            bool closing = *t == '/';
            if (closing) t++;
            char tag[12]; int k = 0;
            while (t < end && k < 11 && ((*t >= 'a' && *t <= 'z') || (*t >= 'A' && *t <= 'Z') || (*t >= '0' && *t <= '9'))) tag[k++] = lc(*t++);
            tag[k] = '\0';
            if (!closing && (strcmp(tag, "script") == 0 || strcmp(tag, "style") == 0)) {   /* skip to its end */
                const char *close = strcmp(tag, "script") == 0 ? "</script" : "</style";
                while (s < end && !starts_ci(s, close)) s++;
            }
            while (s < end && *s != '>') s++;
            if (s < end) s++;
            static const char *const block[] = { "p", "br", "div", "h1", "h2", "h3", "h4", "h5", "h6", "li", "tr", "title", "ul", "ol", "table", "pre", "hr", "blockquote", "section", "article", "header", "footer", "nav" };
            for (size_t b = 0; b < sizeof block / sizeof block[0]; b++)
                if (strcmp(tag, block[b]) == 0) {
                    if (col) { kputc('\n'); col = 0; shown++; blank = 0; }
                    else if (!blank && (tag[0] == 'p' || tag[0] == 'h')) { kputc('\n'); shown++; blank = 1; }
                    space = false;
                    if (strcmp(tag, "li") == 0 && !closing) { kprint("  - "); col = 4; }
                    break;
                }
            continue;
        }
        char c = *s++;
        if (c == '&') {                                    /* entities */
            static const struct { const char *e; char c; } ent[] = {
                { "amp;", '&' }, { "lt;", '<' }, { "gt;", '>' }, { "quot;", '"' }, { "#39;", '\'' }, { "apos;", '\'' }, { "nbsp;", ' ' } };
            for (size_t e = 0; e < sizeof ent / sizeof ent[0]; e++)
                if (starts_ci(s, ent[e].e)) { c = ent[e].c; s += strlen(ent[e].e); break; }
        }
        if (c == '\r' || c == '\n' || c == '\t' || c == ' ') { space = col > 0; continue; }
        if ((unsigned char)c < 32) continue;
        if (space) { if (col >= 76) { kputc('\n'); col = 0; shown++; } else { kputc(' '); col++; } space = false; }
        if ((unsigned char)c >= 128) c = '?';               /* (beyond plain English letters, for now) */
        kputc(c);
        col++;
        blank = 0;
    }
    if (col) kputc('\n');
    if (shown >= lines) kprint("[...more: save the whole page with  fetch <address> <file>]\n");
}

void cmd_fetch(const char *args) {
    while (*args == ' ') args++;
    char addr[600], file[256] = "";
    size_t n = 0;
    while (*args && *args != ' ' && n < sizeof addr - 1) addr[n++] = *args++;
    addr[n] = '\0';
    while (*args == ' ') args++;
    for (n = 0; *args && *args != ' ' && n < sizeof file - 1; ) file[n++] = *args++;
    file[n] = '\0';
    struct url u;
    if (!addr[0] || !parse_url(addr, &u)) {
        kprint("usage: fetch <address> [file]   e.g. fetch example.com, fetch info.cern.ch\n"
               "Shows the page as text, or saves it into the file. Plain http only for now:\n"
               "https (most big sites) comes in the next version.\n");
        return;
    }
    if (!have_card) { kprint("No network card.\n"); return; }
    if (!configured) { kprint("No network address yet ('net' shows why).\n"); return; }
    uint32_t mem = pmm_alloc_pages(PAGE_MAX / PAGE_SIZE);
    if (!mem) { kprint("Not enough memory.\n"); return; }
    char *page = (char *)(uintptr_t)mem;
    for (int hop = 0; hop < 4; hop++) {
        if (u.https) {
            kprint("That's an https address: encrypted pages come in the next version (Ed8 V4).\n");
            break;
        }
        uint32_t ip = 0;
        uint32_t start = timer_ticks();
        long len = http_get(&u, page, &ip);
        if (len == -34) break;
        if (len < 0) { kprint("Couldn't get it from "); kprint(u.host); kprint(": "); kprint(net_error_text(len)); kprint(".\n"); break; }
        char *body = page;
        while (body + 3 < page + len && !(body[0] == '\r' && body[1] == '\n' && body[2] == '\r' && body[3] == '\n')) body++;
        if (body + 3 >= page + len) { kprint("That didn't look like a web page (no HTTP answer).\n"); break; }
        char *hdr_end = body;
        body += 4;
        int status = 0;
        const char *sp = page;
        while (sp < hdr_end && *sp != ' ') sp++;
        while (sp < hdr_end && *sp == ' ') sp++;
        while (sp < hdr_end && *sp >= '0' && *sp <= '9') status = status * 10 + (*sp++ - '0');
        char type[80] = "", loc[600] = "";
        header(page, hdr_end, "Content-Type", type, sizeof type);
        if (status >= 300 && status < 400 && header(page, hdr_end, "Location", loc, sizeof loc)) {
            kprint("(moved to "); kprint(loc); kprint(")\n");
            struct url next;
            if (loc[0] == '/') { next = u; size_t k = 0; for (; loc[k] && k < sizeof next.path - 1; k++) next.path[k] = loc[k]; next.path[k] = '\0'; }
            else if (!parse_url(loc, &next)) { kprint("Couldn't follow that.\n"); break; }
            u = next;
            continue;
        }
        long blen = len - (body - page);
        kprint("From "); kprint(u.host); kprint(" ("); print_ip(ip); kprint("): ");
        kprint_dec((uint32_t)status); kprint(status == 200 ? " OK, " : ", ");
        kprint_dec((uint32_t)blen); kprint(" bytes");
        if (type[0]) { kprint(", "); kprint(type); }
        kprint(" in "); kprint_dec((timer_ticks() - start) * (1000 / TIMER_HZ)); kprint(" ms\n");
        if (file[0]) {
            enum fs_result r = fs_write(file, body, (size_t)blen);
            if (r == FS_OK) { kprint("Saved it in "); kprint(file); kprint(".\n"); }
            else { kprint("Couldn't save it: "); kprint(fs_error_string(r)); kprint(".\n"); }
        } else {
            kputc('\n');
            bool html = starts_ci(type, "text/html") || !type[0];
            if (html) print_html(body, page + len, 60);
            else if (starts_ci(type, "text/")) { int lines = 0; for (char *c = body; c < page + len && lines < 60; c++) { kputc(*c); if (*c == '\n') lines++; } }
            else kprint("(it isn't text: save it with  fetch <address> <file>)\n");
        }
        break;
    }
    pmm_free_pages(mem, PAGE_MAX / PAGE_SIZE);
}
