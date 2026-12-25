#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/stream_buffer.h"

// WebSocket-Verbindung zum Server. Protokoll: docs/protocol.md
// Ton: binäre Nachrichten, PCM 16 Bit little-endian, mono, 16 kHz.
// Steuerung: JSON-Textnachrichten.

typedef enum {
    NET_EV_CONNECTED,
    NET_EV_DISCONNECTED,
    NET_EV_AUDIO_END,      // Server hat seinen Ton vollständig gesendet
    NET_EV_PONG,           // value = Umlaufzeit in ms
    NET_EV_TRANSCRIPT,     // text = erkannte Frage
    NET_EV_SPEAKING,       // Server beginnt mit der Antwort
    NET_EV_REPLY,          // text = nächster Satz der Antwort
    NET_EV_ERROR,          // text = Fehlermeldung des Servers
    NET_EV_OTA,            // text = neue Firmware-Version auf dem Server
} net_event_kind_t;

#define NET_TEXT_MAX 400

typedef struct {
    net_event_kind_t kind;
    int value;
    char text[NET_TEXT_MAX];
} net_event_t;

// events: erhält net_event_t. rx_audio: empfangener Ton (Bytes) für die Wiedergabe.
esp_err_t net_start(QueueHandle_t events, StreamBufferHandle_t rx_audio);
bool net_is_connected(void);

// Nicht blockierend. Liefert die Zahl der übernommenen Samples (bei vollem Puffer weniger).
size_t net_send_audio(const int16_t *mono, size_t samples);
// Steuernachricht in die Warteschlange. Sie wird erst nach dem bis dahin
// eingereihten Ton gesendet.
void net_send_json(const char *json);
void net_send_ping(void);

typedef struct {
    uint32_t tx_bytes, rx_bytes, tx_dropped, rx_dropped;
} net_stats_t;
net_stats_t net_stats(void);
void net_reset_stats(void);
