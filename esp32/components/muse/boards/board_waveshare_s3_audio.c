/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*
 * Waveshare ESP32-S3-AUDIO-Board (sold as the "ESP32-S3 AI Smart Speaker"
 * dev board): ES8311 speaker DAC + ES7210 two-mic ADC, a TCA9555 I/O
 * expander (speaker amp enable and three keys), a ring of seven WS2812 LEDs,
 * no screen. The UI draws into PSRAM as on the virtual display, so the full
 * Muse firmware (voice notes, spoken replies, the wake word) runs; with
 * CONFIG_MUSE_MIRROR, tools/muse/mirror.py shows it over the USB cable.
 * Status shows on the LED ring. BOOT and KEY1 are the talk button.
 *
 * Pins from Waveshare's wiki and the ESPHome device config for this board:
 * I2C SDA 11 / SCL 10; I2S MCLK 12, BCLK 13, WS 14, DIN 15 (mics),
 * DOUT 16 (speaker); TCA9555 at 0x20 with P10 the amp enable and P11-P13
 * the keys (active low); LEDs on GPIO38.
 *
 * Battery: the schematic's divider (200K/100K, 3x) reaches GPIO1 (ADC1
 * channel 0) only through a 0 ohm link that ships unfitted, and GPIO1 is
 * also the camera's HREF. Without it the pin reads nothing, the board
 * reports no battery, and the rest works as before (read_power).
 */
#include <math.h>
#include <string.h>
#include "sdkconfig.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "driver/usb_serial_jtag.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "es8311_codec.h"
#include "es7210_adc.h"
#include "esp_check.h"
#include "esp_codec_dev_defaults.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "led_strip.h"

#include "muse_audio.h"
#include "muse_board.h"
#include "muse_link.h"
#include "muse_lipo.h"
#include "muse_mem.h"

static const char *TAG = "board";

#define I2C_SDA GPIO_NUM_11
#define I2C_SCL GPIO_NUM_10

#define I2S_MCLK GPIO_NUM_12
#define I2S_BCLK GPIO_NUM_13
#define I2S_WS GPIO_NUM_14
#define I2S_DIN GPIO_NUM_15    /* from the ES7210 */
#define I2S_DOUT GPIO_NUM_16   /* to the ES8311 */

#define LED_GPIO GPIO_NUM_38
#define LED_COUNT 7

#define BAT_GPIO GPIO_NUM_1
#define BAT_ADC ADC_CHANNEL_0     /* GPIO1 on ADC1 */
#define BAT_DIVIDER 3             /* 200K over 100K */
/* With the internal pull-down on, an unconnected pin reads near 0 V; the
 * divider (67K source) still holds it above this. */
#define BAT_PRESENT_MV 150
#define BAT_MIN_MV 2500           /* under this (at the cell) it isn't a cell */

/* TCA9555: 16 pins in two ports; registers come in pairs (port 0, port 1). */
#define TCA_ADDR 0x20
#define TCA_IN1 0x01
#define TCA_OUT1 0x03
#define TCA_CFG0 0x06
#define TCA_CFG1 0x07
#define TCA_AMP_BIT (1u << 0)    /* P10 (pin 8): speaker amp enable, active high */
#define TCA_KEY1_BIT (1u << 1)   /* P11 (pin 9) */
#define TCA_KEY2_BIT (1u << 2)   /* P12 (pin 10) */
#define TCA_KEY3_BIT (1u << 3)   /* P13 (pin 11) */
#define TCA_KEYS (TCA_KEY1_BIT | TCA_KEY2_BIT | TCA_KEY3_BIT)

/* The UI's canvas in PSRAM: nothing shows it but the cable mirror. */
#define W 240
#define H 240
#define BUF_LINES 40

static i2c_master_bus_handle_t s_i2c;
static i2c_master_dev_handle_t s_tca;
static SemaphoreHandle_t s_tca_lock;
static uint8_t s_out1 = 0xff;   /* amp on from init and kept on (as Waveshare's own configs do) */
static muse_gpio_button_t s_boot;
static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;
static SemaphoreHandle_t s_bat_lock;   /* read_power runs from several tasks */
static led_strip_handle_t s_leds;
static SemaphoreHandle_t s_lv_lock;

static esp_err_t tca_write(uint8_t reg, uint8_t val)
{
    xSemaphoreTake(s_tca_lock, portMAX_DELAY);
    esp_err_t err = i2c_master_transmit(s_tca, (uint8_t[]){ reg, val }, 2, 50);
    xSemaphoreGive(s_tca_lock);
    return err;
}

