#include "ui.hpp"
#include "boot_brightness.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "bsp/display.h"
#include "esp_err.h"
#include "esp_log.h"
#include "instrument_data.hpp"
#include "lvgl.h"
#include "n2k_bridge.hpp"
#include "n2k_input.hpp"
#include "n2k_sources.hpp"
#include <cmath>
#include "smartshunt_ble.hpp"
#include "tile_number_fit.hpp"
#include "tile_presentation.hpp"
#include "depth_display.hpp"
#include "graph_history.hpp"
#include "trip_log.hpp"
#include "tile_labels.hpp"
#include "ui_keyboard.hpp"
#include "psram_object.hpp"
#include "metric_groups.hpp"
#include "esp_heap_caps.h"
#include <new>
#include "wifi_service.hpp"
#include "ota.hpp"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_app_desc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace {
constexpr const char *TAG = "ui";

lv_obj_t *require_obj(lv_obj_t *obj, const char *what)
{
    if (obj == nullptr) {
        ESP_LOGE(TAG, "LVGL allocation failed for %s", what);
        std::abort();
    }
    return obj;
}

AppSettings g_settings;
lv_obj_t *g_rotation_button=nullptr, *g_theme_button=nullptr, *g_brightness_label=nullptr;
using DepthDisplays = std::array<DepthDisplay, MAX_DATA_PAGES*MAX_DATA_FIELDS_PER_PAGE>;
PsramObject<DepthDisplays> g_depth_displays;
size_t g_active_page = 0;
size_t g_edit_page = 0;
size_t g_edit_field = 0;
size_t g_edit_shunt = 0;

std::atomic<uint32_t> g_startup_notices{0};
lv_obj_t *g_data_screen = nullptr;
lv_obj_t *g_boot_screen = nullptr;
lv_obj_t *g_boot_status = nullptr;
lv_obj_t *g_boot_recovery_status = nullptr;
BootBrightnessRecovery g_boot_recovery;
lv_indev_t *g_boot_indev = nullptr;
bool g_boot_brightness_override = false;
lv_obj_t *g_input_screen = nullptr;
lv_obj_t *g_shunt_source_picker = nullptr, *g_shunt_source_list = nullptr;
lv_obj_t *g_source_picker = nullptr, *g_source_list = nullptr, *g_source_status = nullptr;
lv_obj_t *g_metric_picker = nullptr, *g_metric_list = nullptr;
MetricGroup g_metric_group=MetricGroup::Count;
void metric_picker_cb(lv_event_t *);
lv_obj_t *g_graph_window_button=nullptr;
TileLabels *g_tile_labels=nullptr;
bool g_tile_labels_writable=false;
lv_obj_t *g_tile_label_input=nullptr;
UiKeyboard g_editor_keyboard;
struct GraphBuffer { GraphHistory history; std::array<char,16> unit{}; };
std::array<GraphBuffer *,MAX_DATA_PAGES*2> g_graph_buffers{};
std::array<lv_obj_t *,2> g_graph_charts{};
std::array<lv_chart_series_t *,2> g_graph_series{};
lv_obj_t *g_depth_screen = nullptr, *g_depth_mode = nullptr, *g_depth_keel = nullptr, *g_depth_waterline = nullptr;
lv_obj_t *g_depth_status = nullptr;
struct PickerTables {
    std::array<N2kSourceOption,16> sources{};
    std::array<DiscoveredSmartShunt,MAX_DISCOVERED_SMARTSHUNTS> devices{};
};
PsramObject<PickerTables> g_picker_tables;
bool ensure_picker_tables(){
    if(g_picker_tables.get())return true;
    if(!g_picker_tables.initialize()){
        ESP_LOGE(TAG,"Picker PSRAM allocation failed");return false;
    }
    ESP_LOGI(TAG,"Picker tables: %u bytes at %p (PSRAM)",unsigned(sizeof(PickerTables)),static_cast<void *>(g_picker_tables.get()));
    return true;
}
size_t g_source_count = 0;
DepthConfig g_depth_draft{};
N2kSourceChoice g_depth_source{};
bool g_source_depth_picker=false;
lv_obj_t *g_depth_source_button=nullptr;
void source_picker_cb(lv_event_t *);
void metric_picker_cb(lv_event_t *);
void depth_screen_cb(lv_event_t *);
uint8_t editing_field_id() {return static_cast<uint8_t>(g_edit_page*MAX_DATA_FIELDS_PER_PAGE+g_edit_field);}
uint8_t editing_choice_id() {return n2k_sources_is_gps(g_settings.pages[g_edit_page].fields[g_edit_field].metric)?N2K_GPS_CHOICE:editing_field_id();}
lv_obj_t *g_input_mode = nullptr;
lv_obj_t *g_input_ip = nullptr;
lv_obj_t *g_input_port = nullptr;
lv_obj_t *g_input_status = nullptr;
N2kInputConfig g_input_draft{};
bool g_input_feedback = false;
void update_input_status();
void create_units_screen();
void create_shunts_screen();
void create_shunt_edit_screen();
void create_shunt_picker_screen();
void open_ota_screen_cb(lv_event_t *);

lv_obj_t *g_settings_screen = nullptr;
lv_obj_t *g_page_setup_screen = nullptr;
lv_obj_t *g_field_editor_screen = nullptr;
lv_obj_t *g_units_screen = nullptr;
lv_obj_t *g_shunts_screen = nullptr;
lv_obj_t *g_shunt_edit_screen = nullptr;
lv_obj_t *g_wifi_screen = nullptr;
lv_obj_t *g_shunt_picker_screen = nullptr;
lv_timer_t *g_refresh_timer = nullptr;
std::atomic<uint32_t> g_ui_refreshes{0};
std::atomic<uint32_t> g_ui_last_refresh_ms{0};

lv_obj_t *g_page_title = nullptr;
std::array<lv_obj_t *, MAX_DATA_FIELDS_PER_PAGE> g_tile_boxes{};
std::array<lv_obj_t *, MAX_DATA_FIELDS_PER_PAGE> g_tile_titles{};
std::array<lv_obj_t *, MAX_DATA_FIELDS_PER_PAGE> g_tile_values{};
std::array<lv_obj_t *, MAX_DATA_FIELDS_PER_PAGE> g_tile_units{};
std::array<lv_obj_t *, MAX_DATA_FIELDS_PER_PAGE> g_tile_sources{};
std::array<lv_obj_t *, MAX_DATA_FIELDS_PER_PAGE> g_rudder_gauges{};
std::array<lv_obj_t *, MAX_DATA_FIELDS_PER_PAGE> g_rudder_tracks{};
std::array<lv_obj_t *, MAX_DATA_FIELDS_PER_PAGE> g_rudder_markers{};
std::array<lv_obj_t *, MAX_DATA_FIELDS_PER_PAGE> g_rudder_centers{};
std::array<lv_obj_t *, MAX_DATA_FIELDS_PER_PAGE> g_rudder_values{};
std::array<lv_obj_t *, MAX_DATA_FIELDS_PER_PAGE> g_rudder_ports{};
std::array<lv_obj_t *, MAX_DATA_FIELDS_PER_PAGE> g_rudder_starboards{};
std::array<lv_obj_t *, MAX_DATA_PAGES> g_page_dots{};

lv_obj_t *g_page_setup_title = nullptr;
lv_obj_t *g_page_enable_switch = nullptr;
lv_obj_t *g_layout_button_label = nullptr;
std::array<lv_obj_t *, MAX_DATA_FIELDS_PER_PAGE> g_field_buttons{};
std::array<lv_obj_t *, MAX_DATA_FIELDS_PER_PAGE> g_field_button_labels{};

lv_obj_t *g_field_source_label = nullptr;
lv_obj_t *g_field_metric_label = nullptr;
lv_obj_t *g_field_device_label = nullptr;
lv_obj_t *g_field_device_button = nullptr;

lv_obj_t *g_units_heading = nullptr;
lv_obj_t *g_units_depth = nullptr;
lv_obj_t *g_units_temp = nullptr;
lv_obj_t *g_units_wind = nullptr;
lv_obj_t *g_units_vessel = nullptr;
lv_obj_t *g_units_distance = nullptr;
lv_obj_t *g_units_short = nullptr;
lv_obj_t *g_units_latlon = nullptr;
lv_obj_t *g_units_threshold = nullptr;

std::array<lv_obj_t *, MAX_SMARTSHUNTS> g_shunt_slot_labels{};
lv_obj_t *g_shunt_name = nullptr;
lv_obj_t *g_shunt_key = nullptr;
lv_obj_t *g_shunt_n2k = nullptr;
lv_obj_t *g_shunt_instance = nullptr;
std::array<lv_obj_t *, MAX_DISCOVERED_SMARTSHUNTS> g_shunt_picker_buttons{};
std::array<lv_obj_t *, MAX_DISCOVERED_SMARTSHUNTS> g_shunt_picker_labels{};
size_t g_picker_count = 0;

lv_obj_t *g_wifi_enabled = nullptr;
lv_obj_t *g_wifi_ssid = nullptr;
lv_obj_t *g_wifi_password = nullptr;
lv_obj_t *g_wifi_status = nullptr;
lv_obj_t *g_wifi_mode = nullptr;
lv_obj_t *g_wifi_show = nullptr;
lv_obj_t *g_wifi_open = nullptr;
lv_obj_t *g_wifi_picker = nullptr;
lv_obj_t *g_wifi_scan_status = nullptr;
lv_obj_t *g_wifi_scan_list = nullptr;
WifiConfig g_wifi_draft{};
char g_wifi_feedback[128]{};
uint32_t g_wifi_feedback_time = 0;
void wifi_feedback(const char *text) {
    std::snprintf(g_wifi_feedback,sizeof(g_wifi_feedback),"%s",text);
    g_wifi_feedback_time=lv_tick_get();
    lv_label_set_text(g_wifi_status,text);
}
WifiScanResults g_wifi_scan_snapshot{};
uint32_t g_wifi_scan_generation = UINT32_MAX;
lv_obj_t *g_ota_screen = nullptr;
lv_obj_t *g_ota_url = nullptr;
lv_obj_t *g_ota_status = nullptr;
lv_obj_t *g_ota_web_button = nullptr;
lv_obj_t *g_ota_keyboard = nullptr;
char g_ota_feedback[128]{};
uint32_t g_ota_feedback_time=0;
void ota_feedback(const char *text) {
    std::snprintf(g_ota_feedback,sizeof(g_ota_feedback),"%s",text);g_ota_feedback_time=lv_tick_get();
    lv_label_set_text(g_ota_status,text);
}
void update_wifi_scan();
void update_ota_status();
void update_shunt_picker();

TripLog g_trip_log;

InstrumentValue field_value(const DataFieldSelection &field, uint8_t field_id) {
    if (field.metric != DataMetric::LocalTripDistance) return instrument_data_get(field, field_id);
    InstrumentValue value{};
    value.valid = true;
    value.stale = false;
    value.value = g_trip_log.metres();
    return value;
}

const char *field_source_name(const DataFieldSelection &field, const AppSettings &settings, uint8_t field_id) {
    if (field.metric != DataMetric::LocalTripDistance) return instrument_source_name(field, settings, field_id);
    const auto config = g_trip_log.config();
    if (!config.enabled) return "Trip Log: paused";
    if (!g_trip_log.receiving()) return "Trip Log: waiting";
    return config.source == TripSpeed::Stw ? "Trip Log: STW" : "Trip Log: GPS SOG";
}

struct MetricList { std::array<DataMetric,static_cast<size_t>(DataMetric::Count)> values{}; size_t count=0; };
const MetricList NMEA_METRICS=[] {
    MetricList list;
    for(unsigned group=0;group<unsigned(MetricGroup::Count);++group)
        for(unsigned m=0;m<unsigned(DataMetric::Count);++m)
            if(metric_group(DataMetric(m))==MetricGroup(group) && (m==0 || instrument_metric_supported(DataSourceType::Nmea2000,DataMetric(m))))list.values[list.count++]=DataMetric(m);
    return list;
}();
const std::array<DataMetric, 6> SHUNT_METRICS = {
    DataMetric::BatteryVoltage, DataMetric::BatteryCurrent, DataMetric::BatterySoc,
    DataMetric::BatteryConsumedAh, DataMetric::BatteryTimeToGo, DataMetric::BatteryTemperature
};

uint8_t active_brightness()
{
    return g_settings.theme == DisplayTheme::Day ? g_settings.day_brightness : g_settings.night_brightness;
}

size_t layout_count(PageLayout layout) { return static_cast<size_t>(layout); }

lv_color_t ui_bg() { return lv_color_hex(0x081014); }
lv_color_t ui_card() { return lv_color_hex(0x0D171C); }
lv_color_t ui_card_alt() { return lv_color_hex(0x101D23); }
lv_color_t ui_border() { return lv_color_hex(0x29414A); }
lv_color_t ui_text() { return lv_color_hex(0xF4F7F8); }
lv_color_t ui_muted() { return lv_color_hex(0x93A4AA); }
lv_color_t ui_accent() { return lv_color_hex(0x2EB7F3); }

// Shared immutable styles avoid a heap-backed property list for every button/card.
lv_style_t g_button_style, g_card_style;
void init_shared_styles()
{
    lv_style_init(&g_button_style);
    lv_style_set_bg_color(&g_button_style,ui_card_alt());
    lv_style_set_border_color(&g_button_style,ui_border());
    lv_style_set_border_width(&g_button_style,1);
    lv_style_set_radius(&g_button_style,8);
    lv_style_set_shadow_width(&g_button_style,0);
    lv_style_set_text_color(&g_button_style,ui_text());
    lv_style_init(&g_card_style);
    lv_style_set_bg_color(&g_card_style,ui_card());
    lv_style_set_border_color(&g_card_style,ui_border());
    lv_style_set_border_width(&g_card_style,1);
    lv_style_set_radius(&g_card_style,10);
    lv_style_set_shadow_width(&g_card_style,0);
    lv_style_set_text_color(&g_card_style,ui_text());
}
void style_button(lv_obj_t *button) { lv_obj_add_style(button,&g_button_style,0); }
void style_card(lv_obj_t *card) { lv_obj_add_style(card,&g_card_style,0); }

void set_label_if_changed(lv_obj_t *label,const char *text)
{
    if(std::strcmp(lv_label_get_text(label),text)!=0)lv_label_set_text(label,text);
}

