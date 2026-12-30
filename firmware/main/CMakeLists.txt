# Anzeige: das Waveshare 1.54 (240 x 240) zeigt das sprechende Gesicht, das LAFVIN-Kit
# die Anzeige mit Symbol und Text.
if(CONFIG_BOARD_WAVESHARE_154)
    set(ui_src "ui_face.c")
    set(ui_embed "face_data.bin")
else()
    set(ui_src "ui.c")
    set(ui_embed "")
endif()

idf_component_register(
    SRCS "main.c" ${ui_src} "wake.c" "config.c" "setup.c" "ota.c" "display.c" "font5x7.c" "audio.c" "buttons.c" "touch.c" "wifi.c" "net.c"
    INCLUDE_DIRS "."
    EMBED_FILES ${ui_embed}
    REQUIRES esp_lcd esp_driver_spi esp_driver_ledc esp_driver_i2c esp_driver_gpio esp_driver_i2s
             esp_psram spi_flash esp_wifi esp_netif esp_event nvs_flash json esp_timer esp_http_server esp_http_client esp_https_ota app_update
)

# Zugangsdaten aus firmware/secrets.env (nicht in Git) in einen erzeugten Header
# im Build-Verzeichnis übernehmen. Vorlage: firmware/secrets.env.example
set(SECRETS_FILE "${CMAKE_CURRENT_LIST_DIR}/../secrets.env")
# Die Datei ist optional: Ohne sie startet das Gerät in der Einrichtung (WLAN-Seite).
set(secret_lines "")
if(EXISTS "${SECRETS_FILE}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${SECRETS_FILE}")
    file(STRINGS "${SECRETS_FILE}" secret_lines)
endif()
set(secrets_h "// Automatisch erzeugt aus secrets.env. Nicht einchecken.\n#pragma once\n")
foreach(key WIFI_SSID WIFI_PASSWORD SERVER_URL DEVICE_TOKEN)
    set(value "")
    set(found FALSE)
    foreach(line IN LISTS secret_lines)
        if(line MATCHES "^[ \t]*${key}[ \t]*=(.*)$")
            set(value "${CMAKE_MATCH_1}")
            set(found TRUE)
        endif()
    endforeach()
    string(STRIP "${value}" value)
    if(value MATCHES "^\"(.*)\"$" OR value MATCHES "^'(.*)'$")
        set(value "${CMAKE_MATCH_1}")
    endif()
    string(REPLACE "\\" "\\\\" value "${value}")
    string(REPLACE "\"" "\\\"" value "${value}")
    string(APPEND secrets_h "#define SECRET_${key} \"${value}\"\n")
endforeach()
# Nur schreiben, wenn sich etwas geändert hat (kein file(CONFIGURE): das würde @ und ${} in Passwörtern ersetzen)
set(secrets_out "${CMAKE_CURRENT_BINARY_DIR}/secrets_gen.h")
set(old_secrets "")
if(EXISTS "${secrets_out}")
    file(READ "${secrets_out}" old_secrets)
endif()
if(NOT old_secrets STREQUAL secrets_h)
    file(WRITE "${secrets_out}" "${secrets_h}")
endif()
target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
