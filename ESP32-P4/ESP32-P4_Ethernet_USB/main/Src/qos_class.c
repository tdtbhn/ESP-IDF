#include <stddef.h>
#include <stdbool.h>
#include "qos_class.h"

#define IP_PROTO_ICMP           1
#define IP_PROTO_TCP            6
#define IP_PROTO_UDP            17
#define IP_PROTO_ICMPV6         58

/* A port rule. `proto` of 0 matches both TCP and UDP. Ranges are inclusive;
 * a single port sets first == last. */
typedef struct {
    uint8_t proto;
    uint16_t first;
    uint16_t last;
    qos_class_t cls;
} port_rule_t;

/* ---------------------------------------------------------------------------
 * Site-specific rules. Edit these for your own network.
 *
 * Checked before the well-known port table below, so they win. Kept separate
 * because these are local facts, not standards - somebody reading the table
 * below should not have to wonder why an arbitrary high port appears in it.
 * ------------------------------------------------------------------------ */
static const port_rule_t s_site_rules[] = {
    // SSH on a non-default port. Worth noting the limitation this inherits:
    // an interactive shell and an scp of a large file share this port, so a
    // bulk transfer over SSH is promoted to the high queue along with the
    // keystrokes. Ports cannot separate the two; behaviour can.
    { IP_PROTO_TCP, 2234, 2234, QOS_CLASS_CONTROL },

    // ZeroTier. Deliberately NOT in the high queue: a VPN tunnel carries
    // whatever the user puts through it, and this one was the largest flow
    // by volume in testing. Promoting a tunnel of unknown content is exactly
    // how a priority queue ends up holding the bulk traffic it was meant to
    // protect against. Classified only so it stops sitting in "unknown".
    { IP_PROTO_UDP, 9993, 9993, QOS_CLASS_VPN },
};

/* Ordered most specific first: the first match wins, so narrow real-time
 * ranges are tested before the catch-all web ports.
 *
 * The uncomfortable truth this table cannot hide: on a modern network almost
 * everything arrives on 443, and increasingly on UDP/443 as QUIC rather than
 * TCP. A browser tab, a 4K stream and a multi-gigabyte download are then
 * indistinguishable by port alone - they all land in QOS_CLASS_WEB. Splitting
 * those apart needs per-flow behaviour (packet sizes, rate, inter-arrival
 * time), which is exactly what the flow table already measures and what a
 * model would later learn from. */
static const port_rule_t s_rules[] = {
    // Voice and real-time media
    { IP_PROTO_UDP, 5060, 5061, QOS_CLASS_VOIP },      // SIP
    { IP_PROTO_TCP, 5060, 5061, QOS_CLASS_VOIP },
    { IP_PROTO_UDP, 3478, 3481, QOS_CLASS_VOIP },      // STUN / TURN, WebRTC setup
    { IP_PROTO_UDP, 16384, 16482, QOS_CLASS_VOIP },    // Common RTP range

    // Games that use well-known ports
    { IP_PROTO_UDP, 27015, 27020, QOS_CLASS_GAMING },  // Source engine
    { IP_PROTO_UDP, 3074, 3074, QOS_CLASS_GAMING },    // Xbox Live
    { IP_PROTO_UDP, 3479, 3480, QOS_CLASS_GAMING },    // PlayStation Network

    // Small and latency-critical: a slow lookup delays everything after it
    { 0, 53, 53, QOS_CLASS_CONTROL },                  // DNS
    { IP_PROTO_UDP, 123, 123, QOS_CLASS_CONTROL },     // NTP
    { IP_PROTO_TCP, 22, 22, QOS_CLASS_CONTROL },       // SSH
    { IP_PROTO_TCP, 853, 853, QOS_CLASS_CONTROL },     // DNS over TLS

    // Streaming with dedicated ports
    { 0, 1935, 1935, QOS_CLASS_VIDEO },                // RTMP
    { IP_PROTO_UDP, 554, 554, QOS_CLASS_VIDEO },       // RTSP

    // Bulk transfer
    { IP_PROTO_TCP, 20, 21, QOS_CLASS_BULK },          // FTP
    { IP_PROTO_TCP, 445, 445, QOS_CLASS_BULK },        // SMB
    { IP_PROTO_TCP, 873, 873, QOS_CLASS_BULK },        // rsync
    { IP_PROTO_TCP, 6881, 6889, QOS_CLASS_BULK },      // BitTorrent

    // Web last: the widest net, and where QUIC on UDP/443 also lands
    { IP_PROTO_TCP, 443, 443, QOS_CLASS_WEB },
    { IP_PROTO_UDP, 443, 443, QOS_CLASS_WEB },         // QUIC / HTTP-3
    { IP_PROTO_TCP, 80, 80, QOS_CLASS_WEB },
    { IP_PROTO_TCP, 8080, 8080, QOS_CLASS_WEB },
};

