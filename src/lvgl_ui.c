#include <SDL.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/hidraw.h>
#endif

#include "lvgl.h"
#include "draw/sdl/lv_draw_sdl.h"
#include "tv_bridge_worker.h"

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
#define CTM_USBIP_PORT 3240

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
    pid_t pid;
    int port;
    bool usbip_export;
    tv_bridge_worker_t *worker;
} bridge_session_t;

typedef struct {
    char key[96];
    tv_bridge_worker_settings_t settings;
    unsigned int headset_volume_percent;
    unsigned int speaker_volume_percent;
} ui_device_settings_t;

static SDL_Window *g_window;
static SDL_Renderer *g_renderer;
static SDL_Texture *g_texture;
static lv_disp_draw_buf_t g_draw_buf;
static lv_disp_drv_t g_disp_drv;
static lv_draw_sdl_drv_param_t g_sdl_param;

static lv_obj_t *g_device_list;
static lv_obj_t *g_status_label;
static lv_obj_t *g_detail_panel;
static lv_obj_t *g_log_area;
static lv_obj_t *g_debug_button_label;
static lv_obj_t *g_latency_value_label;
static lv_obj_t *g_haptics_value_label;
static lv_obj_t *g_headset_volume_value_label;
static lv_obj_t *g_speaker_volume_value_label;
static lv_obj_t *g_ds5_patch_high_value_label;
static lv_obj_t *g_ds5_patch_low_value_label;
static lv_obj_t *g_ds5_patch2_high_value_label;
static lv_obj_t *g_ds5_patch2_low_value_label;
static lv_obj_t *g_row_buttons[MAX_DEVICES];
static lv_obj_t *g_plug_labels[MAX_DEVICES];
static lv_obj_t *g_expand_labels[MAX_DEVICES];
static scan_result_t g_scan;
static logical_result_t g_devices;
static int g_selected_index = -1;
static char g_selected_key[96];
static char g_plugged_keys[MAX_DEVICES][96];
static int g_plugged_key_count;
static char g_expanded_keys[MAX_DEVICES][96];
static int g_expanded_key_count;
static bridge_session_t g_sessions[MAX_SESSIONS];
static int g_session_count;
static ui_device_settings_t g_settings[MAX_DEVICES];
static int g_settings_count;
static pid_t g_usbip_exporter_pid = -1;
static char g_agent_host[64];
static int g_agent_port = CTM_AGENT_PORT;
static bool g_agent_online;
static int g_device_list_width;
static bool g_debug_visible = true;
static bool g_running = true;
static pthread_t g_stop_sniff_thread;
static bool g_stop_sniff_thread_started;
static pthread_mutex_t g_bt_mac_mutex = PTHREAD_MUTEX_INITIALIZER;
static char g_bt_macs[MAX_DEVICES][64];
static int g_bt_mac_count;

static char g_log[LOG_LEN];
static size_t g_log_used;

static uint32_t g_key;
static bool g_key_pending;
static int g_pointer_x;
static int g_pointer_y;
static bool g_pointer_down;

static void render_device_list(void);
static const char *bridge_kind_for_item(const logical_device_t *item);
static int session_index_for_key(const char *key);
static void update_details(void);

static void log_append(const char *fmt, ...)
{
    char body[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);

    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);

    char line[640];
    int written = snprintf(line, sizeof(line), "[%02d:%02d:%02d] %s\n",
                           tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec, body);
    if (written <= 0) {
        return;
    }
    if ((size_t)written >= sizeof(line)) {
        written = (int)sizeof(line) - 1;
        line[written] = '\0';
    }

    if (g_log_used + (size_t)written + 1 >= sizeof(g_log)) {
        size_t keep = sizeof(g_log) / 2;
        if (g_log_used < keep) {
            keep = g_log_used;
        }
        memmove(g_log, g_log + g_log_used - keep, keep);
        g_log_used = keep;
        g_log[g_log_used] = '\0';
    }

    memcpy(g_log + g_log_used, line, (size_t)written);
    g_log_used += (size_t)written;
    g_log[g_log_used] = '\0';

    fputs(line, stderr);
    fflush(stderr);

    if (g_log_area) {
        lv_textarea_set_text(g_log_area, g_log);
        lv_textarea_set_cursor_pos(g_log_area, LV_TEXTAREA_CURSOR_LAST);
    }
}

static int count_dir_entries(const char *path)
{
    DIR *dir = opendir(path);
    if (!dir) {
        return -1;
    }
    int count = 0;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, ".") != 0 && strcmp(ent->d_name, "..") != 0) {
            count++;
        }
    }
    closedir(dir);
    return count;
}

static int read_text_file(const char *path, char *out, size_t out_len)
{
    if (!out || out_len == 0) {
        return -1;
    }
    out[0] = '\0';

    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }

    ssize_t n = read(fd, out, out_len - 1);
    close(fd);
    if (n < 0) {
        out[0] = '\0';
        return -1;
    }
    out[n] = '\0';
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' ' || out[n - 1] == '\t')) {
        out[--n] = '\0';
    }
    return 0;
}

static void join_path(char *out, size_t out_len, const char *a, const char *b)
{
    snprintf(out, out_len, "%s/%s", a, b);
}

static bool starts_with(const char *text, const char *prefix)
{
    return strncmp(text, prefix, strlen(prefix)) == 0;
}

static char ascii_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static bool contains_ci(const char *text, const char *needle)
{
    if (!text || !needle || !needle[0]) return false;
    size_t needle_len = strlen(needle);
    for (const char *p = text; *p; ++p) {
        size_t i = 0;
        while (i < needle_len && p[i] &&
               ascii_lower(p[i]) == ascii_lower(needle[i])) {
            ++i;
        }
        if (i == needle_len) return true;
    }
    return false;
}

static bool valid_bt_address(const char *s)
{
    if (!s || strlen(s) != 17) {
        return false;
    }
    for (int i = 0; i < 17; ++i) {
        if ((i + 1) % 3 == 0) {
            if (s[i] != ':') return false;
        } else {
            if (!((s[i] >= '0' && s[i] <= '9') ||
                  (s[i] >= 'a' && s[i] <= 'f') ||
                  (s[i] >= 'A' && s[i] <= 'F'))) {
                return false;
            }
        }
    }
    return true;
}

static void append_unique(char *dst, size_t dst_len, const char *value)
{
    if (!value || !value[0]) {
        return;
    }
    if (strstr(dst, value)) {
        return;
    }
    size_t used = strlen(dst);
    snprintf(dst + used, dst_len - used, "%s%s", used ? ", " : "", value);
}

static device_info_t *find_or_add_device(scan_result_t *result, const char *hidraw)
{
    for (int i = 0; i < result->count; ++i) {
        if (strcmp(result->devices[i].hidraw, hidraw) == 0) {
            return &result->devices[i];
        }
    }
    if (result->count >= MAX_DEVICES) {
        return NULL;
    }

    device_info_t *dev = &result->devices[result->count++];
    memset(dev, 0, sizeof(*dev));
    snprintf(dev->hidraw, sizeof(dev->hidraw), "%s", hidraw);
    snprintf(dev->node, sizeof(dev->node), "/dev/%s", hidraw);
    return dev;
}

static device_info_t *find_or_add_input_device(scan_result_t *result,
                                               const char *input_name,
                                               const char *usb_busid)
{
    for (int i = 0; i < result->count; ++i) {
        device_info_t *dev = &result->devices[i];
        if (dev->hidraw[0]) {
            continue;
        }
        if (usb_busid && usb_busid[0] && strcmp(dev->usb_busid, usb_busid) == 0) {
            return dev;
        }
        if (input_name && input_name[0] && strstr(dev->inputs, input_name)) {
            return dev;
        }
    }
    if (result->count >= MAX_DEVICES) {
        return NULL;
    }

    device_info_t *dev = &result->devices[result->count++];
    memset(dev, 0, sizeof(*dev));
    if (usb_busid && usb_busid[0]) {
        snprintf(dev->usb_busid, sizeof(dev->usb_busid), "%s", usb_busid);
    }
    return dev;
}

static void usb_busid_from_input_path(const char *input_path, char *out, size_t out_len)
{
    out[0] = '\0';
    char device_link[PATH_MAX];
    char real[PATH_MAX];
    snprintf(device_link, sizeof(device_link), "%s/device", input_path);
    if (!realpath(device_link, real)) {
        return;
    }

    char copy[PATH_MAX];
    snprintf(copy, sizeof(copy), "%s", real);
    char *save = NULL;
    for (char *part = strtok_r(copy, "/", &save); part; part = strtok_r(NULL, "/", &save)) {
        if (!strchr(part, '-')) {
            continue;
        }
        if (strchr(part, ':')) {
            char tmp[64];
            snprintf(tmp, sizeof(tmp), "%s", part);
            char *colon = strchr(tmp, ':');
            if (colon) *colon = '\0';
            snprintf(out, out_len, "%s", tmp);
            return;
        }
        if (part[0] >= '0' && part[0] <= '9') {
            snprintf(out, out_len, "%s", part);
        }
    }
}

static void inspect_hidraw(device_info_t *dev)
{
    if (!dev || !dev->node[0]) {
        return;
    }

    struct stat st;
    if (stat(dev->node, &st) != 0) {
        return;
    }

    int fd = open(dev->node, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd >= 0) {
        dev->readable = true;
        dev->writable = true;
    } else {
        fd = open(dev->node, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0) {
            dev->readable = true;
        }
    }
    if (fd < 0) {
        return;
    }

    struct hidraw_devinfo info;
    memset(&info, 0, sizeof(info));
    if (ioctl(fd, HIDIOCGRAWINFO, &info) == 0) {
        if (!dev->bus[0]) snprintf(dev->bus, sizeof(dev->bus), "%04x", info.bustype);
        if (!dev->vid[0]) snprintf(dev->vid, sizeof(dev->vid), "%04x", (unsigned short)info.vendor);
        if (!dev->pid[0]) snprintf(dev->pid, sizeof(dev->pid), "%04x", (unsigned short)info.product);
    }

    char raw_name[TEXT_LEN] = {0};
    if (!dev->name[0] && ioctl(fd, HIDIOCGRAWNAME(sizeof(raw_name) - 1), raw_name) >= 0) {
        snprintf(dev->name, sizeof(dev->name), "%s", raw_name);
    }

    char raw_phys[TEXT_LEN] = {0};
    if (!dev->phys[0] && ioctl(fd, HIDIOCGRAWPHYS(sizeof(raw_phys) - 1), raw_phys) >= 0) {
        snprintf(dev->phys, sizeof(dev->phys), "%s", raw_phys);
    }

    char raw_uniq[64] = {0};
    if (!dev->mac[0] && ioctl(fd, HIDIOCGRAWUNIQ(sizeof(raw_uniq) - 1), raw_uniq) >= 0) {
        snprintf(dev->mac, sizeof(dev->mac), "%s", raw_uniq);
    }

    int desc_size = 0;
    if (dev->report_descriptor_bytes <= 0 && ioctl(fd, HIDIOCGRDESCSIZE, &desc_size) == 0 && desc_size > 0) {
        dev->report_descriptor_bytes = desc_size;
    }

    close(fd);
}

