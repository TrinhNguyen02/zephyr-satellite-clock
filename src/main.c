#include <zephyr/kernel.h>
#include <zephyr/net/wifi_mgmt.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/net_core.h>
#include <zephyr/net/socket.h>
#include <zephyr/net/dns_resolve.h>
#include <zephyr/display/display.h>
#include <lvgl.h>
#include <zephyr/logging/log.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/settings/settings.h>

LOG_MODULE_REGISTER(main);

// Pin definitions from DisplayConfig.h
#define TFT_RST 1
#define TFT_DC 2
#define TFT_CS 3
#define TFT_SCLK 4
#define TFT_MOSI 6
#define BLINK_PIN 8
#define BUZZER_PIN 9
#define BTN_PIN 10

// Display dimensions
#define SCR_W 160
#define SCR_H 80

// Layout constants
#define CLOCK_Y 20
#define CLOCK_HH_X 10
#define CLOCK_MM_X 70
#define CLOCK_SS_X 130
#define TIME_DATE_X 10
#define TIME_DATE_Y 5
#define WDAY_X 90
#define WDAY_Y 60

// Colors
#define COLOR_BLACK 0x0000
#define SOFT_GREEN 0x07E0

// NTP
#define NTP_SERVER "pool.ntp.org"
#define NTP_PORT 123

struct ntp_packet {
    uint8_t li_vn_mode;
    uint8_t stratum;
    uint8_t poll;
    uint8_t precision;
    uint32_t root_delay;
    uint32_t root_dispersion;
    uint32_t ref_id;
    uint32_t ref_timestamp[2];
    uint32_t orig_timestamp[2];
    uint32_t recv_timestamp[2];
    uint32_t trans_timestamp[2];
};

// Button enum
typedef enum {
    BTN_RELEASE,
    BTN_CLICK,
    BTN_DOUBLE,
    BTN_HOLD
} e_button_status;

// Global state
static lv_obj_t *time_label;
static lv_obj_t *date_label;
static lv_obj_t *wday_label;
static struct net_if *wifi_iface;
static uint32_t current_time = 0;
static bool time_synced = false;

// Alarm struct
typedef struct {
    uint8_t hours;
    uint8_t minutes;
    bool enabled;
    bool triggered;
} alarm_info_t;

static alarm_info_t alarm = {7, 0, false, false};

// GPIO
static const struct gpio_dt_spec blink_led = GPIO_DT_SPEC_GET(DT_NODELABEL(blink_led), gpios);
static const struct gpio_dt_spec buzzer = GPIO_DT_SPEC_GET(DT_NODELABEL(buzzer_pin), gpios);
static const struct gpio_dt_spec button = GPIO_DT_SPEC_GET(DT_NODELABEL(btn_pin), gpios);

// Button state
static bool btn_last_status = false;
static uint32_t btn_last_change = 0;
static uint32_t btn_pressed_time = 0;
static bool btn_hold_fired = false;
static int btn_click_count = 0;
static uint32_t btn_last_release = 0;

e_button_status get_button_event(void) {
    bool btn_down_raw = gpio_pin_get_dt(&button);
    uint32_t now = k_uptime_get();

    static uint32_t last_hold_repeat = 0;

    /* Debounce 40ms */
    if (btn_down_raw != btn_last_status && (now - btn_last_change) > 40) {
        btn_last_status = btn_down_raw;
        btn_last_change = now;

        if (btn_last_status) {
            btn_pressed_time = now;
            btn_hold_fired = false;
            last_hold_repeat = now;
        } else {
            if (!btn_hold_fired) {
                btn_click_count++;
                btn_last_release = now;
            } else {
                btn_click_count = 0;
            }
        }
    }

    /* Handle button hold repeat */
    if (btn_last_status && (now - btn_pressed_time > 1500)) {
        if (!btn_hold_fired) {
            btn_hold_fired = true;
            btn_click_count = 0;
            last_hold_repeat = now;
            return BTN_HOLD;
        }

        /* Repeat HOLD event every 20ms */
        if (now - last_hold_repeat > 20) {
            last_hold_repeat = now;
            return BTN_HOLD;
        }
    }

    /* Handle single click */
    if (!btn_last_status && btn_click_count == 1 && (now - btn_last_release > 200)) {
        btn_click_count = 0;
        return BTN_CLICK;
    }

    /* Handle double click */
    else if (!btn_last_status && btn_click_count == 2 && (now - btn_last_release < 400)) {
        btn_click_count = 0;
        return BTN_DOUBLE;
    } else {
        return BTN_RELEASE;
    }
}