static esp_err_t tca_read(uint8_t reg, uint8_t *val)
{
    xSemaphoreTake(s_tca_lock, portMAX_DELAY);
    esp_err_t err = i2c_master_transmit_receive(s_tca, &reg, 1, val, 1, 50);
    xSemaphoreGive(s_tca_lock);
    return err;
}

/* Status on the ring: what the screen would say. */
static void led_task(void *arg)
{
    (void)arg;
    for (;;) {
        unsigned r = 0, g = 0, b = 0;
        bool pulse = false, spin = false;
        muse_link_state_t link = muse_link_state();
        muse_mode_t mode = muse_state_mode(NULL);
        if (mode == MUSE_MODE_OFF) {
            /* off */
        } else if (mode == MUSE_MODE_ERROR || link == MUSE_LINK_ERROR) {
            r = 40; pulse = true;
        } else if (link == MUSE_LINK_ONLINE) {
            if (mode == MUSE_MODE_LISTENING) { b = 48; }
            else if (mode == MUSE_MODE_THINKING) { r = 24; b = 36; spin = true; }
            else if (mode == MUSE_MODE_SPEAKING) { g = 40; b = 16; pulse = true; }
            else { g = 6; }   /* idle: a dim green, ready */
        } else if (link == MUSE_LINK_PAIRING || link == MUSE_LINK_CONFIRM || link == MUSE_LINK_CONNECTING) {
            b = 32; pulse = true;
        } else if (link == MUSE_LINK_OFFLINE) {
            r = 32; g = 20; pulse = true;
        } else {
            r = 36; g = 12; pulse = true;
        }
        int64_t now = esp_timer_get_time();
        /* Wrap to one 2*pi*250 ms period first: a float of the raw uptime
         * loses the sub-second steps after a few weeks. */
        float phase = (float)(now % 1570796) / 250000.0f;
        float level = pulse ? 0.15f + 0.85f * (1.0f + sinf(phase)) / 2.0f : 1.0f;
        int lit = (int)((now / 120000) % LED_COUNT);   /* thinking: one LED goes round */
        for (int i = 0; i < LED_COUNT; ++i) {
            float l = spin ? (i == lit ? 1.0f : 0.1f) : level;
            led_strip_set_pixel(s_leds, i, r * l, g * l, b * l);
        }
        led_strip_refresh(s_leds);
        vTaskDelay(pdMS_TO_TICKS(60));
    }
}

/* The battery ADC; on failure read_power just reports no battery. */
static void battery_init(void)
{
    s_bat_lock = xSemaphoreCreateMutex();
    const adc_oneshot_unit_init_cfg_t unit = { .unit_id = ADC_UNIT_1 };
    const adc_oneshot_chan_cfg_t ch = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12 };
    if (adc_oneshot_new_unit(&unit, &s_adc) != ESP_OK || adc_oneshot_config_channel(s_adc, BAT_ADC, &ch) != ESP_OK) {
        ESP_LOGW(TAG, "battery ADC unavailable");
        s_adc = NULL;
        return;
    }
    const adc_cali_curve_fitting_config_t cali = {
        .unit_id = ADC_UNIT_1, .chan = BAT_ADC, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12,
    };
    if (adc_cali_create_scheme_curve_fitting(&cali, &s_cali) != ESP_OK) {
        s_cali = NULL;   /* uncalibrated: raw * 3300 / 4095 */
    }
}

/* The pin's voltage in mV, the average of 8 readings; -1 on error. */
static int battery_pin_mv(void)
{
    int sum = 0;
    for (int i = 0; i < 8; i++) {
        int v;
        if (adc_oneshot_read(s_adc, BAT_ADC, &v) != ESP_OK) return -1;
        sum += v;
    }
    int raw = sum / 8, mv;
    if (!s_cali || adc_cali_raw_to_voltage(s_cali, raw, &mv) != ESP_OK) mv = raw * 3300 / 4095;
    return mv;
}

/*
 * The battery through the divider on GPIO1. A first reading with the pin's
 * pull-down on tells a fitted divider from an open pin (the 0 ohm link
 * isn't fitted at the factory); the second, without it, is the voltage.
 * No charge-state line reaches the chip, and USB is seen only when a
 * computer is on the other end.
 *
 * The percentage reaches Muse (battery_pct) only with
 * CONFIG_MUSE_S3AUDIO_BATTERY_PERCENT: a USB charger without data looks like
 * "on battery", which turns on battery-saving Wi-Fi. Without it the voltage
 * is still reported (battery_mv) for the notification check and >battery.
 */