static const char *bus_label(const char *bus)
{
    if (strcmp(bus, "0003") == 0 || strcmp(bus, "3") == 0) return "USB";
    if (strcmp(bus, "0005") == 0 || strcmp(bus, "5") == 0) return "BT";
    return bus[0] ? bus : "-";
}

static bool is_steam_puck_device(const device_info_t *dev)
{
    return dev && strcmp(dev->vid, "28de") == 0 && strcmp(dev->pid, "1304") == 0;
}

static bool is_ds5_device(const device_info_t *dev)
{
    return dev && strcmp(dev->vid, "054c") == 0 && strcmp(dev->pid, "0ce6") == 0;
}

static bool is_ds4_device(const device_info_t *dev)
{
    return dev && strcmp(dev->vid, "054c") == 0 &&
           (strcmp(dev->pid, "09cc") == 0 || strcmp(dev->pid, "05c4") == 0);
}

static bool is_xbox_pid(const char *pid)
{
    return pid &&
           (strcmp(pid, "02d1") == 0 || strcmp(pid, "02dd") == 0 ||
            strcmp(pid, "02e0") == 0 || strcmp(pid, "02e3") == 0 ||
            strcmp(pid, "02ea") == 0 ||
            strcmp(pid, "02fd") == 0 || strcmp(pid, "0b00") == 0 ||
            strcmp(pid, "0b05") == 0 || strcmp(pid, "0b0a") == 0 ||
            strcmp(pid, "0b12") == 0 || strcmp(pid, "0b13") == 0 ||
            strcmp(pid, "0b20") == 0);
}

static bool is_xbox_device(const device_info_t *dev)
{
    return dev && strcmp(dev->vid, "045e") == 0 &&
           (is_xbox_pid(dev->pid) || contains_ci(dev->name, "xbox"));
}

static bool is_xpad_compatible_pid(const char *vid, const char *pid)
{
    if (!vid || !pid) return false;
    if (strcmp(vid, "045e") == 0 &&
        (strcmp(pid, "028e") == 0 || strcmp(pid, "028f") == 0 ||
         strcmp(pid, "0291") == 0 || strcmp(pid, "0719") == 0 ||
         is_xbox_pid(pid))) {
        return true;
    }
    return false;
}

static bool is_gulikit_named_device(const char *name)
{
    return contains_ci(name, "gulikit") || contains_ci(name, "guli");
}

static bool is_xpad_input_only_candidate(const char *bus, const char *vid,
                                         const char *pid, const char *name,
                                         const char *usb_busid)
{
    return usb_busid && usb_busid[0] &&
           (strcmp(bus_label(bus), "USB") == 0) &&
           (is_xpad_compatible_pid(vid, pid) ||
            is_gulikit_named_device(name) ||
            contains_ci(name, "xinput") ||
            contains_ci(name, "x-box") ||
            contains_ci(name, "xbox"));
}

static void steam_root_from_phys(const char *phys, char *out, size_t out_len)
{
    snprintf(out, out_len, "%s", phys && phys[0] ? phys : "unknown");
    char *input = strstr(out, "/input");
    if (input) {
        *input = '\0';
    }
}

static void logical_key_for_device(const device_info_t *dev, char *out, size_t out_len)
{
    if (is_steam_puck_device(dev)) {
        char root[TEXT_LEN];
        steam_root_from_phys(dev->phys, root, sizeof(root));
        snprintf(out, out_len, "steam:%s:%s:%s", dev->vid, dev->pid, root);
    } else if (dev && !dev->hidraw[0] && dev->usb_busid[0]) {
        snprintf(out, out_len, "usb:%s", dev->usb_busid);
    } else if (dev && !dev->hidraw[0] && dev->inputs[0]) {
        snprintf(out, out_len, "input:%s", dev->inputs);
    } else {
        snprintf(out, out_len, "hid:%s", dev->hidraw);
    }
}

static void logical_name_for_device(const device_info_t *dev, char *out, size_t out_len)
{
    if (is_steam_puck_device(dev)) {
        snprintf(out, out_len, "Valve Software Steam Controller Puck");
    } else if (is_ds5_device(dev)) {
        snprintf(out, out_len, "Sony DS5 Controller");
    } else if (is_ds4_device(dev)) {
        snprintf(out, out_len, "Sony DS4 Controller");
    } else if (is_gulikit_named_device(dev->name)) {
        snprintf(out, out_len, "Gulikit Gamepad");
    } else if (is_xbox_device(dev)) {
        snprintf(out, out_len, "Microsoft Xbox Controller");
    } else if (dev && !dev->hidraw[0] && is_xpad_compatible_pid(dev->vid, dev->pid)) {
        snprintf(out, out_len, "XInput-compatible Gamepad");
    } else {
        snprintf(out, out_len, "%s", dev->name[0] ? dev->name : "Unnamed HID device");
    }
}

static bool plug_key_is_set(const char *key)
{
    for (int i = 0; i < g_plugged_key_count; ++i) {
        if (strcmp(g_plugged_keys[i], key) == 0) {
            return true;
        }
    }
    return false;
}

static void set_plug_key(const char *key, bool plugged)
{
    for (int i = 0; i < g_plugged_key_count; ++i) {
        if (strcmp(g_plugged_keys[i], key) == 0) {
            if (!plugged) {
                memmove(&g_plugged_keys[i], &g_plugged_keys[i + 1],
                        (size_t)(g_plugged_key_count - i - 1) * sizeof(g_plugged_keys[0]));
                g_plugged_key_count--;
            }
            return;
        }
    }
    if (plugged && g_plugged_key_count < MAX_DEVICES) {
        snprintf(g_plugged_keys[g_plugged_key_count++], sizeof(g_plugged_keys[0]), "%s", key);
    }
}

static bool expand_key_is_set(const char *key)
{
    for (int i = 0; i < g_expanded_key_count; ++i) {
        if (strcmp(g_expanded_keys[i], key) == 0) {
            return true;
        }
    }
    return false;
}

static void set_expand_key(const char *key, bool expanded)
{
    for (int i = 0; i < g_expanded_key_count; ++i) {
        if (strcmp(g_expanded_keys[i], key) == 0) {
            if (!expanded) {
                memmove(&g_expanded_keys[i], &g_expanded_keys[i + 1],
                        (size_t)(g_expanded_key_count - i - 1) * sizeof(g_expanded_keys[0]));
                g_expanded_key_count--;
            }
            return;
        }
    }
    if (expanded && g_expanded_key_count < MAX_DEVICES) {
        snprintf(g_expanded_keys[g_expanded_key_count++], sizeof(g_expanded_keys[0]), "%s", key);
    }
}

static bool logical_device_can_expand(const logical_device_t *item)
{
    return item && starts_with(item->key, "steam:") && item->device_count > 1;
}

static logical_device_t *find_or_add_logical_device(logical_result_t *logical, const device_info_t *dev, int scan_index)
{
    char key[96];
    logical_key_for_device(dev, key, sizeof(key));

    for (int i = 0; i < logical->count; ++i) {
        if (strcmp(logical->items[i].key, key) == 0) {
            logical_device_t *item = &logical->items[i];
            if (item->device_count < MAX_DEVICES) {
                item->device_indices[item->device_count++] = scan_index;
            }
            return item;
        }
    }

    if (logical->count >= MAX_DEVICES) {
        return NULL;
    }

    logical_device_t *item = &logical->items[logical->count++];
    memset(item, 0, sizeof(*item));
    snprintf(item->key, sizeof(item->key), "%s", key);
    logical_name_for_device(dev, item->name, sizeof(item->name));
    snprintf(item->bus, sizeof(item->bus), "%s", dev->bus);
    snprintf(item->vid, sizeof(item->vid), "%s", dev->vid);
    snprintf(item->pid, sizeof(item->pid), "%s", dev->pid);
    snprintf(item->mac, sizeof(item->mac), "%s", dev->mac);
    snprintf(item->usb_busid, sizeof(item->usb_busid), "%s", dev->usb_busid);
    item->plugged = plug_key_is_set(item->key);
    item->device_indices[item->device_count++] = scan_index;
    return item;
}

static void build_logical_devices(const scan_result_t *scan, logical_result_t *logical)
{
    memset(logical, 0, sizeof(*logical));
    for (int i = 0; i < scan->count; ++i) {
        find_or_add_logical_device(logical, &scan->devices[i], i);
    }
}

