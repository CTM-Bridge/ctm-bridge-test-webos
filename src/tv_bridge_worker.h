#ifndef TV_BRIDGE_WORKER_H
#define TV_BRIDGE_WORKER_H

typedef struct tv_bridge_worker tv_bridge_worker_t;

typedef enum {
    TV_BRIDGE_KIND_HID = 0,
    TV_BRIDGE_KIND_DS4 = 4,
    TV_BRIDGE_KIND_DS5 = 5
} tv_bridge_kind_t;

typedef enum {
    TV_BRIDGE_AUDIO_OFF = 0,
    TV_BRIDGE_AUDIO_SPEAKER = 1,
    TV_BRIDGE_AUDIO_HEADSET = 2,
    TV_BRIDGE_AUDIO_BOTH = 3
} tv_bridge_audio_mode_t;

typedef struct {
    tv_bridge_kind_t kind;
    tv_bridge_audio_mode_t audio_mode;
    unsigned int latency_ms;
    unsigned int haptics_gain_centi;
    unsigned int headset_volume_percent;
    unsigned int speaker_volume_percent;
    unsigned int ds5_patch_high_nibble;
    unsigned int ds5_patch_low_nibble;
    unsigned int ds5_patch2_high_nibble;
    unsigned int ds5_patch2_low_nibble;
} tv_bridge_worker_settings_t;

typedef struct {
    char host[64];
    int port;
    char path[64];
    char bt_address[64];
    unsigned int vid;
    unsigned int pid;
    tv_bridge_worker_settings_t settings;
} tv_bridge_worker_config_t;

int tv_bridge_worker_start(tv_bridge_worker_t **out, const tv_bridge_worker_config_t *cfg);
void tv_bridge_worker_update_settings(tv_bridge_worker_t *worker,
                                      const tv_bridge_worker_settings_t *settings);
void tv_bridge_worker_stop(tv_bridge_worker_t *worker);

#endif