static esp_err_t read_power(muse_power_t *out)
{
    out->battery_pct = -1;
    out->battery_mv = 0;
    out->charging = false;
    out->usb = usb_serial_jtag_is_connected();
    if (!s_adc || !s_bat_lock) return ESP_OK;
    xSemaphoreTake(s_bat_lock, portMAX_DELAY);
    gpio_pulldown_en(BAT_GPIO);
    int probe = battery_pin_mv();
    gpio_pulldown_dis(BAT_GPIO);
    vTaskDelay(pdMS_TO_TICKS(2));
    int pin = battery_pin_mv();
    xSemaphoreGive(s_bat_lock);
    if (probe < BAT_PRESENT_MV || pin < 0 || pin * BAT_DIVIDER < BAT_MIN_MV) {
        return ESP_OK;   /* no divider fitted, or no cell */
    }
    out->battery_mv = pin * BAT_DIVIDER;
#if CONFIG_MUSE_S3AUDIO_BATTERY_PERCENT
    out->battery_pct = muse_lipo_pct(out->battery_mv);
#endif
    return ESP_OK;
}

static esp_err_t init(void)
{
    s_tca_lock = xSemaphoreCreateMutex();
    s_lv_lock = xSemaphoreCreateRecursiveMutex();
    ESP_RETURN_ON_FALSE(s_tca_lock && s_lv_lock, ESP_ERR_NO_MEM, TAG, "locks");

    const i2c_master_bus_config_t i2c_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = I2C_SDA,
        .scl_io_num = I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&i2c_cfg, &s_i2c), TAG, "i2c");
    const i2c_device_config_t tca_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = TCA_ADDR,
        .scl_speed_hz = 400000,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_i2c, &tca_cfg, &s_tca), TAG, "tca9555");
    /* Port 0 stays as it powers up (all inputs). Port 1: the amp enable is an
     * output, driven high and left on; the rest are inputs (the keys among them). */
    ESP_RETURN_ON_ERROR(tca_write(TCA_OUT1, s_out1), TAG, "tca outputs");
    ESP_RETURN_ON_ERROR(tca_write(TCA_CFG1, (uint8_t)~TCA_AMP_BIT), TAG, "tca config");
    uint8_t out1 = 0, cfg1 = 0;
    esp_err_t rb = tca_read(TCA_OUT1, &out1);
    if (rb == ESP_OK) rb = tca_read(TCA_CFG1, &cfg1);
    if (rb != ESP_OK) {
        ESP_LOGE(TAG, "TCA9555 read-back failed: %s", esp_err_to_name(rb));
    } else {
        ESP_LOGI(TAG, "TCA9555 port 1: out 0x%02x cfg 0x%02x; amp %s", out1, cfg1,
                 (out1 & TCA_AMP_BIT) && !(cfg1 & TCA_AMP_BIT) ? "on" : "NOT on");
    }

    ESP_RETURN_ON_ERROR(muse_gpio_button_init(&s_boot, GPIO_NUM_0), TAG, "boot button");
    /* BOOT is held at flashing time; don't count a held button as a press. */
    s_boot.pressed = gpio_get_level(GPIO_NUM_0) == 0;

    battery_init();

    const led_strip_config_t strip = {
        .strip_gpio_num = LED_GPIO, .max_leds = LED_COUNT, .led_model = LED_MODEL_WS2812,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_RGB,   /* this ring shows GRB idle-green as red */
    };
    const led_strip_rmt_config_t rmt = { .clk_src = RMT_CLK_SRC_DEFAULT, .resolution_hz = 10000000 };
    ESP_RETURN_ON_ERROR(led_strip_new_rmt_device(&strip, &rmt, &s_leds), TAG, "LED ring");
    led_strip_clear(s_leds);
    ESP_RETURN_ON_FALSE(xTaskCreateWithCaps(led_task, "ring", 3072, NULL, 2, NULL, MUSE_BIG_CAPS) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "LED task");
    ESP_LOGI(TAG, "TCA9555 ready; LED ring GPIO38 x%d", LED_COUNT);
    return ESP_OK;
}

/* ---- The screen nobody sees: LVGL draws into PSRAM (board_virtual_display.c) ---- */

static uint32_t tick_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* Nothing to send; with CONFIG_MUSE_MIRROR the mirror copies the area at LV_EVENT_FLUSH_START. */
static void flush(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
    (void)area;
    (void)px;
    lv_display_flush_ready(disp);
}