static void enumerate_devices(scan_result_t *result)
{
    memset(result, 0, sizeof(*result));

    DIR *input_dir = opendir("/sys/class/input");
    if (input_dir) {
        struct dirent *input_ent;
        while ((input_ent = readdir(input_dir)) != NULL) {
            if (!starts_with(input_ent->d_name, "input")) {
                continue;
            }
            result->input_count++;

            char input_path[PATH_MAX];
            snprintf(input_path, sizeof(input_path), "/sys/class/input/%s", input_ent->d_name);

            char name[TEXT_LEN] = {0};
            char phys[TEXT_LEN] = {0};
            char bus[16] = {0};
            char vid[16] = {0};
            char pid[16] = {0};
            char version[16] = {0};
            char uniq[64] = {0};
            char usb_busid[64] = {0};
            char child_path[PATH_MAX];
            read_text_file((snprintf(child_path, sizeof(child_path), "%s/name", input_path), child_path), name, sizeof(name));
            read_text_file((snprintf(child_path, sizeof(child_path), "%s/phys", input_path), child_path), phys, sizeof(phys));
            read_text_file((snprintf(child_path, sizeof(child_path), "%s/id/bustype", input_path), child_path), bus, sizeof(bus));
            read_text_file((snprintf(child_path, sizeof(child_path), "%s/id/vendor", input_path), child_path), vid, sizeof(vid));
            read_text_file((snprintf(child_path, sizeof(child_path), "%s/id/product", input_path), child_path), pid, sizeof(pid));
            read_text_file((snprintf(child_path, sizeof(child_path), "%s/id/version", input_path), child_path), version, sizeof(version));
            read_text_file((snprintf(child_path, sizeof(child_path), "%s/uniq", input_path), child_path), uniq, sizeof(uniq));
            usb_busid_from_input_path(input_path, usb_busid, sizeof(usb_busid));

            char event_names[TEXT_LEN] = {0};
            char input_node[64] = {0};
            DIR *one_input = opendir(input_path);
            if (one_input) {
                struct dirent *child;
                while ((child = readdir(one_input)) != NULL) {
                    if (starts_with(child->d_name, "js")) {
                        append_unique(event_names, sizeof(event_names), child->d_name);
                        snprintf(input_node, sizeof(input_node), "/dev/input/%s", child->d_name);
                    } else if (starts_with(child->d_name, "event")) {
                        append_unique(event_names, sizeof(event_names), child->d_name);
                        if (!input_node[0]) {
                            snprintf(input_node, sizeof(input_node), "/dev/input/%s", child->d_name);
                        }
                    }
                }
                closedir(one_input);
            }

            char hidraw_path[PATH_MAX];
            snprintf(hidraw_path, sizeof(hidraw_path), "%s/device/hidraw", input_path);
            DIR *hidraw_dir = opendir(hidraw_path);
            if (!hidraw_dir) {
                if (is_xpad_input_only_candidate(bus, vid, pid, name, usb_busid)) {
                    device_info_t *dev = find_or_add_input_device(result, input_ent->d_name, usb_busid);
                    if (dev) {
                        if (!dev->node[0]) {
                            snprintf(dev->node, sizeof(dev->node), "%s",
                                     input_node[0] ? input_node : input_path);
                        }
                        if (!dev->name[0]) snprintf(dev->name, sizeof(dev->name), "%s", name);
                        if (!dev->phys[0]) snprintf(dev->phys, sizeof(dev->phys), "%s", phys);
                        if (!dev->bus[0]) snprintf(dev->bus, sizeof(dev->bus), "%s", bus);
                        if (!dev->vid[0]) snprintf(dev->vid, sizeof(dev->vid), "%s", vid);
                        if (!dev->pid[0]) snprintf(dev->pid, sizeof(dev->pid), "%s", pid);
                        if (!dev->version[0]) snprintf(dev->version, sizeof(dev->version), "%s", version);
                        if (!dev->mac[0]) snprintf(dev->mac, sizeof(dev->mac), "%s", uniq);
                        if (!dev->usb_busid[0]) snprintf(dev->usb_busid, sizeof(dev->usb_busid), "%s", usb_busid);
                        append_unique(dev->inputs, sizeof(dev->inputs), input_ent->d_name);
                        append_unique(dev->events, sizeof(dev->events), event_names);
                    }
                }
                continue;
            }

            struct dirent *hidraw_ent;
            while ((hidraw_ent = readdir(hidraw_dir)) != NULL) {
                if (!starts_with(hidraw_ent->d_name, "hidraw")) {
                    continue;
                }
                device_info_t *dev = find_or_add_device(result, hidraw_ent->d_name);
                if (!dev) {
                    continue;
                }
                if (!dev->name[0]) snprintf(dev->name, sizeof(dev->name), "%s", name);
                if (!dev->phys[0]) snprintf(dev->phys, sizeof(dev->phys), "%s", phys);
                if (!dev->bus[0]) snprintf(dev->bus, sizeof(dev->bus), "%s", bus);
                if (!dev->vid[0]) snprintf(dev->vid, sizeof(dev->vid), "%s", vid);
                if (!dev->pid[0]) snprintf(dev->pid, sizeof(dev->pid), "%s", pid);
                if (!dev->version[0]) snprintf(dev->version, sizeof(dev->version), "%s", version);
                if (!dev->mac[0]) snprintf(dev->mac, sizeof(dev->mac), "%s", uniq);
                if (!dev->usb_busid[0]) snprintf(dev->usb_busid, sizeof(dev->usb_busid), "%s", usb_busid);
                append_unique(dev->inputs, sizeof(dev->inputs), input_ent->d_name);
                append_unique(dev->events, sizeof(dev->events), event_names);

                snprintf(child_path, sizeof(child_path), "%s/device/report_descriptor", input_path);
                struct stat report_st;
                if (dev->report_descriptor_bytes <= 0 && stat(child_path, &report_st) == 0) {
                    dev->report_descriptor_bytes = (int)report_st.st_size;
                }
            }
            closedir(hidraw_dir);
        }
        closedir(input_dir);
    }

    for (int i = 0; i < 32; ++i) {
        char hidraw[32];
        char node[64];
        snprintf(hidraw, sizeof(hidraw), "hidraw%d", i);
        snprintf(node, sizeof(node), "/dev/%s", hidraw);
        struct stat st;
        if (stat(node, &st) != 0) {
            continue;
        }
        device_info_t *dev = find_or_add_device(result, hidraw);
        if (dev) {
            inspect_hidraw(dev);
        }
    }

    for (int i = 0; i < result->count; ++i) {
        inspect_hidraw(&result->devices[i]);
    }
}

static lv_obj_t *make_label(lv_obj_t *parent, const char *text, int x, int y, int w,
                            const lv_font_t *font, lv_color_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text && text[0] ? text : "-");
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_width(label, w);
    lv_obj_set_pos(label, x, y);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, color, 0);
    return label;
}

static void style_row(lv_obj_t *row, bool selected)
{
    lv_obj_set_style_radius(row, 8, 0);
    lv_obj_set_style_border_width(row, selected ? 2 : 1, 0);
    lv_obj_set_style_border_color(row, selected ? lv_color_hex(0x38bdf8) : lv_color_hex(0x263540), 0);
    lv_obj_set_style_bg_color(row, selected ? lv_color_hex(0x12384a) : lv_color_hex(0x18232c), 0);
    lv_obj_set_style_bg_color(row, selected ? lv_color_hex(0x16455d) : lv_color_hex(0x202e38), LV_STATE_PRESSED);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
}

static void update_row_styles(void)
{
    for (int i = 0; i < g_devices.count; ++i) {
        if (g_row_buttons[i]) {
            style_row(g_row_buttons[i], i == g_selected_index);
        }
    }
}

static const char *audio_mode_name(tv_bridge_audio_mode_t mode)
{
    switch (mode) {
        case TV_BRIDGE_AUDIO_AUTO: return "Auto";
        case TV_BRIDGE_AUDIO_SPEAKER: return "Speaker";
        case TV_BRIDGE_AUDIO_HEADSET: return "Headset";
        case TV_BRIDGE_AUDIO_BOTH: return "Speaker + headset";
        case TV_BRIDGE_AUDIO_OFF:
        default: return "Off";
    }
}

static tv_bridge_worker_settings_t default_settings_for_item(const logical_device_t *item)
{
    tv_bridge_worker_settings_t settings;
    memset(&settings, 0, sizeof(settings));
    settings.kind = TV_BRIDGE_KIND_HID;
    settings.audio_mode = TV_BRIDGE_AUDIO_AUTO;
    settings.latency_ms = 96;
    settings.haptics_gain_centi = 100;
    settings.headset_volume_percent = 100;
    settings.speaker_volume_percent = 100;
    settings.ds5_patch_high_nibble = 0xf;
    settings.ds5_patch_low_nibble = 0xd;
    settings.ds5_patch2_high_nibble = 0xf;
    settings.ds5_patch2_low_nibble = 0x7;

    const char *kind = bridge_kind_for_item(item);
    if (strcmp(kind, "ds5") == 0) {
        settings.kind = TV_BRIDGE_KIND_DS5;
        settings.headset_volume_percent = 0x4d;
        settings.speaker_volume_percent = 0x41;
    } else if (strcmp(kind, "ds4") == 0) {
        settings.kind = TV_BRIDGE_KIND_DS4;
        settings.haptics_gain_centi = 0;
    }
    return settings;
}

static ui_device_settings_t *ui_record_for_item(const logical_device_t *item)
{
    if (!item) return NULL;
    for (int i = 0; i < g_settings_count; ++i) {
        if (strcmp(g_settings[i].key, item->key) == 0) {
            return &g_settings[i];
        }
    }
    if (g_settings_count >= MAX_DEVICES) {
        return NULL;
    }
    snprintf(g_settings[g_settings_count].key, sizeof(g_settings[0].key), "%s", item->key);
    g_settings[g_settings_count].settings = default_settings_for_item(item);
    g_settings[g_settings_count].headset_volume_percent =
        g_settings[g_settings_count].settings.headset_volume_percent;
    g_settings[g_settings_count].speaker_volume_percent =
        g_settings[g_settings_count].settings.speaker_volume_percent;
    return &g_settings[g_settings_count++];
}

static tv_bridge_worker_settings_t *settings_for_item(const logical_device_t *item)
{
    ui_device_settings_t *record = ui_record_for_item(item);
    return record ? &record->settings : NULL;
}

static void apply_settings_to_session(const logical_device_t *item)
{
    tv_bridge_worker_settings_t *settings = settings_for_item(item);
    if (!item || !settings) return;
    int session = session_index_for_key(item->key);
    if (session >= 0 && g_sessions[session].worker) {
        tv_bridge_worker_update_settings(g_sessions[session].worker, settings);
    }
}

