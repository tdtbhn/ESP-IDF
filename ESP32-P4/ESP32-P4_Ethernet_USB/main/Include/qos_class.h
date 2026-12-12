/* Traffic classification for QoS.
 *
 * Maps a flow's transport protocol and ports onto a service class, and each
 * class onto a priority and a scheduler queue. Classification happens once
 * per flow rather than once per packet: the 5-tuple never changes, so there
 * is nothing to recompute as packets arrive.
 *
 * Port matching is deliberate groundwork, not a finished answer - see the
 * note on QUIC in qos_class.c.
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Service class a flow belongs to.
 */
typedef enum {
    QOS_CLASS_UNKNOWN = 0,  /*!< Nothing matched */
    QOS_CLASS_VOIP,         /*!< Calls: SIP, STUN/TURN, WebRTC media */
    QOS_CLASS_GAMING,       /*!< Real-time game traffic */
    QOS_CLASS_CONTROL,      /*!< Small, latency-critical: DNS, SSH, ICMP */
    QOS_CLASS_VIDEO,        /*!< Streaming media */
    QOS_CLASS_WEB,          /*!< Interactive browsing */
    QOS_CLASS_VPN,          /*!< Encrypted tunnel carrying unknown traffic */
    QOS_CLASS_BULK,         /*!< File transfer, backups, sync */
    QOS_CLASS_MAX
} qos_class_t;

/**
 * @brief Scheduler queue a class is served from.
 */
typedef enum {
    QOS_QUEUE_HIGH = 0,
    QOS_QUEUE_LOW,
    QOS_QUEUE_MAX
} qos_queue_t;

/**
 * @brief Classify a flow from its transport protocol and ports.
 *
 * Both ports are examined: the flow key stores endpoints in a canonical
 * order, so which one belongs to the server is not known in advance.
 *
 * @param[in] ip_proto IP protocol number.
 * @param[in] port_a One endpoint's port, 0 if the protocol has none.
 * @param[in] port_b The other endpoint's port.
 *
 * @return The matching class, or QOS_CLASS_UNKNOWN.
 */
qos_class_t qos_classify(uint8_t ip_proto, uint16_t port_a, uint16_t port_b);

/**
 * @brief Priority of a class, 7 being the most urgent.
 */
uint8_t qos_priority(qos_class_t cls);

/**
 * @brief Queue a class is served from.
 */
qos_queue_t qos_queue_for(qos_class_t cls);

/**
 * @brief Short name of a class, for logging.
 */
const char *qos_class_name(qos_class_t cls);

#ifdef __cplusplus
}
#endif
