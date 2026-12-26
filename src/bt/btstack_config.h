#ifndef _PICO_BTSTACK_BTSTACK_CONFIG_H
#define _PICO_BTSTACK_BTSTACK_CONFIG_H

// BTstack configuration for a Bluetooth Classic A2DP sink with AVRCP (no BLE).
// Based on pico-examples' Pico W Bluetooth config, the one its A2DP sink demo uses.

// BTstack features that can be enabled
#define ENABLE_LOG_INFO
#define ENABLE_LOG_ERROR
#define ENABLE_PRINTF_HEXDUMP

// BTstack configuration. buffers, sizes, ...
#define HCI_OUTGOING_PRE_BUFFER_SIZE 4
#define HCI_ACL_PAYLOAD_SIZE (1691 + 4)
#define HCI_ACL_CHUNK_SIZE_ALIGNMENT 4
// Room for two sources at once: "last one wins" needs the new source's connections to come up while the old
// one is being disconnected (bt.cpp). Two stream endpoints, so the new source finds a free one to configure
// while the old source still holds the other; only the current source's audio is played.
#define MAX_NR_AVDTP_CONNECTIONS 2
#define MAX_NR_AVDTP_STREAM_ENDPOINTS 2
#define MAX_NR_AVRCP_CONNECTIONS 4  // Controller and target role per source
#define MAX_NR_BTSTACK_LINK_KEY_DB_MEMORY_ENTRIES 2
#define MAX_NR_HCI_CONNECTIONS 2
#define MAX_NR_L2CAP_CHANNELS 10    // Per source: AVDTP signaling + media, AVCTP; plus SDP server + client, spares
#define MAX_NR_L2CAP_SERVICES 4     // SDP, AVDTP, AVCTP, one spare
#define MAX_NR_RFCOMM_CHANNELS 1
#define MAX_NR_RFCOMM_MULTIPLEXERS 1
#define MAX_NR_RFCOMM_SERVICES 1
#define MAX_NR_SERVICE_RECORD_ITEMS 4
#define MAX_NR_WHITELIST_ENTRIES 16

// Limit number of ACL/SCO Buffer to use by stack to avoid cyw43 shared bus overrun
#define MAX_NR_CONTROLLER_ACL_BUFFERS 3
#define MAX_NR_CONTROLLER_SCO_PACKETS 3

// Enable and configure HCI Controller to Host Flow Control to avoid cyw43 shared bus overrun
#define ENABLE_HCI_CONTROLLER_TO_HOST_FLOW_CONTROL
#define HCI_HOST_ACL_PACKET_LEN 1024
#define HCI_HOST_ACL_PACKET_NUM 3
#define HCI_HOST_SCO_PACKET_LEN 120
#define HCI_HOST_SCO_PACKET_NUM 3

// Link Key DB using TLV on top of Flash Sector interface (pairings survive a power cycle)
#define NVM_NUM_DEVICE_DB_ENTRIES 16
#define NVM_NUM_LINK_KEYS 16

// We don't give btstack a malloc, so use a fixed-size ATT DB.
#define MAX_ATT_DB_SIZE 512

// BTstack HAL configuration
#define HAVE_EMBEDDED_TIME_MS

// map btstack_assert onto Pico SDK assert()
#define HAVE_ASSERT

// Some USB dongles take longer to respond to HCI reset (e.g. BCM20702A).
#define HCI_RESET_RESEND_TIMEOUT_MS 1000

#define ENABLE_SOFTWARE_AES128
#define ENABLE_MICRO_ECC_FOR_LE_SECURE_CONNECTIONS

// No L2CAP Enhanced Retransmission Mode: only AVRCP browsing and cover art (not used here) need it. With it
// advertised, Windows asks for it on the AVRCP control channel, BTstack refuses, and Windows then drops AVRCP.

#endif // _PICO_BTSTACK_BTSTACK_CONFIG_H
