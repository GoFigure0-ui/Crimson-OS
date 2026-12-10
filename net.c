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
               router's and the name server's when we start.

   The firewall: an incoming packet is only let in if it answers something
   we asked for (a reply to our ping, a DHCP answer to our request, ARP
   addressed to us). Everything else is dropped and counted ('firewall').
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
        drop(src, PROTO_UDP, dport);
        return;
    }
    if (h->proto == PROTO_TCP && blen >= 4) { drop(src, PROTO_TCP, (uint16_t)(body[2] << 8 | body[3])); return; }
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
        kprint("Name server: "); print_ip(my_dns); kprint("  (names come in the next version)\n");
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
           "for: replies to our pings, DHCP answers to our requests, and ARP about us.\n"
           "Nothing else can reach Crimson OS: no one can connect in, or ping it.\n\n");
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
    if (!parse_ip(args, &dst)) {
        kprint("usage: ping <address> [count]   e.g. ping 1.1.1.1   (names like example.com come\n"
               "in the next version)\n");
        return;
    }
    const char *c = args;
    while (*c && *c != ' ') c++;
    while (*c == ' ') c++;
    int count = 4;
    if (*c >= '0' && *c <= '9') { count = 0; while (*c >= '0' && *c <= '9') count = count * 10 + (*c++ - '0'); }
    if (count < 1) count = 1;
    if (count > 100) count = 100;
    if (!have_card) { kprint("No network card.\n"); return; }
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
