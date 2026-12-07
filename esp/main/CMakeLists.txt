idf_component_register(SRCS "bench.c" "transport.c" "clock_sync.c" "quic.c"
    INCLUDE_DIRS "." ".."
    REQUIRES ngtcp2 wolfssl coreMQTT esp_timer esp_wifi esp_netif nvs_flash lwip
    EMBED_TXTFILES "../ca.crt")
