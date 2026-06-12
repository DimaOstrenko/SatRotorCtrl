/*
 * SatRotorCtrl - Satellite Rotor Controller
 * Target: Raspberry Pi Pico 2 W (RP2350)
 *
 * Step 2: Mongoose web server + WiFi (lazy init)
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include "pico/stdlib.h"
#include "hardware/sync.h"
#include "hardware/uart.h"
#include "hardware/watchdog.h"
#include "wifi_config.h"
#include "rotor.h"
#include "web_server.h"

/* cyw43_delay_ms/us — override the default async-context-semaphore-based wait.
 *
 * The threadsafe_background async context posts its work semaphore whenever the
 * CYW43 GPIO IRQ fires (WL_HOST_WAKE goes HIGH during chip power-up).
 * The default cyw43_delay_ms() uses sem_acquire_block_until() on that semaphore,
 * so the 250 ms pause inside cyw43_spi_reset() can return early — the SPI test
 * pattern is then read before the chip is ready.
 *
 * busy_wait_us_32() is a plain timer-read spin loop; it cannot be short-circuited
 * by IRQs and is safe from any execution context.                                 */
void __wrap_cyw43_delay_ms(uint32_t ms) { busy_wait_us_32(ms * 1000u); }
void __wrap_cyw43_delay_us(uint32_t us) { busy_wait_us_32(us); }

/* cyw43_spi_init — make idempotent.
 *
 * cyw43_ll_bus_init() (called by cyw43_ensure_up()) calls cyw43_spi_init() but
 * does NOT call cyw43_spi_deinit() when the test-pattern check fails.  This
 * leaves bus_data set.  The second call to cyw43_ensure_up() (from
 * cyw43_wifi_join()) then hits the assert(!self->bus_data) in cyw43_spi_init().
 *
 * This wrapper calls cyw43_spi_deinit() first (no-op when bus_data is NULL),
 * making cyw43_spi_init() safe to call multiple times.  The second attempt also
 * gives cyw43_spi_reset() another chance to fully power-cycle the chip.          */
struct _cyw43_int_t;
typedef struct _cyw43_int_t cyw43_int_t;
extern int  __real_cyw43_spi_init(cyw43_int_t *self);
extern void cyw43_spi_deinit(cyw43_int_t *self);

static int s_spi_init_attempt = 0;
int __wrap_cyw43_spi_init(cyw43_int_t *self) {
    s_spi_init_attempt++;
    if (s_spi_init_attempt > 1)
        printf("[CYW43] spi_init attempt %d — cleaning up previous state\r\n",
               s_spi_init_attempt);
    cyw43_spi_deinit(self);
    return __real_cyw43_spi_init(self);
}

/* Wrap read_reg_u32_swap to show what the CYW43 actually returns for the
 * test-pattern register (SPI_READ_TEST_REGISTER = 0x14, expected 0xFEEDBEAD).
 * This tells us whether SPI communication works at all.                      */
extern uint32_t __real_read_reg_u32_swap(cyw43_int_t *self, uint32_t fn, uint32_t reg);
uint32_t __wrap_read_reg_u32_swap(cyw43_int_t *self, uint32_t fn, uint32_t reg) {
    uint32_t val = __real_read_reg_u32_swap(self, fn, reg);
    if (reg == 0x14u)   /* SPI_READ_TEST_REGISTER */
        printf("[SPI] test reg -> 0x%08lx (want 0xFEEDBEAD)\r\n", (unsigned long)val);
    return val;
}

/* cyw43_arch_init — call the real init exactly once and cache the result.
 *
 * Mongoose's pico-w driver retries initialization from mg_mgr_poll() after a
 * failure, calling cyw43_arch_init() again.  cyw43_arch_init() has no
 * idempotency guard: the second call re-runs cyw43_irq_init(), which hits
 * assert(!(raw_irq_mask & gpio_mask)) because the GPIO IRQ handler is still
 * registered from the first call.                                            */
extern int __real_cyw43_arch_init(void);
static bool s_arch_init_called = false;
static int  s_arch_init_result = 0;
int __wrap_cyw43_arch_init(void) {
    if (s_arch_init_called) return s_arch_init_result;
    s_arch_init_called = true;
    s_arch_init_result = __real_cyw43_arch_init();
    return s_arch_init_result;
}

/* -------------------------------------------------------------------------
 * Configuration
 * ---------------------------------------------------------------------- */
