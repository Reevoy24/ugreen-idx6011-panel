#include "config.h"
#include "disk_stats.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int json_get_int(const char *json, const char *key, int *value) {
    char search[256];
    snprintf(search, sizeof(search), "\"%s\":", key);

    const char *found = strstr(json, search);
    if (!found) return -1;

    found += strlen(search);
    while (*found == ' ' || *found == '\t' || *found == '\n') found++;

    char *end;
    long v = strtol(found, &end, 10);
    if (end == found) return -1;

    *value = (int)v;
    return 0;
}

static int json_get_bool(const char *json, const char *key, int *value) {
    char search[256];
    snprintf(search, sizeof(search), "\"%s\":", key);

    const char *found = strstr(json, search);
    if (!found) return -1;

    found += strlen(search);
    while (*found == ' ' || *found == '\t' || *found == '\n' || *found == '\r') found++;

    if (strncmp(found, "true", 4) == 0) { *value = 1; return 0; }
    if (strncmp(found, "false", 5) == 0) { *value = 0; return 0; }

    char *end;
    long v = strtol(found, &end, 10);
    if (end == found) return -1;

    *value = (v != 0);
    return 0;
}

static int json_get_str(const char *json, const char *key, char *buf, size_t buf_size) {
    char search[256];
    snprintf(search, sizeof(search), "\"%s\":", key);

    const char *found = strstr(json, search);
    if (!found) return -1;

    found += strlen(search);
    while (*found == ' ' || *found == '\t' || *found == '\n') found++;
    if (*found != '"') return -1;
    found++;

    const char *end = strchr(found, '"');
    if (!end) return -1;

    size_t len = (size_t)(end - found);
    if (len >= buf_size) len = buf_size - 1;
    memcpy(buf, found, len);
    buf[len] = '\0';
    return 0;
}

/* ug-fand's config, read-only. The drive-temperature source belongs to the fan
 * daemon (it owns the curve that needs it), and the panel already reads and
 * writes that same file for fan mode and curves — so the path is configured
 * once, there, instead of being kept in sync in two places. A disk_temp_file in
 * config.json still wins if someone wants the panel to differ. */

static int fand_config_get(const char *key, char *buf, size_t buf_size) {
    FILE *f = fopen(FAND_CONFIG_PATH, "r");
    if (!f) return -1;

    char line[256], k[64], v[192];
    int found = -1;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, " %63[^= ] = %191[^\n\r]", k, v) != 2) continue;
        if (strcmp(k, key) != 0) continue;       /* a commented-out key never matches */
        size_t len = strlen(v);
        while (len && (v[len-1] == ' ' || v[len-1] == '\t' || v[len-1] == '\r')) v[--len] = 0;
        snprintf(buf, buf_size, "%s", v);
        found = 0;                               /* last occurrence wins, as in ug-fand */
    }
    fclose(f);
    return found;
}

/* Fill in whatever config.json did not set from ug-fand's config. */
static void disk_temp_from_fand(config_t *config, int json_set_max_age) {
    if (!config->disk_temp_file[0]) {
        fand_config_get("disk_temp_file", config->disk_temp_file,
                        sizeof(config->disk_temp_file));
        /* ug-fand's SNMP poller writes to the default path unless told otherwise */
        char snmp[64];
        if (!config->disk_temp_file[0] &&
            fand_config_get("disk_temp_snmp", snmp, sizeof(snmp)) == 0 && snmp[0])
            snprintf(config->disk_temp_file, sizeof(config->disk_temp_file), "%s",
                     DISK_EXT_DEFAULT_PATH);
    }
    if (!json_set_max_age) {
        char v[32];
        if (fand_config_get("disk_temp_max_age", v, sizeof(v)) == 0) {
            int age = atoi(v);
            if (age >= 0) config->disk_temp_max_age = age;
        }
    }
}

void config_disk_temp_refresh(config_t *config) {
    if (!config->disk_temp_file_json) config->disk_temp_file[0] = '\0';
    if (!config->disk_temp_max_age_json) config->disk_temp_max_age = DEFAULT_DISK_TEMP_MAX_AGE;
    disk_temp_from_fand(config, config->disk_temp_max_age_json);
    if (config->disk_temp_max_age < 0) config->disk_temp_max_age = 0;
}