void log_ui_heap(const char *phase)
{
    constexpr uint32_t caps=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
    ESP_LOGI(TAG,"%s: internal free=%u largest=%u min=%u; PSRAM free=%u",
        phase,unsigned(heap_caps_get_free_size(caps)),unsigned(heap_caps_get_largest_free_block(caps)),
        unsigned(heap_caps_get_minimum_free_size(caps)),unsigned(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
}

void apply_backlight()
{
    const esp_err_t err = bsp_display_brightness_set(g_boot_brightness_override?DEFAULT_DAY_BRIGHTNESS:active_brightness());
    if (err != ESP_OK) ESP_LOGW(TAG, "Unable to set brightness: %s", esp_err_to_name(err));
}

void update_display_controls();

void apply_theme_to(lv_obj_t *screen)
{
    if (!screen) return;
    if (g_settings.theme == DisplayTheme::Night) {
        lv_obj_set_style_bg_color(screen, ui_bg(), 0);
        lv_obj_set_style_text_color(screen, ui_text(), 0);
    } else {
        lv_obj_set_style_bg_color(screen, lv_color_hex(0xF4F7F8), 0);
        lv_obj_set_style_text_color(screen, lv_color_hex(0x102027), 0);
    }
}

void apply_theme()
{
    apply_theme_to(g_shunt_source_picker);apply_theme_to(g_source_picker);apply_theme_to(g_metric_picker);apply_theme_to(g_depth_screen);
    apply_theme_to(g_input_screen);
    apply_theme_to(g_data_screen); apply_theme_to(g_settings_screen); apply_theme_to(g_page_setup_screen);
    apply_theme_to(g_field_editor_screen); apply_theme_to(g_units_screen); apply_theme_to(g_shunts_screen);
    apply_theme_to(g_shunt_edit_screen); apply_theme_to(g_shunt_picker_screen); apply_theme_to(g_wifi_screen); apply_theme_to(g_wifi_picker); apply_theme_to(g_ota_screen); apply_backlight(); update_display_controls();
}

void apply_runtime_settings()
{
    // BLE is now independent of NMEA input mode, so every SmartShunt edit must
    // refresh the active scanner/runtime cache immediately.
    smartshunt_ble_apply_settings(g_settings);

    if(g_settings.n2k_input.mode==N2kInputMode::W2kTcp) {
        WifiConfig wifi=g_settings.wifi;
        wifi.enabled=true;
        wifi.mode=WifiMode::Station;
        wifi_service_apply_config(wifi);
    } else {
        WifiConfig wifi=g_settings.wifi;
        wifi.mode=WifiMode::Station;
        wifi_service_apply_config(wifi);
    }
    n2k_bridge_apply_settings(g_settings);
}

void persist()
{
    if (!settings_save(g_settings)) ESP_LOGW(TAG, "Could not persist settings");
    apply_runtime_settings(); apply_theme();
}

lv_obj_t *make_button(lv_obj_t *parent, const char *text, lv_event_cb_t cb, int w=120, int h=48, void *user=nullptr)
{
    lv_obj_t *b = require_obj(lv_button_create(parent), "button");
    lv_obj_set_size(b,w,h); lv_obj_add_event_cb(b,cb,LV_EVENT_CLICKED,user); style_button(b);
    lv_obj_t *l = require_obj(lv_label_create(b), "button label"); lv_label_set_text(l,text); lv_obj_set_style_text_font(l,&lv_font_montserrat_14,0);
    // Navigation buttons have room for a more legible 20px label. Compact
    // controls and dynamic multi-line picker rows retain the smaller font.
    if(h>=46 && w>=100 && text[0] && std::strlen(text)<=14 && !std::strchr(text,'\n'))
        lv_obj_set_style_text_font(l,&lv_font_montserrat_20,0);
    lv_obj_center(l); return b;
}

lv_obj_t *button_label(lv_obj_t *button) { return lv_obj_get_child(button,0); }

size_t first_enabled_page()
{
    for (size_t i = 0; i < g_settings.pages.size(); ++i) {
        if (g_settings.pages[i].enabled) return i;
    }
    return 0;
}

size_t next_enabled_page(size_t from,int direction)
{
    for(size_t step=1;step<=MAX_DATA_PAGES;++step){
        const int raw=static_cast<int>(from)+direction*static_cast<int>(step);
        const size_t idx=static_cast<size_t>((raw%static_cast<int>(MAX_DATA_PAGES)+static_cast<int>(MAX_DATA_PAGES))%static_cast<int>(MAX_DATA_PAGES));
        if(g_settings.pages[idx].enabled) return idx;
    }
    return from;
}

void position_tile(size_t index, PageLayout layout)
{
    lv_obj_t *box=g_tile_boxes[index]; if(!box) return;
    // Gestures replace the bottom toolbar; reserve only the page indicator.
    constexpr int top=48, area_height=410, gap=8;
    const size_t count=layout_count(layout);
    const int columns=count>=4?2:1;
    const int rows=static_cast<int>(count)/columns;
    const int w=columns==2?226:460;
    const int h=(area_height-(rows-1)*gap)/rows;
    const int x=10+static_cast<int>(index%columns)*(w+gap);
    const int y=top+static_cast<int>(index/columns)*(h+gap);
    lv_obj_set_pos(box,x,y);lv_obj_set_size(box,w,h);
    lv_obj_set_style_text_font(g_tile_titles[index],count<=2?&lv_font_montserrat_24:&lv_font_montserrat_20,0);
    lv_obj_set_style_text_font(g_tile_units[index],count<=2?&lv_font_montserrat_24:&lv_font_montserrat_20,0);
    lv_obj_set_width(g_tile_titles[index],w-20);
    lv_label_set_long_mode(g_tile_titles[index],LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_color(g_tile_titles[index], ui_muted(), 0);
    lv_obj_set_style_text_color(g_tile_units[index], ui_muted(), 0);
    lv_obj_set_style_text_color(g_tile_sources[index], ui_muted(), 0);
    lv_obj_align(g_tile_titles[index],LV_ALIGN_TOP_LEFT,2,0);
    lv_obj_set_width(g_tile_sources[index],w-20);
    lv_label_set_long_mode(g_tile_sources[index],LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_align(g_tile_sources[index],LV_TEXT_ALIGN_RIGHT,0);
    lv_obj_align(g_tile_sources[index],LV_ALIGN_BOTTOM_RIGHT,-2,0);
}

void ensure_rudder_graphic(size_t i)
{
    if(g_rudder_gauges[i])return;
    g_rudder_gauges[i]=lv_obj_create(g_tile_boxes[i]);
    lv_obj_remove_flag(g_rudder_gauges[i],LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(g_rudder_gauges[i],LV_OPA_TRANSP,0);
    lv_obj_set_style_border_width(g_rudder_gauges[i],0,0);
    lv_obj_set_style_pad_all(g_rudder_gauges[i],0,0);
    g_rudder_tracks[i]=lv_obj_create(g_rudder_gauges[i]);
    g_rudder_markers[i]=lv_obj_create(g_rudder_gauges[i]);
    g_rudder_centers[i]=lv_obj_create(g_rudder_gauges[i]);
    for(auto *o:{g_rudder_tracks[i],g_rudder_markers[i],g_rudder_centers[i]}){
        lv_obj_remove_flag(o,LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_border_width(o,0,0);
        lv_obj_set_style_radius(o,0,0);
        lv_obj_set_style_pad_all(o,0,0);
    }
    g_rudder_values[i]=lv_label_create(g_rudder_gauges[i]);
    lv_obj_set_style_text_font(g_rudder_values[i],&lv_font_montserrat_32,0);
    g_rudder_ports[i]=lv_label_create(g_rudder_gauges[i]);lv_label_set_text(g_rudder_ports[i],"-45°  PORT");
    g_rudder_starboards[i]=lv_label_create(g_rudder_gauges[i]);lv_label_set_text(g_rudder_starboards[i],"STBD  +45°");
    lv_obj_set_style_text_font(g_rudder_ports[i],&lv_font_montserrat_14,0);
    lv_obj_set_style_text_font(g_rudder_starboards[i],&lv_font_montserrat_14,0);
    lv_obj_add_flag(g_rudder_gauges[i],LV_OBJ_FLAG_HIDDEN);
    log_ui_heap("Rudder graphic allocated");
}

void render_rudder_graphic(size_t index,size_t count,const InstrumentValue &value)
{
    ensure_rudder_graphic(index);
    auto *gauge=g_rudder_gauges[index];
    if(!gauge)return;
    lv_obj_remove_flag(gauge,LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(g_tile_values[index],LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(g_tile_units[index],LV_OBJ_FLAG_HIDDEN);

    const auto area=tile_content_area(count);
    const int width=area.width;
    const int title=lv_font_get_line_height(count<=2?&lv_font_montserrat_24:&lv_font_montserrat_20);
    const int height=std::min(128,area.height-title-4);
    lv_obj_set_size(gauge,width,height);
    lv_obj_align(gauge,LV_ALIGN_TOP_MID,0,title+3+(area.height-title-4-height)/2);
    const auto *ends=count<=2?&lv_font_montserrat_20:&lv_font_montserrat_14;
    lv_obj_set_style_text_font(g_rudder_ports[index],ends,0);
    lv_obj_set_style_text_font(g_rudder_starboards[index],ends,0);

    const int track_x=20;
    const int track_w=width-40;
    const int track_y=height-30;
    lv_obj_set_pos(g_rudder_tracks[index],track_x,track_y);
    lv_obj_set_size(g_rudder_tracks[index],track_w,6);
    lv_obj_set_style_bg_color(g_rudder_tracks[index],ui_muted(),0);
    lv_obj_set_style_bg_opa(g_rudder_tracks[index],LV_OPA_COVER,0);

    lv_obj_set_size(g_rudder_centers[index],2,18);
    lv_obj_set_pos(g_rudder_centers[index],width/2-1,track_y-6);
    lv_obj_set_style_bg_color(g_rudder_centers[index],ui_text(),0);
    lv_obj_set_style_bg_opa(g_rudder_centers[index],LV_OPA_COVER,0);

    lv_obj_set_style_text_color(g_rudder_values[index],ui_text(),0);
    lv_obj_set_style_text_color(g_rudder_ports[index],lv_color_hex(0xFF3B30),0);
    lv_obj_set_style_text_color(g_rudder_starboards[index],lv_color_hex(0x34C759),0);
    lv_obj_align(g_rudder_values[index],LV_ALIGN_TOP_MID,0,-2);
    lv_obj_align(g_rudder_ports[index],LV_ALIGN_BOTTOM_LEFT,0,0);
    lv_obj_align(g_rudder_starboards[index],LV_ALIGN_BOTTOM_RIGHT,0,0);

    if(!value.valid || value.stale || !std::isfinite(value.value)){
        set_label_if_changed(g_rudder_values[index],value.valid&&value.stale?"STALE":"NO DATA");
        lv_obj_set_style_text_color(g_rudder_values[index],value.valid&&value.stale?lv_color_hex(0xFFBF47):ui_muted(),0);
        lv_obj_add_flag(g_rudder_markers[index],LV_OBJ_FLAG_HIDDEN);
        return;
    }

    constexpr double RAD_TO_DEG=57.29577951308232;
    const double degrees=value.value*RAD_TO_DEG;
    char text[24];std::snprintf(text,sizeof(text),"%+.0f°",degrees);
    set_label_if_changed(g_rudder_values[index],text);
    lv_obj_set_style_text_color(g_rudder_values[index],
        degrees<0?lv_color_hex(0xFF3B30):(degrees>0?lv_color_hex(0x34C759):ui_text()),0);

    // Visual scale is +/-45 degrees. Only the marker is clamped; the numeric
    // value always shows the actual PGN 127245 rudder position.
    const double clamped=degrees<-45.0?-45.0:(degrees>45.0?45.0:degrees);
    const int marker_w=10;
    const int x=track_x+static_cast<int>(std::lround((clamped+45.0)/90.0*(track_w-marker_w)));
    lv_obj_set_size(g_rudder_markers[index],marker_w,18);
    lv_obj_set_pos(g_rudder_markers[index],x,track_y-6);
    // Keep the moving pointer white so it remains obvious against either side.
    lv_obj_set_style_bg_color(g_rudder_markers[index],ui_text(),0);
    lv_obj_set_style_bg_opa(g_rudder_markers[index],LV_OPA_COVER,0);
    lv_obj_remove_flag(g_rudder_markers[index],LV_OBJ_FLAG_HIDDEN);
}

void fit_numeric_tile(size_t index,size_t count,const char *text,const char *unit,bool waypoint=false)
{
    auto *value=g_tile_values[index];
    const auto area=tile_content_area(count);
    const auto *title_font=count<=2?&lv_font_montserrat_24:&lv_font_montserrat_20;
    const int title=lv_font_get_line_height(title_font);
    const int units=unit[0]?lv_font_get_line_height(title_font):0;
    const int footer=lv_obj_has_flag(g_tile_sources[index],LV_OBJ_FLAG_HIDDEN)?0:
        lv_font_get_line_height(&lv_font_montserrat_14);
    const lv_font_t *fonts[]={&lv_font_montserrat_48,&lv_font_montserrat_32,
        &lv_font_montserrat_24,&lv_font_montserrat_20,&lv_font_montserrat_14};
    const lv_font_t *font=fonts[0];
    lv_point_t measured{};
    TileNumberFit fit{};
    for(auto *candidate:fonts){
        font=candidate;
        lv_text_get_size(&measured,text,font,0,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
        fit=tile_number_fit(area.width,area.height,title,units,footer,measured.x,measured.y);
        if(fit.scale>=256)break;
    }
    // Native fonts avoid LVGL's intermediate transform layer on compact grids.
    // Maintain the very large single/two-tile numbers. Scale down only when
    // even the smallest native font would otherwise clip the complete value.
    if(fit.scale>=256 && (count==6 || (count==4 && fit.scale<=384) || font!=fonts[0] || waypoint)){
        fit.scale=256;fit.width=measured.x;fit.height=measured.y;
        fit.x=(area.width-fit.width)/2;
        const int available=area.height-title-6-(units?units+6:0)-(footer?footer+6:0);
        fit.y=title+6+(available-fit.height)/2;
    }
    // Waypoint names can be much longer than a number; show an ellipsis
    // rather than shrinking arbitrary text to an unreadable size.
    if(waypoint && fit.scale<256){
        fit.scale=256;fit.x=0;fit.width=area.width;fit.height=measured.y;
        fit.y=title+6+(area.height-title-6-(units?units+6:0)-(footer?footer+6:0)-fit.height)/2;
        measured.x=area.width;
    }
    lv_obj_set_style_text_font(value,font,0);
    lv_obj_set_style_text_letter_space(value,0,0);
    lv_obj_set_style_text_line_space(value,0,0);
    lv_obj_set_style_transform_pivot_x(value,0,0);
    lv_obj_set_style_transform_pivot_y(value,0,0);
    lv_obj_set_style_transform_scale_x(value,fit.scale,0);
    lv_obj_set_style_transform_scale_y(value,fit.scale,0);
    lv_obj_set_align(value,LV_ALIGN_TOP_LEFT);
    lv_label_set_long_mode(value,waypoint?LV_LABEL_LONG_MODE_DOTS:LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_size(value,measured.x,measured.y);
    lv_obj_set_pos(value,fit.x,fit.y);
    lv_obj_set_width(g_tile_units[index],area.width);
    lv_obj_set_style_text_align(g_tile_units[index],LV_TEXT_ALIGN_CENTER,0);
    lv_obj_set_align(g_tile_units[index],LV_ALIGN_TOP_LEFT);
    lv_obj_set_pos(g_tile_units[index],0,fit.unit_y);
}

uint64_t graph_context(const DataFieldSelection &selection,const InstrumentValue &value,const char *unit) {
    uint64_t hash=1469598103934665603ULL;
    auto add=[&](uint64_t v){for(unsigned i=0;i<8;++i){hash^=(v>>(i*8))&255;hash*=1099511628211ULL;}};
    add(unsigned(selection.source));add(unsigned(selection.metric));add(selection.source_index);
    add(value.source_identity);add(value.display_context);
    const auto &u=g_settings.units;
    add(unsigned(u.depth));add(unsigned(u.temperature));add(unsigned(u.wind_speed));add(unsigned(u.vessel_speed));
    add(unsigned(u.heading_reference));add(unsigned(u.distance));add(unsigned(u.short_distance));
    if(selection.source==DataSourceType::SmartShunt && selection.source_index<MAX_SMARTSHUNTS)
        for(char c:g_settings.smartshunts[selection.source_index].mac)add(static_cast<unsigned char>(c));
    for(const char *c=unit;*c;++c)add(static_cast<unsigned char>(*c));
    return hash;
}
void sample_graph_pages() {
    const int64_t now=esp_timer_get_time();
    for(size_t page=0;page<MAX_DATA_PAGES;++page){
        if(!g_settings.pages[page].enabled)continue;
        const auto &config=g_settings.graphs[page];
        for(size_t panel=0;panel<config.panels;++panel){
            const auto &selection=g_settings.pages[page].fields[panel];
            auto *&buffer=g_graph_buffers[page*2+panel];
            if(!buffer){
                void *memory=heap_caps_malloc(sizeof(GraphBuffer),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
                if(!memory){ESP_LOGE(TAG,"Graph PSRAM allocation failed");continue;}
                buffer=new(memory) GraphBuffer{};
                ESP_LOGI(TAG,"Graph history: %u bytes in PSRAM, page %u panel %u",unsigned(sizeof(GraphBuffer)),unsigned(page+1),unsigned(panel+1));
            }
            auto value=field_value(selection,static_cast<uint8_t>(page*MAX_DATA_FIELDS_PER_PAGE+panel));
            // Keep graph gaps consistent with the existing 3-second depth UI rule.
            if(selection.source==DataSourceType::Nmea2000 && n2k_sources_is_depth(selection.metric) && value.age_ms>=3000)value.stale=true;
            char text[80],unit[16];instrument_format_value(selection,g_settings.units,value,text,sizeof(text),unit,sizeof(unit));
            char *end=nullptr;const double number=std::strtod(text,&end);
            const bool valid=metric_graphable(selection.metric)&&value.valid&&!value.stale&&end!=text&&*end=='\0'&&std::isfinite(number);
            if(valid)std::snprintf(buffer->unit.data(),buffer->unit.size(),"%s",unit);
            buffer->history.sample(now,graph_context(selection,value,buffer->unit.data()),config.window,valid,number);
        }
    }
}
void render_graph(size_t panel,const DataFieldSelection &selection,const InstrumentValue &value) {
    auto *buffer=g_graph_buffers[g_active_page*2+panel];
    const auto &config=g_settings.graphs[g_active_page];
    auto *box=g_tile_boxes[panel];const int w=440,h=(410-(config.panels-1)*8)/config.panels-20;
    lv_obj_set_style_transform_scale_x(g_tile_values[panel],256,0);lv_obj_set_style_transform_scale_y(g_tile_values[panel],256,0);
    lv_obj_set_style_text_font(g_tile_values[panel],&lv_font_montserrat_24,0);
    lv_label_set_long_mode(g_tile_values[panel],LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_size(g_tile_values[panel],w,LV_SIZE_CONTENT);lv_obj_set_style_text_align(g_tile_values[panel],LV_TEXT_ALIGN_RIGHT,0);
    lv_obj_align(g_tile_values[panel],LV_ALIGN_TOP_RIGHT,-2,32);
    char text[80],unit[16];instrument_format_value(selection,g_settings.units,value,text,sizeof(text),unit,sizeof(unit));
    const auto status=tile_data_status(value.valid,value.stale,text);
    if(status==TileDataStatus::Stale)std::snprintf(text,sizeof(text),"STALE");
    else if(status==TileDataStatus::Missing)std::snprintf(text,sizeof(text),"NO DATA");
    lv_obj_set_style_text_color(g_tile_values[panel],status==TileDataStatus::Stale?lv_color_hex(0xFFBF47):
        status==TileDataStatus::Missing?ui_muted():ui_text(),0);
    set_label_if_changed(g_tile_values[panel],text);
    if(!buffer || !metric_graphable(selection.metric)) {
        if(g_graph_charts[panel])lv_obj_add_flag(g_graph_charts[panel],LV_OBJ_FLAG_HIDDEN);
        set_label_if_changed(g_tile_units[panel],buffer?"Choose a numeric field":"Graph memory unavailable");
    } else {
        buffer->history.prepare_plot();
        if(!g_graph_charts[panel]){
            auto *chart=lv_chart_create(box);g_graph_charts[panel]=chart;
            lv_chart_set_type(chart,LV_CHART_TYPE_LINE);
            g_graph_series[panel]=lv_chart_add_series(chart,ui_accent(),LV_CHART_AXIS_PRIMARY_Y);
            lv_obj_set_style_size(chart,0,0,LV_PART_INDICATOR);
            lv_obj_set_style_pad_all(chart,0,0);lv_chart_set_div_line_count(chart,4,5);
            lv_obj_remove_flag(chart,LV_OBJ_FLAG_SCROLLABLE);lv_obj_remove_flag(chart,LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_flag(chart,LV_OBJ_FLAG_GESTURE_BUBBLE);
        }
        auto *chart=g_graph_charts[panel];lv_obj_remove_flag(chart,LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(chart,8,64);lv_obj_set_size(chart,w-16,h-108);
        lv_obj_set_style_bg_color(chart,ui_bg(),0);lv_obj_set_style_line_color(chart,ui_muted(),LV_PART_MAIN);
        lv_chart_set_series_color(chart,g_graph_series[panel],ui_accent());
        lv_chart_set_series_ext_y_array(chart,g_graph_series[panel],buffer->history.plot.data());
        lv_chart_set_point_count(chart,buffer->history.capacity);lv_chart_set_axis_range(chart,LV_CHART_AXIS_PRIMARY_Y,0,1000);lv_chart_refresh(chart);
        char range[80];
        if(buffer->history.has_range)std::snprintf(range,sizeof(range),"%.3g .. %.3g %s",buffer->history.minimum,buffer->history.maximum,buffer->unit.data());
        else std::snprintf(range,sizeof(range),"Waiting for fresh data");
        set_label_if_changed(g_tile_units[panel],range);
    }
    lv_obj_set_style_text_font(g_tile_units[panel],&lv_font_montserrat_20,0);
    lv_obj_set_width(g_tile_units[panel],w);lv_obj_set_style_text_align(g_tile_units[panel],LV_TEXT_ALIGN_LEFT,0);
    lv_obj_align(g_tile_units[panel],LV_ALIGN_BOTTOM_LEFT,2,-18);
    char footer[100];std::snprintf(footer,sizeof(footer),"%s | %s",GraphHistory::window_name(config.window),field_source_name(selection,g_settings,static_cast<uint8_t>(g_active_page*MAX_DATA_FIELDS_PER_PAGE+panel)));
    set_label_if_changed(g_tile_sources[panel],footer);lv_obj_remove_flag(g_tile_sources[panel],LV_OBJ_FLAG_HIDDEN);
}

void render_active_page()
{

    if(!g_settings.pages[g_active_page].enabled) g_active_page=first_enabled_page();
    auto &active=g_settings.pages[g_active_page];
    unsigned enabled_count=0,active_position=0;
    for(size_t i=0;i<MAX_DATA_PAGES;++i)if(g_settings.pages[i].enabled){
        ++enabled_count;if(i==g_active_page)active_position=enabled_count;
    }
    char title[40];std::snprintf(title,sizeof(title),"%s   %u/%u",active.name.data(),active_position,enabled_count);
    set_label_if_changed(g_page_title,title);
    lv_obj_set_style_text_color(g_page_title,g_settings.theme==DisplayTheme::Night?ui_text():lv_color_hex(0x102027),0);
    unsigned dot_position=0;
    for(size_t i=0;i<MAX_DATA_PAGES;++i){
        if(!g_page_dots[i]) continue;
        if(!g_settings.pages[i].enabled){lv_obj_add_flag(g_page_dots[i],LV_OBJ_FLAG_HIDDEN);continue;}
        lv_obj_remove_flag(g_page_dots[i],LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(g_page_dots[i],(480-(static_cast<int>(enabled_count)*14-6))/2+static_cast<int>(dot_position++)*14,466);
        lv_obj_set_style_bg_color(g_page_dots[i], i==g_active_page ? ui_accent() : ui_muted(), 0);
        lv_obj_set_style_bg_opa(g_page_dots[i], LV_OPA_COVER, 0);
    }
    const size_t count=g_settings.graphs[g_active_page].panels?g_settings.graphs[g_active_page].panels:layout_count(active.layout);
    for(size_t i=0;i<MAX_DATA_FIELDS_PER_PAGE;++i){
        if(i>=count){lv_obj_add_flag(g_tile_boxes[i],LV_OBJ_FLAG_HIDDEN);continue;}
        lv_obj_remove_flag(g_tile_boxes[i],LV_OBJ_FLAG_HIDDEN);
        const bool graph=g_settings.graphs[g_active_page].panels!=0;
        position_tile(i,graph?(count==1?PageLayout::One:PageLayout::Two):active.layout);
        lv_obj_set_style_text_align(g_tile_values[i],LV_TEXT_ALIGN_LEFT,0);
        if(!graph && i<2 && g_graph_charts[i])lv_obj_add_flag(g_graph_charts[i],LV_OBJ_FLAG_HIDDEN);
        const auto &sel=active.fields[i];
        if(graph || sel.metric!=DataMetric::RudderGraphic){
            if(g_rudder_gauges[i])lv_obj_add_flag(g_rudder_gauges[i],LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(g_tile_values[i],LV_OBJ_FLAG_HIDDEN);lv_obj_remove_flag(g_tile_units[i],LV_OBJ_FLAG_HIDDEN);
        }
        const auto field_id=static_cast<uint8_t>(g_active_page*MAX_DATA_FIELDS_PER_PAGE+i);
        DepthDisplay fallback;
        auto &depth=g_depth_displays.get()?(*g_depth_displays.get())[field_id]:fallback;
        const InstrumentValue v=depth.apply(sel,g_settings.units.depth,field_value(sel,field_id));
        const char *custom=g_tile_labels?g_tile_labels->get(field_id):"";
        const char *name=custom[0]?custom:instrument_field_name(sel);
        if(sel.metric==DataMetric::Depth && !custom[0]){
            const char *depth_titles[]={"Depth (transducer)","Depth (sensor)","Depth (keel)","Depth (surface)"};
            name=depth_titles[v.depth_reference<4?v.depth_reference:0];
        }
        set_label_if_changed(g_tile_titles[i],name);
        if(graph){render_graph(i,sel,v);continue;}
        if(sel.source==DataSourceType::SmartShunt){
            set_label_if_changed(g_tile_sources[i],field_source_name(sel,g_settings,static_cast<uint8_t>(g_active_page*MAX_DATA_FIELDS_PER_PAGE+i)));
            lv_obj_remove_flag(g_tile_sources[i],LV_OBJ_FLAG_HIDDEN);
        }else if(sel.metric==DataMetric::TankLevel || sel.metric==DataMetric::TankCapacity){
            const char *fluid[]={"Fuel","Water","Grey water","Live well","Oil","Sewage","Gasoline"};
            set_label_if_changed(g_tile_sources[i],v.source_kind<7?fluid[v.source_kind]:"Tank");
            lv_obj_remove_flag(g_tile_sources[i],LV_OBJ_FLAG_HIDDEN);
        }else{
            lv_obj_add_flag(g_tile_sources[i],LV_OBJ_FLAG_HIDDEN);
        }
        if(sel.metric==DataMetric::RudderGraphic){render_rudder_graphic(i,count,v);continue;}
        char value[80],unit[16];instrument_format_value(sel,g_settings.units,v,value,sizeof(value),unit,sizeof(unit));
        const auto status=tile_data_status(v.valid,v.stale,value);
        if(status==TileDataStatus::Stale)std::snprintf(value,sizeof(value),"STALE");
        else if(status==TileDataStatus::Missing && sel.metric!=DataMetric::None)
            std::snprintf(unit,sizeof(unit),"NO DATA");
        lv_obj_set_style_text_color(g_tile_values[i],status==TileDataStatus::Stale?lv_color_hex(0xFFBF47):
            status==TileDataStatus::Missing?ui_muted():ui_text(),0);
        set_label_if_changed(g_tile_values[i],value);set_label_if_changed(g_tile_units[i],unit);
        fit_numeric_tile(i,count,value,unit,sel.metric==DataMetric::WaypointName);

    }
}

#include "ui_trip_log.inc"
#include "ui_wifi_status.inc"
void show_startup_notice() {
    const uint32_t flags=g_startup_notices.exchange(0);
    if(!flags)return;
    auto *panel=lv_obj_create(lv_layer_top());lv_obj_set_size(panel,440,220);lv_obj_center(panel);
    auto *text=lv_label_create(panel);lv_obj_set_width(text,400);lv_obj_set_pos(text,0,0);
    lv_label_set_text(text,(flags&UI_NOTICE_NVS_RESET)?
        "Settings storage was reset after an NVS error. No backup was made. Re-enter Wi-Fi and BLE settings and review pages/sources.":
        "Startup environment error. Settings, Bluetooth or Wi-Fi could not initialize. Firmware retained; check serial logs and Settings.");
    auto *close=make_button(panel,"DISMISS",[](lv_event_t *e){lv_obj_delete(static_cast<lv_obj_t *>(lv_event_get_user_data(e)));},200,48,panel);
    lv_obj_align(close,LV_ALIGN_BOTTOM_MID,0,0);
}
void refresh_cb(lv_timer_t *){sample_trip_log();show_startup_notice();if(++g_ui_refreshes%120==0)log_ui_heap("Runtime (60s)");g_ui_last_refresh_ms=static_cast<uint32_t>(esp_timer_get_time()/1000);sample_graph_pages();if(lv_screen_active()==g_data_screen)render_active_page();if(lv_screen_active()==g_wifi_screen)update_wifi_status();update_wifi_scan();update_ota_status();if(lv_screen_active()==g_input_screen || g_boot_status)update_input_status();if(lv_screen_active()==g_shunt_picker_screen)update_shunt_picker();}
void previous_page_cb(lv_event_t *){g_active_page=next_enabled_page(g_active_page,-1);render_active_page();}
void next_page_cb(lv_event_t *){g_active_page=next_enabled_page(g_active_page,+1);render_active_page();}
void data_screen_cb(lv_event_t *){render_active_page();lv_screen_load(g_data_screen);}
void settings_screen_cb(lv_event_t *){lv_screen_load(g_settings_screen);}
void rotation_label(){
    lv_label_set_text(button_label(g_rotation_button),g_settings.rotation==DisplayRotation::Normal?"Rotation: Normal (tap)":"Rotation: 180° (tap)");
}
void rotation_cb(lv_event_t *){
    AppSettings next=g_settings;
    next.rotation=next.rotation==DisplayRotation::Normal?DisplayRotation::Rotated180:DisplayRotation::Normal;
    if(!settings_save(next)){
        lv_label_set_text(button_label(g_rotation_button),"Rotation save failed; tap to retry");return;
    }
    g_settings.rotation=next.rotation;
    // Runs in LVGL's callback, under its existing ownership/lock. Display
    // rotation also transforms the associated touch coordinates in LVGL.
    if(auto *input=lv_indev_active())lv_indev_wait_release(input);
    lv_display_set_rotation(lv_obj_get_display(g_settings_screen),next.rotation==DisplayRotation::Normal?LV_DISPLAY_ROTATION_0:LV_DISPLAY_ROTATION_180);
    rotation_label();
}
void update_display_controls(){
    if(g_theme_button)set_label_if_changed(button_label(g_theme_button),g_settings.theme==DisplayTheme::Day?"Day mode":"Night mode");
    if(g_brightness_label){char text[16];std::snprintf(text,sizeof(text),"%u%%",unsigned(active_brightness()));set_label_if_changed(g_brightness_label,text);}
}
void save_display_only(const AppSettings &candidate){
    if(!settings_save(candidate)){ESP_LOGW(TAG,"Display setting save failed");if(g_brightness_label)set_label_if_changed(g_brightness_label,"Retry");return;}
    g_settings=candidate;apply_theme();
}
void theme_toggle_cb(lv_event_t *){auto next=g_settings;next.theme=next.theme==DisplayTheme::Day?DisplayTheme::Night:DisplayTheme::Day;save_display_only(next);}
void step_brightness(int delta){
    auto next=g_settings;
    uint8_t &v=next.theme==DisplayTheme::Day?next.day_brightness:next.night_brightness;
    const uint8_t target=static_cast<uint8_t>(std::clamp(int(v)+delta,int(MIN_BRIGHTNESS),100));
    if(v==target)return;
    v=target;save_display_only(next);
}
void brightness_down_cb(lv_event_t *){step_brightness(-10);}
void brightness_up_cb(lv_event_t *){step_brightness(10);}

void update_page_setup()
{
    auto &p=g_settings.pages[g_edit_page];char b[120];std::snprintf(b,sizeof(b),"PAGE %u - %s",static_cast<unsigned>(g_edit_page+1),p.name.data());lv_label_set_text(g_page_setup_title,b);
    if(p.enabled)lv_obj_add_state(g_page_enable_switch,LV_STATE_CHECKED);else lv_obj_remove_state(g_page_enable_switch,LV_STATE_CHECKED);
    const auto &graph=g_settings.graphs[g_edit_page];
    std::snprintf(b,sizeof(b),graph.panels?"GRAPHS: %u":"NUMBERS: %u",static_cast<unsigned>(graph.panels?graph.panels:layout_count(p.layout)));lv_label_set_text(g_layout_button_label,b);
    if(graph.panels)lv_obj_remove_flag(g_graph_window_button,LV_OBJ_FLAG_HIDDEN);else lv_obj_add_flag(g_graph_window_button,LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(button_label(g_graph_window_button),GraphHistory::window_name(graph.window));
    const size_t count=g_settings.graphs[g_edit_page].panels?g_settings.graphs[g_edit_page].panels:layout_count(p.layout);
    for(size_t i=0;i<MAX_DATA_FIELDS_PER_PAGE;++i){if(i>=count){lv_obj_add_flag(g_field_buttons[i],LV_OBJ_FLAG_HIDDEN);continue;}lv_obj_remove_flag(g_field_buttons[i],LV_OBJ_FLAG_HIDDEN);const auto &f=p.fields[i];const char *label=g_tile_labels?g_tile_labels->get(g_edit_page*MAX_DATA_FIELDS_PER_PAGE+i):"";std::snprintf(b,sizeof(b),"%u. %s\n%s",static_cast<unsigned>(i+1),label[0]?label:instrument_field_name(f),field_source_name(f,g_settings,static_cast<uint8_t>(g_edit_page*MAX_DATA_FIELDS_PER_PAGE+i)));lv_label_set_text(g_field_button_labels[i],b);}
}
void page_setup_screen_cb(lv_event_t *){update_page_setup();lv_screen_load(g_page_setup_screen);}
void edit_prev_page_cb(lv_event_t *){g_edit_page=(g_edit_page+MAX_DATA_PAGES-1)%MAX_DATA_PAGES;update_page_setup();}
void edit_next_page_cb(lv_event_t *){g_edit_page=(g_edit_page+1)%MAX_DATA_PAGES;update_page_setup();}
void page_enabled_cb(lv_event_t *e){g_settings.pages[g_edit_page].enabled=lv_obj_has_state(lv_event_get_target_obj(e),LV_STATE_CHECKED);bool any=false;for(const auto&p:g_settings.pages)any|=p.enabled;if(!any){g_settings.pages[g_edit_page].enabled=true;lv_obj_add_state(g_page_enable_switch,LV_STATE_CHECKED);}persist();update_page_setup();}
void graph_window_cb(lv_event_t *){auto &graph=g_settings.graphs[g_edit_page];graph.window=(graph.window+1)%3;persist();update_page_setup();}
void layout_cb(lv_event_t *){
    auto &graph=g_settings.graphs[g_edit_page];auto &l=g_settings.pages[g_edit_page].layout;
    if(graph.panels==1)graph.panels=2;
    else if(graph.panels==2){graph.panels=0;l=PageLayout::One;}
    else if(l==PageLayout::One)l=PageLayout::Two;else if(l==PageLayout::Two)l=PageLayout::Four;else if(l==PageLayout::Four)l=PageLayout::Six;else graph.panels=1;
    persist();update_page_setup();
}

void tile_label_closed(){lv_obj_align(g_tile_label_input,LV_ALIGN_TOP_MID,0,338);}
void tile_label_focus_cb(lv_event_t *){
    g_editor_keyboard.show(g_field_editor_screen,g_tile_label_input,LV_KEYBOARD_MODE_TEXT_LOWER,480,200,tile_label_closed);
    lv_obj_align(g_tile_label_input,LV_ALIGN_TOP_MID,0,224);lv_obj_move_foreground(g_tile_label_input);
}
void update_field_editor()
{
    lv_obj_align(g_tile_label_input,LV_ALIGN_TOP_MID,0,338);
    lv_textarea_set_text(g_tile_label_input,g_tile_labels?g_tile_labels->get(editing_field_id()):"");
    g_editor_keyboard.hide(g_field_editor_screen);
    auto &f=g_settings.pages[g_edit_page].fields[g_edit_field];lv_label_set_text(g_field_source_label,f.source==DataSourceType::Nmea2000?"NMEA 2000":"VICTRON BLE");lv_label_set_text(g_field_metric_label,instrument_field_name(f));
    lv_obj_remove_flag(g_field_device_button,LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(g_field_device_label,f.metric==DataMetric::LocalTripDistance ? "Trip Log setup" : field_source_name(f,g_settings,editing_field_id()));
}
void open_field_editor_cb(lv_event_t *e){g_edit_field=static_cast<size_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(e)));update_field_editor();lv_screen_load(g_field_editor_screen);}
void field_source_cb(lv_event_t *){if(!n2k_sources_save_choice(editing_field_id(),N2kSourceChoice{}))return;auto &f=g_settings.pages[g_edit_page].fields[g_edit_field];f.source=f.source==DataSourceType::Nmea2000?DataSourceType::SmartShunt:DataSourceType::Nmea2000;f.metric=f.source==DataSourceType::Nmea2000?DataMetric::Depth:DataMetric::BatteryVoltage;persist();update_field_editor();}
void field_metric_step(int direction){auto &f=g_settings.pages[g_edit_page].fields[g_edit_field];if(f.source==DataSourceType::Nmea2000){if(!n2k_sources_save_choice(editing_field_id(),N2kSourceChoice{}))return;int pos=0;for(size_t i=0;i<NMEA_METRICS.count;++i)if(NMEA_METRICS.values[i]==f.metric){pos=static_cast<int>(i);break;}const int n=static_cast<int>(NMEA_METRICS.count);pos=(pos+direction+n)%n;f.metric=NMEA_METRICS.values[static_cast<size_t>(pos)];}else{int pos=0;for(size_t i=0;i<SHUNT_METRICS.size();++i)if(SHUNT_METRICS[i]==f.metric){pos=static_cast<int>(i);break;}const int n=static_cast<int>(SHUNT_METRICS.size());pos=(pos+direction+n)%n;f.metric=SHUNT_METRICS[static_cast<size_t>(pos)];}persist();update_field_editor();}
void field_metric_prev_cb(lv_event_t *){field_metric_step(-1);}void field_metric_next_cb(lv_event_t *){field_metric_step(1);}
void field_shunt_choice_cb(lv_event_t *event)
{
    const size_t index=reinterpret_cast<uintptr_t>(lv_event_get_user_data(event));
    if(index>=MAX_SMARTSHUNTS || !g_settings.smartshunts[index].configured)return;
    AppSettings candidate=g_settings;
    candidate.pages[g_edit_page].fields[g_edit_field].source_index=index;
    if(!settings_save(candidate)){
        ESP_LOGW(TAG,"Could not save SmartShunt field selection");return;
    }
    g_settings=candidate;
    apply_runtime_settings();apply_theme();update_field_editor();lv_screen_load(g_field_editor_screen);
}
void field_device_cb(lv_event_t *)
{
    const auto &field=g_settings.pages[g_edit_page].fields[g_edit_field];
    if(field.metric==DataMetric::LocalTripDistance){trip_log_screen_cb(nullptr);return;}
    if(field.source==DataSourceType::Nmea2000){g_source_depth_picker=false;n2k_bridge_request_sources();source_picker_cb(nullptr);return;}
    lv_obj_clean(g_shunt_source_list);
    size_t row=0;
    for(size_t i=0;i<MAX_SMARTSHUNTS;++i){
        const auto &config=g_settings.smartshunts[i];
        if(!config.configured)continue;
        char text[80];
        std::snprintf(text,sizeof(text),"%u. %s%s%s",static_cast<unsigned>(i+1),
            config.name[0]?config.name.data():"SmartShunt",
            i==field.source_index?" / selected":"",config.enabled?"":" / disabled");
        lv_obj_t *button=make_button(g_shunt_source_list,text,field_shunt_choice_cb,410,62,reinterpret_cast<void *>(i));
        lv_obj_set_width(button_label(button),390);lv_label_set_long_mode(button_label(button),LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_pos(button,0,static_cast<int>(row++*68));
    }
    if(!row){lv_obj_t *label=lv_label_create(g_shunt_source_list);lv_label_set_text(label,"Add a device in Settings > Victron BLE first.");lv_obj_set_width(label,400);}
    lv_screen_load(g_shunt_source_picker);
}
void field_done_cb(lv_event_t *){
    if(g_tile_labels_writable && !g_tile_labels->save(editing_field_id(),lv_textarea_get_text(g_tile_label_input))){
        lv_label_set_text(g_field_metric_label,"Label save failed; retry DONE");return;
    }
    g_editor_keyboard.hide(g_field_editor_screen);
    update_page_setup();lv_screen_load(g_page_setup_screen);
}

const char *depth_name(){return g_settings.units.depth==DepthUnit::Metres?"METRES":"FEET";}const char *temp_name(){return g_settings.units.temperature==TemperatureUnit::Celsius?"CELSIUS":"FAHRENHEIT";}const char *speed_name(SpeedUnit u){return u==SpeedUnit::Knots?"KNOTS":(u==SpeedUnit::KilometresPerHour?"KM/H":"M/S");}const char *distance_name(){return g_settings.units.distance==DistanceUnit::NauticalMiles?"NM":"KM";}const char *short_name(){return g_settings.units.short_distance==ShortDistanceUnit::Metres?"METRES":(g_settings.units.short_distance==ShortDistanceUnit::Feet?"FEET":"YARDS");}
const char *latlon_name(){switch(g_settings.units.lat_lon_format){case LatLonFormat::DecimalDegrees:return "DECIMAL";case LatLonFormat::DegreesMinutesSeconds:return "DMS";default:return "DEG + MIN";}}
void update_units(){lv_label_set_text(g_units_heading,g_settings.units.heading_reference==HeadingReference::True?"TRUE":"MAGNETIC");lv_label_set_text(g_units_depth,depth_name());lv_label_set_text(g_units_temp,temp_name());lv_label_set_text(g_units_wind,speed_name(g_settings.units.wind_speed));lv_label_set_text(g_units_vessel,speed_name(g_settings.units.vessel_speed));lv_label_set_text(g_units_distance,distance_name());lv_label_set_text(g_units_short,short_name());lv_label_set_text(g_units_latlon,latlon_name());char b[24];std::snprintf(b,sizeof(b),"< %.2f NM",g_settings.units.short_distance_threshold_nm);lv_label_set_text(g_units_threshold,b);}
void unit_heading_cb(lv_event_t *){g_settings.units.heading_reference=g_settings.units.heading_reference==HeadingReference::True?HeadingReference::Magnetic:HeadingReference::True;persist();update_units();}
void unit_latlon_cb(lv_event_t *){auto &f=g_settings.units.lat_lon_format;f=f==LatLonFormat::DecimalDegrees?LatLonFormat::DegreesMinutes:(f==LatLonFormat::DegreesMinutes?LatLonFormat::DegreesMinutesSeconds:LatLonFormat::DecimalDegrees);persist();update_units();}
void units_screen_cb(lv_event_t *){if(!g_units_screen){create_units_screen();apply_theme_to(g_units_screen);log_ui_heap("Units allocated");}update_units();lv_screen_load(g_units_screen);}void unit_depth_cb(lv_event_t *){g_settings.units.depth=g_settings.units.depth==DepthUnit::Metres?DepthUnit::Feet:DepthUnit::Metres;persist();update_units();}void unit_temp_cb(lv_event_t *){g_settings.units.temperature=g_settings.units.temperature==TemperatureUnit::Celsius?TemperatureUnit::Fahrenheit:TemperatureUnit::Celsius;persist();update_units();}
SpeedUnit next_speed(SpeedUnit u){return u==SpeedUnit::Knots?SpeedUnit::KilometresPerHour:(u==SpeedUnit::KilometresPerHour?SpeedUnit::MetresPerSecond:SpeedUnit::Knots);}void unit_wind_cb(lv_event_t *){g_settings.units.wind_speed=next_speed(g_settings.units.wind_speed);persist();update_units();}void unit_vessel_cb(lv_event_t *){g_settings.units.vessel_speed=next_speed(g_settings.units.vessel_speed);persist();update_units();}void unit_distance_cb(lv_event_t *){g_settings.units.distance=g_settings.units.distance==DistanceUnit::NauticalMiles?DistanceUnit::Kilometres:DistanceUnit::NauticalMiles;persist();update_units();}void unit_short_cb(lv_event_t *){auto&u=g_settings.units.short_distance;u=u==ShortDistanceUnit::Metres?ShortDistanceUnit::Feet:(u==ShortDistanceUnit::Feet?ShortDistanceUnit::Yards:ShortDistanceUnit::Metres);persist();update_units();}void unit_threshold_down_cb(lv_event_t *){auto&t=g_settings.units.short_distance_threshold_nm;if(t>0.05f)t-=0.05f;persist();update_units();}void unit_threshold_up_cb(lv_event_t *){auto&t=g_settings.units.short_distance_threshold_nm;if(t<1.0f)t+=0.05f;persist();update_units();}

#include "ui_wifi.inc"
#include "ui_ota.inc"
void update_shunts_list(){for(size_t i=0;i<MAX_SMARTSHUNTS;++i){char b[48];const auto&c=g_settings.smartshunts[i];std::snprintf(b,sizeof(b),"%u. %s",static_cast<unsigned>(i+1),c.configured?(c.name[0]?c.name.data():"SmartShunt"):"ADD VICTRON BLE");lv_label_set_text(g_shunt_slot_labels[i],b);}}
void shunts_screen_cb(lv_event_t *){if(!g_shunts_screen){create_shunts_screen();apply_theme_to(g_shunts_screen);log_ui_heap("BLE list allocated");}update_shunts_list();lv_screen_load(g_shunts_screen);}void shunt_slot_cb(lv_event_t *e){if(!g_shunt_edit_screen){create_shunt_edit_screen();g_editor_keyboard.watch_screen(g_shunt_edit_screen);apply_theme_to(g_shunt_edit_screen);log_ui_heap("BLE editor allocated");}g_edit_shunt=static_cast<size_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(e)));auto &c=g_settings.smartshunts[g_edit_shunt];lv_textarea_set_text(g_shunt_name,c.name.data());lv_textarea_set_text(g_shunt_key,c.bindkey.data());if(c.n2k_enabled)lv_obj_add_state(g_shunt_n2k,LV_STATE_CHECKED);else lv_obj_remove_state(g_shunt_n2k,LV_STATE_CHECKED);char b[12];std::snprintf(b,sizeof(b),"%u",c.battery_instance);lv_label_set_text(g_shunt_instance,b);lv_screen_load(g_shunt_edit_screen);}
void update_shunt_picker()
{
    // Keep row identities unchanged throughout a press, so a refreshed list
    // cannot select a different device when the finger is released.
    for(lv_indev_t *input=lv_indev_get_next(nullptr);input;input=lv_indev_get_next(input))
        if(lv_indev_get_state(input)==LV_INDEV_STATE_PRESSED)return;
    if(!ensure_picker_tables()){
        g_picker_count=0;
        for(auto *button:g_shunt_picker_buttons)lv_obj_add_flag(button,LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(g_shunt_picker_labels[0],"Discovery memory unavailable; reopen to retry");
        lv_obj_remove_flag(g_shunt_picker_buttons[0],LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_state(g_shunt_picker_buttons[0],LV_STATE_DISABLED);return;
    }
    g_picker_tables.get()->devices = {};
    g_picker_count = smartshunt_ble_get_discovered(g_picker_tables.get()->devices);
    for (size_t i = 0; i < MAX_DISCOVERED_SMARTSHUNTS; ++i) {
        if (i >= g_picker_count) {
            lv_obj_add_flag(g_shunt_picker_buttons[i], LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_remove_state(g_shunt_picker_buttons[i],LV_STATE_DISABLED);
        lv_obj_remove_flag(g_shunt_picker_buttons[i], LV_OBJ_FLAG_HIDDEN);
        char b[64]{};
        std::snprintf(b, sizeof(b), "%s   %d dBm", g_picker_tables.get()->devices[i].name.data(), g_picker_tables.get()->devices[i].rssi);
        lv_label_set_text(g_shunt_picker_labels[i], b);
    }
}
void choose_nearby_cb(lv_event_t *)
{
    if(!g_shunt_picker_screen){create_shunt_picker_screen();apply_theme_to(g_shunt_picker_screen);log_ui_heap("BLE discovery allocated");}
    update_shunt_picker();
    lv_screen_load(g_shunt_picker_screen);
}
void shunt_picker_select_cb(lv_event_t *e)
{
    const size_t idx = static_cast<size_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(e)));
    if (idx >= g_picker_count || !g_picker_tables.get()) return;
    const auto &picked = g_picker_tables.get()->devices[idx];
    auto &c = g_settings.smartshunts[g_edit_shunt];
    c.configured = true;
    c.enabled = true;
    std::snprintf(c.mac.data(), c.mac.size(), "%s", picked.mac.data());
    std::snprintf(c.name.data(), c.name.size(), "%s", picked.name.data());
    lv_textarea_set_text(g_shunt_name, c.name.data());
    persist();
    lv_screen_load(g_shunt_edit_screen);
}
void shunt_picker_back_cb(lv_event_t *) { lv_screen_load(g_shunt_edit_screen); }
void shunt_instance_down_cb(lv_event_t *){auto&c=g_settings.smartshunts[g_edit_shunt];if(c.battery_instance>0)--c.battery_instance;char b[12];std::snprintf(b,sizeof(b),"%u",c.battery_instance);lv_label_set_text(g_shunt_instance,b);persist();}void shunt_instance_up_cb(lv_event_t *){auto&c=g_settings.smartshunts[g_edit_shunt];if(c.battery_instance<252)++c.battery_instance;char b[12];std::snprintf(b,sizeof(b),"%u",c.battery_instance);lv_label_set_text(g_shunt_instance,b);persist();}
void shunt_save_cb(lv_event_t *){auto&c=g_settings.smartshunts[g_edit_shunt];std::snprintf(c.name.data(),c.name.size(),"%s",lv_textarea_get_text(g_shunt_name));std::snprintf(c.bindkey.data(),c.bindkey.size(),"%s",lv_textarea_get_text(g_shunt_key));c.n2k_enabled=lv_obj_has_state(g_shunt_n2k,LV_STATE_CHECKED);persist();update_shunts_list();lv_screen_load(g_shunts_screen);}void textarea_focus_cb(lv_event_t *e){g_editor_keyboard.show(g_shunt_edit_screen,lv_event_get_target_obj(e),LV_KEYBOARD_MODE_TEXT_LOWER,460,205);}

void data_gesture_cb(lv_event_t *event)
{
    lv_indev_t *indev = lv_event_get_indev(event);
    if (!indev || lv_screen_active() != g_data_screen) return;
    // Consume the release before loading a different screen to prevent a click.
    lv_indev_wait_release(indev);
    switch (lv_indev_get_gesture_dir(indev)) {
    case LV_DIR_LEFT: next_page_cb(nullptr); break;
    case LV_DIR_RIGHT: previous_page_cb(nullptr); break;
    case LV_DIR_TOP: settings_screen_cb(nullptr); break;
    case LV_DIR_BOTTOM:
        g_edit_page = g_active_page; page_setup_screen_cb(nullptr); break;
    default: break;
    }
}
void boot_touch_cb(lv_event_t *event)
{
    if(lv_screen_active()!=g_boot_screen)return;
    const auto code=lv_event_get_code(event);
    if(code==LV_EVENT_PRESSED){
        g_boot_indev=lv_event_get_indev(event);
        g_boot_recovery.press(lv_tick_get());
    }else if(code==LV_EVENT_RELEASED || code==LV_EVENT_PRESS_LOST){
        g_boot_recovery.release(lv_tick_get());
    }
}
void boot_timer_cb(lv_timer_t *timer)
{
    const uint32_t now=lv_tick_get();
    if(g_boot_recovery.restore_due(now)){
        const bool saved=settings_restore_brightness();
        g_boot_recovery.attempt_completed(saved,lv_tick_get());
        // Restore visibility even if NVS fails; a new hold can retry the save.
        g_settings.day_brightness=DEFAULT_DAY_BRIGHTNESS;
        g_settings.night_brightness=DEFAULT_NIGHT_BRIGHTNESS;
        lv_label_set_text(g_boot_recovery_status,saved?
            "BRIGHTNESS RESTORED: DAY 80% / NIGHT 20%":
            "Brightness restored for this boot; save failed.\nRelease and hold again to retry.");
    }
    if(!g_boot_recovery.can_finish(now))return;
    if(g_boot_indev)lv_indev_wait_release(g_boot_indev);
    render_active_page();lv_screen_load(g_data_screen);
    g_boot_brightness_override=false;
    apply_backlight();
    g_boot_status=nullptr;g_boot_recovery_status=nullptr;
    lv_obj_delete(g_boot_screen);g_boot_screen=nullptr;g_boot_indev=nullptr;
    lv_timer_delete(timer);
    log_ui_heap("Boot screen released");
}
void update_input_status()
{
    const N2kInputStatus input=n2k_input_status();
    if(g_input_status && !g_input_feedback) {
        if(g_input_draft.mode==N2kInputMode::Wired)
            lv_label_set_text(g_input_status,"Source: CAN / TWAI\nBluetooth remains enabled; Wi-Fi/OTA is independent.");
        else
            lv_label_set_text_fmt(g_input_status,"Source: Wi-Fi / W2K-1 TCP\nBluetooth remains enabled\n%s\nMessages: %lu  Rejected: %lu  Dropped: %lu",
                input.message.data(),static_cast<unsigned long>(input.received),
                static_cast<unsigned long>(input.rejected),static_cast<unsigned long>(input.dropped));
    }
    if(g_boot_status) {
        const WifiStatus wifi=wifi_service_get_status();
        if(g_settings.n2k_input.mode==N2kInputMode::Wired)
            lv_label_set_text_fmt(g_boot_status,"NMEA 2000: CAN / TWAI\nBluetooth: enabled\nWi-Fi: %s",
                                  wifi.message[0]?wifi.message.data():(wifi.state==WifiState::Connected?"connected":"ready"));
        else
            lv_label_set_text_fmt(g_boot_status,"NMEA 2000: Wi-Fi / W2K-1\nBluetooth: enabled\nWi-Fi: %s\nN2K: %s",
                                  wifi.message.data(),input.message.data());
    }
}
void input_keyboard_hide(){g_editor_keyboard.hide(g_input_screen);}
void input_focus_cb(lv_event_t *event){
    g_editor_keyboard.show(g_input_screen,lv_event_get_target_obj(event),LV_KEYBOARD_MODE_NUMBER,460,220);
}
void input_mode_cb(lv_event_t *) {
    g_input_draft.mode=g_input_draft.mode==N2kInputMode::Wired?N2kInputMode::W2kTcp:N2kInputMode::Wired;
    lv_label_set_text(button_label(g_input_mode),
        g_input_draft.mode==N2kInputMode::Wired?"SOURCE: CAN NMEA 2000":"SOURCE: WI-FI NMEA 2000");
    update_input_status();
}
void input_screen_cb(lv_event_t *) {
    g_input_feedback=false;
    g_input_draft=g_settings.n2k_input;
    lv_label_set_text(button_label(g_input_mode),
        g_input_draft.mode==N2kInputMode::Wired?"SOURCE: CAN NMEA 2000":"SOURCE: WI-FI NMEA 2000");
    lv_textarea_set_text(g_input_ip,g_input_draft.ip.data());
    char port[8];std::snprintf(port,sizeof(port),"%u",g_input_draft.port);
    lv_textarea_set_text(g_input_port,port);
    input_keyboard_hide();update_input_status();lv_screen_load(g_input_screen);
}
void input_back_cb(lv_event_t *) {input_keyboard_hide();lv_screen_load(g_settings_screen);}
void input_save_cb(lv_event_t *) {
    input_keyboard_hide();
    std::snprintf(g_input_draft.ip.data(),g_input_draft.ip.size(),"%s",lv_textarea_get_text(g_input_ip));
    const char *text=lv_textarea_get_text(g_input_port);char *end=nullptr;
    const unsigned long port=std::strtoul(text,&end,10);
    if(g_input_draft.mode==N2kInputMode::W2kTcp &&
       (!*text || *end || port>65535 || !n2k_endpoint_valid(g_input_draft.ip.data(),static_cast<uint16_t>(port)))) {
        g_input_feedback=true;lv_label_set_text(g_input_status,"Wi-Fi NMEA 2000 requires a valid W2K-1 IPv4 address and port");return;
    }
    if(*text && !*end && port && port<=65535) g_input_draft.port=static_cast<uint16_t>(port);

    AppSettings candidate=g_settings;
    candidate.n2k_input=g_input_draft;
    if(candidate.n2k_input.mode==N2kInputMode::W2kTcp) {
        candidate.wifi.enabled=true;
        candidate.wifi.mode=WifiMode::Station;
        const char *reason=nullptr;
        if(!wifi_config_valid(candidate.wifi,&reason)) {
            g_input_feedback=true;lv_label_set_text_fmt(g_input_status,"Configure Station Wi-Fi first: %s",reason?reason:"invalid Wi-Fi settings");return;
        }
    }
    const bool source_changed=candidate.n2k_input.mode!=g_settings.n2k_input.mode;
    if(source_changed && !g_trip_log.checkpoint(esp_timer_get_time(), true)) {
        g_input_feedback=true;lv_label_set_text(g_input_status,"Could not save trip distance; please retry");return;
    }
    if(!settings_save(candidate)) {
        g_input_feedback=true;lv_label_set_text(g_input_status,"Could not save NMEA source; please retry");return;
    }
    g_settings=candidate;
    if(source_changed) {
        lv_label_set_text(g_input_status,"NMEA source saved. Rebooting...");
        vTaskDelay(pdMS_TO_TICKS(150));
        esp_restart();
        return;
    }
    g_input_feedback=false;
    n2k_bridge_apply_settings(g_settings);
    update_input_status();
}
void source_choice_cb(lv_event_t *event) {
    const size_t item=reinterpret_cast<uintptr_t>(lv_event_get_user_data(event));
    if(item>g_source_count || (item && !g_picker_tables.get()))return;
    const N2kSourceChoice choice=item?g_picker_tables.get()->sources[item-1].choice:N2kSourceChoice{};
    if(g_source_depth_picker){
        g_depth_source=choice;
        lv_label_set_text(button_label(g_depth_source_button),item?g_picker_tables.get()->sources[item-1].label.data():"DEFAULT FOR UNCONFIGURED SENSORS");
        depth_screen_cb(nullptr);return;
    }
    if(!n2k_sources_save_choice(editing_choice_id(),choice)){lv_label_set_text(g_source_status,"Could not save selection; please retry");return;}
    update_field_editor();lv_screen_load(g_field_editor_screen);
}
void source_back_cb(lv_event_t *) {
    if(lv_screen_active()==g_metric_picker && g_metric_group!=MetricGroup::Count){g_metric_group=MetricGroup::Count;metric_picker_cb(nullptr);return;}
    if(lv_screen_active()==g_source_picker && g_source_depth_picker){lv_screen_load(g_depth_screen);return;}
    update_field_editor();lv_screen_load(g_field_editor_screen);
}
void source_refresh_cb(lv_event_t *) {n2k_bridge_request_sources();source_picker_cb(nullptr);}
void source_picker_cb(lv_event_t *) {
    const auto &field=g_settings.pages[g_edit_page].fields[g_edit_field];
    lv_obj_clean(g_source_list);
    const DataMetric metric=instrument_source_metric(g_source_depth_picker?DataMetric::Depth:field.metric);
    const bool memory_ready=ensure_picker_tables();
    g_source_count=memory_ready?n2k_sources_options(metric,g_picker_tables.get()->sources.data(),g_picker_tables.get()->sources.size()):0;
    lv_label_set_text(g_source_status,g_source_depth_picker?"Select the transducer for these installation distances":n2k_sources_is_gps(metric)?"One GPS for position, altitude, speed and course":"Selection stays locked; missing data shows --");
    lv_obj_t *button=make_button(g_source_list,g_source_depth_picker?"DEFAULT FOR UNCONFIGURED SENSORS":"AUTOMATIC: FIRST SOURCE (NO FALLBACK)",source_choice_cb,410,54);
    lv_obj_set_pos(button,0,0);
    for(size_t i=0;i<g_source_count;++i){
        char text[110];std::snprintf(text,sizeof(text),"%s%s",g_picker_tables.get()->sources[i].label.data(),g_picker_tables.get()->sources[i].stale?" / stale":"");
        button=make_button(g_source_list,text,source_choice_cb,410,74,reinterpret_cast<void *>(i+1));
        lv_obj_set_width(button_label(button),390);lv_label_set_long_mode(button_label(button),LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_pos(button,0,static_cast<int>(60+i*80));
    }
    if(!memory_ready)lv_label_set_text(g_source_status,"Source memory unavailable; press Refresh to retry.");
    else if(!g_source_count)lv_label_set_text(g_source_status,g_source_depth_picker?"No depth sensor received yet. Check input, then Refresh.":"No sources received yet. Wait for data, then Refresh.");
    lv_screen_load(g_source_picker);
}
void metric_choice_cb(lv_event_t *event) {
    const auto metric=static_cast<DataMetric>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
    auto &field=g_settings.pages[g_edit_page].fields[g_edit_field];
    if(field.source==DataSourceType::Nmea2000 && field.metric!=metric && !n2k_sources_save_choice(editing_field_id(),N2kSourceChoice{}))return;
    field.metric=metric;persist();update_field_editor();lv_screen_load(g_field_editor_screen);
}
void metric_group_cb(lv_event_t *event){g_metric_group=static_cast<MetricGroup>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));metric_picker_cb(nullptr);}
void metric_picker_cb(lv_event_t *event) {
    if(event)g_metric_group=MetricGroup::Count;
    lv_obj_clean(g_metric_list);
    const bool nmea=g_settings.pages[g_edit_page].fields[g_edit_field].source==DataSourceType::Nmea2000;
    size_t row=0;
    if(nmea && g_metric_group==MetricGroup::Count){
        auto *none=make_button(g_metric_list,"None",metric_choice_cb,410,48,nullptr);lv_obj_set_pos(none,0,0);row=1;
        for(unsigned g=1;g<unsigned(MetricGroup::Count);++g){
            auto *button=make_button(g_metric_list,metric_group_name(MetricGroup(g)),metric_group_cb,410,48,reinterpret_cast<void *>(g));
            lv_obj_set_pos(button,0,static_cast<int>(row++*54));
        }
        lv_screen_load(g_metric_picker);return;
    }
    for(unsigned i=0;i<static_cast<unsigned>(DataMetric::Count);++i){
        const auto metric=static_cast<DataMetric>(i);
        if(nmea && metric_group(metric)!=g_metric_group)continue;
        if(metric!=DataMetric::None && !instrument_metric_supported(nmea?DataSourceType::Nmea2000:DataSourceType::SmartShunt,metric))continue;
        if (!nmea && metric != DataMetric::None) {
            const auto &field=g_settings.pages[g_edit_page].fields[g_edit_field];
            const auto type=smartshunt_ble_get_data(field.source_index).record_type;
            if (type==1 && !(metric>=DataMetric::SolarVoltage && metric<=DataMetric::SolarPower)) continue;
            if (type==2 && metric>=DataMetric::SolarVoltage) continue;
        }
        lv_obj_t *button=make_button(g_metric_list,instrument_metric_name(metric),metric_choice_cb,410,48,reinterpret_cast<void *>(i));
        lv_obj_set_pos(button,0,static_cast<int>(row++*54));
    }
    lv_screen_load(g_metric_picker);
}
const char *depth_reference_name(DepthReference ref) {
    switch(ref){case DepthReference::SensorOffset:return "SENSOR-PROVIDED OFFSET";case DepthReference::Keel:return "BELOW KEEL";
    case DepthReference::Waterline:return "BELOW WATER SURFACE";default:return "BELOW TRANSDUCER";}
}
void depth_keyboard_hide(){g_editor_keyboard.hide(g_depth_screen);}
void depth_focus_cb(lv_event_t *event){g_editor_keyboard.show(g_depth_screen,lv_event_get_target_obj(event),LV_KEYBOARD_MODE_NUMBER,460,220);}
void depth_mode_cb(lv_event_t *) {g_depth_draft.reference=static_cast<DepthReference>((static_cast<unsigned>(g_depth_draft.reference)+1)%4);lv_label_set_text(button_label(g_depth_mode),depth_reference_name(g_depth_draft.reference));}
void depth_screen_cb(lv_event_t *) {
    g_depth_draft=n2k_sources_depth(&g_depth_source);depth_keyboard_hide();
    lv_label_set_text(button_label(g_depth_mode),depth_reference_name(g_depth_draft.reference));
    char value[20];std::snprintf(value,sizeof(value),"%.3f",g_depth_draft.transducer_to_keel_m);lv_textarea_set_text(g_depth_keel,g_depth_draft.keel_set?value:"");
    std::snprintf(value,sizeof(value),"%.3f",g_depth_draft.transducer_to_waterline_m);lv_textarea_set_text(g_depth_waterline,g_depth_draft.waterline_set?value:"");
    lv_label_set_text(g_depth_status,g_depth_source.mode==SourceChoiceMode::Automatic?"Select a depth sensor above before setting keel/surface distances.":"Distances apply to this sensor after SAVE.");lv_screen_load(g_depth_screen);
}
void depth_back_cb(lv_event_t *) {depth_keyboard_hide();lv_screen_load(g_settings_screen);}
bool depth_distance(lv_obj_t *field,float &value,bool &set) {
    const char *text=lv_textarea_get_text(field);set=*text;
    if(!set){value=0;return true;}
    char *end=nullptr;value=std::strtof(text,&end);return end && !*end && std::isfinite(value) && value>=0 && value<=100;
}
void depth_save_cb(lv_event_t *) {
    depth_keyboard_hide();
    if(g_depth_source.mode==SourceChoiceMode::Automatic && (g_depth_draft.reference==DepthReference::Keel || g_depth_draft.reference==DepthReference::Waterline || *lv_textarea_get_text(g_depth_keel) || *lv_textarea_get_text(g_depth_waterline))){
        lv_label_set_text(g_depth_status,"Select the depth sensor before entering installation distances.");return;
    }
    if(!depth_distance(g_depth_keel,g_depth_draft.transducer_to_keel_m,g_depth_draft.keel_set) ||
       !depth_distance(g_depth_waterline,g_depth_draft.transducer_to_waterline_m,g_depth_draft.waterline_set) ||
       (g_depth_draft.reference==DepthReference::Keel&&!g_depth_draft.keel_set) ||
       (g_depth_draft.reference==DepthReference::Waterline&&!g_depth_draft.waterline_set)){
        lv_label_set_text(g_depth_status,"Enter the required distance in metres (0-100).");return;
    }
    lv_label_set_text(g_depth_status,n2k_sources_save_depth(g_depth_draft,&g_depth_source)?"Depth settings saved":"Could not save depth settings; please retry");render_active_page();
}
void depth_source_cb(lv_event_t *) {depth_keyboard_hide();g_source_depth_picker=true;n2k_bridge_request_sources();source_picker_cb(nullptr);}
void create_source_depth_screens() {
    auto picker=[](const char *title,lv_obj_t *&list){
        lv_obj_t *screen=require_obj(lv_obj_create(nullptr),"source/metric screen");lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t *label=lv_label_create(screen);lv_label_set_text(label,title);lv_obj_align(label,LV_ALIGN_TOP_MID,0,18);
        list=lv_obj_create(screen);lv_obj_set_size(list,440,305);lv_obj_align(list,LV_ALIGN_TOP_MID,0,78);lv_obj_set_scroll_dir(list,LV_DIR_VER);
        lv_obj_t *back=make_button(screen,"BACK",source_back_cb,150,48);lv_obj_align(back,LV_ALIGN_BOTTOM_LEFT,35,-18);return screen;
    };
    g_source_picker=picker("SELECT NMEA SOURCE",g_source_list);
    g_source_status=lv_label_create(g_source_picker);lv_obj_set_width(g_source_status,440);lv_obj_set_style_text_align(g_source_status,LV_TEXT_ALIGN_CENTER,0);lv_obj_align(g_source_status,LV_ALIGN_TOP_MID,0,45);
    lv_obj_t *button=make_button(g_source_picker,"REFRESH",source_refresh_cb,150,48);lv_obj_align(button,LV_ALIGN_BOTTOM_RIGHT,-35,-18);
    g_metric_picker=picker("SELECT DATA FIELD",g_metric_list);
    g_shunt_source_picker=picker("SELECT VICTRON BLE",g_shunt_source_list);
    g_depth_screen=require_obj(lv_obj_create(nullptr),"depth screen");lv_obj_remove_flag(g_depth_screen,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *label=lv_label_create(g_depth_screen);lv_label_set_text(label,"DEPTH SETUP");lv_obj_set_style_text_font(label,&lv_font_montserrat_24,0);lv_obj_align(label,LV_ALIGN_TOP_MID,0,18);
    g_depth_source_button=make_button(g_depth_screen,"DEFAULT FOR UNCONFIGURED SENSORS",depth_source_cb,410,54);
    lv_obj_set_width(button_label(g_depth_source_button),390);lv_label_set_long_mode(button_label(g_depth_source_button),LV_LABEL_LONG_MODE_WRAP);
    lv_obj_align(g_depth_source_button,LV_ALIGN_TOP_MID,0,56);
    g_depth_mode=make_button(g_depth_screen,"BELOW TRANSDUCER",depth_mode_cb,380,48);lv_obj_align(g_depth_mode,LV_ALIGN_TOP_MID,0,120);
    auto field=[](const char *text,int y){
        lv_obj_t *label=lv_label_create(g_depth_screen);lv_label_set_text(label,text);lv_obj_align(label,LV_ALIGN_TOP_LEFT,25,y);
        lv_obj_t *ta=lv_textarea_create(g_depth_screen);lv_obj_set_size(ta,175,48);lv_obj_align(ta,LV_ALIGN_TOP_RIGHT,-25,y-14);
        lv_textarea_set_one_line(ta,true);lv_textarea_set_max_length(ta,8);lv_textarea_set_accepted_chars(ta,"0123456789.");lv_obj_add_event_cb(ta,depth_focus_cb,LV_EVENT_FOCUSED,nullptr);return ta;
    };
    g_depth_keel=field("Transducer to keel (m)",190);g_depth_waterline=field("Transducer to surface (m)",248);
    label=lv_label_create(g_depth_screen);lv_obj_set_width(label,430);
    lv_label_set_text(label,"Distances belong to the selected transducer.\nKeel: raw minus distance; surface: raw plus distance.\nDepth >1000m and 30s-old values show --.");lv_obj_align(label,LV_ALIGN_TOP_MID,0,288);
    g_depth_status=lv_label_create(g_depth_screen);lv_obj_set_width(g_depth_status,430);lv_obj_set_style_text_align(g_depth_status,LV_TEXT_ALIGN_CENTER,0);lv_obj_align(g_depth_status,LV_ALIGN_TOP_MID,0,365);
    button=make_button(g_depth_screen,"SAVE",depth_save_cb,150,48);lv_obj_align(button,LV_ALIGN_BOTTOM_RIGHT,-35,-18);
    button=make_button(g_depth_screen,"BACK",depth_back_cb,150,48);lv_obj_align(button,LV_ALIGN_BOTTOM_LEFT,35,-18);

}
void create_input_screen() {
    g_input_screen = require_obj(lv_obj_create(nullptr), "NMEA input screen");
    lv_obj_remove_flag(g_input_screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *title = lv_label_create(g_input_screen); lv_label_set_text(title, "NMEA 2000 Source");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0); lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 18);
    g_input_mode = make_button(g_input_screen, "SOURCE: CAN NMEA 2000", input_mode_cb, 400, 48);
    lv_obj_align(g_input_mode, LV_ALIGN_TOP_MID, 0, 64);
    auto field = [](const char *placeholder, int y, size_t max_length, const char *accepted) {
        lv_obj_t *ta = require_obj(lv_textarea_create(g_input_screen), "gateway field");
        lv_obj_set_size(ta, 400, 48); lv_obj_align(ta, LV_ALIGN_TOP_MID, 0, y);
        lv_textarea_set_one_line(ta, true); lv_textarea_set_max_length(ta, max_length);
        lv_textarea_set_placeholder_text(ta, placeholder); lv_textarea_set_accepted_chars(ta, accepted);
        lv_obj_add_event_cb(ta, input_focus_cb, LV_EVENT_FOCUSED, nullptr); return ta;
    };
    g_input_ip = field("W2K-1 IP address", 124, 15, "0123456789.");
    g_input_port = field("TCP port", 182, 5, "0123456789");
    lv_obj_t *hint = lv_label_create(g_input_screen);
    lv_label_set_text(hint, "Choose the NMEA 2000 input source.\nWi-Fi/OTA and Victron Bluetooth can remain active with either source.");
    lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 240);
    g_input_status = lv_label_create(g_input_screen); lv_obj_set_width(g_input_status, 440);
    lv_obj_set_style_text_align(g_input_status, LV_TEXT_ALIGN_CENTER, 0); lv_obj_align(g_input_status, LV_ALIGN_TOP_MID, 0, 294);
    lv_obj_t *button = make_button(g_input_screen, "SAVE", input_save_cb, 150, 48);
    lv_obj_align(button, LV_ALIGN_BOTTOM_RIGHT, -40, -22);
    button = make_button(g_input_screen, "BACK", input_back_cb, 150, 48); lv_obj_align(button, LV_ALIGN_BOTTOM_LEFT, 40, -22);

}
void create_data_screen()
{
    g_data_screen=require_obj(lv_obj_create(nullptr),"screen root");
    lv_obj_remove_flag(g_data_screen,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(g_data_screen,data_gesture_cb,LV_EVENT_GESTURE,nullptr);
    lv_obj_set_style_bg_color(g_data_screen,ui_bg(),0);
    lv_obj_set_style_pad_all(g_data_screen,0,0);

    g_page_title=lv_label_create(g_data_screen);
    lv_obj_set_style_text_font(g_page_title,&lv_font_montserrat_24,0);
    lv_obj_set_style_text_color(g_page_title,ui_text(),0);
    lv_obj_align(g_page_title,LV_ALIGN_TOP_MID,0,12);

    for(size_t i=0;i<MAX_DATA_FIELDS_PER_PAGE;++i){
        g_tile_boxes[i]=lv_obj_create(g_data_screen);
        lv_obj_remove_flag(g_tile_boxes[i],LV_OBJ_FLAG_SCROLLABLE);
        style_card(g_tile_boxes[i]);
        lv_obj_set_style_pad_all(g_tile_boxes[i],8,0);

        g_tile_titles[i]=lv_label_create(g_tile_boxes[i]);
        lv_obj_set_style_text_font(g_tile_titles[i],&lv_font_montserrat_20,0);
        g_tile_values[i]=lv_label_create(g_tile_boxes[i]);
        g_tile_units[i]=lv_label_create(g_tile_boxes[i]);
        lv_obj_set_style_text_font(g_tile_units[i],&lv_font_montserrat_20,0);
        g_tile_sources[i]=lv_label_create(g_tile_boxes[i]);
        lv_obj_set_style_text_font(g_tile_sources[i],&lv_font_montserrat_14,0);


    }

    for(size_t i=0;i<MAX_DATA_PAGES;++i){
        g_page_dots[i]=lv_obj_create(g_data_screen);
        lv_obj_remove_flag(g_page_dots[i],LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(g_page_dots[i],8,8);
        lv_obj_set_style_radius(g_page_dots[i],LV_RADIUS_CIRCLE,0);
        lv_obj_set_style_border_width(g_page_dots[i],0,0);
        lv_obj_set_style_pad_all(g_page_dots[i],0,0);
        lv_obj_set_pos(g_page_dots[i],201+static_cast<int>(i)*14,466);
    }
}
// Main already contains the maintenance OTA callbacks, but no screen or
// entry point. Restore access without changing the OTA transport/window.
void open_ota_screen_cb(lv_event_t *event)
{
    if(!g_ota_screen){
        g_ota_screen=require_obj(lv_obj_create(nullptr),"OTA screen");
        lv_obj_remove_flag(g_ota_screen,LV_OBJ_FLAG_SCROLLABLE);
        auto *title=lv_label_create(g_ota_screen);
        lv_label_set_text(title,"Firmware update");
        lv_obj_set_style_text_font(title,&lv_font_montserrat_24,0);
        lv_obj_align(title,LV_ALIGN_TOP_MID,0,16);
        g_ota_url=lv_textarea_create(g_ota_screen);
        lv_obj_set_size(g_ota_url,430,46);lv_obj_align(g_ota_url,LV_ALIGN_TOP_MID,0,56);
        lv_textarea_set_one_line(g_ota_url,true);
        lv_textarea_set_placeholder_text(g_ota_url,"HTTPS firmware URL");
        lv_obj_add_event_cb(g_ota_url,[](lv_event_t *e){
            g_editor_keyboard.show(g_ota_screen,lv_event_get_target_obj(e),LV_KEYBOARD_MODE_TEXT_LOWER,460,205);
        },LV_EVENT_FOCUSED,nullptr);
        auto *b=make_button(g_ota_screen,"START HTTPS",ota_start_cb,200,48);
        lv_obj_align(b,LV_ALIGN_TOP_MID,0,112);
        g_ota_web_button=make_button(g_ota_screen,"ENABLE WEB UPDATE (120s)",ota_web_cb,420,48);
        lv_obj_align(g_ota_web_button,LV_ALIGN_TOP_MID,0,168);
        g_ota_status=lv_label_create(g_ota_screen);lv_obj_set_width(g_ota_status,430);
        lv_obj_set_style_text_align(g_ota_status,LV_TEXT_ALIGN_CENTER,0);
        lv_obj_align(g_ota_status,LV_ALIGN_TOP_MID,0,230);
        b=make_button(g_ota_screen,"REBOOT",ota_reboot_cb,150,48);
        lv_obj_align(b,LV_ALIGN_BOTTOM_RIGHT,-24,-14);
        b=make_button(g_ota_screen,"BACK",settings_screen_cb,150,48);
        lv_obj_align(b,LV_ALIGN_BOTTOM_LEFT,24,-14);
        g_editor_keyboard.watch_screen(g_ota_screen);
        apply_theme_to(g_ota_screen); log_ui_heap("OTA screen allocated");
    }
    ota_screen_cb(event);
}
void create_settings_screen()
{
    g_settings_screen=require_obj(lv_obj_create(nullptr),"screen root");
    lv_obj_remove_flag(g_settings_screen,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t*l=lv_label_create(g_settings_screen);
    lv_label_set_text(l,"Settings");
    lv_obj_set_style_text_font(l,&lv_font_montserrat_24,0);
    lv_obj_align(l,LV_ALIGN_TOP_MID,0,18);

    lv_obj_t*b=make_button(g_settings_screen,"Pages",page_setup_screen_cb,200,48);
    lv_obj_align(b,LV_ALIGN_TOP_LEFT,30,62);
    b=make_button(g_settings_screen,"UNITS",units_screen_cb,200,48);
    lv_obj_align(b,LV_ALIGN_TOP_RIGHT,-30,62);
    b=make_button(g_settings_screen,"NMEA Source",input_screen_cb,200,48);
    lv_obj_align(b,LV_ALIGN_TOP_LEFT,30,116);
    b=make_button(g_settings_screen,"Depth Setup",depth_screen_cb,200,48);
    lv_obj_align(b,LV_ALIGN_TOP_RIGHT,-30,116);
    b=make_button(g_settings_screen,"Wi-Fi",wifi_screen_cb,200,48);
    lv_obj_align(b,LV_ALIGN_TOP_LEFT,30,170);
    b=make_button(g_settings_screen,"Trip Log",trip_log_screen_cb,200,48);
    lv_obj_align(b,LV_ALIGN_TOP_RIGHT,-30,170);
    b=make_button(g_settings_screen,"Victron BLE",shunts_screen_cb,200,48);
    lv_obj_align(b,LV_ALIGN_TOP_LEFT,30,224);
    b=make_button(g_settings_screen,"Firmware OTA",open_ota_screen_cb,200,48);
    lv_obj_align(b,LV_ALIGN_TOP_RIGHT,-30,224);

    g_theme_button=make_button(g_settings_screen,"Day mode",theme_toggle_cb,150,46);
    lv_obj_align(g_theme_button,LV_ALIGN_TOP_LEFT,30,286);
    b=make_button(g_settings_screen,"-",brightness_down_cb,54,46);
    lv_obj_align(b,LV_ALIGN_TOP_LEFT,204,286);
    g_brightness_label=lv_label_create(g_settings_screen);
    lv_obj_set_style_text_font(g_brightness_label,&lv_font_montserrat_24,0);
    lv_obj_align(g_brightness_label,LV_ALIGN_TOP_MID,64,296);
    b=make_button(g_settings_screen,"+",brightness_up_cb,54,46);
    lv_obj_align(b,LV_ALIGN_TOP_RIGHT,-30,286);
    update_display_controls();

    g_rotation_button=make_button(g_settings_screen,"",rotation_cb,380,38);
    lv_obj_align(g_rotation_button,LV_ALIGN_TOP_MID,0,338);rotation_label();

    lv_obj_t *identity = require_obj(lv_label_create(g_settings_screen), "firmware identity");
    const esp_app_desc_t *app = esp_app_get_description();
    lv_label_set_text_fmt(identity, "Firmware: %s\nBuilt: %s %s", app->version, app->date, app->time);
    lv_obj_set_width(identity, 440);
    lv_obj_set_style_text_align(identity, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(identity,&lv_font_montserrat_14,0);
    lv_obj_align(identity, LV_ALIGN_TOP_MID, 0, 382);

    b=make_button(g_settings_screen,"BACK",data_screen_cb,120,46);
    lv_obj_align(b,LV_ALIGN_BOTTOM_MID,0,-18);
}
void create_page_setup_screen()
{
    g_page_setup_screen = require_obj(lv_obj_create(nullptr), "page setup screen");
    lv_obj_remove_flag(g_page_setup_screen, LV_OBJ_FLAG_SCROLLABLE);

    g_page_setup_title = require_obj(lv_label_create(g_page_setup_screen), "page setup title");
    lv_obj_set_style_text_font(g_page_setup_title, &lv_font_montserrat_20, 0);
    lv_obj_align(g_page_setup_title, LV_ALIGN_TOP_MID, 0, 18);

    lv_obj_t *b = make_button(g_page_setup_screen, "< PAGE", edit_prev_page_cb, 90, 42);
    lv_obj_align(b, LV_ALIGN_TOP_LEFT, 20, 52);
    b = make_button(g_page_setup_screen, "PAGE >", edit_next_page_cb, 90, 42);
    lv_obj_align(b, LV_ALIGN_TOP_RIGHT, -20, 52);

    lv_obj_t *l = require_obj(lv_label_create(g_page_setup_screen), "page enabled label");
    lv_label_set_text(l, "Enabled");
    lv_obj_align(l, LV_ALIGN_TOP_LEFT, 140, 64);

    g_page_enable_switch = require_obj(lv_switch_create(g_page_setup_screen), "page enabled switch");
    lv_obj_align(g_page_enable_switch, LV_ALIGN_TOP_RIGHT, -120, 54);
    lv_obj_add_event_cb(g_page_enable_switch, page_enabled_cb, LV_EVENT_VALUE_CHANGED, nullptr);

    b = make_button(g_page_setup_screen, "", layout_cb, 180, 44);
    g_layout_button_label = button_label(b);
    lv_obj_align(b, LV_ALIGN_TOP_MID, 0, 106);
    g_graph_window_button=make_button(g_page_setup_screen,"5 min",graph_window_cb,112,44);
    lv_obj_align(g_graph_window_button,LV_ALIGN_TOP_LEFT,16,106);

    for (size_t i = 0; i < MAX_DATA_FIELDS_PER_PAGE; ++i) {
        b = make_button(g_page_setup_screen, "", open_field_editor_cb, 216, 74, nullptr);
        g_field_buttons[i] = b;
        g_field_button_labels[i] = button_label(b);
        lv_label_set_long_mode(g_field_button_labels[i], LV_LABEL_LONG_WRAP);
        lv_obj_set_width(g_field_button_labels[i], 196);
        lv_obj_set_style_text_align(g_field_button_labels[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(b, 16 + static_cast<int>(i % 2) * 232,
                      164 + static_cast<int>(i / 2) * 82);
        lv_obj_remove_event_cb(b, open_field_editor_cb);
        lv_obj_add_event_cb(b, open_field_editor_cb, LV_EVENT_CLICKED,
                            reinterpret_cast<void *>(i));
    }

    b = make_button(g_page_setup_screen, "BACK", settings_screen_cb, 120, 46);
    lv_obj_align(b, LV_ALIGN_BOTTOM_MID, 0, -12);
}

void create_field_editor_screen()
{
    g_field_editor_screen = require_obj(lv_obj_create(nullptr), "field editor screen");
    lv_obj_remove_flag(g_field_editor_screen, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *l = require_obj(lv_label_create(g_field_editor_screen), "field editor title");
    lv_label_set_text(l, "DATA FIELD");
    lv_obj_set_style_text_font(l, &lv_font_montserrat_24, 0);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 24);

    l = require_obj(lv_label_create(g_field_editor_screen), "field source label");
    lv_label_set_text(l, "Source");
    lv_obj_align(l, LV_ALIGN_TOP_LEFT, 40, 95);
    lv_obj_t *b = make_button(g_field_editor_screen, "SOURCE", field_source_cb, 190, 52);
    g_field_source_label = button_label(b);
    lv_obj_align(b, LV_ALIGN_TOP_RIGHT, -40, 80);

    l = require_obj(lv_label_create(g_field_editor_screen), "field data label");
    lv_label_set_text(l, "Data");
    lv_obj_align(l, LV_ALIGN_TOP_LEFT, 40, 175);
    b = make_button(g_field_editor_screen, "<", field_metric_prev_cb, 55, 50);
    lv_obj_align(b, LV_ALIGN_TOP_LEFT, 130, 157);
    b = make_button(g_field_editor_screen, "", metric_picker_cb, 190, 50);
    g_field_metric_label = button_label(b);
    lv_obj_align(b, LV_ALIGN_TOP_MID, 55, 157);
    b = make_button(g_field_editor_screen, ">", field_metric_next_cb, 55, 50);
    lv_obj_align(b, LV_ALIGN_TOP_RIGHT, -25, 157);

    l = require_obj(lv_label_create(g_field_editor_screen), "field device label");
    lv_label_set_text(l, "Device");
    lv_obj_align(l, LV_ALIGN_TOP_LEFT, 40, 250);
    g_field_device_button = make_button(g_field_editor_screen, "", field_device_cb, 320, 100);
    lv_obj_set_width(button_label(g_field_device_button),300);
    lv_label_set_long_mode(button_label(g_field_device_button),LV_LABEL_LONG_MODE_WRAP);
    g_field_device_label = button_label(g_field_device_button);
    lv_obj_align(g_field_device_button, LV_ALIGN_TOP_RIGHT, -40, 232);

    g_tile_label_input=lv_textarea_create(g_field_editor_screen);
    lv_obj_set_size(g_tile_label_input,380,42);lv_obj_align(g_tile_label_input,LV_ALIGN_TOP_MID,0,338);
    lv_textarea_set_one_line(g_tile_label_input,true);lv_textarea_set_max_length(g_tile_label_input,20);
    // ASCII keeps the byte-based persistent length and on-screen limit identical.
    lv_textarea_set_accepted_chars(g_tile_label_input," ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_/().:%+");
    lv_textarea_set_placeholder_text(g_tile_label_input,g_tile_labels_writable?"Custom label (optional)":"Custom labels unavailable");
    if(g_tile_labels_writable)lv_obj_add_event_cb(g_tile_label_input,tile_label_focus_cb,LV_EVENT_CLICKED,nullptr);
    else lv_obj_add_state(g_tile_label_input,LV_STATE_DISABLED);
    b = make_button(g_field_editor_screen, "DONE", field_done_cb, 150, 54);
    lv_obj_align(b, LV_ALIGN_BOTTOM_MID, 0, -40);
}

void create_units_screen()
{
    g_units_screen = require_obj(lv_obj_create(nullptr), "units screen");
    lv_obj_remove_flag(g_units_screen, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *l = require_obj(lv_label_create(g_units_screen), "units title");
    lv_label_set_text(l, "UNITS");
    lv_obj_set_style_text_font(l, &lv_font_montserrat_24, 0);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 18);

    const char *names[] = {"Heading", "Depth", "Temperature", "Wind speed", "Boat speed", "Distance", "Short distance", "Lat / long"};
    lv_obj_t **vals[] = {&g_units_heading, &g_units_depth, &g_units_temp, &g_units_wind,
                         &g_units_vessel, &g_units_distance, &g_units_short, &g_units_latlon};
    lv_event_cb_t cbs[] = {unit_heading_cb, unit_depth_cb, unit_temp_cb, unit_wind_cb,
                           unit_vessel_cb, unit_distance_cb, unit_short_cb, unit_latlon_cb};

    for (int i = 0; i < 8; ++i) {
        l = require_obj(lv_label_create(g_units_screen), "unit row label");
        lv_label_set_text(l, names[i]);
        lv_obj_set_style_text_font(l,&lv_font_montserrat_14,0);
        lv_obj_align(l, LV_ALIGN_TOP_LEFT, 32, 58 + i * 38);

        lv_obj_t *b = make_button(g_units_screen, "", cbs[i], 170, 36);
        *vals[i] = button_label(b);
        lv_obj_align(b, LV_ALIGN_TOP_RIGHT, -32, 48 + i * 38);
    }

    l = require_obj(lv_label_create(g_units_screen), "short-distance threshold label");
    lv_label_set_text(l, "Short if");
    lv_obj_align(l, LV_ALIGN_TOP_LEFT, 32, 366);

    lv_obj_t *b = make_button(g_units_screen, "-", unit_threshold_down_cb, 48, 36);
    lv_obj_align(b, LV_ALIGN_TOP_LEFT, 145, 354);
    b = make_button(g_units_screen, "", unit_threshold_up_cb, 125, 36);
    g_units_threshold = button_label(b);
    lv_obj_align(b, LV_ALIGN_TOP_MID, 60, 354);
    b = make_button(g_units_screen, "+", unit_threshold_up_cb, 48, 36);
    lv_obj_align(b, LV_ALIGN_TOP_RIGHT, -32, 354);

    b = make_button(g_units_screen, "BACK", settings_screen_cb, 120, 46);
    lv_obj_align(b, LV_ALIGN_BOTTOM_MID, 0, -12);
}

void create_wifi_screen()
{
    g_wifi_screen=require_obj(lv_obj_create(nullptr),"Wi-Fi screen");
    lv_obj_remove_flag(g_wifi_screen,LV_OBJ_FLAG_SCROLLABLE);
    auto *title=lv_label_create(g_wifi_screen);lv_label_set_text(title,"Wi-Fi");lv_obj_align(title,LV_ALIGN_TOP_MID,0,12);
    auto *form=lv_obj_create(g_wifi_screen);lv_obj_set_size(form,460,365);lv_obj_align(form,LV_ALIGN_TOP_MID,0,42);
    lv_obj_set_scroll_dir(form,LV_DIR_VER);lv_obj_set_style_pad_all(form,8,0);
    auto label=[form](const char *text,int x,int y){auto *l=lv_label_create(form);lv_label_set_text(l,text);lv_obj_set_pos(l,x,y);return l;};
    label("Mode",4,12);
    g_wifi_mode=lv_dropdown_create(form);lv_dropdown_set_options(g_wifi_mode,"Station");lv_obj_set_pos(g_wifi_mode,132,0);lv_obj_set_width(g_wifi_mode,280);lv_obj_add_event_cb(g_wifi_mode,wifi_mode_cb,LV_EVENT_VALUE_CHANGED,nullptr);
    label("Enabled",4,64);g_wifi_enabled=lv_switch_create(form);lv_obj_set_pos(g_wifi_enabled,340,56);
    auto field=[form](int y,int max,bool password){
        auto *ta=lv_textarea_create(form);lv_obj_set_size(ta,280,44);lv_obj_set_pos(ta,132,y);
        lv_textarea_set_one_line(ta,true);lv_textarea_set_max_length(ta,max);lv_textarea_set_password_mode(ta,password);
        lv_textarea_set_password_show_time(ta,0);lv_obj_add_event_cb(ta,wifi_textarea_focus_cb,LV_EVENT_FOCUSED,nullptr);return ta;
    };
    label("SSID",4,112);g_wifi_ssid=field(98,32,false);
    label("Password",4,166);g_wifi_password=field(152,64,true);
    g_wifi_show=lv_checkbox_create(form);lv_checkbox_set_text(g_wifi_show,"Show password");lv_obj_set_pos(g_wifi_show,4,206);lv_obj_add_event_cb(g_wifi_show,wifi_show_cb,LV_EVENT_VALUE_CHANGED,nullptr);
    g_wifi_open=lv_checkbox_create(form);lv_checkbox_set_text(g_wifi_open,"Open network");lv_obj_set_pos(g_wifi_open,232,206);
    auto *b=make_button(form,"SCAN NETWORKS",wifi_scan_cb,196,44);lv_obj_set_pos(b,4,246);
    g_wifi_status=lv_label_create(form);lv_obj_set_width(g_wifi_status,410);lv_obj_set_pos(g_wifi_status,4,300);
    b=make_button(g_wifi_screen,"SAVE / CONNECT",wifi_save_cb,190,48);lv_obj_align(b,LV_ALIGN_BOTTOM_LEFT,24,-8);
    b=make_button(g_wifi_screen,"BACK",settings_screen_cb,120,48);lv_obj_align(b,LV_ALIGN_BOTTOM_RIGHT,-24,-8);
    lv_obj_add_event_cb(g_wifi_screen,wifi_mask_cb,LV_EVENT_SCREEN_UNLOADED,nullptr);

    g_wifi_picker=lv_obj_create(nullptr);lv_obj_remove_flag(g_wifi_picker,LV_OBJ_FLAG_SCROLLABLE);
    g_wifi_scan_status=lv_label_create(g_wifi_picker);lv_obj_set_width(g_wifi_scan_status,420);lv_obj_align(g_wifi_scan_status,LV_ALIGN_TOP_MID,0,16);
    g_wifi_scan_list=lv_obj_create(g_wifi_picker);lv_obj_set_size(g_wifi_scan_list,440,320);lv_obj_align(g_wifi_scan_list,LV_ALIGN_TOP_MID,0,66);lv_obj_set_flex_flow(g_wifi_scan_list,LV_FLEX_FLOW_COLUMN);
    b=make_button(g_wifi_picker,"SCAN AGAIN",wifi_scan_again_cb,180,48);lv_obj_align(b,LV_ALIGN_BOTTOM_LEFT,24,-16);
    b=make_button(g_wifi_picker,"BACK",wifi_picker_back_cb,120,48);lv_obj_align(b,LV_ALIGN_BOTTOM_RIGHT,-24,-16);

}
void create_shunts_screen()
{
    g_shunts_screen = require_obj(lv_obj_create(nullptr), "SmartShunts screen");
    lv_obj_remove_flag(g_shunts_screen, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *l = require_obj(lv_label_create(g_shunts_screen), "SmartShunts title");
    lv_label_set_text(l, "VICTRON BLE");
    lv_obj_set_style_text_font(l, &lv_font_montserrat_24, 0);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 22);

    for (size_t i = 0; i < MAX_SMARTSHUNTS; ++i) {
        lv_obj_t *b = make_button(g_shunts_screen, "", shunt_slot_cb, 360, 62, nullptr);
        g_shunt_slot_labels[i] = button_label(b);
        lv_obj_align(b, LV_ALIGN_TOP_MID, 0, 78 + static_cast<int>(i) * 72);
        lv_obj_remove_event_cb(b, shunt_slot_cb);
        lv_obj_add_event_cb(b, shunt_slot_cb, LV_EVENT_CLICKED, reinterpret_cast<void *>(i));
    }

    lv_obj_t *b = make_button(g_shunts_screen, "BACK", settings_screen_cb, 120, 46);
    lv_obj_align(b, LV_ALIGN_BOTTOM_MID, 0, -12);
}
void create_shunt_picker_screen()
{
    g_shunt_picker_screen = lv_obj_create(nullptr);
    lv_obj_remove_flag(g_shunt_picker_screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *l = lv_label_create(g_shunt_picker_screen);
    lv_label_set_text(l, "Select Victron BLE");
    lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 16);

    for (size_t i = 0; i < MAX_DISCOVERED_SMARTSHUNTS; ++i) {
        lv_obj_t *b = make_button(g_shunt_picker_screen, "", shunt_picker_select_cb, 400, 42,
                                  reinterpret_cast<void *>(i));
        g_shunt_picker_buttons[i] = b;
        g_shunt_picker_labels[i] = button_label(b);
        lv_obj_align(b, LV_ALIGN_TOP_MID, 0, 52 + static_cast<int>(i) * 45);
    }

    lv_obj_t *b = make_button(g_shunt_picker_screen, "BACK", shunt_picker_back_cb, 120, 44);
    lv_obj_align(b, LV_ALIGN_BOTTOM_MID, 0, -10);
}
void create_shunt_edit_screen()
{
    g_shunt_edit_screen = require_obj(lv_obj_create(nullptr), "SmartShunt edit screen");
    lv_obj_remove_flag(g_shunt_edit_screen, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *l = require_obj(lv_label_create(g_shunt_edit_screen), "SmartShunt title");
    lv_label_set_text(l, "VICTRON BLE");
    lv_obj_set_style_text_font(l, &lv_font_montserrat_24, 0);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 14);

    lv_obj_t *b = make_button(g_shunt_edit_screen, "SELECT NEARBY", choose_nearby_cb, 200, 44);
    lv_obj_align(b, LV_ALIGN_TOP_MID, 0, 52);

    l = require_obj(lv_label_create(g_shunt_edit_screen), "SmartShunt name label");
    lv_label_set_text(l, "Name");
    lv_obj_align(l, LV_ALIGN_TOP_LEFT, 30, 112);
    g_shunt_name = require_obj(lv_textarea_create(g_shunt_edit_screen), "SmartShunt name field");
    lv_obj_set_style_bg_color(g_shunt_name, ui_card(), 0);
    lv_obj_set_style_text_color(g_shunt_name, ui_text(), 0);
    lv_obj_set_style_border_color(g_shunt_name, ui_border(), 0);
    lv_obj_set_style_radius(g_shunt_name, 8, 0);
    lv_obj_set_size(g_shunt_name, 300, 42);
    lv_textarea_set_one_line(g_shunt_name, true);
    lv_textarea_set_max_length(g_shunt_name, 24);
    lv_obj_align(g_shunt_name, LV_ALIGN_TOP_RIGHT, -30, 100);
    lv_obj_add_event_cb(g_shunt_name, textarea_focus_cb, LV_EVENT_FOCUSED, nullptr);

    l = require_obj(lv_label_create(g_shunt_edit_screen), "SmartShunt key label");
    lv_label_set_text(l, "Key");
    lv_obj_align(l, LV_ALIGN_TOP_LEFT, 30, 167);
    g_shunt_key = require_obj(lv_textarea_create(g_shunt_edit_screen), "SmartShunt key field");
    lv_obj_set_style_bg_color(g_shunt_key, ui_card(), 0);
    lv_obj_set_style_text_color(g_shunt_key, ui_text(), 0);
    lv_obj_set_style_border_color(g_shunt_key, ui_border(), 0);
    lv_obj_set_style_radius(g_shunt_key, 8, 0);
    lv_obj_set_size(g_shunt_key, 360, 42);
    lv_textarea_set_one_line(g_shunt_key, true);
    lv_textarea_set_password_mode(g_shunt_key, false);
    lv_textarea_set_max_length(g_shunt_key, 32);
    lv_obj_align(g_shunt_key, LV_ALIGN_TOP_RIGHT, -20, 155);
    lv_obj_add_event_cb(g_shunt_key, textarea_focus_cb, LV_EVENT_FOCUSED, nullptr);

    l = require_obj(lv_label_create(g_shunt_edit_screen), "NMEA bridge label");
    lv_label_set_text(l, "Shunt to N2K");
    lv_obj_align(l, LV_ALIGN_TOP_LEFT, 30, 220);
    g_shunt_n2k = require_obj(lv_switch_create(g_shunt_edit_screen), "NMEA bridge switch");
    lv_obj_align(g_shunt_n2k, LV_ALIGN_TOP_RIGHT, -45, 207);

    l = require_obj(lv_label_create(g_shunt_edit_screen), "battery instance label");
    lv_label_set_text(l, "Battery instance");
    lv_obj_align(l, LV_ALIGN_TOP_LEFT, 30, 272);
    b = make_button(g_shunt_edit_screen, "-", shunt_instance_down_cb, 48, 38);
    lv_obj_align(b, LV_ALIGN_TOP_RIGHT, -180, 258);
    g_shunt_instance = require_obj(lv_label_create(g_shunt_edit_screen), "battery instance value");
    lv_obj_set_style_text_font(g_shunt_instance, &lv_font_montserrat_20, 0);
    lv_obj_align(g_shunt_instance, LV_ALIGN_TOP_RIGHT, -112, 267);
    b = make_button(g_shunt_edit_screen, "+", shunt_instance_up_cb, 48, 38);
    lv_obj_align(b, LV_ALIGN_TOP_RIGHT, -40, 258);

    b = make_button(g_shunt_edit_screen, "SAVE", shunt_save_cb, 120, 46);
    lv_obj_align(b, LV_ALIGN_BOTTOM_LEFT, 45, -18);
    b = make_button(g_shunt_edit_screen, "BACK", shunts_screen_cb, 120, 46);
    lv_obj_align(b, LV_ALIGN_BOTTOM_RIGHT, -45, -18);


}

} // namespace

void ui_start(const AppSettings &initial_settings)
{
    g_settings = initial_settings;
    if (!g_trip_log.restore(esp_timer_get_time())) ESP_LOGW(TAG, "Could not restore trip log; logging disabled");
    init_shared_styles();
    if(!g_depth_displays.initialize())ESP_LOGW(TAG,"Depth display PSRAM unavailable; using unsmoothed readings with normal stale checks");
    if(void *memory=heap_caps_malloc(sizeof(TileLabels),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)){
        g_tile_labels=new(memory) TileLabels{};g_tile_labels_writable=g_tile_labels->load();
    }
    g_boot_brightness_override=true;
    g_active_page = first_enabled_page();

    create_data_screen();
    require_obj(g_editor_keyboard.create(g_data_screen),"shared editor keyboard");
    create_source_depth_screens();
    create_input_screen();
    create_settings_screen();
    create_page_setup_screen();
    create_field_editor_screen();
    create_wifi_screen();
    g_editor_keyboard.watch_screen(g_depth_screen);
    g_editor_keyboard.watch_screen(g_input_screen);
    g_editor_keyboard.watch_screen(g_field_editor_screen);
    g_editor_keyboard.watch_screen(g_wifi_screen);

    apply_theme();
    sample_graph_pages();
    render_active_page();
    update_page_setup();
    g_boot_screen = require_obj(lv_obj_create(nullptr), "boot screen");
    lv_obj_remove_flag(g_boot_screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(g_boot_screen,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(g_boot_screen,boot_touch_cb,LV_EVENT_ALL,nullptr);
    apply_theme_to(g_boot_screen);
    lv_obj_t *identity = require_obj(lv_label_create(g_boot_screen), "boot firmware identity");
    const esp_app_desc_t *app = esp_app_get_description();
    lv_label_set_text_fmt(identity, "ESP32 N2K TOUCH\nFirmware: %s\nBuilt: %s %s",
                          app->version, app->date, app->time);
    lv_obj_set_width(identity, 440);
    lv_obj_set_style_text_font(identity, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_align(identity, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(identity, LV_ALIGN_TOP_MID, 0, 18);
    lv_obj_t *hints = lv_label_create(g_boot_screen);
    lv_label_set_text(hints, "Swipe left / right: change page\nSwipe down: edit current page\nSwipe up: open Settings");
    lv_obj_set_style_text_font(hints, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_align(hints, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(hints, LV_ALIGN_TOP_MID, 0, 112);
    lv_obj_t *recovery=require_obj(lv_label_create(g_boot_screen),"brightness recovery hint");
    lv_label_set_text(recovery,"TOUCH SCREEN FOR 3 SECONDS\nTO RESTORE BRIGHTNESS");
    lv_obj_set_width(recovery,440);
    lv_obj_set_style_text_font(recovery,&lv_font_montserrat_20,0);
    lv_obj_set_style_text_align(recovery,LV_TEXT_ALIGN_CENTER,0);
    lv_obj_align(recovery,LV_ALIGN_TOP_MID,0,215);
    g_boot_recovery_status=require_obj(lv_label_create(g_boot_screen),"brightness recovery status");
    lv_label_set_text(g_boot_recovery_status,"");lv_obj_set_width(g_boot_recovery_status,440);
    lv_obj_set_style_text_font(g_boot_recovery_status,&lv_font_montserrat_14,0);
    lv_obj_set_style_text_align(g_boot_recovery_status,LV_TEXT_ALIGN_CENTER,0);
    lv_obj_align(g_boot_recovery_status,LV_ALIGN_TOP_MID,0,275);
    g_boot_status = lv_label_create(g_boot_screen); lv_obj_set_width(g_boot_status, 440);
    lv_obj_set_style_text_align(g_boot_status, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(g_boot_status,&lv_font_montserrat_14,0);
    lv_obj_set_height(g_boot_status,100);lv_label_set_long_mode(g_boot_status,LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(g_boot_status, LV_ALIGN_TOP_MID, 0, 335);
    // Decorative labels must not intercept a hold anywhere on the boot screen.
    for(uint32_t i=0;i<lv_obj_get_child_count(g_boot_screen);++i)
        lv_obj_remove_flag(lv_obj_get_child(g_boot_screen,i),LV_OBJ_FLAG_CLICKABLE);
    update_input_status();
    lv_screen_load(g_boot_screen);
    // This callback runs on the LVGL task, retaining display/touch ownership.
    g_boot_recovery.begin(lv_tick_get());
    lv_timer_t *boot_timer = lv_timer_create(boot_timer_cb,50,nullptr);
    if (!boot_timer) std::abort();
    g_refresh_timer = lv_timer_create(refresh_cb, 500, nullptr);
    if (g_refresh_timer == nullptr) {
        ESP_LOGE(TAG, "LVGL allocation failed for refresh timer");
        std::abort();
    }
}

bool ui_is_healthy() {
    const uint32_t now=static_cast<uint32_t>(esp_timer_get_time()/1000);
    return g_ui_refreshes.load()>=5 && now-g_ui_last_refresh_ms.load()<1000;
}

void ui_post_startup_notice(uint32_t flags){g_startup_notices.fetch_or(flags);}