static lv_obj_t *detail_label(lv_obj_t *parent, const char *text, int x, int y, int w,
                              const lv_font_t *font, lv_color_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text && text[0] ? text : "-");
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(label, w);
    lv_obj_set_pos(label, x, y);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, color, 0);
    lv_obj_set_style_text_line_space(label, 4, 0);
    return label;
}

static void audio_mode_cb(lv_event_t *event)
{
    int mode = (int)(intptr_t)lv_event_get_user_data(event);
    if (g_selected_index < 0 || g_selected_index >= g_devices.count) return;
    logical_device_t *item = &g_devices.items[g_selected_index];
    tv_bridge_worker_settings_t *settings = settings_for_item(item);
    if (!settings) return;
    settings->audio_mode = (tv_bridge_audio_mode_t)mode;
    apply_settings_to_session(item);
    log_append("%s audio output %s", item->name, audio_mode_name(settings->audio_mode));
    update_details();
}

static void slider_cb(lv_event_t *event)
{
    int which = (int)(intptr_t)lv_event_get_user_data(event);
    if (g_selected_index < 0 || g_selected_index >= g_devices.count) return;
    logical_device_t *item = &g_devices.items[g_selected_index];
    ui_device_settings_t *record = ui_record_for_item(item);
    if (!record) return;
    tv_bridge_worker_settings_t *settings = &record->settings;

    lv_obj_t *slider = lv_event_get_target(event);
    int value = (int)lv_slider_get_value(slider);
    char text[32];
    if (which == 1) {
        settings->latency_ms = (unsigned int)value;
        snprintf(text, sizeof(text), "%d ms", value);
        if (g_latency_value_label) lv_label_set_text(g_latency_value_label, text);
        apply_settings_to_session(item);
    } else if (which == 2) {
        settings->haptics_gain_centi = (unsigned int)value;
        snprintf(text, sizeof(text), "%u.%02u", settings->haptics_gain_centi / 100,
                 settings->haptics_gain_centi % 100);
        if (g_haptics_value_label) lv_label_set_text(g_haptics_value_label, text);
        apply_settings_to_session(item);
    } else if (which == 3) {
        record->headset_volume_percent = (unsigned int)value;
        settings->headset_volume_percent = (unsigned int)value;
        snprintf(text, sizeof(text), "%d", value);
        if (g_headset_volume_value_label) lv_label_set_text(g_headset_volume_value_label, text);
        apply_settings_to_session(item);
        log_append("%s headset volume %d", item->name, value);
    } else if (which == 4) {
        record->speaker_volume_percent = (unsigned int)value;
        settings->speaker_volume_percent = (unsigned int)value;
        snprintf(text, sizeof(text), "%d", value);
        if (g_speaker_volume_value_label) lv_label_set_text(g_speaker_volume_value_label, text);
        apply_settings_to_session(item);
        log_append("%s speaker volume %d", item->name, value);
    } else if (which == 5) {
        settings->ds5_patch_high_nibble = (unsigned int)(value & 0x0f);
        snprintf(text, sizeof(text), "%X", value & 0x0f);
        if (g_ds5_patch_high_value_label) lv_label_set_text(g_ds5_patch_high_value_label, text);
        apply_settings_to_session(item);
        log_append("%s 0x90 patch high nibble %X", item->name, value & 0x0f);
    } else if (which == 6) {
        settings->ds5_patch_low_nibble = (unsigned int)(value & 0x0f);
        snprintf(text, sizeof(text), "%X", value & 0x0f);
        if (g_ds5_patch_low_value_label) lv_label_set_text(g_ds5_patch_low_value_label, text);
        apply_settings_to_session(item);
        log_append("%s 0x90 patch low nibble %X", item->name, value & 0x0f);
    } else if (which == 7) {
        settings->ds5_patch2_high_nibble = (unsigned int)(value & 0x0f);
        snprintf(text, sizeof(text), "%X", value & 0x0f);
        if (g_ds5_patch2_high_value_label) lv_label_set_text(g_ds5_patch2_high_value_label, text);
        apply_settings_to_session(item);
        log_append("%s 0x90 second byte high nibble %X", item->name, value & 0x0f);
    } else if (which == 8) {
        settings->ds5_patch2_low_nibble = (unsigned int)(value & 0x0f);
        snprintf(text, sizeof(text), "%X", value & 0x0f);
        if (g_ds5_patch2_low_value_label) lv_label_set_text(g_ds5_patch2_low_value_label, text);
        apply_settings_to_session(item);
        log_append("%s 0x90 second byte low nibble %X", item->name, value & 0x0f);
    }
}

static int detail_add_identity(lv_obj_t *parent, const logical_device_t *item, int y, int width)
{
    char line[256];
    snprintf(line, sizeof(line), "Transport %s   VID:PID %s:%s   State %s",
             bus_label(item->bus),
             item->vid[0] ? item->vid : "----",
             item->pid[0] ? item->pid : "----",
             item->plugged ? "plugged" : "not plugged");
    detail_label(parent, line, 0, y, width, &lv_font_montserrat_14, lv_color_hex(0xc7d4dc));
    y += 32;
    snprintf(line, sizeof(line), "MAC %s   USB busid %s",
             item->mac[0] ? item->mac : "-",
             item->usb_busid[0] ? item->usb_busid : "-");
    detail_label(parent, line, 0, y, width, &lv_font_montserrat_14, lv_color_hex(0x9fb2bd));
    return y + 38;
}

static int detail_add_audio_modes(lv_obj_t *parent, const tv_bridge_worker_settings_t *settings,
                                  int y, int width)
{
    detail_label(parent, "Audio output", 0, y, width, &lv_font_montserrat_16, lv_color_hex(0xf5f8fa));
    y += 30;

    const char *labels[] = {"Auto", "Off", "Speaker", "Headset", "Both"};
    const int modes[] = {
        TV_BRIDGE_AUDIO_AUTO,
        TV_BRIDGE_AUDIO_OFF,
        TV_BRIDGE_AUDIO_SPEAKER,
        TV_BRIDGE_AUDIO_HEADSET,
        TV_BRIDGE_AUDIO_BOTH
    };
    int gap = 8;
    int button_w = (width - gap * 4) / 5;
    if (button_w < 70) button_w = 70;
    for (int i = 0; i < 5; ++i) {
        bool selected = settings && settings->audio_mode == (tv_bridge_audio_mode_t)modes[i];
        lv_obj_t *button = lv_btn_create(parent);
        lv_obj_set_pos(button, i * (button_w + gap), y);
        lv_obj_set_size(button, button_w, 38);
        lv_obj_set_style_radius(button, 6, 0);
        lv_obj_set_style_bg_color(button, selected ? lv_color_hex(0x0f766e) : lv_color_hex(0x1f2933), 0);
        lv_obj_set_style_bg_color(button, lv_color_hex(0x0d9488), LV_STATE_PRESSED);
        lv_obj_add_event_cb(button, audio_mode_cb, LV_EVENT_CLICKED, (void *)(intptr_t)modes[i]);
        if (lv_group_get_default()) lv_group_add_obj(lv_group_get_default(), button);

        lv_obj_t *label = lv_label_create(button);
        lv_label_set_text(label, labels[i]);
        lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
        lv_obj_center(label);
    }
    return y + 58;
}

static int detail_add_slider(lv_obj_t *parent, const char *label_text, int value, int min, int max,
                             int y, int width, int which)
{
    int label_w = 150;
    int value_w = 64;
    int gap = 12;
    int slider_x = label_w + gap;
    int slider_w = width - slider_x - value_w - gap;
    if (slider_w < 120) {
        label_w = 122;
        slider_x = label_w + gap;
        slider_w = width - slider_x - value_w - gap;
    }
    if (slider_w < 80) slider_w = 80;

    detail_label(parent, label_text, 0, y + 2, label_w, &lv_font_montserrat_14, lv_color_hex(0xf5f8fa));
    char value_text[32];
    if (which == 1) {
        snprintf(value_text, sizeof(value_text), "%d ms", value);
    } else if (which == 2) {
        snprintf(value_text, sizeof(value_text), "%d.%02d", value / 100, value % 100);
    } else if (which == 3 || which == 4) {
        snprintf(value_text, sizeof(value_text), "%d", value);
    } else if (which >= 5 && which <= 8) {
        snprintf(value_text, sizeof(value_text), "%X", value & 0x0f);
    } else {
        snprintf(value_text, sizeof(value_text), "%d%%", value);
    }
    lv_obj_t *value_label = detail_label(parent, value_text, slider_x + slider_w + gap, y + 2, value_w,
                                         &lv_font_montserrat_14, lv_color_hex(0x7dd3fc));
    lv_obj_set_style_text_align(value_label, LV_TEXT_ALIGN_RIGHT, 0);
    if (which == 1) g_latency_value_label = value_label;
    if (which == 2) g_haptics_value_label = value_label;
    if (which == 3) g_headset_volume_value_label = value_label;
    if (which == 4) g_speaker_volume_value_label = value_label;
    if (which == 5) g_ds5_patch_high_value_label = value_label;
    if (which == 6) g_ds5_patch_low_value_label = value_label;
    if (which == 7) g_ds5_patch2_high_value_label = value_label;
    if (which == 8) g_ds5_patch2_low_value_label = value_label;

    lv_obj_t *slider = lv_slider_create(parent);
    lv_obj_set_pos(slider, slider_x, y + 8);
    lv_obj_set_size(slider, slider_w, 16);
    lv_slider_set_range(slider, min, max);
    lv_slider_set_value(slider, value, LV_ANIM_OFF);
    lv_obj_clear_flag(slider, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x1f2933), LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x38bdf8), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0xe0f2fe), LV_PART_KNOB);
    lv_obj_add_event_cb(slider, slider_cb, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)which);
    if (lv_group_get_default()) lv_group_add_obj(lv_group_get_default(), slider);
    return y + 42;
}

