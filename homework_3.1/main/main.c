/*
 * Нічник з фоторезистором — ESP32-S3, ESP-IDF
 *
 * LDR у подільнику напруги -> ADC1 (oneshot) -> Simple Moving Average ->
 * два пороги (гістерезис) -> світлодіод.
 *   стало темно  (U < DARK_MV)  -> LED вмикається
 *   стало світло (U > LIGHT_MV) -> LED вимикається
 *   між порогами                -> стан не змінюється (без мерехтіння)
 *
 * Підключення:
 *   3V3 -> LDR -> GPIO1 (ADC1_CH0) -> 10 кОм -> GND
 *     (більше світла -> менший опір LDR -> вища напруга на GPIO1)
 *   GPIO4 -> 220 Ом -> LED -> GND
 */

#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_log.h"

#define LDR_ADC_UNIT     ADC_UNIT_1
#define LDR_ADC_CHANNEL  ADC_CHANNEL_0       /* GPIO1 на ESP32-S3 */
#define LDR_ADC_ATTEN    ADC_ATTEN_DB_12     /* діапазон ~0..3.1 В */
#define PIN_LED          GPIO_NUM_4

#define SAMPLE_PERIOD_MS 50                  /* 20 вимірювань на секунду */
#define SMA_WINDOW       20                  /* усереднення за ~1 с */

/* Пороги гістерезису, мВ. DARK_MV < LIGHT_MV, різниця — «мертва зона». */
#define DARK_MV          1000                /* нижче — темно, LED ON  */
#define LIGHT_MV         1400                /* вище — світло, LED OFF */

#define LOG_EVERY_N      10                  /* лог раз на 0.5 с */

static const char *TAG = "ldr";

/* ---------- Simple Moving Average (кільцевий буфер + поточна сума) ---------- */

typedef struct {
    int buf[SMA_WINDOW];
    int idx;
    int count;      /* скільки значень уже є (до заповнення вікна) */
    long sum;
} sma_t;

static int sma_add(sma_t *f, int x)
{
    if (f->count == SMA_WINDOW) {
        f->sum -= f->buf[f->idx];            /* викидаємо найстаріше */
    } else {
        f->count++;
    }
    f->buf[f->idx] = x;
    f->sum += x;
    f->idx = (f->idx + 1) % SMA_WINDOW;
    return (int)(f->sum / f->count);
}

static bool sma_full(const sma_t *f)
{
    return f->count == SMA_WINDOW;
}

/* ---------- ADC ---------- */

static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;
static bool s_cali_ok;

static void adc_init(void)
{
    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id = LDR_ADC_UNIT,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit_cfg, &s_adc));

    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten = LDR_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,    /* 12 біт: 0..4095 */
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(s_adc, LDR_ADC_CHANNEL, &chan_cfg));

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t cali_cfg = {
        .unit_id = LDR_ADC_UNIT,
        .chan = LDR_ADC_CHANNEL,
        .atten = LDR_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    s_cali_ok = adc_cali_create_scheme_curve_fitting(&cali_cfg, &s_cali) == ESP_OK;
#endif
    if (!s_cali_ok) {
        ESP_LOGW(TAG, "Калібрування ADC недоступне, використовую наближене перетворення");
    }
}

static int raw_to_mv(int raw)
{
    int mv;
    if (s_cali_ok && adc_cali_raw_to_voltage(s_cali, raw, &mv) == ESP_OK) {
        return mv;
    }
    return raw * 3100 / 4095;                /* грубо, без калібрування */
}

/* ---------- LED ---------- */

static void led_init(void)
{
    gpio_config_t out = {
        .pin_bit_mask = 1ULL << PIN_LED,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&out));
    gpio_set_level(PIN_LED, 0);
}

void app_main(void)
{
    _Static_assert(DARK_MV < LIGHT_MV, "DARK_MV має бути меншим за LIGHT_MV");

    led_init();
    adc_init();

    sma_t filter = {0};
    bool led_on = false;
    unsigned tick = 0;

    ESP_LOGI(TAG, "Старт: SMA=%d, пороги %d / %d мВ", SMA_WINDOW, DARK_MV, LIGHT_MV);

    while (1) {
        int raw;
        if (adc_oneshot_read(s_adc, LDR_ADC_CHANNEL, &raw) == ESP_OK) {
            int avg_raw = sma_add(&filter, raw);
            int avg_mv = raw_to_mv(avg_raw);

            /* Рішення приймаємо лише після заповнення вікна фільтра */
            if (sma_full(&filter)) {
                if (!led_on && avg_mv < DARK_MV) {
                    led_on = true;
                    gpio_set_level(PIN_LED, 1);
                    ESP_LOGI(TAG, "Темно (%d мВ) -> LED ON", avg_mv);
                } else if (led_on && avg_mv > LIGHT_MV) {
                    led_on = false;
                    gpio_set_level(PIN_LED, 0);
                    ESP_LOGI(TAG, "Світло (%d мВ) -> LED OFF", avg_mv);
                }
            }

            if (++tick % LOG_EVERY_N == 0) {
                ESP_LOGI(TAG, "raw=%4d  sma=%4d  %4d мВ  LED=%s",
                         raw, avg_raw, avg_mv, led_on ? "ON" : "OFF");
            }
        } else {
            ESP_LOGW(TAG, "Помилка зчитування ADC");
        }

        vTaskDelay(pdMS_TO_TICKS(SAMPLE_PERIOD_MS));
    }
}