#define VERSION_STR         "0.2.0"
#define WATCHDOG_MS         8000
#define TERMINAL_BUF_SIZE   128

/* -------------------------------------------------------------------------
 * Rotor state
 * ---------------------------------------------------------------------- */
static RotorState rotor = {0.0f, 0.0f, 0.0f, 0.0f, false};

/* -------------------------------------------------------------------------
 * WiFi / web server lazy-init flag
 * ---------------------------------------------------------------------- */
static bool s_wifi_started = false;

/* -------------------------------------------------------------------------
 * USB terminal
 * ---------------------------------------------------------------------- */
static char rx_buf[TERMINAL_BUF_SIZE];
static int  rx_pos    = 0;
static bool line_ready = false;

static void terminal_print_prompt(void)
{
    printf("\r\n> ");
}

static void terminal_feed_char(char c)
{
    if (c == '\r' || c == '\n') {
        rx_buf[rx_pos] = '\0';
        line_ready = true;
        printf("\r\n");
    } else if ((c == '\b' || c == 0x7f) && rx_pos > 0) {
        rx_pos--;
        printf("\b \b");
    } else if (rx_pos < TERMINAL_BUF_SIZE - 1 && isprint((unsigned char)c)) {
        rx_buf[rx_pos++] = c;
        putchar(c);
    }
}

static bool terminal_poll(void)
{
    int c;
    while ((c = getchar_timeout_us(0)) != PICO_ERROR_TIMEOUT) {
        terminal_feed_char((char)c);
        if (line_ready)
            return true;
    }
    return line_ready;
}

/* -------------------------------------------------------------------------
 * Command handlers
 * ---------------------------------------------------------------------- */
static void cmd_help(void)
{
    printf("Commands:\r\n"
           "  help             - this message\r\n"
           "  version          - firmware version\r\n"
           "  status           - rotor status\r\n"
           "  move <az> <el>   - set target position\r\n"
           "  stop             - stop movement\r\n"
           "  park             - move to az=0 el=0\r\n"
           "  wifi             - show WiFi status\r\n"
           "  wifi start       - connect to WiFi + start web server\r\n"
           "  boardtest        - check if this board is a Pico W\r\n"
           "  esp [AT-cmd]     - send AT command to ESP8285 (default: AT)\r\n"
           "  reboot           - software reboot\r\n");
}

static void cmd_version(void)
{
    printf("SatRotorCtrl v%s  (RP2350 Pico 2 W)\r\n", VERSION_STR);
}

static void cmd_status(void)
{
    printf("AZ: %.1f  EL: %.1f  Target: %.1f/%.1f  %s\r\n",
           rotor.az_current, rotor.el_current,
           rotor.az_target,  rotor.el_target,
           rotor.moving ? "[MOVING]" : "[IDLE]");
}

static void cmd_move(const char *args)
{
    float az, el;
    if (sscanf(args, "%f %f", &az, &el) != 2) {
        printf("Usage: move <az> <el>\r\n");
        return;
    }
    if (az < 0.0f || az > 360.0f || el < 0.0f || el > 90.0f) {
        printf("Error: AZ 0-360, EL 0-90\r\n");
        return;
    }
    rotor.az_target = az;
    rotor.el_target = el;
    rotor.moving    = true;
    printf("Moving to AZ=%.1f EL=%.1f\r\n", az, el);
}

static void cmd_stop(void)
{
    rotor.moving = false;
    printf("Stopped at AZ=%.1f EL=%.1f\r\n", rotor.az_current, rotor.el_current);
}

static void cmd_park(void)
{
    rotor.az_target = 0.0f;
    rotor.el_target = 0.0f;
    rotor.moving    = true;
    printf("Parking...\r\n");
}

/* -------------------------------------------------------------------------
 * ESP8285 AT bridge
 *
 * This board is an RP2040 "Pico W" clone: WiFi is an ESP8285 running
 * Espressif AT firmware, wired to UART0 (GP0 = TX to ESP, GP1 = RX from
 * ESP) at 115200 baud — NOT a CYW43 on SPI.
 *
 * 'esp [command]' sends one AT command and prints the reply, e.g.:
 *    esp              -> sends "AT"      (expect: OK)
 *    esp AT+GMR       -> firmware version
 *    esp baud 9600    -> re-open the UART at a different baud rate
 * ---------------------------------------------------------------------- */
#define ESP_UART    uart0
#define ESP_TX_PIN  0
#define ESP_RX_PIN  1
#define ESP_BAUD    115200