static void build_generic_detail(lv_obj_t *parent, const logical_device_t *item, int width)
{
    int y = 0;
    detail_label(parent, item->name, 0, y, width, &lv_font_montserrat_20, lv_color_hex(0xf5f8fa));
    y += 38;
    y = detail_add_identity(parent, item, y, width);
    detail_label(parent, "Interfaces", 0, y, width, &lv_font_montserrat_16, lv_color_hex(0xf5f8fa));
    y += 30;
    for (int i = 0; i < item->device_count; ++i) {
        int scan_index = item->device_indices[i];
        if (scan_index < 0 || scan_index >= g_scan.count) continue;
        const device_info_t *dev = &g_scan.devices[scan_index];
        char line[384];
        snprintf(line, sizeof(line), "d%d  %s  %s  %dB  %s",
                 i + 1,
                 dev->hidraw[0] ? dev->hidraw : dev->node,
                 dev->readable ? (dev->writable ? "rw" : "ro") : "sys",
                 dev->report_descriptor_bytes,
                 dev->inputs[0] ? dev->inputs : "-");
        detail_label(parent, line, 0, y, width, &lv_font_montserrat_14, lv_color_hex(0xc7d4dc));
        y += 28;
    }
}

static void build_ds4_detail(lv_obj_t *parent, const logical_device_t *item,
                             tv_bridge_worker_settings_t *settings, int width)
{
    ui_device_settings_t *record = ui_record_for_item(item);
    int y = 0;
    detail_label(parent, "Sony DS4 Controller", 0, y, width, &lv_font_montserrat_20, lv_color_hex(0xf5f8fa));
    y += 38;
    y = detail_add_identity(parent, item, y, width);
    y = detail_add_audio_modes(parent, settings, y, width);
    /* DS4 volume bytes are 0..0x4F (79) per the controller wiki firmware
     * ceiling. Slider max matches so the top of the slider == max audible. */
    y = detail_add_slider(parent, "Headset volume", record ? (int)record->headset_volume_percent : 0x4f,
                          0, 0x4f, y, width, 3);
    y = detail_add_slider(parent, "Speaker volume", record ? (int)record->speaker_volume_percent : 0x4f,
                          0, 0x4f, y, width, 4);
}

static void build_ds5_detail(lv_obj_t *parent, const logical_device_t *item,
                             tv_bridge_worker_settings_t *settings, int width)
{
    ui_device_settings_t *record = ui_record_for_item(item);
    int y = 0;
    detail_label(parent, "Sony DS5 Controller", 0, y, width, &lv_font_montserrat_20, lv_color_hex(0xf5f8fa));
    y += 38;
    y = detail_add_identity(parent, item, y, width);
    y = detail_add_audio_modes(parent, settings, y, width);
    y = detail_add_slider(parent, "Headset volume", record ? (int)record->headset_volume_percent : 0x4d,
                          0, 100, y, width, 3);
    y = detail_add_slider(parent, "Speaker volume", record ? (int)record->speaker_volume_percent : 0x41,
                          0, 100, y, width, 4);
    y = detail_add_slider(parent, "Latency", (int)settings->latency_ms, 20, 255, y, width, 1);
    y = detail_add_slider(parent, "Haptics gain", (int)settings->haptics_gain_centi, 0, 500, y, width, 2);
}

static void update_details(void)
{
    if (!g_detail_panel) return;
    lv_obj_clean(g_detail_panel);
    g_latency_value_label = NULL;
    g_haptics_value_label = NULL;
    g_headset_volume_value_label = NULL;
    g_speaker_volume_value_label = NULL;
    g_ds5_patch_high_value_label = NULL;
    g_ds5_patch_low_value_label = NULL;
    g_ds5_patch2_high_value_label = NULL;
    g_ds5_patch2_low_value_label = NULL;

    if (g_selected_index < 0 || g_selected_index >= g_devices.count) {
        detail_label(g_detail_panel, "No device selected", 0, 0, lv_obj_get_width(g_detail_panel),
                     &lv_font_montserrat_20, lv_color_hex(0xf5f8fa));
        detail_label(g_detail_panel, "Click a row to select a device.",
                     0, 42, lv_obj_get_width(g_detail_panel),
                     &lv_font_montserrat_14, lv_color_hex(0x9fb2bd));
        return;
    }

    logical_device_t *item = &g_devices.items[g_selected_index];
    tv_bridge_worker_settings_t *settings = settings_for_item(item);
    int width = lv_obj_get_width(g_detail_panel);
    if (width < 320) width = 520;
    width -= 8;

    const char *kind = bridge_kind_for_item(item);
    if (strcmp(kind, "ds5") == 0 && settings) {
        build_ds5_detail(g_detail_panel, item, settings, width);
    } else if (strcmp(kind, "ds4") == 0 && settings) {
        build_ds4_detail(g_detail_panel, item, settings, width);
    } else {
        build_generic_detail(g_detail_panel, item, width);
    }
}

static int run_child_wait(char *const argv[])
{
    pid_t pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        int nullfd = open("/dev/null", O_RDWR);
        if (nullfd >= 0) {
            dup2(nullfd, STDOUT_FILENO);
            dup2(nullfd, STDERR_FILENO);
            if (nullfd > STDERR_FILENO) close(nullfd);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) {
        return -1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static void stop_sniff_once(const char *mac)
{
    if (!valid_bt_address(mac)) {
        return;
    }
    char payload[96];
    snprintf(payload, sizeof(payload), "{\"address\":\"%s\"}", mac);
    char *const argv[] = {
        "luna-send-pub",
        "-n",
        "1",
        "-f",
        "luna://com.webos.service.bluetooth2/device/internal/stopSniff",
        payload,
        NULL
    };
    (void)run_child_wait(argv);
}

static void *stop_sniff_worker(void *arg)
{
    (void)arg;
    while (g_running) {
        char macs[MAX_DEVICES][64];
        int count = 0;
        pthread_mutex_lock(&g_bt_mac_mutex);
        count = g_bt_mac_count;
        if (count > MAX_DEVICES) count = MAX_DEVICES;
        for (int i = 0; i < count; ++i) {
            snprintf(macs[i], sizeof(macs[i]), "%s", g_bt_macs[i]);
        }
        pthread_mutex_unlock(&g_bt_mac_mutex);

        for (int i = 0; i < count; ++i) {
            stop_sniff_once(macs[i]);
        }
        usleep(500000);
    }
    return NULL;
}

static void publish_bt_macs(void)
{
    char macs[MAX_DEVICES][64];
    int count = 0;
    for (int i = 0; i < g_devices.count && count < MAX_DEVICES; ++i) {
        const logical_device_t *item = &g_devices.items[i];
        if (strcmp(bus_label(item->bus), "BT") != 0 || !valid_bt_address(item->mac)) {
            continue;
        }
        bool duplicate = false;
        for (int j = 0; j < count; ++j) {
            if (strcmp(macs[j], item->mac) == 0) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) {
            snprintf(macs[count++], sizeof(macs[0]), "%s", item->mac);
        }
    }

    pthread_mutex_lock(&g_bt_mac_mutex);
    g_bt_mac_count = count;
    for (int i = 0; i < count; ++i) {
        snprintf(g_bt_macs[i], sizeof(g_bt_macs[0]), "%s", macs[i]);
    }
    pthread_mutex_unlock(&g_bt_mac_mutex);
}

static bool discover_agent_once(void)
{
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        return false;
    }
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
    struct timeval tv;
    tv.tv_sec = 0;
    tv.tv_usec = 180000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(CTM_AGENT_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    const char probe[] = "CTM_DISCOVER_V1";
    sendto(fd, probe, sizeof(probe) - 1, 0, (struct sockaddr *)&addr, sizeof(addr));

    char buf[256];
    struct sockaddr_in from;
    socklen_t from_len = sizeof(from);
    ssize_t n = recvfrom(fd, buf, sizeof(buf) - 1, 0, (struct sockaddr *)&from, &from_len);
    close(fd);
    if (n <= 0) {
        return false;
    }
    buf[n] = '\0';
    if (!starts_with(buf, "CTM_AGENT_V1")) {
        return false;
    }
    const char *port = strstr(buf, "port=");
    g_agent_port = port ? atoi(port + 5) : CTM_AGENT_PORT;
    if (g_agent_port <= 0 || g_agent_port > 65535) {
        g_agent_port = CTM_AGENT_PORT;
    }
    const char *ip = inet_ntoa(from.sin_addr);
    snprintf(g_agent_host, sizeof(g_agent_host), "%s", ip ? ip : "");
    g_agent_online = g_agent_host[0] != '\0';
    return g_agent_online;
}

static int send_agent_command(const char *command, char *response, size_t response_len)
{
    if (!g_agent_host[0] && !discover_agent_once()) {
        return -1;
    }
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        return -1;
    }
    struct timeval tv;
    tv.tv_sec = 1;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)g_agent_port);
    if (inet_aton(g_agent_host, &addr.sin_addr) == 0 ||
        connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        g_agent_online = false;
        return -1;
    }

    char line[512];
    snprintf(line, sizeof(line), "%s\n", command);
    if (send(fd, line, strlen(line), 0) < 0) {
        close(fd);
        return -1;
    }
    ssize_t n = recv(fd, response, response_len > 0 ? response_len - 1 : 0, 0);
    close(fd);
    if (response_len > 0) {
        response[n > 0 ? n : 0] = '\0';
    }
    return n > 0 && response && starts_with(response, "OK") ? 0 : -1;
}

static int session_index_for_key(const char *key)
{
    for (int i = 0; i < g_session_count; ++i) {
        if (strcmp(g_sessions[i].key, key) == 0) {
            return i;
        }
    }
    return -1;
}

static int next_bridge_port(void)
{
    int port = CTM_BRIDGE_BASE_PORT;
    for (;;) {
        bool used = false;
        for (int i = 0; i < g_session_count; ++i) {
            if (g_sessions[i].port == port) {
                used = true;
                break;
            }
        }
        if (!used) {
            return port;
        }
        ++port;
    }
}

static int first_scan_index_for_item(const logical_device_t *item)
{
    if (!item || item->device_count <= 0) return -1;
    int index = item->device_indices[0];
    return index >= 0 && index < g_scan.count ? index : -1;
}

static pid_t spawn_process(char *const argv[])
{
    pid_t pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        setsid();
        execvp(argv[0], argv);
        _exit(127);
    }
    return pid;
}

