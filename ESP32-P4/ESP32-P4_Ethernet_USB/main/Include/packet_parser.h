/* Read-only header parsing for bridged Ethernet frames.
 *
 * Walks Ethernet -> IPv4/IPv6 -> TCP/UDP/ICMP far enough to produce the
 * 5-tuple, and nothing further: payload is never inspected. Shared by the
 * traffic counters and, later, the flow table, so both classify a frame the
 * same way.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PKT_IPV6_ADDR_LEN   16
#define PKT_MAC_ADDR_LEN    6

/**
 * @brief Network layer protocol carried by a frame.
 */
typedef enum {
    PKT_L3_UNKNOWN = 0, /*!< Not recognised, or the frame was too short */
    PKT_L3_ARP,
    PKT_L3_IPV4,
    PKT_L3_IPV6,
} pkt_l3_proto_t;

/**
 * @brief Transport layer protocol carried by a frame.
 */
typedef enum {
    PKT_L4_NONE = 0,    /*!< No transport header: not IP, or a non-first fragment */
    PKT_L4_TCP,
    PKT_L4_UDP,
    PKT_L4_ICMP,        /*!< ICMP or ICMPv6 */
    PKT_L4_OTHER,       /*!< An IP protocol number we do not decode */
} pkt_l4_proto_t;

/**
 * @brief Everything parsed out of one frame.
 *
 * @note @c src_mac, @c dst_mac, @c src_ip6 and @c dst_ip6 point into the
 *       caller's frame buffer rather than copying it. They are valid only as
 *       long as that buffer is, and are NULL when not applicable.
 */
typedef struct {
    const uint8_t *src_mac;     /*!< Source MAC, PKT_MAC_ADDR_LEN bytes */
    const uint8_t *dst_mac;     /*!< Destination MAC, PKT_MAC_ADDR_LEN bytes */
    uint16_t vlan_id;           /*!< VLAN id, or 0 when the frame is untagged */

    pkt_l3_proto_t l3;
    uint32_t src_ip;            /*!< IPv4 source, host byte order */
    uint32_t dst_ip;            /*!< IPv4 destination, host byte order */
    const uint8_t *src_ip6;     /*!< IPv6 source, PKT_IPV6_ADDR_LEN bytes */
    const uint8_t *dst_ip6;     /*!< IPv6 destination, PKT_IPV6_ADDR_LEN bytes */
    uint8_t ip_proto;           /*!< Raw IP protocol number, 0 if not IP */
    bool is_fragment;           /*!< A non-first IP fragment, so no ports */

    pkt_l4_proto_t l4;
    bool has_ports;             /*!< Whether @c src_port / @c dst_port are set */
    uint16_t src_port;          /*!< Host byte order, ready to compare to 443 etc. */
    uint16_t dst_port;          /*!< Host byte order */
} packet_info_t;

/**
 * @brief Parse one frame.
 *
 * Every read is bounds-checked against @p len: frames come straight off the
 * wire, so nothing about their contents may be assumed. Anything that cannot
 * be decoded degrades to PKT_L3_UNKNOWN / PKT_L4_NONE rather than failing.
 *
 * @note IPv6 extension headers are not walked. A frame carrying them reports
 *       PKT_L4_OTHER with no ports.
 *
 * @param[in] frame Frame, starting at the Ethernet header. May be NULL.
 * @param[in] len Frame length in bytes.
 * @param[out] out Parse result, always fully initialised.
 */
void packet_parse(const uint8_t *frame, uint32_t len, packet_info_t *out);

#ifdef __cplusplus
}
#endif