static void lvgl_task(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTakeRecursive(s_lv_lock, portMAX_DELAY);
        uint32_t ms = lv_timer_handler();
        xSemaphoreGiveRecursive(s_lv_lock);
        ms = ms < 5 ? 5 : ms > 50 ? 50 : ms;
        vTaskDelay(pdMS_TO_TICKS(ms) ? pdMS_TO_TICKS(ms) : 1);
    }
}

static lv_display_t *display_start(lv_indev_t **touch)
{
    size_t bytes = (size_t)W * BUF_LINES * 2;
    void *buf = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
    if (!buf) {
        ESP_LOGE(TAG, "canvas: no memory");
        return NULL;
    }
    lv_init();
    lv_tick_set_cb(tick_ms);
    lv_display_t *disp = lv_display_create(W, H);
    if (!disp) {
        return NULL;
    }
    lv_display_set_buffers(disp, buf, NULL, bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(disp, flush);
    if (xTaskCreatePinnedToCoreWithCaps(lvgl_task, "lvgl", 8192, NULL, MUSE_UI_PRIORITY, NULL, MUSE_UI_CORE,
                                        MUSE_BIG_CAPS) != pdPASS) {
        return NULL;
    }
    *touch = NULL;
    return disp;
}

static bool display_lock(int timeout_ms)
{
    return xSemaphoreTakeRecursive(s_lv_lock, timeout_ms < 0 ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

static void display_unlock(void)
{
    xSemaphoreGiveRecursive(s_lv_lock);
}

static void set_brightness(int pct)
{
    (void)pct;   /* no panel; the ring keeps its own levels */
}

/* ---- Audio ---- */

/* The amp stays on (set in init): switching it with the codecs left replies
 * silent on the first board tested. Only make sure it is still on. */
static void audio_power(bool on)
{
    if (!on || (s_out1 & TCA_AMP_BIT)) {
        return;
    }
    esp_err_t err = tca_write(TCA_OUT1, s_out1 | TCA_AMP_BIT);
    if (err == ESP_OK) {
        s_out1 |= TCA_AMP_BIT;
    } else {
        ESP_LOGE(TAG, "amp on: TCA9555 write failed: %s", esp_err_to_name(err));
    }
}

/*
 * ES8311 @ 0x18 (speaker) + ES7210 @ 0x40 (two mics) on I2S1, as on the
 * Waveshare 1.85C (board_waveshare_s3_185c.c) with this board's pins.
 * audio_codec_new_i2c_ctrl takes the 8-bit shifted addresses
 * (ES8311_CODEC_DEFAULT_ADDR, ES7210_CODEC_DEFAULT_ADDR).
 */
static esp_err_t audio_init(esp_codec_dev_handle_t *spk, esp_codec_dev_handle_t *mic)
{
    i2s_chan_handle_t tx, rx;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &tx, &rx), TAG, "i2s chan");
    const i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(MUSE_AUDIO_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_MCLK,
            .bclk = I2S_BCLK,
            .ws = I2S_WS,
            .dout = I2S_DOUT,
            .din = I2S_DIN,
        },
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(tx, &std_cfg), TAG, "i2s tx");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(rx, &std_cfg), TAG, "i2s rx");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(tx), TAG, "i2s tx on");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(rx), TAG, "i2s rx on");

    const audio_codec_data_if_t *spk_data = audio_codec_new_i2s_data(&(audio_codec_i2s_cfg_t){
        .port = I2S_NUM_1, .rx_handle = NULL, .tx_handle = tx });
    ESP_RETURN_ON_FALSE(spk_data, ESP_ERR_NO_MEM, TAG, "spk data if");
    const audio_codec_ctrl_if_t *spk_ctrl = audio_codec_new_i2c_ctrl(&(audio_codec_i2c_cfg_t){
        .port = I2C_NUM_0, .addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = s_i2c });
    const audio_codec_gpio_if_t *spk_gpio = audio_codec_new_gpio();
    ESP_RETURN_ON_FALSE(spk_ctrl && spk_gpio, ESP_ERR_NO_MEM, TAG, "spk ctrl");
    const audio_codec_if_t *spk_codec = es8311_codec_new(&(es8311_codec_cfg_t){
        .ctrl_if = spk_ctrl,
        .gpio_if = spk_gpio,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = -1,   /* the amp is on the TCA9555: audio_power */
        .use_mclk = false,
    });
    ESP_RETURN_ON_FALSE(spk_codec, ESP_FAIL, TAG, "ES8311 not responding");
    *spk = esp_codec_dev_new(&(esp_codec_dev_cfg_t){
        .dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = spk_codec, .data_if = spk_data });
    ESP_RETURN_ON_FALSE(*spk, ESP_FAIL, TAG, "spk dev");

    const audio_codec_data_if_t *mic_data = audio_codec_new_i2s_data(&(audio_codec_i2s_cfg_t){
        .port = I2S_NUM_1, .rx_handle = rx, .tx_handle = NULL });
    ESP_RETURN_ON_FALSE(mic_data, ESP_ERR_NO_MEM, TAG, "mic data if");
    const audio_codec_ctrl_if_t *mic_ctrl = audio_codec_new_i2c_ctrl(&(audio_codec_i2c_cfg_t){
        .port = I2C_NUM_0, .addr = ES7210_CODEC_DEFAULT_ADDR, .bus_handle = s_i2c });
    ESP_RETURN_ON_FALSE(mic_ctrl, ESP_ERR_NO_MEM, TAG, "mic ctrl");
    const audio_codec_if_t *mic_codec = es7210_codec_new(&(es7210_codec_cfg_t){
        .ctrl_if = mic_ctrl,
        .mic_selected = ES7210_SEL_MIC1 | ES7210_SEL_MIC2,
    });
    ESP_RETURN_ON_FALSE(mic_codec, ESP_FAIL, TAG, "ES7210 not responding");
    *mic = esp_codec_dev_new(&(esp_codec_dev_cfg_t){
        .dev_type = ESP_CODEC_DEV_TYPE_IN, .codec_if = mic_codec, .data_if = mic_data });
    ESP_RETURN_ON_FALSE(*mic, ESP_FAIL, TAG, "mic dev");

    ESP_LOGI(TAG, "audio: ES8311 (spk) + ES7210 (mics) on I2S1");
    return ESP_OK;
}

