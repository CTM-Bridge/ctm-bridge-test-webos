#ifndef CTM_UI_COMMON_H
#define CTM_UI_COMMON_H

/* Shared types, constants and global state for the ctm_bridge_lvgl_ui app.
 * Extracted verbatim from the original single-file lvgl_ui.c so the split is a
 * pure relocation: globals are defined once in ui_common.c and declared extern
 * here; every app/*.c includes this header. */

#include <SDL.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __linux__
#include <linux/hidraw.h>
#endif

#include "lvgl.h"
#include "draw/sdl/lv_draw_sdl.h"
#include "ctm_controller.h"   /* controller lifecycle + ctm_settings types */

/* ---- HID ioctl fallbacks (sysroot may predate these) -------------------- */
#ifndef HIDIOCGRAWINFO
struct hidraw_devinfo {
    unsigned int bustype;
    short vendor;
    short product;
};
#define HIDIOCGRAWINFO _IOR('H', 0x03, struct hidraw_devinfo)
#endif

#ifndef HIDIOCGRAWNAME
#define HIDIOCGRAWNAME(len) _IOC(_IOC_READ, 'H', 0x04, len)
#endif

#ifndef HIDIOCGRAWPHYS
#define HIDIOCGRAWPHYS(len) _IOC(_IOC_READ, 'H', 0x05, len)
#endif

#ifndef HIDIOCGRAWUNIQ
#define HIDIOCGRAWUNIQ(len) _IOC(_IOC_READ, 'H', 0x08, len)
#endif

#ifndef HIDIOCGRDESCSIZE
#define HIDIOCGRDESCSIZE _IOR('H', 0x01, int)
#endif

#define MAX_DEVICES 64
#define MAX_SESSIONS 32
#define TEXT_LEN 256
#define LOG_LEN 8192
#define CTM_AGENT_PORT 48054
#define CTM_BRIDGE_BASE_PORT 48055

typedef struct {
    char hidraw[32];
    char node[64];
    char name[TEXT_LEN];
    char phys[TEXT_LEN];
    char bus[16];
    char vid[16];
    char pid[16];
    char version[16];
    char mac[64];
    char usb_busid[64];
    char inputs[TEXT_LEN];
    char events[TEXT_LEN];
    int report_descriptor_bytes;
    uint16_t usage_page;     /* top-level HID usage page (interface class) */
    uint16_t usage;          /* top-level HID usage */
    char iface[20];          /* human label, e.g. "vendor 64B" / "keyboard 8B" */
    bool readable;
    bool writable;
} device_info_t;

typedef struct {
    device_info_t devices[MAX_DEVICES];
    int count;
    int input_count;
} scan_result_t;

typedef struct {
    char key[96];
    char name[TEXT_LEN];
    char bus[16];
    char vid[16];
    char pid[16];
    char mac[64];
    char usb_busid[64];
    int device_indices[MAX_DEVICES];
    int device_count;
    bool plugged;
} logical_device_t;

typedef struct {
    logical_device_t items[MAX_DEVICES];
    int count;
} logical_result_t;

typedef struct {
    char key[96];
    char busid[32];
    int port;
    ctm_controller_t *controller;   /* owns the in-process bridging session */
} bridge_session_t;

typedef struct {
    char key[96];
    tv_bridge_worker_settings_t settings;
    unsigned int headset_volume_percent;
    unsigned int speaker_volume_percent;
} ui_device_settings_t;

/* Puck expanded-view activity watch: one entry per HID interface (slot). The UI
 * drains each hidraw for traffic to show connected/idle — pure activity, no byte
 * interpretation (the TV stays blind). */
typedef struct {
    char node[64];       /* /dev/hidrawN */
    int  iface;          /* USB interface number (2-5 = Controller 0-3, 6 = service) */
    int  fd;             /* O_RDONLY|O_NONBLOCK; -1 = not watching */
    uint64_t last_ms;    /* CLOCK_MONOTONIC ms of last traffic */
    lv_obj_t *status;    /* row status label (rebound each render) */
} puck_slot_t;

/* One USB interface of the puck (from the device-dir sysfs walk). */
typedef struct { int num; char cls[8]; char node[64]; char dir[32]; } puck_if_t;

/* Cached puck USB enumeration — captured ONCE at physical plug (Stage 1) and
 * forwarded verbatim to Windows at bridge plug. The enumeration is static
 * (wireless controllers coming/going do not change it). */
