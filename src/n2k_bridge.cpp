#include "n2k_bridge.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>

#include "N2kMessages.h"
#include "third_party/nmea2000_esp32xx/NMEA2000_esp32xx.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "instrument_data.hpp"
#include "n2k_input.hpp"
#include "n2k_receive_pgns.hpp"
#include "n2k_instruments.hpp"
#include "smartshunt_ble.hpp"

namespace {
constexpr const char *TAG = "n2k_bridge";
// Waveshare ESP32-S3-Touch-LCD-4 hardware routes the onboard CAN transceiver
// directly to CANTX=GPIO6 and CANRX=GPIO0; these are not freely assignable.
// GPIO0 is also an ESP32-S3 strapping pin. The board schematic is authoritative:
// avoid externally forcing CANRX low during reset/boot, because that can affect
// boot-mode sampling. Do not "fix" this by selecting an unrouted GPIO in software.
constexpr gpio_num_t CAN_TX = GPIO_NUM_6;
constexpr gpio_num_t CAN_RX = GPIO_NUM_0;
constexpr TickType_t LOOP_DELAY = pdMS_TO_TICKS(20);
constexpr uint32_t BATTERY_STATUS_PERIOD_MS = 1000;
constexpr uint32_t DC_STATUS_PERIOD_MS = 1500;

SemaphoreHandle_t g_settings_mutex = nullptr;
AppSettings g_settings;
AppSettings g_cached_settings; // N2K-task-owned after start.
tNMEA2000_esp32xx g_nmea2000(CAN_TX, CAN_RX);
bool g_started = false;
// Read and changed only on the N2K task; gateway input never forwards to CAN.
std::atomic<bool> g_wireless_input{false};
bool g_can_open=false; // Set before task creation; never changed by settings.
std::atomic<bool> g_discover_sources{false};
std::atomic<bool> g_can_paused{false};


#include "n2k_settings_snapshot.inc"

uint32_t unique_device_number()
{
    uint8_t mac[6]{};
    if (esp_efuse_mac_get_default(mac) != ESP_OK) return 1;
    const uint32_t folded = (static_cast<uint32_t>(mac[2]) << 24U) |
                            (static_cast<uint32_t>(mac[3]) << 16U) |
                            (static_cast<uint32_t>(mac[4]) << 8U) |
                            static_cast<uint32_t>(mac[5]);
    return folded & 0x1FFFFFU;
}

void handle_nmea_message(const tN2kMsg &msg) { n2k_instruments_receive(msg); }

void handle_wired_message(const tN2kMsg &msg) {
    if (!g_wireless_input) handle_nmea_message(msg);
}

void send_battery_status(const SmartShuntConfig &cfg, const SmartShuntData &data, uint8_t sid)
{
    if (!data.voltage_valid && !data.current_valid && !data.temperature_valid) return;
    tN2kMsg message;
    SetN2kPGN127508(message, cfg.battery_instance,
                    data.voltage_valid ? data.voltage_v : N2kDoubleNA,
                    data.current_valid ? data.current_a : N2kDoubleNA,
                    data.temperature_valid ? static_cast<double>(data.temperature_c) + 273.15 : N2kDoubleNA,
                    sid);
    if (!g_nmea2000.SendMsg(message)) ESP_LOGW(TAG, "Failed to send PGN 127508 for %s", cfg.name.data());
}

void send_dc_status(const SmartShuntConfig &cfg, const SmartShuntData &data, uint8_t sid)
{
    if (!data.soc_valid && !data.time_to_go_valid) return;
    tN2kMsg message;
    const uint8_t soc = data.soc_valid ? static_cast<uint8_t>(std::clamp(std::lround(data.soc_pct), 0L, 100L)) : 0xFF;
    const double time_remaining_s = data.time_to_go_valid ? static_cast<double>(data.time_to_go_min) * 60.0 : N2kDoubleNA;
    SetN2kDCStatus(message, sid, cfg.battery_instance, N2kDCt_Battery, soc, 0xFF,
                   time_remaining_s, N2kDoubleNA, N2kDoubleNA);
    if (!g_nmea2000.SendMsg(message)) ESP_LOGW(TAG, "Failed to send PGN 127506 for %s", cfg.name.data());
}

bool duplicate_instance(const AppSettings &settings, size_t index)
{
    const auto &cfg = settings.smartshunts[index];
    if (!cfg.configured || !cfg.enabled || !cfg.n2k_enabled) return false;
    for (size_t i = 0; i < settings.smartshunts.size(); ++i) {
        if (i == index) continue;
        const auto &other = settings.smartshunts[i];
        if (other.configured && other.enabled && other.n2k_enabled && other.battery_instance == cfg.battery_instance) return true;
    }
    return false;
}

void n2k_task(void *)
{
    std::array<uint32_t, MAX_SMARTSHUNTS> last_battery_ms{};
    std::array<uint32_t, MAX_SMARTSHUNTS> last_dc_ms{};
    std::array<uint8_t, MAX_SMARTSHUNTS> sid{};

    N2kInputConfig previous{};
    const TickType_t started=xTaskGetTickCount();
    bool stack_logged=false;
    TickType_t last_diagnostic=started;
    for (;;) {
        const AppSettings settings = settings_snapshot();
        if (previous.mode != settings.n2k_input.mode || previous.ip != settings.n2k_input.ip || previous.port != settings.n2k_input.port) {
            instrument_data_reset_nmea(); n2k_instruments_reset(); previous = settings.n2k_input;
        }
        g_wireless_input = settings.n2k_input.mode == N2kInputMode::W2kTcp;
        if (!g_wireless_input && g_can_open && !g_can_paused.load()) g_nmea2000.ParseMessages();
        if(g_discover_sources.exchange(false) && !g_wireless_input && !g_can_paused.load()){
            tN2kMsg request;
            SetN2kPGNISORequest(request,255,60928);g_nmea2000.SendMsg(request);
            SetN2kPGNISORequest(request,255,126996);g_nmea2000.SendMsg(request);
        }
        ActisenseMessage received;
        for (unsigned i = 0; i < 64 && n2k_input_receive(received); ++i) {
            if (!g_wireless_input) continue;
            tN2kMsg message;
            message.SetPGN(received.pgn);
            message.Priority = received.priority; message.Source = received.source;
            message.Destination = received.destination; message.DataLen = received.length;
            std::copy_n(received.data.begin(), received.length, message.Data);
            handle_nmea_message(message);
        }
        const uint32_t now_ms = static_cast<uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS);

        for (size_t i = 0; i < settings.smartshunts.size() && !g_can_paused.load(); ++i) {
            const auto &cfg = settings.smartshunts[i];
            if (!cfg.configured || !cfg.enabled || !cfg.n2k_enabled || duplicate_instance(settings, i)) continue;
            const SmartShuntData data = smartshunt_ble_get_data(i);
            if (!data.valid || data.stale || data.record_type != 2) continue;
            if (now_ms - last_battery_ms[i] >= BATTERY_STATUS_PERIOD_MS) {
                last_battery_ms[i] = now_ms; send_battery_status(cfg, data, sid[i]);
            }
            if (now_ms - last_dc_ms[i] >= DC_STATUS_PERIOD_MS) {
                last_dc_ms[i] = now_ms; send_dc_status(cfg, data, sid[i]); sid[i] = sid[i] >= 252 ? 0 : static_cast<uint8_t>(sid[i] + 1);
            }
        }
        if(!stack_logged && xTaskGetTickCount()-started>=pdMS_TO_TICKS(5000)) {
            ESP_LOGI(TAG,"N2K task minimum free stack after startup: %u bytes",
                     static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
            stack_logged=true;
        }
        const TickType_t diagnostic_now=xTaskGetTickCount();
        // Unsigned tick subtraction remains valid across the FreeRTOS tick wrap.
        if (diagnostic_now-last_diagnostic>=pdMS_TO_TICKS(60000)) {
            last_diagnostic=diagnostic_now;
            ESP_LOGI(TAG,"TWAI RX queue dropped frames: %lu",static_cast<unsigned long>(g_nmea2000.RxDropped()));
            ESP_LOGI(TAG,"Runtime N2K task minimum free stack: %u bytes",
                     static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
            ESP_LOGI(TAG,"Runtime heap (bytes): internal free=%u largest=%u minimum=%u; PSRAM free=%u largest=%u minimum=%u",
                     static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                     static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)),
                     static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)),
                     static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
                     static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)),
                     static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM)));
            // Internal-capability totals include regions not usable for byte buffers.
            ESP_LOGI(TAG,"Runtime internal 8-bit heap (bytes): free=%u largest=%u minimum=%u",
                     static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)),
                     static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)),
                     static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)));
        }
        vTaskDelay(LOOP_DELAY);
    }
}
}

