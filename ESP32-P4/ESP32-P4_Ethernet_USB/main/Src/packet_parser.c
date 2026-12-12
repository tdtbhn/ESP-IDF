#include <string.h>
#include "packet_parser.h"

#define ETH_HDR_LEN             14
#define ETH_DST_OFFSET          0
#define ETH_SRC_OFFSET          6
#define ETH_TYPE_OFFSET         12
#define VLAN_TAG_LEN            4
#define VLAN_ID_MASK            0x0FFF

#define ETHERTYPE_IPV4          0x0800
#define ETHERTYPE_ARP           0x0806
#define ETHERTYPE_VLAN          0x8100
#define ETHERTYPE_QINQ          0x88A8
#define ETHERTYPE_IPV6          0x86DD

#define IPV4_MIN_HDR_LEN        20
#define IPV4_IHL_MASK           0x0F
#define IPV4_FRAG_OFFSET        6
#define IPV4_FRAG_MASK          0x1FFF
#define IPV4_PROTO_OFFSET       9
#define IPV4_SRC_OFFSET         12
#define IPV4_DST_OFFSET         16

#define IPV6_HDR_LEN            40
#define IPV6_NEXT_HDR_OFFSET    6
#define IPV6_SRC_OFFSET         8
#define IPV6_DST_OFFSET         24

#define L4_PORTS_LEN            4
#define TCP_MIN_HDR_LEN         20
#define UDP_HDR_LEN             8

#define IP_PROTO_ICMP           1
#define IP_PROTO_TCP            6
#define IP_PROTO_UDP            17
#define IP_PROTO_ICMPV6         58

static inline uint16_t read_be16(const uint8_t *p)
{
    return ((uint16_t)p[0] << 8) | p[1];
}

static inline uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static pkt_l4_proto_t l4_from_ip_proto(uint8_t ip_proto)
{
    switch (ip_proto) {
    case IP_PROTO_TCP:
        return PKT_L4_TCP;
    case IP_PROTO_UDP:
        return PKT_L4_UDP;
    case IP_PROTO_ICMP:
    case IP_PROTO_ICMPV6:
        return PKT_L4_ICMP;
    default:
        return PKT_L4_OTHER;
    }
}

/* Pull the ports out of a TCP or UDP header starting at l4_offset. Both put
 * source and destination in the first four bytes, so one path covers each. */
static void parse_ports(const uint8_t *frame, uint32_t len, uint32_t l4_offset, packet_info_t *out)
{
    if (out->l4 != PKT_L4_TCP && out->l4 != PKT_L4_UDP) {
        return;
    }

    uint32_t min_hdr = (out->l4 == PKT_L4_TCP) ? TCP_MIN_HDR_LEN : UDP_HDR_LEN;
    if (len < l4_offset + min_hdr) {
        return;
    }

    out->src_port = read_be16(frame + l4_offset);
    out->dst_port = read_be16(frame + l4_offset + 2);
    out->has_ports = true;
}

static void parse_ipv4(const uint8_t *frame, uint32_t len, uint32_t offset, packet_info_t *out)
{
    if (len < offset + IPV4_MIN_HDR_LEN) {
        return;
    }

    // The IPv4 header length is variable: IHL counts 32-bit words, so options
    // push the transport header past the usual 20 bytes. Reading ports at a
    // fixed +20 would silently decode the wrong bytes.
    uint32_t ihl = (frame[offset] & IPV4_IHL_MASK) * 4;
    if (ihl < IPV4_MIN_HDR_LEN || len < offset + ihl) {
        return;
    }

    out->l3 = PKT_L3_IPV4;
    out->src_ip = read_be32(frame + offset + IPV4_SRC_OFFSET);
    out->dst_ip = read_be32(frame + offset + IPV4_DST_OFFSET);
    out->ip_proto = frame[offset + IPV4_PROTO_OFFSET];

    // Only the first fragment carries the transport header; later ones start
    // mid-payload, where a "port" would be meaningless.
    if ((read_be16(frame + offset + IPV4_FRAG_OFFSET) & IPV4_FRAG_MASK) != 0) {
        out->is_fragment = true;
        return;
    }

    out->l4 = l4_from_ip_proto(out->ip_proto);
    parse_ports(frame, len, offset + ihl, out);
}

static void parse_ipv6(const uint8_t *frame, uint32_t len, uint32_t offset, packet_info_t *out)
{
    if (len < offset + IPV6_HDR_LEN) {
        return;
    }

    out->l3 = PKT_L3_IPV6;
    out->src_ip6 = frame + offset + IPV6_SRC_OFFSET;
    out->dst_ip6 = frame + offset + IPV6_DST_OFFSET;
    out->ip_proto = frame[offset + IPV6_NEXT_HDR_OFFSET];

    // No extension header walking: if the next header is not a transport we
    // recognise, it stays PKT_L4_OTHER with no ports.
    out->l4 = l4_from_ip_proto(out->ip_proto);
    parse_ports(frame, len, offset + IPV6_HDR_LEN, out);
}

void packet_parse(const uint8_t *frame, uint32_t len, packet_info_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (frame == NULL || len < ETH_HDR_LEN) {
        return;
    }

    out->dst_mac = frame + ETH_DST_OFFSET;
    out->src_mac = frame + ETH_SRC_OFFSET;

    uint16_t ethertype = read_be16(frame + ETH_TYPE_OFFSET);
    uint32_t offset = ETH_HDR_LEN;

    // A VLAN tag pushes the real EtherType 4 bytes further in. Loop, since
    // QinQ stacks more than one; the innermost tag is the one reported.
    while ((ethertype == ETHERTYPE_VLAN || ethertype == ETHERTYPE_QINQ) &&
            len >= offset + VLAN_TAG_LEN) {
        out->vlan_id = read_be16(frame + offset) & VLAN_ID_MASK;
        ethertype = read_be16(frame + offset + 2);
        offset += VLAN_TAG_LEN;
    }

    switch (ethertype) {
    case ETHERTYPE_ARP:
        out->l3 = PKT_L3_ARP;
        break;
    case ETHERTYPE_IPV4:
        parse_ipv4(frame, len, offset, out);
        break;
    case ETHERTYPE_IPV6:
        parse_ipv6(frame, len, offset, out);
        break;
    default:
        break;
    }
}
