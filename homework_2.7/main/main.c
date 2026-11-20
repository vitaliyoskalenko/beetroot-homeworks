/*
 * Світлофор за ПДР України — ESP32-S3, ESP-IDF
 *
 * Звичайний цикл:
 *   ЗЕЛЕНИЙ -> ЗЕЛЕНИЙ МИГОТЛИВИЙ -> ЖОВТИЙ -> ЧЕРВОНИЙ -> ЧЕРВОНИЙ+ЖОВТИЙ -> ЗЕЛЕНИЙ ...
 * Особливий режим (кнопка):
 *   ЖОВТИЙ МИГОТЛИВИЙ — нерегульоване перехрестя
 *
 * Підключення:
 *   GPIO4 -> 220 Ом -> червоний LED -> GND
 *   GPIO5 -> 220 Ом -> жовтий LED   -> GND
 *   GPIO6 -> 220 Ом -> зелений LED  -> GND
 *   GPIO7 -> кнопка -> GND (внутрішній pull-up)
 */

#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"

#define PIN_RED     GPIO_NUM_4
#define PIN_YELLOW  GPIO_NUM_5
#define PIN_GREEN   GPIO_NUM_6
#define PIN_BUTTON  GPIO_NUM_7

/* Тривалості, мс */
#define T_GREEN         10000
#define T_GREEN_BLINK    3000   /* 3 спалахи з частотою 1 Гц */
#define T_YELLOW         3000
#define T_RED           10000
#define T_RED_YELLOW     2000
#define T_BLINK_HALF      500   /* півперіод миготіння */

static const char *TAG = "traffic";

typedef enum {
    ST_GREEN,
    ST_GREEN_BLINK,
    ST_YELLOW,
    ST_RED,
    ST_RED_YELLOW,
    ST_YELLOW_BLINK,
} state_t;

static const char *STATE_NAMES[] = {
    "ЗЕЛЕНИЙ", "ЗЕЛЕНИЙ МИГОТЛИВИЙ", "ЖОВТИЙ",
    "ЧЕРВОНИЙ", "ЧЕРВОНИЙ + ЖОВТИЙ", "ЖОВТИЙ МИГОТЛИВИЙ",
};

static volatile bool s_blink_mode = false;   /* перемикається кнопкою */

static void lights(bool r, bool y, bool g)
{
    gpio_set_level(PIN_RED, r);
    gpio_set_level(PIN_YELLOW, y);
    gpio_set_level(PIN_GREEN, g);
}

/* Чекає ms мілісекунд. Повертає false, якщо за цей час змінився режим. */
static bool wait_ms(uint32_t ms, bool mode)
{
    while (ms > 0) {
        if (s_blink_mode != mode) return false;
        vTaskDelay(pdMS_TO_TICKS(10));
        ms = (ms > 10) ? ms - 10 : 0;
    }
    return true;
}

/* Миготить одним кольором total мс */
static bool blink(gpio_num_t pin, uint32_t total, bool mode)
{
    for (uint32_t t = 0; t < total; t += 2 * T_BLINK_HALF) {
        lights(false, false, false);
        gpio_set_level(pin, 1);
        if (!wait_ms(T_BLINK_HALF, mode)) return false;
        gpio_set_level(pin, 0);
        if (!wait_ms(T_BLINK_HALF, mode)) return false;
    }
    return true;
}

static void button_task(void *arg)
{
    int last = 1;
    while (1) {
        int lvl = gpio_get_level(PIN_BUTTON);
        if (last == 1 && lvl == 0) {                 /* натиснули */
            vTaskDelay(pdMS_TO_TICKS(30));           /* антидребезг */
            if (gpio_get_level(PIN_BUTTON) == 0) {
                s_blink_mode = !s_blink_mode;
                ESP_LOGI(TAG, "Режим: %s",
                         s_blink_mode ? "жовтий миготливий" : "звичайний");
            }
        }
        last = lvl;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

static void gpio_init_all(void)
{
    gpio_config_t out = {
        .pin_bit_mask = (1ULL << PIN_RED) | (1ULL << PIN_YELLOW) | (1ULL << PIN_GREEN),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&out);

    gpio_config_t in = {
        .pin_bit_mask = 1ULL << PIN_BUTTON,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&in);

    lights(false, false, false);
}

void app_main(void)
{
    gpio_init_all();
    xTaskCreate(button_task, "button", 2048, NULL, 5, NULL);

    state_t st = ST_GREEN;
    int prev = -1;

    while (1) {
        bool mode = s_blink_mode;

        if (mode) {
            st = ST_YELLOW_BLINK;
        } else if (st == ST_YELLOW_BLINK) {
            st = ST_YELLOW;          /* вихід із нічного режиму: жовтий -> червоний */
        }

        if ((int)st != prev) {
            ESP_LOGI(TAG, "-> %s", STATE_NAMES[st]);
            prev = st;
        }

        switch (st) {
        case ST_GREEN:
            lights(false, false, true);
            if (wait_ms(T_GREEN, mode)) st = ST_GREEN_BLINK;
            break;

        case ST_GREEN_BLINK:
            if (blink(PIN_GREEN, T_GREEN_BLINK, mode)) st = ST_YELLOW;
            break;

        case ST_YELLOW:
            lights(false, true, false);
            if (wait_ms(T_YELLOW, mode)) st = ST_RED;
            break;

        case ST_RED:
            lights(true, false, false);
            if (wait_ms(T_RED, mode)) st = ST_RED_YELLOW;
            break;

        case ST_RED_YELLOW:
            lights(true, true, false);
            if (wait_ms(T_RED_YELLOW, mode)) st = ST_GREEN;
            break;

        case ST_YELLOW_BLINK:
            blink(PIN_YELLOW, 2 * T_BLINK_HALF, mode);   /* один період, далі знову перевірка режиму */
            break;
        }
    }
}