static bool s_esp_uart_up = false;

static void esp_uart_open(uint32_t baud)
{
    uart_init(ESP_UART, baud);
    gpio_set_function(ESP_TX_PIN, GPIO_FUNC_UART);
    gpio_set_function(ESP_RX_PIN, GPIO_FUNC_UART);
    s_esp_uart_up = true;
}

static void cmd_esp(const char *args)
{
    if (strncmp(args, "baud ", 5) == 0) {
        uint32_t baud = (uint32_t)atoi(args + 5);
        if (baud < 300 || baud > 2000000) {
            printf("Usage: esp baud <300..2000000>\r\n");
            return;
        }
        esp_uart_open(baud);
        printf("[ESP] UART0 reopened at %lu baud\r\n", (unsigned long)baud);
        return;
    }

    if (!s_esp_uart_up) esp_uart_open(ESP_BAUD);

    const char *at = (*args) ? args : "AT";
    printf("[ESP] >> %s\r\n", at);

    /* Drain any stale bytes, then send the command */
    while (uart_is_readable(ESP_UART)) (void)uart_getc(ESP_UART);
    uart_puts(ESP_UART, at);
    uart_puts(ESP_UART, "\r\n");

    /* Print the reply: wait up to 3 s for the first byte, then finish
     * 250 ms after the line goes quiet. */
    absolute_time_t deadline = make_timeout_time_ms(3000);
    int n = 0;
    while (!time_reached(deadline)) {
        watchdog_update();
        if (uart_is_readable(ESP_UART)) {
            char ch = uart_getc(ESP_UART);
            if (isprint((unsigned char)ch) || ch == '\r' || ch == '\n')
                putchar(ch);
            else
                printf("<%02x>", (unsigned char)ch);
            n++;
            deadline = make_timeout_time_ms(250);
        }
    }
    if (n == 0)
        printf("[ESP] no response (wrong pins/baud, or chip held in reset?)\r\n");
    else
        printf("\r\n[ESP] %d bytes received\r\n", n);
}

/* Hardware identity check: is this board really a Pico W?
 *
 * The SPI test pattern consistently reads back all-ones (0xffff7fff) even
 * though DATA_IN (GPIO 24) has an internal pull-down — something external is
 * driving the pin HIGH.  On a regular Pico (non-W), GPIO 24 is the VBUS-sense
 * voltage divider (high whenever USB is plugged in) and GPIO 25 is the
 * onboard LED.  On a Pico W, GPIO 24 is the CYW43 data line (floats low with
 * the radio powered off) and GPIO 25 is the SPI chip-select (no LED).
 *
 * Test 1: hold WL_REG_ON (GPIO 23) low so a CYW43 — if present — cannot
 *         drive anything, then sample GPIO 24 with pull-down enabled.
 *         HIGH  -> VBUS divider -> regular Pico.
 *         LOW   -> consistent with a genuine Pico W.
 * Test 2: blink GPIO 25.  Onboard LED blinks ONLY on a regular Pico.       */
static void cmd_boardtest(void)
{
    printf("Board identity check\r\n");
    printf("--------------------\r\n");

    /* Power the radio down (no-op if there is no radio) */
    gpio_init(23);
    gpio_set_dir(23, GPIO_OUT);
    gpio_put(23, 0);
    busy_wait_us_32(100000);
    watchdog_update();

    /* Sample GPIO 24 as a plain input with pull-down */
    gpio_init(24);
    gpio_set_dir(24, GPIO_IN);
    gpio_set_pulls(24, false, true);
    busy_wait_us_32(1000);

    int high = 0;
    for (int i = 0; i < 1000; i++) {
        if (gpio_get(24)) high++;
        busy_wait_us_32(100);
    }
    watchdog_update();

    printf("GPIO24 (radio off, pull-down): high on %d/1000 samples\r\n", high);
    if (high > 500) {
        printf("  -> driven HIGH externally = VBUS sense divider\r\n");
        printf("  -> this looks like a REGULAR PICO (no WiFi chip)\r\n");
    } else {
        printf("  -> floats low = consistent with a genuine Pico W\r\n");
    }

    printf("Blinking GPIO25 five times — watch the onboard LED...\r\n");
    gpio_init(25);
    gpio_set_dir(25, GPIO_OUT);
    for (int i = 0; i < 5; i++) {
        gpio_put(25, 1); busy_wait_us_32(300000); watchdog_update();
        gpio_put(25, 0); busy_wait_us_32(300000); watchdog_update();
    }
    gpio_put(25, 1);   /* leave CS deasserted (idle high) for the CYW43 */

    printf("LED blinked  -> regular Pico  (GPIO25 = LED)\r\n");
    printf("LED dark     -> Pico W        (GPIO25 = WiFi chip-select)\r\n");
}

