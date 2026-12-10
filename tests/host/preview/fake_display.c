#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "fake_display.h"
#include "sdkconfig.h"

static uint16_t s_fb[480 * 320];
static int s_dc;
static uint8_t s_cmd;
static int s_x0, s_x1, s_y0, s_y1;
static int s_cx, s_cy;
static bool s_addressed;
static uint8_t s_align[4];
static int s_align_n;

/* --- GPIO --------------------------------------------------------------- */

int gpio_config(const gpio_config_t *cfg)
{
    (void)cfg;
    return 0;
}

int gpio_set_level(gpio_num_t gpio, uint32_t level)
{
    if (gpio == CONFIG_DISP_DC_GPIO) {
        s_dc = (int)level;
    }
    return 0;
}

/* --- LEDC --------------------------------------------------------------- */

int ledc_timer_config(const ledc_timer_config_t *cfg)
{
    (void)cfg;
    return 0;
}

int ledc_channel_config(const ledc_channel_config_t *cfg)
{
    (void)cfg;
    return 0;
}

int ledc_set_duty(ledc_mode_t mode, ledc_channel_t ch, uint32_t duty)
{
    (void)mode;
    (void)ch;
    (void)duty;
    return 0;
}

int ledc_update_duty(ledc_mode_t mode, ledc_channel_t ch)
{
    (void)mode;
    (void)ch;
    return 0;
}

/* --- SPI / ILI9488 emulation -------------------------------------------- */

int spi_bus_initialize(spi_host_device_t host, const spi_bus_config_t *cfg,
                       int dma_chan)
{
    (void)host;
    (void)cfg;
    (void)dma_chan;
    return 0;
}

int spi_bus_add_device(spi_host_device_t host,
                       const spi_device_interface_config_t *cfg,
                       spi_device_handle_t *out)
{
    (void)host;
    (void)cfg;
    *out = (spi_device_handle_t)1;
    return 0;
}

void *spi_bus_dma_memory_alloc(spi_host_device_t host, size_t size,
                               uint32_t caps)
{
    (void)host;
    (void)caps;
    return malloc(size);
}

static void put_pixel565(int x, int y, uint16_t color)
{
    if (x >= 0 && x < 480 && y >= 0 && y < 320) {
        s_fb[y * 480 + x] = color;
    }
}

static void pixel_rgb888(const uint8_t *p)
{
    if (!s_addressed) {
        return;
    }
    uint8_t r8 = p[0], g8 = p[1], b8 = p[2];
    uint16_t color =
        (uint16_t)(((r8 & 0xF8) << 8) | ((g8 & 0xFC) << 3) | (b8 >> 3));
    put_pixel565(s_cx, s_cy, color);
    s_cx++;
    if (s_cx > s_x1) {
        s_cx = s_x0;
        s_cy++;
    }
}

int spi_device_polling_transmit(spi_device_handle_t dev,
                                spi_transaction_t *trans)
{
    (void)dev;
    size_t n = trans->length / 8;
    const uint8_t *p = (const uint8_t *)trans->tx_buffer;

    if (!s_dc) {
        if (n == 0) {
            return 0;
        }
        s_cmd = p[0];
        s_align_n = 0;
        if (s_cmd == 0x2C) {
            s_addressed = true;
            s_cx = s_x0;
            s_cy = s_y0;
        }
        return 0;
    }

    switch (s_cmd) {
    case 0x2A:
    case 0x2B:
        for (size_t i = 0; i < n && s_align_n < 4; i++) {
            s_align[s_align_n++] = p[i];
        }
        if (s_align_n >= 4) {
            int a = (s_align[0] << 8) | s_align[1];
            int b = (s_align[2] << 8) | s_align[3];
            if (s_cmd == 0x2A) {
                s_x0 = a;
                s_x1 = b;
            } else {
                s_y0 = a;
                s_y1 = b;
            }
        }
        break;
    case 0x2C:
        for (size_t i = 0; i + 2 < n; i += 3) {
            pixel_rgb888(p + i);
        }
        break;
    default:
        break;
    }
    return 0;
}

/* --- output ------------------------------------------------------------- */

const uint16_t *fake_display_fb(void)
{
    return s_fb;
}

int fake_display_save_ppm(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        return -1;
    }
    fprintf(f, "P6\n480 320\n255\n");
    for (int i = 0; i < 480 * 320; i++) {
        uint16_t c = s_fb[i];
        uint8_t rgb[3] = {
            (uint8_t)(((c >> 11) & 0x1F) * 255 / 31),
            (uint8_t)(((c >> 5) & 0x3F) * 255 / 63),
            (uint8_t)((c & 0x1F) * 255 / 31),
        };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
    return 0;
}