bool n2k_bridge_start(const AppSettings &settings)
{
    if (g_started) { n2k_bridge_apply_settings(settings); return true; }
    if (!n2k_instruments_init()) return false;
    g_settings_mutex = xSemaphoreCreateMutex();
    if (g_settings_mutex == nullptr) return false;
    g_settings = settings;
    g_cached_settings = settings;

    g_wireless_input = settings.n2k_input.mode == N2kInputMode::W2kTcp;
    if (g_wireless_input) {
        if (!n2k_input_start(settings.n2k_input)) return false;
        ESP_LOGI(TAG, "NMEA 2000 input active over W2K-1 TCP; CAN/TWAI not initialized");
    } else {
        g_nmea2000.SetDeviceInformation(unique_device_number(), 170, 35, 2046);
        g_nmea2000.SetMode(tNMEA2000::N2km_ListenAndNode, 40);
        g_nmea2000.EnableForward(false);
        g_nmea2000.SetMsgHandler(handle_wired_message);
        g_nmea2000.ExtendReceiveMessages(RECEIVE_PGNS);
        g_nmea2000.SetN2kCANMsgBufSize(20);
        if (!g_nmea2000.Open()) { ESP_LOGE(TAG, "Failed to open NMEA 2000/TWAI interface"); return false; }
        g_can_open=true;
        ESP_LOGI(TAG, "NMEA 2000 node active on TX GPIO6/RX GPIO0; Wi-Fi N2K input not initialized");
    }
    if (xTaskCreatePinnedToCore(n2k_task, "n2k", 6144, nullptr, 5, nullptr, 1) != pdPASS) return false;
    g_started = true;
    return true;
}