static void cmd_wifi(const char *args)
{
    if (!s_wifi_started) {
        if (strcmp(args, "start") == 0) {
            /* pico_cyw43_arch_none registers a pre-init hook in SDK 2.2.0 that
             * calls cyw43_arch_init() before main() — calling it again asserts.
             * CYW43 is already up; just start the Mongoose stack. */
            printf("Starting web server on port 80...\r\n");
            web_server_init(&rotor);
            s_wifi_started = true;
            printf("WiFi: connecting to '%s'...\r\n", WIFI_SSID);
            printf("Type 'wifi' to check status.\r\n");
        } else {
            printf("WiFi not started. Type 'wifi start' to connect.\r\n");
        }
    } else {
        if (web_server_online())
            printf("WiFi: connected  IP=%s  http://%s\r\n",
                   web_server_ip(), web_server_ip());
        else
            printf("WiFi: connecting to '%s'...\r\n", WIFI_SSID);
    }
}

/* -------------------------------------------------------------------------
 * Command dispatcher
 * ---------------------------------------------------------------------- */
static void dispatch_command(char *line)
{
    while (*line == ' ') line++;
    if (*line == '\0') return;

    char *verb = line;
    char *args = line;
    while (*args && *args != ' ') args++;
    if (*args == ' ') *args++ = '\0';
    while (*args == ' ') args++;

    for (char *p = verb; *p; p++) *p = (char)tolower((unsigned char)*p);

    if      (strcmp(verb, "help")    == 0) cmd_help();
    else if (strcmp(verb, "version") == 0) cmd_version();
    else if (strcmp(verb, "status")  == 0) cmd_status();
    else if (strcmp(verb, "move")    == 0) cmd_move(args);
    else if (strcmp(verb, "stop")    == 0) cmd_stop();
    else if (strcmp(verb, "park")    == 0) cmd_park();
    else if (strcmp(verb, "wifi")     == 0) cmd_wifi(args);
    else if (strcmp(verb, "boardtest")== 0) cmd_boardtest();
    else if (strcmp(verb, "esp")      == 0) cmd_esp(args);
    else if (strcmp(verb, "reboot")  == 0) {
        printf("Rebooting...\r\n");
        watchdog_enable(1, 0);
        while (true) tight_loop_contents();
    }
    else {
        printf("Unknown command: '%s'  (type 'help')\r\n", verb);
    }
}

/* -------------------------------------------------------------------------
 * Banner
 * ---------------------------------------------------------------------- */
static void print_banner(bool wdog_reboot)
{
    printf("\r\n\r\n");
    printf("========================================\r\n");
    printf("  SatRotorCtrl v%s\r\n", VERSION_STR);
    printf("  Raspberry Pi Pico 2 W  /  RP2350\r\n");
    printf("========================================\r\n");
    if (wdog_reboot)
        printf("  [!] Restarted by watchdog\r\n");
    printf("  Type 'help' for commands.\r\n");
    printf("  Type 'wifi start' to connect to WiFi.\r\n");
}

/* -------------------------------------------------------------------------
 * main
 * ---------------------------------------------------------------------- */
int main(void)
{
    stdio_init_all();

    /* Allow USB CDC to fully enumerate on the host before entering the
     * main loop.  No CYW43 or Mongoose is started here — they are
     * initialized on demand when the user types 'wifi start'. */
    sleep_ms(2000);

    bool wdog_reboot = watchdog_caused_reboot();
    watchdog_enable(WATCHDOG_MS, true);

    bool usb_prev = false;

    while (true) {
        watchdog_update();

        if (s_wifi_started) web_server_poll();

        bool usb_now = stdio_usb_connected();
        if (usb_now && !usb_prev) {
            print_banner(wdog_reboot);
            terminal_print_prompt();
        }
        usb_prev = usb_now;

        if (usb_now && terminal_poll()) {
            dispatch_command(rx_buf);
            rx_pos     = 0;
            line_ready = false;
            terminal_print_prompt();
        }
    }
}