/* ---- Keys ---- */

/* The expander's keys, debounced: three equal reads in a row (30 ms). */
static uint8_t keys_down(void)
{
    static uint8_t stable, last, same;
    uint8_t in;
    if (tca_read(TCA_IN1, &in) != ESP_OK) {
        return stable;
    }
    uint8_t down = (uint8_t)(~in & TCA_KEYS);   /* active low */
    if (down == last) {
        if (same < 3 && ++same == 3) {
            stable = down;
        }
    } else {
        last = down;
        same = 0;
    }
    return stable;
}

static unsigned poll_buttons(void)
{
    unsigned ev = 0;
    static bool boot_down, key1_down, talking, aux_down;
    unsigned boot = muse_gpio_button_poll(&s_boot);
    if (boot & MUSE_BTN_TALK_PRESS) boot_down = true;
    if (boot & MUSE_BTN_TALK_RELEASE) boot_down = false;
    uint8_t keys = keys_down();
    key1_down = keys & TCA_KEY1_BIT;
    /* BOOT and KEY1 are one talk button: down while either is. */
    bool talk = boot_down || key1_down;
    if (talk != talking) {
        ev |= talk ? MUSE_BTN_TALK_PRESS : MUSE_BTN_TALK_RELEASE;
        talking = talk;
    }
    bool aux = keys & TCA_KEY2_BIT;
    if (aux != aux_down) {
        ev |= aux ? MUSE_BTN_AUX_PRESS : MUSE_BTN_AUX_RELEASE;
        aux_down = aux;
    }
    return ev;
}

/* The SAFE key (muse_board_t.safe_key): BOOT (GPIO0), read raw. */
static bool safe_key(void)
{
    return muse_gpio_safe_key(GPIO_NUM_0, true);
}

static const muse_board_t s_board = {
    .name = "Waveshare ESP32-S3-AUDIO-Board",
    .width = W,
    .height = H,
    .round = false,
    .touch = false,
    .diagonal_in = 1.3f,
    .talk_button = "BOOT",
    .aux_button = "KEY2",
    .frame_ms = 40,
    .init = init,
    .display_start = display_start,
    .display_lock = display_lock,
    .display_unlock = display_unlock,
    .set_brightness = set_brightness,
    .audio_init = audio_init,
    .audio_power = audio_power,
    .mic_slot = 0,   /* MIC1 */
    .set_mic_gain = NULL,   /* default: esp_codec_dev_set_in_gain */
    .poll_buttons = poll_buttons,
    .safe_key = safe_key,
    .read_power = read_power,
};

/* Home Link's app_main starts Muse with this board (main/main.c). */
const muse_board_t *muse_board_get(void)
{
    return &s_board;
}