#define PUCK_ENUM_MAX_IF    12
#define PUCK_ENUM_MAX_DESC  4096
#define PUCK_ENUM_MAX_RDESC 1024
typedef struct {
    int num;
    char cls[8];
    char node[64];
    int rdesc_len;
    uint8_t rdesc[PUCK_ENUM_MAX_RDESC];
} puck_enum_if_t;
typedef struct {
    int valid;
    char usbdir[256];
    char serial[64];
    int descriptors_len;
    uint8_t descriptors[PUCK_ENUM_MAX_DESC];   /* device + config + all ifaces + endpoints */
    int if_count;
    puck_enum_if_t ifs[PUCK_ENUM_MAX_IF];
} puck_enum_t;
extern puck_enum_t g_puck_enum;

/* ---- global state (defined in ui_common.c) ------------------------------ */
extern SDL_Window *g_window;
extern SDL_Renderer *g_renderer;
extern SDL_Texture *g_texture;
extern lv_disp_draw_buf_t g_draw_buf;
extern lv_disp_drv_t g_disp_drv;
extern lv_draw_sdl_drv_param_t g_sdl_param;

extern lv_obj_t *g_device_list;
extern lv_obj_t *g_status_label;
extern lv_obj_t *g_detail_panel;
extern lv_obj_t *g_log_area;
extern lv_obj_t *g_debug_button_label;
extern lv_obj_t *g_latency_value_label;
extern lv_obj_t *g_haptics_value_label;
extern lv_obj_t *g_headset_volume_value_label;
extern lv_obj_t *g_speaker_volume_value_label;
extern lv_obj_t *g_detail_status_label;   /* live bridging-status strip */
extern puck_slot_t g_puck_slots[8];        /* puck expanded-view activity rows */
extern int g_puck_slot_count;
extern char g_puck_watch_key[96];          /* logical key whose slots we're watching */
extern bool g_puck_watch_plugged;          /* the watched puck is bridged (fds released) */
extern lv_obj_t *g_ds5_patch_high_value_label;
extern lv_obj_t *g_ds5_patch_low_value_label;
extern lv_obj_t *g_ds5_patch2_high_value_label;
extern lv_obj_t *g_ds5_patch2_low_value_label;
extern lv_obj_t *g_row_buttons[MAX_DEVICES];
extern lv_obj_t *g_plug_labels[MAX_DEVICES];
extern lv_obj_t *g_expand_labels[MAX_DEVICES];
extern scan_result_t g_scan;
extern logical_result_t g_devices;
extern int g_selected_index;
extern char g_selected_key[96];
extern char g_plugged_keys[MAX_DEVICES][96];
extern int g_plugged_key_count;
extern char g_expanded_keys[MAX_DEVICES][96];
extern int g_expanded_key_count;
extern bridge_session_t g_sessions[MAX_SESSIONS];
extern int g_session_count;
extern ui_device_settings_t g_settings[MAX_DEVICES];
extern int g_settings_count;
extern char g_agent_host[64];
extern int g_agent_port;
extern bool g_agent_online;
extern int g_device_list_width;
extern bool g_debug_visible;
extern bool g_running;
extern pthread_t g_stop_sniff_thread;
extern bool g_stop_sniff_thread_started;
extern pthread_mutex_t g_bt_mac_mutex;
extern char g_bt_macs[MAX_DEVICES][64];
extern int g_bt_mac_count;

extern char g_log[LOG_LEN];
extern size_t g_log_used;

extern uint32_t g_key;
extern bool g_key_pending;
extern int g_pointer_x;
extern int g_pointer_y;
extern bool g_pointer_down;

/* ---- ui_common.c: log + generic string/file helpers ---- */
void log_append(const char *fmt, ...);
void ctm_ui_log_flush(void);   /* UI-thread: push buffered log to the console */
int count_dir_entries(const char *path);
int read_text_file(const char *path, char *out, size_t out_len);
void join_path(char *out, size_t out_len, const char *a, const char *b);
bool starts_with(const char *text, const char *prefix);
char ascii_lower(char c);
bool contains_ci(const char *text, const char *needle);
bool valid_bt_address(const char *s);
void append_unique(char *dst, size_t dst_len, const char *value);

/* ---- ui_devices.c: enumeration + classification + logical model ---- */
device_info_t *find_or_add_device(scan_result_t *result, const char *hidraw);
device_info_t *find_or_add_input_device(scan_result_t *result, const char *input_name,
                                        const char *usb_busid);
