#include "app_settings.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "esp_err.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

namespace {
constexpr const char *TAG = "settings";
std::atomic<bool> g_reset_notice{false};
void sanitize_bool(bool &value){unsigned char raw;std::memcpy(&raw,&value,1);value=raw==1;}
constexpr const char *NAMESPACE = "app";
constexpr const char *KEY_THEME = "theme";
constexpr const char *KEY_ROTATION = "rotation";
constexpr const char *KEY_DAY_BRIGHTNESS = "day_br";
constexpr const char *KEY_NIGHT_BRIGHTNESS = "night_br";
constexpr const char *KEY_SHUNTS = "shunts_v2";
constexpr const char *KEY_DISPLAY = "display_v1";
constexpr const char *KEY_HEADING_REFERENCE = "heading_ref";
constexpr const char *KEY_LAT_LON_FORMAT = "latlon_fmt";
constexpr const char *KEY_WIFI = "wifi_v3";
constexpr const char *KEY_WIFI_LEGACY = "wifi_v1";
constexpr uint32_t SHUNTS_SCHEMA = 2;
constexpr uint32_t DISPLAY_SCHEMA = 1;
constexpr uint32_t WIFI_SCHEMA = 3;

struct PersistedGraphs {
    uint32_t schema = 1;
    std::array<GraphPageConfig, MAX_DATA_PAGES> pages{};
};
static_assert(sizeof(PersistedGraphs) == 16, "Graph preferences ABI changed");
struct PersistedSmartShunts {
    uint32_t schema = SHUNTS_SCHEMA;
    std::array<SmartShuntConfig, MAX_SMARTSHUNTS> devices{};
};

struct PersistedDisplayConfig {
    uint32_t schema = DISPLAY_SCHEMA;
    UnitsSettings units{};
    std::array<DataPageConfig, MAX_DATA_PAGES> pages{};
};

struct PersistedN2kInput {
    uint32_t schema = 1;
    uint8_t mode = 0;
    std::array<char, 16> ip{};
    uint8_t reserved = 0;
    uint16_t port = 60001;
};
static_assert(sizeof(PersistedN2kInput) == 24, "N2K input v1 ABI changed");

struct LegacyWifiConfig {
    uint32_t schema = 2;
    bool enabled = false;
    bool open_network = false;
    std::array<char, 33> ssid{};
};

static_assert(sizeof(SmartShuntConfig) == 80, "SmartShuntConfig ABI changed; bump SHUNTS_SCHEMA and migrate");
static_assert(sizeof(PersistedSmartShunts) == 324, "PersistedSmartShunts ABI changed; bump SHUNTS_SCHEMA and migrate");
static_assert(sizeof(UnitsSettings) == 12, "UnitsSettings ABI changed; bump DISPLAY_SCHEMA and migrate");
static_assert(offsetof(UnitsSettings, short_distance_threshold_nm) == 8, "Legacy unit layout changed");
static_assert(offsetof(UnitsSettings, heading_reference) == 6, "Heading layout changed");
static_assert(offsetof(UnitsSettings, lat_lon_format) == 7, "Lat/lon format must occupy legacy padding");
static_assert(sizeof(DataPageConfig) == 37, "DataPageConfig ABI changed; bump DISPLAY_SCHEMA and migrate");
static_assert(sizeof(PersistedDisplayConfig) == 240, "PersistedDisplayConfig ABI changed; bump DISPLAY_SCHEMA and migrate");
static_assert(sizeof(LegacyWifiConfig) == 40, "Legacy Wi-Fi ABI changed");
struct PersistedWifiConfig {
    uint32_t schema = WIFI_SCHEMA;
    uint8_t enabled = 0;
    uint8_t open_network = 0;
    uint8_t mode = 0;
    uint8_t reserved = 0;
    std::array<char, 33> ssid{};
    std::array<char, 65> password{};
    std::array<char, 33> ap_ssid{};
    std::array<char, 65> ap_password{};
};
static_assert(sizeof(PersistedWifiConfig) == 204, "Wi-Fi v3 ABI changed");

uint8_t clamp_brightness(uint8_t value)
{
    return value < MIN_BRIGHTNESS ? MIN_BRIGHTNESS : (value > 100 ? 100 : value);
}

bool valid_layout(PageLayout layout)
{
    return layout == PageLayout::One || layout == PageLayout::Two ||
           layout == PageLayout::Four || layout == PageLayout::Six;
}

void apply_default_pages(AppSettings &settings)
{
    for (size_t i = 0; i < settings.pages.size(); ++i) {
        std::snprintf(settings.pages[i].name.data(), settings.pages[i].name.size(), "PAGE %u",
                      static_cast<unsigned>(i + 1));
    }
    settings.pages[0].enabled = true;
    settings.pages[0].layout = PageLayout::One;
    settings.pages[0].fields[0] = {DataSourceType::Nmea2000, DataMetric::Depth, 0};
}

void sanitize_display_settings(AppSettings &settings)
{
    if (static_cast<uint8_t>(settings.units.depth) > static_cast<uint8_t>(DepthUnit::Feet)) settings.units.depth = DepthUnit::Metres;
    if (static_cast<uint8_t>(settings.units.temperature) > static_cast<uint8_t>(TemperatureUnit::Fahrenheit)) settings.units.temperature = TemperatureUnit::Celsius;
    if (static_cast<uint8_t>(settings.units.wind_speed) > static_cast<uint8_t>(SpeedUnit::MetresPerSecond)) settings.units.wind_speed = SpeedUnit::Knots;
    if (static_cast<uint8_t>(settings.units.vessel_speed) > static_cast<uint8_t>(SpeedUnit::MetresPerSecond)) settings.units.vessel_speed = SpeedUnit::Knots;
    if (static_cast<uint8_t>(settings.units.distance) > static_cast<uint8_t>(DistanceUnit::Kilometres)) settings.units.distance = DistanceUnit::NauticalMiles;
    if (static_cast<uint8_t>(settings.units.short_distance) > static_cast<uint8_t>(ShortDistanceUnit::Yards)) settings.units.short_distance = ShortDistanceUnit::Metres;
    if (static_cast<uint8_t>(settings.units.lat_lon_format) > static_cast<uint8_t>(LatLonFormat::DegreesMinutesSeconds)) settings.units.lat_lon_format = LatLonFormat::DegreesMinutes;
    if (!std::isfinite(settings.units.short_distance_threshold_nm) || settings.units.short_distance_threshold_nm < 0.01f || settings.units.short_distance_threshold_nm > 1.0f) {
        settings.units.short_distance_threshold_nm = 0.2f;
    }

    if(static_cast<uint8_t>(settings.units.heading_reference)>static_cast<uint8_t>(HeadingReference::Magnetic))settings.units.heading_reference=HeadingReference::True;
    for (size_t i = 0; i < settings.pages.size(); ++i) {
        auto &page = settings.pages[i];
        page.name.back() = '\0';
        if (page.name[0] == '\0') {
            std::snprintf(page.name.data(), page.name.size(), "PAGE %u", static_cast<unsigned>(i + 1));
        }
        if (!valid_layout(page.layout)) page.layout = PageLayout::Four;
        for (auto &field : page.fields) {
            if (static_cast<uint8_t>(field.source) > static_cast<uint8_t>(DataSourceType::SmartShunt)) field.source = DataSourceType::Nmea2000;
            if (static_cast<uint8_t>(field.metric) > static_cast<uint8_t>(DataMetric::Count) - 1) field.metric = DataMetric::None;
            if (field.source_index >= MAX_SMARTSHUNTS) field.source_index = 0;
        }
    }
}
}