static bool rule_matches(const port_rule_t *rule, uint8_t ip_proto, uint16_t port)
{
    if (rule->proto != 0 && rule->proto != ip_proto) {
        return false;
    }
    return port >= rule->first && port <= rule->last;
}

static qos_class_t match_table(const port_rule_t *rules, size_t count,
                               uint8_t ip_proto, uint16_t port_a, uint16_t port_b)
{
    for (size_t i = 0; i < count; i++) {
        if (rule_matches(&rules[i], ip_proto, port_a) ||
                rule_matches(&rules[i], ip_proto, port_b)) {
            return rules[i].cls;
        }
    }
    return QOS_CLASS_UNKNOWN;
}

qos_class_t qos_classify(uint8_t ip_proto, uint16_t port_a, uint16_t port_b)
{
    // Ping and neighbour discovery are tiny and latency-visible.
    if (ip_proto == IP_PROTO_ICMP || ip_proto == IP_PROTO_ICMPV6) {
        return QOS_CLASS_CONTROL;
    }

    // Local rules first, so they can override a well-known port.
    qos_class_t cls = match_table(s_site_rules, sizeof(s_site_rules) / sizeof(s_site_rules[0]),
                                  ip_proto, port_a, port_b);
    if (cls != QOS_CLASS_UNKNOWN) {
        return cls;
    }

    return match_table(s_rules, sizeof(s_rules) / sizeof(s_rules[0]),
                       ip_proto, port_a, port_b);
}

uint8_t qos_priority(qos_class_t cls)
{
    switch (cls) {
    case QOS_CLASS_VOIP:    return 7;
    case QOS_CLASS_GAMING:  return 6;
    case QOS_CLASS_CONTROL: return 6;
    case QOS_CLASS_VIDEO:   return 5;
    case QOS_CLASS_WEB:     return 4;
    case QOS_CLASS_VPN:     return 4;
    case QOS_CLASS_BULK:    return 2;
    default:                return 3;   // unknown sits below web, above bulk
    }
}

qos_queue_t qos_queue_for(qos_class_t cls)
{
    switch (cls) {
    case QOS_CLASS_VOIP:
    case QOS_CLASS_GAMING:
    case QOS_CLASS_CONTROL:
        return QOS_QUEUE_HIGH;
    default:
        // Web stays in the low queue on purpose. Nearly all traffic is 443,
        // so promoting it would put everything in the high queue and leave
        // the scheduler with nothing to prioritise against.
        return QOS_QUEUE_LOW;
    }
}

const char *qos_class_name(qos_class_t cls)
{
    switch (cls) {
    case QOS_CLASS_VOIP:    return "voip";
    case QOS_CLASS_GAMING:  return "game";
    case QOS_CLASS_CONTROL: return "ctrl";
    case QOS_CLASS_VIDEO:   return "video";
    case QOS_CLASS_WEB:     return "web";
    case QOS_CLASS_VPN:     return "vpn";
    case QOS_CLASS_BULK:    return "bulk";
    default:                return "unkn";
    }
}