void usb_busid_from_input_path(const char *input_path, char *out, size_t out_len);
void inspect_hidraw(device_info_t *dev);
const char *bus_label(const char *bus);
bool is_steam_puck_device(const device_info_t *dev);
bool is_ds5_device(const device_info_t *dev);
bool is_ds4_device(const device_info_t *dev);
bool is_xbox_pid(const char *pid);
bool is_xbox_device(const device_info_t *dev);
bool is_xpad_compatible_pid(const char *vid, const char *pid);
bool is_gulikit_named_device(const char *name);
bool is_xpad_input_only_candidate(const char *bus, const char *vid, const char *pid,
                                  const char *name, const char *usb_busid);
void steam_root_from_phys(const char *phys, char *out, size_t out_len);
void logical_key_for_device(const device_info_t *dev, char *out, size_t out_len);
void logical_name_for_device(const device_info_t *dev, char *out, size_t out_len);
bool plug_key_is_set(const char *key);
void set_plug_key(const char *key, bool plugged);
bool expand_key_is_set(const char *key);
void set_expand_key(const char *key, bool expanded);
bool logical_device_can_expand(const logical_device_t *item);
logical_device_t *find_or_add_logical_device(logical_result_t *logical,
                                             const device_info_t *dev, int scan_index);
void build_logical_devices(const scan_result_t *scan, logical_result_t *logical);
void enumerate_devices(scan_result_t *result);
/* Resolve the puck's USB device dir (e.g. .../usb5/5-1) via /sys/class/input ->
 * /sys/devices (host controller derived, never hardcoded). Returns 0 on success.
 * Enumerate its interfaces (sorted by interface number) into out[]. Shared by the
 * expanded list (controller/service slots) and the detail panel. */
int puck_usb_device_dir(const char *vid, const char *pid, char *out, size_t out_len);
int puck_enumerate_ifaces(const char *usbdir, puck_if_t *out, int max);
int puck_enum_capture(const char *vid, const char *pid);   /* Stage 1: cache enumeration */

/* ---- ui_bridge.c: settings store + agent client + sessions + plug ---- */
tv_bridge_worker_settings_t default_settings_for_item(const logical_device_t *item);
ui_device_settings_t *ui_record_for_item(const logical_device_t *item);
tv_bridge_worker_settings_t *settings_for_item(const logical_device_t *item);
void apply_settings_to_session(const logical_device_t *item);
int run_child_wait(char *const argv[]);
void stop_sniff_once(const char *mac);
void *stop_sniff_worker(void *arg);
void publish_bt_macs(void);
bool discover_agent_once(void);
int send_agent_command(const char *command, char *response, size_t response_len);
int session_index_for_key(const char *key);
int next_bridge_port(void);
int first_scan_index_for_item(const logical_device_t *item);
void make_bridge_busid(const logical_device_t *item, char *out, size_t out_len);
bool add_session(const char *key, const char *busid, ctm_controller_t *controller, int port);
void stop_session(const char *key);
void release_local_sessions_on_exit(void);
const char *bridge_kind_for_item(const logical_device_t *item);
bool plug_in_item(logical_device_t *item);
bool plug_in_node(logical_device_t *item, int scan_index);   /* bridge ONE chosen hidraw */
void node_session_key(const logical_device_t *item, int scan_index, char *out, size_t out_len);

/* ---- per-controller detail windows (ui_window_*.c) ---- */
const char *audio_mode_name(tv_bridge_audio_mode_t mode);
lv_obj_t *detail_label(lv_obj_t *parent, const char *text, int x, int y, int w,
                       const lv_font_t *font, lv_color_t color);
int detail_add_identity(lv_obj_t *parent, const logical_device_t *item, int y, int width);
int detail_add_audio_modes(lv_obj_t *parent, const tv_bridge_worker_settings_t *settings,
                           int y, int width);
int detail_add_slider(lv_obj_t *parent, const char *label_text, int value, int min, int max,
                      int y, int width, int which);
void build_generic_detail(lv_obj_t *parent, const logical_device_t *item, int width);
void build_ds4_detail(lv_obj_t *parent, const logical_device_t *item,
                      tv_bridge_worker_settings_t *settings, int width);
void build_ds5_detail(lv_obj_t *parent, const logical_device_t *item,
                      tv_bridge_worker_settings_t *settings, int width);
void build_xbox_detail(lv_obj_t *parent, const logical_device_t *item,
                       tv_bridge_worker_settings_t *settings, int width);
void build_steam_puck_detail(lv_obj_t *parent, const logical_device_t *item, int width);
void update_details(void);

#endif /* CTM_UI_COMMON_H */
