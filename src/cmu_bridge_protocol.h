#ifndef CMU_BRIDGE_PROTOCOL_H
#define CMU_BRIDGE_PROTOCOL_H

#include <stdint.h>

#define CMUB_MAGIC 0x54424d43u
#define CMUB_VERSION 1u
#define CMUB_FLAG_OK 0x00000001u
#define CMUB_FLAG_PACED 0x00000002u
#define CMUB_MAX_PAYLOAD 65536u

enum cmub_message_type {
    CMUB_MSG_HELLO = 1,
    CMUB_MSG_HOST_CONFIG = 2,
    CMUB_MSG_INPUT_REPORT = 3,
    CMUB_MSG_OUTPUT_REPORT = 4,
    CMUB_MSG_FEATURE_GET = 5,
    CMUB_MSG_FEATURE_REPORT = 6,
    CMUB_MSG_LOG = 7,
    CMUB_MSG_ERROR = 8,
    CMUB_MSG_FEATURE_SET = 9
};

#pragma pack(push, 1)
typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t type;
    uint32_t flags;
    uint32_t sequence;
    uint64_t timestamp_us;
    uint32_t request_id;
    uint32_t payload_len;
} cmub_header_t;

typedef struct {
    uint16_t vendor_id;
    uint16_t product_id;
    uint16_t version;
    uint16_t bus;
    uint16_t input_report_len;
    uint16_t output_report_len;
    uint16_t feature_report_len;
    uint16_t flags;
    char path[64];
    char serial[64];
    char product[64];
    char manufacturer[64];
} cmub_device_caps_t;

typedef struct {
    uint32_t report_descriptor_len;
    uint8_t reserved[28];
} cmub_hid_descriptor_info_t;

typedef struct {
    uint32_t bt_pace_us;
    uint16_t input_report_len;
    uint16_t output_report_len;
    uint16_t feature_report_len;
    uint8_t paced_report_count;
    uint8_t paced_report_ids[16];
    uint8_t reserved[31];
} cmub_host_config_t;
#pragma pack(pop)

#endif