bool settings_init()
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS requires erase/reinitialization: %s", esp_err_to_name(err));
        ESP_LOGW(TAG,"Resetting settings storage; no backup available. Display notice queued.");
        if(nvs_flash_erase()!=ESP_OK)return false;
        g_reset_notice=true;
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize NVS: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

AppSettings settings_load()
{
    AppSettings settings;
    apply_default_pages(settings);

    nvs_handle_t handle;
    esp_err_t err = nvs_open(NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) return settings;
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Unable to open application settings: %s", esp_err_to_name(err));
        return settings;
    }

    uint8_t value = 0;
    if (nvs_get_u8(handle, KEY_ROTATION, &value) == ESP_OK && value <= 1) {
        settings.rotation = static_cast<DisplayRotation>(value);
    }
    if (nvs_get_u8(handle, KEY_THEME, &value) == ESP_OK && value <= static_cast<uint8_t>(DisplayTheme::Night)) {
        settings.theme = static_cast<DisplayTheme>(value);
    }
    if (nvs_get_u8(handle, KEY_DAY_BRIGHTNESS, &value) == ESP_OK) settings.day_brightness = clamp_brightness(value);
    if (nvs_get_u8(handle, KEY_NIGHT_BRIGHTNESS, &value) == ESP_OK) settings.night_brightness = clamp_brightness(value);

    PersistedSmartShunts persisted_shunts{};
    size_t size = sizeof(persisted_shunts);
    if (nvs_get_blob(handle, KEY_SHUNTS, &persisted_shunts, &size) == ESP_OK &&
        size == sizeof(persisted_shunts) && persisted_shunts.schema == SHUNTS_SCHEMA) {
        for(auto &d:persisted_shunts.devices){sanitize_bool(d.configured);sanitize_bool(d.enabled);sanitize_bool(d.n2k_enabled);}
        settings.smartshunts = persisted_shunts.devices;
        for (auto &device : settings.smartshunts) {
            device.name.back() = '\0';
            device.mac.back() = '\0';
            device.bindkey.back() = '\0';
            if (device.battery_instance > 252) device.battery_instance = 0;
        }
    }

    PersistedDisplayConfig persisted_display{};
    size = sizeof(persisted_display);
    if (nvs_get_blob(handle, KEY_DISPLAY, &persisted_display, &size) == ESP_OK &&
        size == sizeof(persisted_display) && persisted_display.schema == DISPLAY_SCHEMA) {
        for(auto &page:persisted_display.pages)sanitize_bool(page.enabled);
        settings.units = persisted_display.units;
        settings.pages = persisted_display.pages;
    }
    PersistedWifiConfig persisted_wifi{};
    size = sizeof(persisted_wifi);
    const esp_err_t wifi_read = nvs_get_blob(handle, KEY_WIFI, &persisted_wifi, &size);
    const bool wifi_v3 = wifi_read == ESP_OK && size == sizeof(persisted_wifi) && persisted_wifi.schema == WIFI_SCHEMA;
    bool migrate_wifi = false;
    if (wifi_v3) {
        settings.wifi.enabled = persisted_wifi.enabled==1;
        settings.wifi.open_network = persisted_wifi.open_network==1;
        settings.wifi.ssid = persisted_wifi.ssid;
        settings.wifi.ssid.back() = '\0';
        settings.wifi.password = persisted_wifi.password;
        settings.wifi.password.back() = '\0';
        settings.wifi.mode = persisted_wifi.mode == 1 ? WifiMode::AccessPoint : WifiMode::Station;
        settings.wifi.ap_ssid = persisted_wifi.ap_ssid;
        settings.wifi.ap_password = persisted_wifi.ap_password;
        settings.wifi.ap_ssid.back() = '\0';
        settings.wifi.ap_password.back() = '\0';
    } else {
        // Older firmware did not store passwords. Preserve SSID and require
        // re-entry for protected networks; never reinterpret them as open.
        LegacyWifiConfig legacy{};
        size = sizeof(legacy);
        if (nvs_get_blob(handle, KEY_WIFI_LEGACY, &legacy, &size) == ESP_OK &&
            size == sizeof(legacy) && legacy.schema == 2) {
            sanitize_bool(legacy.enabled);sanitize_bool(legacy.open_network);
            migrate_wifi = wifi_read == ESP_ERR_NVS_NOT_FOUND;
            settings.wifi.enabled = legacy.enabled;
            settings.wifi.open_network = legacy.open_network;
            settings.wifi.ssid = legacy.ssid;
            settings.wifi.ssid.back() = '\0';
        }
    }

    PersistedN2kInput input{};
    size = sizeof(input);
    if (nvs_get_blob(handle, "n2k_in_v1", &input, &size) == ESP_OK &&
        size == sizeof(input) && input.schema == 1 && input.mode <= 1) {
        settings.n2k_input.mode = static_cast<N2kInputMode>(input.mode);
        settings.n2k_input.ip = input.ip;
        settings.n2k_input.ip.back() = '\0';
        settings.n2k_input.port = input.port;
    }

    PersistedGraphs graphs{};
    size = sizeof(graphs);
    if (nvs_get_blob(handle,"graphs_v1",&graphs,&size)==ESP_OK && size==sizeof(graphs) && graphs.schema==1) {
        for(size_t i=0;i<settings.graphs.size();++i) {
            if(graphs.pages[i].panels<=2)settings.graphs[i].panels=graphs.pages[i].panels;
            if(graphs.pages[i].window<=2)settings.graphs[i].window=graphs.pages[i].window;
        }
    }
    sanitize_display_settings(settings);

    // Old display blobs contain arbitrary padding at the new field's offset.
    // Never interpret that padding as a saved heading preference.
    settings.units.heading_reference = HeadingReference::True;
    if (nvs_get_u8(handle, KEY_HEADING_REFERENCE, &value) == ESP_OK && value <= 1) {
        settings.units.heading_reference = static_cast<HeadingReference>(value);
    }
    // Byte 7 was padding in the original display_v1 blob, so never trust it
    // when loading old settings. Persist the user's explicit choice separately.
    settings.units.lat_lon_format = LatLonFormat::DegreesMinutes;
    if (nvs_get_u8(handle, KEY_LAT_LON_FORMAT, &value) == ESP_OK &&
        value <= static_cast<uint8_t>(LatLonFormat::DegreesMinutesSeconds)) {
        settings.units.lat_lon_format = static_cast<LatLonFormat>(value);
    }

    nvs_close(handle);
    if (migrate_wifi) {
        if (!settings_save(settings)) ESP_LOGW(TAG, "Wi-Fi migration will retry next boot");
    }
    return settings;
}

