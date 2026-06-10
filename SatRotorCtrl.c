/*
 * SatRotorCtrl - Satellite Rotor Controller
 * Target: Raspberry Pi Pico W (RP2040)
 *
 * Step 1: Application skeleton + USB CDC debug terminal
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include "pico/stdlib.h"
#include "hardware/watchdog.h"

/* -------------------------------------------------------------------------
 * Configuration
 * ---------------------------------------------------------------------- */
#define VERSION_STR         "0.1.0"
#define WATCHDOG_MS         5000
#define LED_HEARTBEAT_MS    1000
#define TERMINAL_BUF_SIZE   128

/* -------------------------------------------------------------------------
 * Rotor state (placeholder for future hardware driver)
 * ---------------------------------------------------------------------- */
typedef struct {
    float az_current;   /* degrees, 0-360 */
    float el_current;   /* degrees, 0-90  */
    float az_target;
    float el_target;
    bool  moving;
} RotorState;

static RotorState rotor = {0.0f, 0.0f, 0.0f, 0.0f, false};

/* -------------------------------------------------------------------------
 * USB terminal helpers
 * ---------------------------------------------------------------------- */

static char   rx_buf[TERMINAL_BUF_SIZE];
static int    rx_pos = 0;
static bool   line_ready = false;

static void terminal_print_prompt(void)
{
    printf("\r\n> ");
}

/* Process one incoming character; sets line_ready when CR received. */
static void terminal_feed_char(char c)
{
    if (c == '\r' || c == '\n') {
        rx_buf[rx_pos] = '\0';
        line_ready = true;
        printf("\r\n");
    } else if ((c == '\b' || c == 0x7f) && rx_pos > 0) {
        rx_pos--;
        printf("\b \b");   /* erase character on terminal */
    } else if (rx_pos < TERMINAL_BUF_SIZE - 1 && isprint((unsigned char)c)) {
        rx_buf[rx_pos++] = c;
        putchar(c);        /* local echo */
    }
}

/* Non-blocking read; returns true when a complete line is available. */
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
           "  help            - this message\r\n"
           "  version         - firmware version\r\n"
           "  status          - rotor status\r\n"
           "  move <az> <el>  - set target position\r\n"
           "  stop            - stop movement\r\n"
           "  park            - move to park position (az=0, el=0)\r\n"
           "  reboot          - software reboot\r\n");
}

static void cmd_version(void)
{
    printf("SatRotorCtrl v%s  (RP2040 Pico W)\r\n", VERSION_STR);
}

static void cmd_status(void)
{
    printf("AZ: %.1f deg  EL: %.1f deg  Target: %.1f / %.1f  %s\r\n",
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
 * Command dispatcher
 * ---------------------------------------------------------------------- */

static void dispatch_command(char *line)
{
    /* skip leading whitespace */
    while (*line == ' ') line++;

    if (*line == '\0')
        return;

    /* split verb and arguments */
    char *verb = line;
    char *args = line;
    while (*args && *args != ' ') args++;
    if (*args == ' ') *args++ = '\0';
    while (*args == ' ') args++;

    /* convert verb to lower-case in place */
    for (char *p = verb; *p; p++) *p = (char)tolower((unsigned char)*p);

    if      (strcmp(verb, "help")    == 0) cmd_help();
    else if (strcmp(verb, "version") == 0) cmd_version();
    else if (strcmp(verb, "status")  == 0) cmd_status();
    else if (strcmp(verb, "move")    == 0) cmd_move(args);
    else if (strcmp(verb, "stop")    == 0) cmd_stop();
    else if (strcmp(verb, "park")    == 0) cmd_park();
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
 * main
 * ---------------------------------------------------------------------- */

static void print_banner(bool wdog_reboot)
{
    printf("\r\n\r\n");
    printf("========================================\r\n");
    printf("  SatRotorCtrl v%s\r\n", VERSION_STR);
    printf("  Raspberry Pi Pico W  /  RP2040\r\n");
    printf("========================================\r\n");
    if (wdog_reboot)
        printf("  [!] Restarted by watchdog\r\n");
    printf("  Type 'help' for available commands.\r\n");
}

int main(void)
{
    stdio_init_all();
    sleep_ms(500);

    bool wdog_reboot = watchdog_caused_reboot();
    watchdog_enable(WATCHDOG_MS, true);

    bool usb_prev = false;

    while (true) {
        watchdog_update();

        bool usb_now = stdio_usb_connected();
        if (usb_now && !usb_prev) {
            /* Terminal just connected — print banner and prompt */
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

        /* Future: rotor_task(), led_task(), wifi_task(), hamlib_task() ... */
    }
}