static bool start_usbip_exporter(void)
{
    if (g_usbip_exporter_pid > 0 && kill(g_usbip_exporter_pid, 0) == 0) {
        return true;
    }
    char port[16];
    snprintf(port, sizeof(port), "%d", CTM_USBIP_PORT);
    char *const argv[] = {"bin/ctm_usbipd_webos", "--port", port, NULL};
    g_usbip_exporter_pid = spawn_process(argv);
    if (g_usbip_exporter_pid <= 0) {
        log_append("USB/IP exporter start failed");
        return false;
    }
    log_append("USB/IP exporter pid=%d port=%d", (int)g_usbip_exporter_pid, CTM_USBIP_PORT);
    return true;
}

static void make_bridge_busid(const logical_device_t *item, char *out, size_t out_len)
{
    static unsigned seq;
    const char *kind = bridge_kind_for_item(item);
    snprintf(out, out_len, "ctm-%s-%u", kind, ++seq);
}

static bool add_session(const char *key, const char *busid, pid_t pid, int port,
                        bool usbip_export, tv_bridge_worker_t *worker)
{
    int index = session_index_for_key(key);
    if (index >= 0) {
        if (g_sessions[index].worker && g_sessions[index].worker != worker) {
            tv_bridge_worker_stop(g_sessions[index].worker);
        }
        snprintf(g_sessions[index].busid, sizeof(g_sessions[index].busid), "%s", busid ? busid : "");
        g_sessions[index].pid = pid;
        g_sessions[index].port = port;
        g_sessions[index].usbip_export = usbip_export;
        g_sessions[index].worker = worker;
        return true;
    }
    if (g_session_count >= MAX_SESSIONS) {
        return false;
    }
    snprintf(g_sessions[g_session_count].key, sizeof(g_sessions[0].key), "%s", key);
    snprintf(g_sessions[g_session_count].busid, sizeof(g_sessions[0].busid), "%s", busid ? busid : "");
    g_sessions[g_session_count].pid = pid;
    g_sessions[g_session_count].port = port;
    g_sessions[g_session_count].usbip_export = usbip_export;
    g_sessions[g_session_count].worker = worker;
    g_session_count++;
    return true;
}

static void stop_session(const char *key)
{
    int index = session_index_for_key(key);
    if (index < 0) {
        return;
    }
    if (g_sessions[index].pid > 0) {
        kill(g_sessions[index].pid, SIGTERM);
    }
    if (g_sessions[index].worker) {
        tv_bridge_worker_stop(g_sessions[index].worker);
        g_sessions[index].worker = NULL;
    }
    if (!g_sessions[index].usbip_export && g_sessions[index].port > 0) {
        char cmd[160];
        char response[256];
        snprintf(cmd, sizeof(cmd), "BRIDGE_STOP %s", g_sessions[index].busid);
        (void)send_agent_command(cmd, response, sizeof(response));
    }
    memmove(&g_sessions[index], &g_sessions[index + 1],
            (size_t)(g_session_count - index - 1) * sizeof(g_sessions[0]));
    g_session_count--;
}

static void release_local_sessions_on_exit(void)
{
    for (int i = 0; i < g_session_count; ++i) {
        if (g_sessions[i].pid > 0) {
            kill(g_sessions[i].pid, SIGTERM);
        }
        if (g_sessions[i].worker) {
            tv_bridge_worker_stop(g_sessions[i].worker);
            g_sessions[i].worker = NULL;
        }
    }
    g_session_count = 0;
}

static const char *bridge_kind_for_item(const logical_device_t *item)
{
    if (!item) return "hid";
    if (strcmp(item->vid, "054c") == 0 && strcmp(item->pid, "0ce6") == 0) return "ds5";
    if (strcmp(item->vid, "054c") == 0 &&
        (strcmp(item->pid, "09cc") == 0 || strcmp(item->pid, "05c4") == 0)) return "ds4";
    if (strcmp(item->vid, "045e") == 0 &&
        (is_xbox_pid(item->pid) || contains_ci(item->name, "xbox"))) return "xbox";
    return "hid";
}

static bool plug_in_item(logical_device_t *item)
{
    if (!item) {
        return false;
    }
    if (!g_agent_online && !discover_agent_once()) {
        log_append("Windows agent not found");
        return false;
    }

    char response[512];
    if (strcmp(bus_label(item->bus), "USB") == 0 &&
        item->usb_busid[0] &&
        strncmp(item->key, "steam:", 6) != 0) {
        if (!start_usbip_exporter()) {
            return false;
        }
        char cmd[160];
        snprintf(cmd, sizeof(cmd), "USBIP_ATTACH %s", item->usb_busid);
        if (send_agent_command(cmd, response, sizeof(response)) != 0) {
            log_append("agent USB attach failed: %s", response);
            return false;
        }
        add_session(item->key, item->usb_busid, -1, 0, true, NULL);
        log_append("USB/IP attach requested busid=%s via %s", item->usb_busid, g_agent_host);
        return true;
    }

    int scan_index = first_scan_index_for_item(item);
    if (scan_index < 0) {
        log_append("no hidraw node for %s", item->name);
        return false;
    }
    const device_info_t *dev = &g_scan.devices[scan_index];
    int port = next_bridge_port();
    char cmd[256];
    char busid[32];
    const char *kind = bridge_kind_for_item(item);
    make_bridge_busid(item, busid, sizeof(busid));
    snprintf(cmd, sizeof(cmd), "BRIDGE_START %s %d %s", kind, port, busid);
    if (send_agent_command(cmd, response, sizeof(response)) != 0) {
        log_append("agent bridge start failed: %s", response);
        return false;
    }

    char port_text[16];
    char connect_text[96];
    snprintf(port_text, sizeof(port_text), "%d", port);
    snprintf(connect_text, sizeof(connect_text), "%s:%d", g_agent_host, port);

    pid_t pid = -1;
    tv_bridge_worker_t *worker = NULL;
    if (strcmp(bus_label(item->bus), "BT") == 0 &&
        (strcmp(kind, "ds5") == 0 || strcmp(kind, "ds4") == 0)) {
        tv_bridge_worker_config_t cfg;
        memset(&cfg, 0, sizeof(cfg));
        snprintf(cfg.host, sizeof(cfg.host), "%s", g_agent_host);
        cfg.port = port;
        snprintf(cfg.path, sizeof(cfg.path), "%s", dev->node);
        snprintf(cfg.bt_address, sizeof(cfg.bt_address), "%s", item->mac);
        cfg.vid = (unsigned int)strtoul(item->vid, NULL, 16);
        cfg.pid = (unsigned int)strtoul(item->pid, NULL, 16);
        tv_bridge_worker_settings_t *settings = settings_for_item(item);
        if (settings) {
            cfg.settings = *settings;
        }
        if (tv_bridge_worker_start(&worker, &cfg) != 0) {
            log_append("TV bridge worker start failed");
            snprintf(cmd, sizeof(cmd), "BRIDGE_STOP %s", busid);
            (void)send_agent_command(cmd, response, sizeof(response));
            return false;
        }
    } else {
        char *const argv[] = {
            "bin/ctm_hidraw_bridge",
            "--device", (char *)dev->node,
            "--connect", connect_text,
            NULL
        };
        pid = spawn_process(argv);
        if (pid <= 0) {
            log_append("TV bridge start failed");
            snprintf(cmd, sizeof(cmd), "BRIDGE_STOP %s", busid);
            (void)send_agent_command(cmd, response, sizeof(response));
            return false;
        }
    }
    add_session(item->key, busid, pid, port, false, worker);
    log_append("bridge started kind=%s busid=%s %s host=%s port=%d",
               kind, busid, worker ? "worker=in-process" : "worker=child",
               g_agent_host, port);
    return true;
}

static void discovery_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    bool old = g_agent_online;
    if (discover_agent_once() && !old) {
        log_append("Windows agent found at %s:%d", g_agent_host, g_agent_port);
    }
}

static void row_clicked_cb(lv_event_t *event)
{
    int index = (int)(intptr_t)lv_event_get_user_data(event);
    if (index < 0 || index >= g_devices.count) {
        return;
    }
    g_selected_index = index;
    snprintf(g_selected_key, sizeof(g_selected_key), "%s", g_devices.items[index].key);
    update_row_styles();
    update_details();
}

static void plug_button_cb(lv_event_t *event)
{
    int index = (int)(intptr_t)lv_event_get_user_data(event);
    if (index < 0 || index >= g_devices.count) {
        return;
    }

    logical_device_t *item = &g_devices.items[index];
    bool requested_state = !item->plugged;
    if (requested_state) {
        if (!plug_in_item(item)) {
            update_details();
            return;
        }
    } else {
        stop_session(item->key);
        log_append("plug out requested for %s", item->name);
    }

    item->plugged = requested_state;
    set_plug_key(item->key, item->plugged);
    g_selected_index = index;
    snprintf(g_selected_key, sizeof(g_selected_key), "%s", item->key);

    if (g_plug_labels[index]) {
        lv_label_set_text(g_plug_labels[index], item->plugged ? "Plug out" : "Plug in");
    }
    update_row_styles();
    update_details();
}

static void expand_button_cb(lv_event_t *event)
{
    int index = (int)(intptr_t)lv_event_get_user_data(event);
    if (index < 0 || index >= g_devices.count) {
        return;
    }

    logical_device_t *item = &g_devices.items[index];
    if (!logical_device_can_expand(item)) {
        return;
    }

    bool expanded = !expand_key_is_set(item->key);
    set_expand_key(item->key, expanded);
    g_selected_index = index;
    snprintf(g_selected_key, sizeof(g_selected_key), "%s", item->key);
    render_device_list();
    update_details();
}

