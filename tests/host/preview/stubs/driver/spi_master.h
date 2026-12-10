#pragma once
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef int spi_host_device_t;
#define SPI2_HOST 1
#define SPI_DMA_CH_AUTO 0
#define SPI_DEVICE_NO_DUMMY 0

typedef void *spi_device_handle_t;

typedef struct {
    int mosi_io_num;
    int miso_io_num;
    int sclk_io_num;
    int quadwp_io_num;
    int quadhd_io_num;
    int max_transfer_sz;
} spi_bus_config_t;

typedef struct {
    int clock_speed_hz;
    int mode;
    int spics_io_num;
    int queue_size;
    int flags;
} spi_device_interface_config_t;

typedef struct {
    size_t length; /* bits */
    const void *tx_buffer;
    void *rx_buffer;
} spi_transaction_t;

int spi_bus_initialize(spi_host_device_t host, const spi_bus_config_t *cfg,
                       int dma_chan);
int spi_bus_add_device(spi_host_device_t host,
                       const spi_device_interface_config_t *cfg,
                       spi_device_handle_t *out);
void *spi_bus_dma_memory_alloc(spi_host_device_t host, size_t size,
                               uint32_t caps);
int spi_device_polling_transmit(spi_device_handle_t dev,
                                spi_transaction_t *trans);
