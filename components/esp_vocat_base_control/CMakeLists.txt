# Vendored from espressif2022/esp_vocat_base_control 1.0.1.
# Upstream declares `REQUIRES driver freertos`, but on ESP-IDF 6.x the legacy
# `driver` umbrella no longer propagates esp_driver_uart, so this component's
# own src/vocat_base_control.c (which includes <driver/uart.h>) fails with
# "driver/uart.h: No such file or directory". Require esp_driver_uart
# explicitly to restore the header.
idf_component_register(
    SRCS "src/vocat_base_control.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_uart freertos
)