static void render_device_list(void)
{
    lv_obj_clean(g_device_list);
    memset(g_row_buttons, 0, sizeof(g_row_buttons));
    memset(g_plug_labels, 0, sizeof(g_plug_labels));
    memset(g_expand_labels, 0, sizeof(g_expand_labels));

    if (g_devices.count == 0) {
        lv_obj_t *empty = lv_label_create(g_device_list);
        lv_label_set_text(empty, "No HID devices visible to the native app");
        lv_obj_set_style_text_font(empty, &lv_font_montserrat_18, 0);
        lv_obj_set_style_text_color(empty, lv_color_hex(0xb6c5cf), 0);
        lv_obj_set_pos(empty, 18, 22);
        return;
    }

    const int row_h = 60;
    const int child_h = 38;
    const int gap = 8;
    const int row_w = g_device_list_width - 20;
    const int button_w = 112;
    const int expand_w = 78;
    int y = 0;

    for (int i = 0; i < g_devices.count; ++i) {
        const logical_device_t *item = &g_devices.items[i];
        const bool expandable = logical_device_can_expand(item);
        const bool expanded = expandable && expand_key_is_set(item->key);
        lv_obj_t *row = lv_obj_create(g_device_list);
        g_row_buttons[i] = row;
        lv_obj_set_pos(row, 0, y);
        lv_obj_set_size(row, row_w, row_h);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, row_clicked_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        if (lv_group_get_default()) {
            lv_group_add_obj(lv_group_get_default(), row);
        }
        style_row(row, i == g_selected_index);

        int name_x = expandable ? expand_w + 18 : 16;
        if (expandable) {
            lv_obj_t *expand_btn = lv_btn_create(row);
            lv_obj_set_size(expand_btn, expand_w, 34);
            lv_obj_set_pos(expand_btn, 12, 13);
            lv_obj_set_style_radius(expand_btn, 6, 0);
            lv_obj_set_style_bg_color(expand_btn, expanded ? lv_color_hex(0x334155) : lv_color_hex(0x1f2933), 0);
            lv_obj_set_style_bg_color(expand_btn, lv_color_hex(0x475569), LV_STATE_PRESSED);
            lv_obj_add_event_cb(expand_btn, expand_button_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
            if (lv_group_get_default()) {
                lv_group_add_obj(lv_group_get_default(), expand_btn);
            }
            g_expand_labels[i] = lv_label_create(expand_btn);
            lv_label_set_text(g_expand_labels[i], expanded ? "Hide" : "Show");
            lv_obj_set_style_text_font(g_expand_labels[i], &lv_font_montserrat_14, 0);
            lv_obj_center(g_expand_labels[i]);
        }

        make_label(row, item->name, name_x, 20, row_w - name_x - button_w - 30,
                   &lv_font_montserrat_18, lv_color_hex(0xf5f8fa));

        lv_obj_t *plug_btn = lv_btn_create(row);
        lv_obj_set_size(plug_btn, button_w, 38);
        lv_obj_set_pos(plug_btn, row_w - button_w - 14, 14);
        lv_obj_set_style_radius(plug_btn, 6, 0);
        lv_obj_set_style_bg_color(plug_btn, item->plugged ? lv_color_hex(0x7f1d1d) : lv_color_hex(0x0f766e), 0);
        lv_obj_set_style_bg_color(plug_btn, item->plugged ? lv_color_hex(0x991b1b) : lv_color_hex(0x0d9488), LV_STATE_PRESSED);
        lv_obj_add_event_cb(plug_btn, plug_button_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        if (lv_group_get_default()) {
            lv_group_add_obj(lv_group_get_default(), plug_btn);
        }
        g_plug_labels[i] = lv_label_create(plug_btn);
        lv_label_set_text(g_plug_labels[i], item->plugged ? "Plug out" : "Plug in");
        lv_obj_set_style_text_font(g_plug_labels[i], &lv_font_montserrat_14, 0);
        lv_obj_center(g_plug_labels[i]);

        y += row_h + gap;

        if (expanded) {
            for (int child = 0; child < item->device_count; ++child) {
                int scan_index = item->device_indices[child];
                if (scan_index < 0 || scan_index >= g_scan.count) {
                    continue;
                }
                const device_info_t *dev = &g_scan.devices[scan_index];
                lv_obj_t *subrow = lv_obj_create(g_device_list);
                lv_obj_set_pos(subrow, 28, y);
                lv_obj_set_size(subrow, row_w - 28, child_h);
                lv_obj_clear_flag(subrow, LV_OBJ_FLAG_SCROLLABLE);
                lv_obj_set_style_radius(subrow, 6, 0);
                lv_obj_set_style_border_width(subrow, 1, 0);
                lv_obj_set_style_border_color(subrow, lv_color_hex(0x263540), 0);
                lv_obj_set_style_bg_color(subrow, lv_color_hex(0x111a21), 0);
                lv_obj_set_style_pad_all(subrow, 0, 0);

                char line[384];
                snprintf(line, sizeof(line), "d%d  %s  %s",
                         child + 1,
                         dev->hidraw[0] ? dev->hidraw : dev->node,
                         dev->name[0] ? dev->name : "HID interface");
                make_label(subrow, line, 14, 10, row_w - 58,
                           &lv_font_montserrat_14, lv_color_hex(0xb6c5cf));
                y += child_h + 4;
            }
            y += gap;
        }
    }
}

static void refresh_devices(void)
{
    enumerate_devices(&g_scan);
    build_logical_devices(&g_scan, &g_devices);
    publish_bt_macs();

    int selected = -1;
    if (g_selected_key[0]) {
        for (int i = 0; i < g_devices.count; ++i) {
            if (strcmp(g_devices.items[i].key, g_selected_key) == 0) {
                selected = i;
                break;
            }
        }
    }
    if (selected < 0 && g_devices.count > 0) {
        selected = 0;
        snprintf(g_selected_key, sizeof(g_selected_key), "%s", g_devices.items[0].key);
    }
    g_selected_index = selected;

    char status[96];
    snprintf(status, sizeof(status), "%d device%s | Windows %s",
             g_devices.count,
             g_devices.count == 1 ? "" : "s",
             g_agent_online ? g_agent_host : "not found");
    lv_label_set_text(g_status_label, status);

    render_device_list();
    update_details();
    log_append("scan inputs=%d hidraw=%d logical=%d", g_scan.input_count, g_scan.count, g_devices.count);
}

static void refresh_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    refresh_devices();
}

static void refresh_button_cb(lv_event_t *event)
{
    (void)event;
    refresh_devices();
}

static void debug_button_cb(lv_event_t *event)
{
    (void)event;
    g_debug_visible = !g_debug_visible;
    if (g_debug_visible) {
        lv_obj_clear_flag(g_log_area, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(g_debug_button_label, "Hide Debug");
        log_append("debug console shown");
    } else {
        lv_obj_add_flag(g_log_area, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(g_debug_button_label, "Show Debug");
    }
}

static void keypad_read_cb(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    (void)drv;
    data->key = g_key;
    if (g_key_pending) {
        data->state = LV_INDEV_STATE_PRESSED;
        g_key_pending = false;
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

static void pointer_read_cb(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    (void)drv;
    data->point.x = g_pointer_x;
    data->point.y = g_pointer_y;
    data->state = g_pointer_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static void set_key(uint32_t key)
{
    g_key = key;
    g_key_pending = true;
}

static void handle_sdl_event(const SDL_Event *event)
{
    switch (event->type) {
        case SDL_QUIT:
            g_running = false;
            break;
        case SDL_MOUSEMOTION:
            g_pointer_x = event->motion.x;
            g_pointer_y = event->motion.y;
            break;
        case SDL_MOUSEBUTTONDOWN:
            g_pointer_x = event->button.x;
            g_pointer_y = event->button.y;
            g_pointer_down = true;
            break;
        case SDL_MOUSEBUTTONUP:
            g_pointer_x = event->button.x;
            g_pointer_y = event->button.y;
            g_pointer_down = false;
            break;
        case SDL_KEYDOWN:
            switch (event->key.keysym.sym) {
                case SDLK_UP: set_key(LV_KEY_UP); break;
                case SDLK_DOWN: set_key(LV_KEY_DOWN); break;
                case SDLK_LEFT: set_key(LV_KEY_LEFT); break;
                case SDLK_RIGHT: set_key(LV_KEY_RIGHT); break;
                case SDLK_RETURN:
                case SDLK_KP_ENTER:
                case SDLK_SPACE:
                    set_key(LV_KEY_ENTER);
                    break;
                case SDLK_TAB:
                    set_key(LV_KEY_NEXT);
                    break;
                case SDLK_BACKSPACE:
                case SDLK_ESCAPE:
                case SDLK_q:
                    g_running = false;
                    break;
#ifdef SDLK_AC_BACK
                case SDLK_AC_BACK:
                    g_running = false;
                    break;
#endif
                default:
                    break;
            }
            break;
        default:
            break;
    }
}

static void display_flush_cb(lv_disp_drv_t *disp_drv, const lv_area_t *area, lv_color_t *src)
{
    LV_UNUSED(src);
    if (area->x2 < 0 || area->y2 < 0 ||
        area->x1 > disp_drv->hor_res - 1 || area->y1 > disp_drv->ver_res - 1) {
        lv_disp_flush_ready(disp_drv);
        return;
    }

    if (lv_disp_flush_is_last(disp_drv)) {
        SDL_SetRenderTarget(g_renderer, NULL);
        SDL_SetRenderDrawColor(g_renderer, 17, 22, 26, 255);
        SDL_RenderClear(g_renderer);
        SDL_SetTextureBlendMode(g_texture, SDL_BLENDMODE_BLEND);
        SDL_RenderCopy(g_renderer, g_texture, NULL, NULL);
        SDL_RenderPresent(g_renderer);
        SDL_SetRenderTarget(g_renderer, g_texture);
    }
    lv_disp_flush_ready(disp_drv);
}

static int init_lvgl_display(int width, int height)
{
    g_renderer = SDL_CreateRenderer(g_window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!g_renderer) {
        g_renderer = SDL_CreateRenderer(g_window, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!g_renderer) {
        log_append("SDL_CreateRenderer failed: %s", SDL_GetError());
        return -1;
    }

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    g_texture = lv_draw_sdl_create_screen_texture(g_renderer, width, height);
    if (!g_texture) {
        log_append("lv_draw_sdl_create_screen_texture failed: %s", SDL_GetError());
        return -1;
    }

    lv_disp_draw_buf_init(&g_draw_buf, g_texture, NULL, (uint32_t)(width * height));
    lv_disp_drv_init(&g_disp_drv);
    g_sdl_param.renderer = g_renderer;
    g_sdl_param.user_data = NULL;
    g_disp_drv.user_data = &g_sdl_param;
    g_disp_drv.draw_buf = &g_draw_buf;
    g_disp_drv.flush_cb = display_flush_cb;
    g_disp_drv.hor_res = (lv_coord_t)width;
    g_disp_drv.ver_res = (lv_coord_t)height;
    g_disp_drv.dpi = 160;
    SDL_SetRenderTarget(g_renderer, g_texture);

    lv_disp_t *disp = lv_disp_drv_register(&g_disp_drv);
    if (!disp) {
        log_append("lv_disp_drv_register failed");
        return -1;
    }
    lv_disp_set_default(disp);
    return 0;
}

static lv_obj_t *make_button(lv_obj_t *parent, const char *text, lv_event_cb_t cb)
{
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_size(btn, 150, 44);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *label = lv_label_create(btn);
    lv_label_set_text(label, text);
    lv_obj_center(label);
    return label;
}

static void build_ui(int width, int height)
{
    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x11161a), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    lv_obj_t *header = lv_obj_create(scr);
    lv_obj_clear_flag(header, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(header, 0, 0);
    lv_obj_set_size(header, width, 72);
    lv_obj_set_style_radius(header, 0, 0);
    lv_obj_set_style_border_width(header, 0, 0);
    lv_obj_set_style_bg_color(header, lv_color_hex(0x18232c), 0);
    lv_obj_set_style_pad_all(header, 0, 0);

    lv_obj_t *title = lv_label_create(header);
    lv_label_set_text(title, "CTM Device Bridge");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0xf5f8fa), 0);
    lv_obj_set_pos(title, 28, 20);

    g_status_label = lv_label_create(header);
    lv_label_set_text(g_status_label, "starting");
    lv_obj_set_style_text_font(g_status_label, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(g_status_label, lv_color_hex(0xaab6bf), 0);
    lv_obj_align(g_status_label, LV_ALIGN_RIGHT_MID, -350, 0);

    lv_obj_t *refresh_label = make_button(header, "Refresh", refresh_button_cb);
    lv_obj_set_pos(lv_obj_get_parent(refresh_label), width - 330, 14);

    g_debug_button_label = make_button(header, "Hide Debug", debug_button_cb);
    lv_obj_set_pos(lv_obj_get_parent(g_debug_button_label), width - 170, 14);

    int margin = 24;
    int top = 96;
    int content_h = height - top - margin;
    int left_w = (width * 42) / 100;
    if (left_w < 520) left_w = 520;
    if (left_w > width - 620) left_w = width - 620;
    int right_x = margin + left_w + 16;
    int right_w = width - right_x - margin;

    lv_obj_t *left = lv_obj_create(scr);
    lv_obj_set_pos(left, margin, top);
    lv_obj_set_size(left, left_w, content_h);
    lv_obj_set_style_radius(left, 8, 0);
    lv_obj_set_style_bg_color(left, lv_color_hex(0x121a20), 0);
    lv_obj_set_style_border_width(left, 1, 0);
    lv_obj_set_style_border_color(left, lv_color_hex(0x2c3d49), 0);
    lv_obj_set_style_pad_all(left, 0, 0);

    lv_obj_t *devices_title = lv_label_create(left);
    lv_label_set_text(devices_title, "Devices");
    lv_obj_set_style_text_font(devices_title, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(devices_title, lv_color_hex(0xf5f8fa), 0);
    lv_obj_set_pos(devices_title, 18, 14);

    lv_obj_t *devices_hint = lv_label_create(left);
    lv_label_set_text(devices_hint, "Live HID devices");
    lv_label_set_long_mode(devices_hint, LV_LABEL_LONG_DOT);
    lv_obj_set_width(devices_hint, left_w - 220);
    lv_obj_set_style_text_font(devices_hint, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(devices_hint, lv_color_hex(0x8fa4af), 0);
    lv_obj_set_pos(devices_hint, 118, 18);

    g_device_list_width = left_w - 24;
    g_device_list = lv_obj_create(left);
    lv_obj_set_pos(g_device_list, 12, 56);
    lv_obj_set_size(g_device_list, g_device_list_width, content_h - 68);
    lv_obj_set_style_bg_opa(g_device_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(g_device_list, 0, 0);
    lv_obj_set_style_pad_all(g_device_list, 0, 0);
    lv_obj_set_scrollbar_mode(g_device_list, LV_SCROLLBAR_MODE_AUTO);

    lv_obj_t *right = lv_obj_create(scr);
    lv_obj_set_pos(right, right_x, top);
    lv_obj_set_size(right, right_w, content_h);
    lv_obj_clear_flag(right, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(right, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_radius(right, 8, 0);
    lv_obj_set_style_bg_color(right, lv_color_hex(0x10171d), 0);
    lv_obj_set_style_border_width(right, 1, 0);
    lv_obj_set_style_border_color(right, lv_color_hex(0x2c3d49), 0);
    lv_obj_set_style_pad_all(right, 16, 0);

    lv_obj_t *detail_title = lv_label_create(right);
    lv_label_set_text(detail_title, "Details");
    lv_obj_set_style_text_font(detail_title, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(detail_title, lv_color_hex(0xf5f8fa), 0);
    lv_obj_set_pos(detail_title, 0, 0);

    g_detail_panel = lv_obj_create(right);
    lv_obj_set_pos(g_detail_panel, 0, 44);
    lv_obj_set_size(g_detail_panel, right_w - 28, content_h - 292);
    lv_obj_set_style_bg_opa(g_detail_panel, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(g_detail_panel, 0, 0);
    lv_obj_set_style_pad_all(g_detail_panel, 0, 0);
    lv_obj_clear_flag(g_detail_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(g_detail_panel, LV_DIR_NONE);
    lv_obj_set_scrollbar_mode(g_detail_panel, LV_SCROLLBAR_MODE_OFF);

    g_log_area = lv_textarea_create(right);
    lv_obj_set_pos(g_log_area, 0, content_h - 230);
    lv_obj_set_size(g_log_area, right_w - 28, 214);
    lv_textarea_set_cursor_click_pos(g_log_area, false);
    lv_textarea_set_one_line(g_log_area, false);
    lv_textarea_set_text(g_log_area, "");
    lv_obj_set_style_text_font(g_log_area, &lv_font_montserrat_12, 0);
    lv_obj_set_style_bg_color(g_log_area, lv_color_hex(0x0b1116), 0);
    lv_obj_set_style_border_color(g_log_area, lv_color_hex(0x263540), 0);

    lv_group_t *group = lv_group_create();
    lv_group_set_default(group);
    lv_group_add_obj(group, lv_obj_get_parent(refresh_label));
    lv_group_add_obj(group, lv_obj_get_parent(g_debug_button_label));
}

static int create_window(int *width, int *height)
{
    SDL_DisplayMode mode;
    int win_w = 1280;
    int win_h = 720;
    if (SDL_GetDisplayMode(0, 0, &mode) == 0 && mode.w > 0 && mode.h > 0) {
        win_w = mode.w;
        win_h = mode.h;
    }

    g_window = SDL_CreateWindow("CTM Device Bridge",
                                SDL_WINDOWPOS_UNDEFINED,
                                SDL_WINDOWPOS_UNDEFINED,
                                win_w,
                                win_h,
                                SDL_WINDOW_SHOWN | SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!g_window) {
        log_append("SDL_CreateWindow failed: %s", SDL_GetError());
        return -1;
    }
    SDL_GetWindowSize(g_window, width, height);
    if (*width <= 0 || *height <= 0) {
        *width = win_w;
        *height = win_h;
    }
    return 0;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    lv_init();

    int width = 0;
    int height = 0;
    if (create_window(&width, &height) != 0 || init_lvgl_display(width, height) != 0) {
        SDL_Quit();
        return 1;
    }

    build_ui(width, height);

    static lv_indev_drv_t keypad_drv;
    lv_indev_drv_init(&keypad_drv);
    keypad_drv.type = LV_INDEV_TYPE_KEYPAD;
    keypad_drv.read_cb = keypad_read_cb;
    lv_indev_t *keypad = lv_indev_drv_register(&keypad_drv);
    lv_indev_set_group(keypad, lv_group_get_default());

    static lv_indev_drv_t pointer_drv;
    lv_indev_drv_init(&pointer_drv);
    pointer_drv.type = LV_INDEV_TYPE_POINTER;
    pointer_drv.read_cb = pointer_read_cb;
    lv_indev_drv_register(&pointer_drv);

    log_append("SDL/LVGL UI started");
    log_append("uid=%u gid=%u", (unsigned)getuid(), (unsigned)getgid());
    log_append("/sys entries=%d /sys/class/input entries=%d /dev entries=%d /dev/input entries=%d",
               count_dir_entries("/sys"),
               count_dir_entries("/sys/class/input"),
               count_dir_entries("/dev"),
               count_dir_entries("/dev/input"));
    if (pthread_create(&g_stop_sniff_thread, NULL, stop_sniff_worker, NULL) == 0) {
        g_stop_sniff_thread_started = true;
        log_append("stopSniff worker interval=500ms");
    } else {
        log_append("stopSniff worker start failed");
    }
    discover_agent_once();
    refresh_devices();
    lv_timer_create(refresh_timer_cb, 2000, NULL);
    lv_timer_create(discovery_timer_cb, 2000, NULL);

    while (g_running) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            handle_sdl_event(&event);
        }
        lv_timer_handler();
        SDL_Delay(5);
    }

    if (g_texture) {
        SDL_DestroyTexture(g_texture);
    }
    if (g_renderer) {
        SDL_DestroyRenderer(g_renderer);
    }
    if (g_window) {
        SDL_DestroyWindow(g_window);
    }
    if (g_stop_sniff_thread_started) {
        pthread_join(g_stop_sniff_thread, NULL);
    }
    release_local_sessions_on_exit();
    if (g_usbip_exporter_pid > 0) {
        kill(g_usbip_exporter_pid, SIGTERM);
    }
    SDL_Quit();
    return 0;
}