void wifi_connect(const char *ssid, const char *psk) {
    // Simplified WiFi connect
    LOG_INF("Connecting to WiFi: %s", ssid);
    // Use wifi_mgmt to connect
}

uint32_t get_ntp_time(void) {
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        LOG_ERR("Failed to create socket");
        return 0;
    }

    struct sockaddr_in server_addr;
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(NTP_PORT);
    inet_pton(AF_INET, "216.239.35.0", &server_addr.sin_addr);

    struct ntp_packet packet = {0};
    packet.li_vn_mode = (0 << 6) | (3 << 3) | 3;

    if (sendto(sock, &packet, sizeof(packet), 0, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) {
        LOG_ERR("Failed to send NTP request");
        close(sock);
        return 0;
    }

    if (recv(sock, &packet, sizeof(packet), 0) < 0) {
        LOG_ERR("Failed to receive NTP response");
        close(sock);
        return 0;
    }

    close(sock);

    uint32_t ntp_time = ntohl(packet.trans_timestamp[0]) - 2208988800UL;
    return ntp_time;
}

void update_display(uint32_t unix_time) {
    struct tm *timeinfo;
    time_t rawtime = unix_time;
    timeinfo = gmtime(&rawtime);

    char time_str[20];
    char date_str[20];
    char wday_str[10];

    strftime(time_str, sizeof(time_str), "%H:%M:%S", timeinfo);
    strftime(date_str, sizeof(date_str), "%d %b %Y", timeinfo);
    strftime(wday_str, sizeof(wday_str), "%A", timeinfo);

    lv_label_set_text(time_label, time_str);
    lv_label_set_text(date_label, date_str);
    lv_label_set_text(wday_label, wday_str);

    lv_task_handler();
}

void check_alarm(uint8_t hours, uint8_t minutes) {
    if (hours == alarm.hours && minutes == alarm.minutes && alarm.enabled && !alarm.triggered) {
        alarm.triggered = true;
        gpio_pin_set_dt(&buzzer, 1);
        LOG_INF("Alarm triggered!");
    }
}

void main(void) {
    LOG_INF("Starting Zephyr Satellite Clock");

    // Init GPIOs
    gpio_pin_configure_dt(&blink_led, GPIO_OUTPUT);
    gpio_pin_configure_dt(&buzzer, GPIO_OUTPUT);
    gpio_pin_configure_dt(&button, GPIO_INPUT);

    // WiFi connect
    wifi_connect("your_ssid", "your_password");
    k_sleep(K_SECONDS(5));

    // Display init
    const struct device *display_dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_display));
    if (!device_is_ready(display_dev)) {
        LOG_ERR("Display device not ready");
        return;
    }

    lv_init();
    lv_disp_drv_t disp_drv;
    lv_disp_drv_init(&disp_drv);
    disp_drv.hor_res = SCR_W;
    disp_drv.ver_res = SCR_H;
    // Add flush callback, etc.

    lv_obj_t *scr = lv_scr_act();
    time_label = lv_label_create(scr);
    lv_obj_set_pos(time_label, CLOCK_HH_X, CLOCK_Y);
    lv_label_set_text(time_label, "00:00:00");

    date_label = lv_label_create(scr);
    lv_obj_set_pos(date_label, TIME_DATE_X, TIME_DATE_Y);
    lv_label_set_text(date_label, "01 Jan 2024");

    wday_label = lv_label_create(scr);
    lv_obj_set_pos(wday_label, WDAY_X, WDAY_Y);
    lv_label_set_text(wday_label, "Monday");

    while (1) {
        e_button_status btn_event = get_button_event();
        if (btn_event == BTN_CLICK) {
            LOG_INF("Button clicked");
            // Handle click, e.g., toggle alarm
        }

        if (!time_synced || (k_uptime_get() % (30 * 60 * 1000)) == 0) {
            current_time = get_ntp_time();
            if (current_time > 0) {
                time_synced = true;
                LOG_INF("Time synced: %u", current_time);
            }
        }

        if (time_synced) {
            current_time++;
            update_display(current_time);

            struct tm *ti = gmtime((time_t *)&current_time);
            check_alarm(ti->tm_hour, ti->tm_min);
        }

        gpio_pin_toggle_dt(&blink_led);
        k_sleep(K_MSEC(100));
    }
}