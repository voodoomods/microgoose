# The suite (../../bench.c) and this board's part of it.
idf_component_register(SRCS "port_esp.c" "../../bench.c"
                       INCLUDE_DIRS "../.."
                       REQUIRES esp_timer esp_driver_gptimer esp_driver_gpio esp_driver_ledc esp_hw_support heap freertos)