int config_load(config_t *config) {
    if (!config) return -1;

    config->poll_rate = DEFAULT_POLL_RATE;
    config->disk_interval = DEFAULT_DISK_INTERVAL;
    config->drm_device[0] = '\0';
    snprintf(config->connector, sizeof(config->connector), "auto");
    config->drm_probe_timeout = DEFAULT_DRM_PROBE_TIMEOUT;
    snprintf(config->i2c_device, sizeof(config->i2c_device), "auto");
    config->debug = 0;
    config->opnsense_url[0] = '\0';
    config->opnsense_key[0] = '\0';
    config->opnsense_secret[0] = '\0';
    snprintf(config->wan_interface, sizeof(config->wan_interface), "wan");
    config->wan_max_mbps = 1000;
    snprintf(config->touch_device, sizeof(config->touch_device), "auto");
    config->touch_probe_timeout = DEFAULT_TOUCH_PROBE_TIMEOUT;
    config->brightness = 100;
    config->backlight_timeout = 30;
    snprintf(config->language, sizeof(config->language), "en");
    config->sleep_brightness = 0; /* full off — touch stays awake as long as we poll it */
    config->clock_24h = 1;
    config->wallpaper[0] = '\0';
    config->leds_on = 1;
    config->led_night = 0;
    config->api_port = 0;
    config->api_password[0] = '\0';
    snprintf(config->led_night_start, sizeof(config->led_night_start), "21:00");
    snprintf(config->led_night_end, sizeof(config->led_night_end), "08:00");
    config->led_identify_secs = 10;
    config->timezone[0] = '\0';
    config->force_shutdown = 0;
    config->guest_shutdown_timeout = DEFAULT_GUEST_SHUTDOWN_TIMEOUT;
    snprintf(config->power_button, sizeof(config->power_button), "auto");
    config->boot_settle_secs = 120;
    config->state_file[0] = '\0';
    config->disk_temp_file[0] = '\0';
    config->disk_temp_max_age = DEFAULT_DISK_TEMP_MAX_AGE;
    config->disk_temp_file_json = 0;
    config->disk_temp_max_age_json = 0;
    snprintf(config->storage_path, sizeof(config->storage_path), "/");

    FILE *fp = fopen(CONFIG_FILE_PATH, "r");
    if (!fp) {
        disk_temp_from_fand(config, 0);
        return 0;
    }

    fseek(fp, 0, SEEK_END);
    long size = ftell(fp);
    fseek(fp, 0, SEEK_SET);

    char *json = malloc(size + 1);
    if (!json) {
        fclose(fp);
        return -1;
    }

    size_t nread = fread(json, 1, size, fp);
    json[nread] = '\0';
    fclose(fp);

    json_get_int(json, "poll_rate", &config->poll_rate);
    if (config->poll_rate < 1) config->poll_rate = 1;
    if (config->poll_rate > 60) config->poll_rate = 60;
    json_get_int(json, "disk_interval", &config->disk_interval);
    /* keep drive-temp polling low-frequency even on a typo'd config: each poll
     * is real SMART traffic outside Unraid */
    if (config->disk_interval < 5) config->disk_interval = 5;
    if (config->disk_interval > 3600) config->disk_interval = 3600;
    /* "drm_card" is the legacy key; "drm_device" wins if both are present */
    json_get_str(json, "drm_card", config->drm_device, sizeof(config->drm_device));
    json_get_str(json, "drm_device", config->drm_device, sizeof(config->drm_device));
    json_get_str(json, "connector", config->connector, sizeof(config->connector));
    json_get_int(json, "drm_probe_timeout", &config->drm_probe_timeout);
    json_get_str(json, "i2c_device", config->i2c_device, sizeof(config->i2c_device));
    json_get_bool(json, "debug", &config->debug);
    json_get_str(json, "opnsense_url", config->opnsense_url, sizeof(config->opnsense_url));
    json_get_str(json, "opnsense_key", config->opnsense_key, sizeof(config->opnsense_key));
    json_get_str(json, "opnsense_secret", config->opnsense_secret, sizeof(config->opnsense_secret));
    json_get_str(json, "wan_interface", config->wan_interface, sizeof(config->wan_interface));
    json_get_int(json, "wan_max_mbps", &config->wan_max_mbps);
    json_get_str(json, "touch_device", config->touch_device, sizeof(config->touch_device));
    json_get_int(json, "touch_probe_timeout", &config->touch_probe_timeout);
    json_get_int(json, "brightness", &config->brightness);
    json_get_int(json, "backlight_timeout", &config->backlight_timeout);
    json_get_str(json, "language", config->language, sizeof(config->language));
    json_get_int(json, "sleep_brightness", &config->sleep_brightness);
    json_get_int(json, "clock_24h", &config->clock_24h);
    json_get_str(json, "wallpaper", config->wallpaper, sizeof(config->wallpaper));
    json_get_int(json, "leds_on", &config->leds_on);
    json_get_int(json, "led_night", &config->led_night);
    json_get_int(json, "api_port", &config->api_port);
    json_get_str(json, "api_password", config->api_password, sizeof(config->api_password));
    json_get_str(json, "led_night_start", config->led_night_start, sizeof(config->led_night_start));
    json_get_str(json, "led_night_end", config->led_night_end, sizeof(config->led_night_end));
    json_get_int(json, "led_identify_secs", &config->led_identify_secs);
    if (config->led_identify_secs < 1) config->led_identify_secs = 1;
    if (config->led_identify_secs > 3600) config->led_identify_secs = 3600;
    json_get_str(json, "timezone", config->timezone, sizeof(config->timezone));
    json_get_bool(json, "force_shutdown", &config->force_shutdown);
    json_get_int(json, "guest_shutdown_timeout", &config->guest_shutdown_timeout);
    json_get_str(json, "power_button", config->power_button, sizeof(config->power_button));
    json_get_int(json, "boot_settle_secs", &config->boot_settle_secs);
    json_get_str(json, "state_file", config->state_file, sizeof(config->state_file));
    json_get_str(json, "storage_path", config->storage_path, sizeof(config->storage_path));
    json_get_str(json, "disk_temp_file", config->disk_temp_file, sizeof(config->disk_temp_file));
    config->disk_temp_file_json = config->disk_temp_file[0] != '\0';
    int json_set_max_age = (json_get_int(json, "disk_temp_max_age", &config->disk_temp_max_age) == 0);
    config->disk_temp_max_age_json = json_set_max_age;
    disk_temp_from_fand(config, json_set_max_age);
    if (config->disk_temp_max_age < 0) config->disk_temp_max_age = 0;

    free(json);
    return 0;
}