void n2k_bridge_apply_settings(const AppSettings &settings)
{
    if (g_wireless_input) n2k_input_apply(settings.n2k_input);
    if (g_settings_mutex != nullptr && xSemaphoreTake(g_settings_mutex, pdMS_TO_TICKS(20)) == pdTRUE) {
        g_settings = settings;
        xSemaphoreGive(g_settings_mutex);
    }
}

void n2k_bridge_request_sources(){g_discover_sources.store(true);}


bool n2k_bridge_pause_can()
{
    if (!g_started || g_wireless_input.load() || !g_can_open) return true;
    g_can_paused = true;
    // Let the N2K task leave ParseMessages()/SendMsg paths before deleting TWAI.
    vTaskDelay(pdMS_TO_TICKS(40));
    if (!g_nmea2000.PauseTransport()) {
        g_can_paused = false;
        return false;
    }
    instrument_data_reset_nmea();
    n2k_instruments_reset();
    return true;
}

bool n2k_bridge_resume_can()
{
    if (!g_started || g_wireless_input.load() || !g_can_open) return true;
    if (!g_nmea2000.ResumeTransport()) return false;
    instrument_data_reset_nmea();
    n2k_instruments_reset();
    g_can_paused = false;
    return true;
}

bool n2k_bridge_can_running()
{
    return g_started && !g_wireless_input.load() && g_can_open &&
           !g_can_paused.load() && g_nmea2000.TransportRunning();
}
