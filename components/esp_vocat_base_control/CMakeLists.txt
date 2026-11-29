# Vendored from espressif2022/esp_vocat_base_control 1.0.1.
# Upstream declares `REQUIRES driver freertos`, but on ESP-IDF 6.x the legacy
# `driver` umbrella no longer propagates the esp_driver_* components, so this
# component's own sources (which include <driver/uart.h> and <driver/gpio.h>)
# fail with "driver/xxx.h: No such file or directory". Require the specific
# driver components (plus `log` for <esp_log.h>) explicitly to restore them.
# NOTE: the logging component is named `log`, NOT `esp_log` -- REQUIRES
# esp_log fails to resolve at configure time ("Failed to resolve component
# 'esp_log'").
idf_component_register(
    SRCS "src/vocat_base_control.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_uart esp_driver_gpio log freertos
)

