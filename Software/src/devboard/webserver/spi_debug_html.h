#ifndef SPI_DEBUG_HTML_H
#define SPI_DEBUG_HTML_H
#ifndef SMALL_FLASH_DEVICE  // Left out of the small flash devices

class AsyncWebServerRequest;

// The SPI metrics page (/spidebug), with one card per SPI bus in use, and its data.

// Whether an SPI bus is in use, which is when the page and its button exist
bool spi_debug_available();

void spi_debug_send_page(AsyncWebServerRequest* request);
// Every counter of every SPI bus in use, as JSON
void spi_debug_send_data(AsyncWebServerRequest* request);
// Switches the timing metrics of one bus: ?host=<SPI host>&on=0|1
void spi_debug_set_timing(AsyncWebServerRequest* request);

#endif  // SMALL_FLASH_DEVICE
#endif