bool settings_save(const AppSettings &settings)
{
    if (static_cast<uint8_t>(settings.rotation) > 1) return false;
    for(const auto &g:settings.graphs)if(g.panels>2 || g.window>2)return false;
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Unable to open application settings for write: %s", esp_err_to_name(err));
        return false;
    }

    PersistedSmartShunts persisted_shunts{};
    persisted_shunts.devices = settings.smartshunts;

    PersistedDisplayConfig persisted_display{};
    persisted_display.units = settings.units;
    persisted_display.pages = settings.pages;

    PersistedWifiConfig persisted_wifi{};
    persisted_wifi.enabled = settings.wifi.enabled;
    persisted_wifi.open_network = settings.wifi.open_network;
    persisted_wifi.ssid = settings.wifi.ssid;
    persisted_wifi.ssid.back() = '\0';
    persisted_wifi.password = settings.wifi.password;
    persisted_wifi.password.back() = '\0';
    persisted_wifi.mode = static_cast<uint8_t>(settings.wifi.mode);
    persisted_wifi.ap_ssid = settings.wifi.ap_ssid;
    persisted_wifi.ap_ssid.back() = '\0';
    persisted_wifi.ap_password = settings.wifi.ap_password;
    persisted_wifi.ap_password.back() = '\0';

    PersistedN2kInput input{};
    input.mode = settings.n2k_input.mode == N2kInputMode::W2kTcp ? 1 : 0;
    input.ip = settings.n2k_input.ip; input.ip.back() = '\0';
    input.port = settings.n2k_input.port;

    err = nvs_set_u8(handle, KEY_THEME, static_cast<uint8_t>(settings.theme));
    if (err == ESP_OK) err = nvs_set_u8(handle, KEY_ROTATION, static_cast<uint8_t>(settings.rotation));
    if (err == ESP_OK) err = nvs_set_u8(handle, KEY_HEADING_REFERENCE,
        settings.units.heading_reference == HeadingReference::Magnetic ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(handle, KEY_LAT_LON_FORMAT,
        static_cast<uint8_t>(settings.units.lat_lon_format));
    if (err == ESP_OK) err = nvs_set_u8(handle, KEY_DAY_BRIGHTNESS, clamp_brightness(settings.day_brightness));
    if (err == ESP_OK) err = nvs_set_u8(handle, KEY_NIGHT_BRIGHTNESS, clamp_brightness(settings.night_brightness));
    if (err == ESP_OK) err = nvs_set_blob(handle, KEY_SHUNTS, &persisted_shunts, sizeof(persisted_shunts));
    if (err == ESP_OK) err = nvs_set_blob(handle, KEY_DISPLAY, &persisted_display, sizeof(persisted_display));
    if (err == ESP_OK) err = nvs_set_blob(handle, KEY_WIFI, &persisted_wifi, sizeof(persisted_wifi));
    if (err == ESP_OK) err = nvs_set_blob(handle, "n2k_in_v1", &input, sizeof(input));
    PersistedGraphs graphs{};
    graphs.pages=settings.graphs;
    if (err == ESP_OK) err = nvs_set_blob(handle,"graphs_v1",&graphs,sizeof(graphs));
    if (err == ESP_OK) err = nvs_commit(handle);

    nvs_close(handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed saving application settings: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

bool settings_restore_brightness()
{
    nvs_handle_t handle;
    esp_err_t err=nvs_open(NAMESPACE,NVS_READWRITE,&handle);
    if(err!=ESP_OK)return false;
    err=nvs_set_u8(handle,KEY_DAY_BRIGHTNESS,DEFAULT_DAY_BRIGHTNESS);
    if(err==ESP_OK)err=nvs_set_u8(handle,KEY_NIGHT_BRIGHTNESS,DEFAULT_NIGHT_BRIGHTNESS);
    if(err==ESP_OK)err=nvs_commit(handle);
    nvs_close(handle);
    if(err!=ESP_OK)ESP_LOGW(TAG,"Brightness recovery could not be saved: %s",esp_err_to_name(err));
    return err==ESP_OK;
}


bool settings_take_reset_notice(){return g_reset_notice.exchange(false);}
