#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/gpio.h"
#include "esp_timer.h"

// Обери режим (номер завдання):
// 1 — без debounce
// 2 — time-based debounce (50 мс)
// 3 — state-based debounce (перевірка рівня)
// 4 — polling + машина станів (без переривань)
#define MODE        4

#define BUTTON_PIN  GPIO_NUM_4

static QueueHandle_t queue;
static int count = 0;

// ISR: тільки запам'ятовує час і віддає подію в чергу
static void IRAM_ATTR button_isr(void *arg)
{
    int64_t now = esp_timer_get_time();
    xQueueSendFromISR(queue, &now, NULL);
}

// Завдання 1: кожне переривання = подія
static void mode_raw(void)
{
    int64_t t;
    while (1) {
        xQueueReceive(queue, &t, portMAX_DELAY);
        count++;
        printf("IRQ #%d\n", count);
    }
}

// Завдання 2: ігноруємо події ближче 50 мс до попередньої прийнятої
static void mode_time(void)
{
    int64_t t, last = -50000;
    while (1) {
        xQueueReceive(queue, &t, portMAX_DELAY);
        if (t - last >= 50000) {
            last = t;
            count++;
            printf("Натискання #%d\n", count);
        }
    }
}

// Завдання 3: ISR лише сигналізує, тут перевіряємо, чи кнопка досі натиснута
static void mode_state(void)
{
    int64_t t;
    while (1) {
        xQueueReceive(queue, &t, portMAX_DELAY);
        vTaskDelay(pdMS_TO_TICKS(20));                 // чекаємо, поки брязкіт стихне

        if (gpio_get_level(BUTTON_PIN) == 0) {         // досі натиснута -> справжнє натискання
            count++;
            printf("Натискання #%d\n", count);

            while (gpio_get_level(BUTTON_PIN) == 0)    // чекаємо відпускання
                vTaskDelay(pdMS_TO_TICKS(10));
            vTaskDelay(pdMS_TO_TICKS(30));             // перечікуємо брязкіт відпускання
        }
        xQueueReset(queue);                            // викидаємо всі зайві події
    }
}

// Завдання 4: без переривань, опитування кожні 5 мс
// Стани: ВІДПУЩЕНА (1) / НАТИСНУТА (0). Перехід лише після 4 однакових читань (20 мс)
static void mode_poll(void)
{
    int state = 1;
    int same = 0;
    while (1) {
        int level = gpio_get_level(BUTTON_PIN);
        if (level != state) {
            if (++same >= 4) {
                state = level;
                same = 0;
                if (state == 0) {
                    count++;
                    printf("Натискання #%d\n", count);
                }
            }
        } else {
            same = 0;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

void app_main(void)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << BUTTON_PIN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,             // зовнішній 10k
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = (MODE == 4) ? GPIO_INTR_DISABLE : GPIO_INTR_NEGEDGE,
    };
    gpio_config(&io);

    printf("Режим %d. Натисни кнопку 20 разів.\n", MODE);

    if (MODE == 4) {
        mode_poll();
        return;
    }

    queue = xQueueCreate(64, sizeof(int64_t));
    gpio_install_isr_service(0);
    gpio_isr_handler_add(BUTTON_PIN, button_isr, NULL);

    if (MODE == 1) mode_raw();
    else if (MODE == 2) mode_time();
    else mode_state();
}