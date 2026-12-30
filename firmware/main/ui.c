#include "ui.h"
#include <stdio.h>
#include <string.h>
#include "board.h"
#include "display.h"
#include "esp_timer.h"

// Aufteilung des Bildschirms (320 x 240 beim LAFVIN-Kit, 240 x 240 beim Waveshare 1.54)
#define SCREEN_W     BOARD_LCD_W
#define SCREEN_H     BOARD_LCD_H
#define BAR_H        24
#define ICON_CX      (SCREEN_W >= 320 ? 58 : 54)
#define ICON_CY      76
#define ICON_R       36
#define LABEL_X      (SCREEN_W >= 320 ? 116 : 96)   // 240 px: "HOERT ZU" in Größe 3 passt genau
#define TEXT_Y       128
#define TEXT_LINE_H  19
#define TEXT_LINES   6
#define TEXT_SCALE   2
#define LINE_CHARS   ((SCREEN_W - 4) / 12)   // 12 px je Zeichen

#define REVEAL_CPS    26          // Antworttext ungefähr im Sprechtempo zeigen (Zeichen je Sekunde)
#define PENDING_MAX   1024
#define TEXT_CLEAR_MS 30000       // Frage und Antwort so lange nach dem Ende stehen lassen

#define COLOR_DRED    0x7800
#define COLOR_DYELLOW 0x6300
#define COLOR_DGREEN  0x0320
#define COLOR_CYAN    0x07FF

static ui_mode_t s_mode = UI_READY;
static int s_level;
static int s_anim;               // Bildnummer der Animation
static int64_t s_next_frame;
static int s_last_r;             // letzter Radius beim Zuhören
static int64_t s_ready_since;    // seit wann wieder bereit (0 = Text schon gelöscht oder keiner da)
static int s_nlines;             // belegte Textzeilen (siehe unten)

// Antworttext, der noch nicht angezeigt ist (wird im Sprechtempo aufgedeckt)
static char s_pending[PENDING_MAX];
static int s_pend_len, s_pend_pos;
static int64_t s_reveal_ms;      // bis zu diesem Zeitpunkt aufgedeckter Text
static void reveal(int64_t now, bool all);

// ---------- Zeichenhilfen ----------

static void fill_circle(int cx, int cy, int r, uint16_t color)
{
    for (int dy = -r; dy <= r; dy++) {
        int dx = 0;
        while ((dx + 1) * (dx + 1) + dy * dy <= r * r) {
            dx++;
        }
        display_fill_rect(cx - dx, cy + dy, 2 * dx + 1, 1, color);
    }
}

static void clear_icon(void)
{
    display_fill_rect(ICON_CX - ICON_R - 2, ICON_CY - ICON_R - 2, 2 * ICON_R + 5, 2 * ICON_R + 5, COLOR_BLACK);
}

// UTF-8 auf die Zeichen der eigenen Schrift abbilden (ä -> AE usw.).
static void fold_ascii(const char *in, char *out, size_t size)
{
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && o + 3 < size; p++) {
        if (*p < 0x80) {
            out[o++] = (*p == '\n' || *p == '\t') ? ' ' : (char)*p;
            continue;
        }
        const char *rep = "";
        if (p[0] == 0xC3 && p[1]) {
            switch (p[1]) {
            case 0xA4: case 0x84: rep = "AE"; break;
            case 0xB6: case 0x96: rep = "OE"; break;
            case 0xBC: case 0x9C: rep = "UE"; break;
            case 0x9F: rep = "SS"; break;
            default: rep = "?"; break;
            }
            p++;
        } else if (p[0] == 0xE2 && p[1] == 0x80 && p[2]) {   // typografische Zeichen
            switch (p[2]) {
            case 0x9E: case 0x9C: case 0x9D: rep = "\""; break;   // „ “ ”
            case 0x98: case 0x99: rep = "'"; break;               // ‘ ’
            case 0x93: case 0x94: rep = "-"; break;               // – —
            case 0xA6: rep = "..."; break;                        // …
            default: rep = ""; break;
            }
            p += 2;
        } else {
            while ((p[1] & 0xC0) == 0x80) {   // restliche Bytes des Zeichens überspringen
                p++;
            }
            rep = "?";
        }
        for (; *rep && o + 1 < size; rep++) {
            out[o++] = *rep;
        }
    }
    out[o] = '\0';
}

// ---------- Statusleiste ----------

void ui_set_status(bool wifi, int rssi, bool server, int ping_ms, int volume)
{
    static int last_bars = -1, last_server = -1, last_ping = -2, last_vol = -1;
    int bars = !wifi ? 0 : rssi > -55 ? 4 : rssi > -65 ? 3 : rssi > -75 ? 2 : 1;
    int ping_shown = server ? (ping_ms < 0 ? -1 : (ping_ms + 5) / 10 * 10) : -1;   // auf 10 ms runden

    if (bars != last_bars) {
        for (int i = 0; i < 4; i++) {
            int h = 5 + 4 * i;
            display_fill_rect(6 + i * 7, 4, 5, 16 - h + 4, COLOR_DGRAY);
            display_fill_rect(6 + i * 7, 20 - h, 5, h, i < bars ? COLOR_WHITE : COLOR_BLACK);
        }
        last_bars = bars;
    }
    if ((int)server != last_server || ping_shown != last_ping) {
        display_fill_rect(44, 7, 10, 10, server ? COLOR_GREEN : COLOR_RED);
        char buf[16] = "";
        if (server && ping_shown >= 0) {
            snprintf(buf, sizeof(buf), "%d MS", ping_shown);
        }
        display_fill_rect(60, 5, 90, 14, COLOR_DGRAY);
        display_text(60, 5, buf, COLOR_GRAY, COLOR_DGRAY, 2);
        last_server = server;
        last_ping = ping_shown;
    }
    if (volume != last_vol) {
        char buf[16];
        snprintf(buf, sizeof(buf), "VOL %3d", volume);
        display_text(SCREEN_W - 7 * 12 - 4, 5, buf, COLOR_WHITE, COLOR_DGRAY, 2);
        last_vol = volume;
    }
}

// ---------- Zustand ----------

static void draw_icon_static(void)
{
    clear_icon();
    switch (s_mode) {
    case UI_READY:
        fill_circle(ICON_CX, ICON_CY, 30, COLOR_GREEN);
        fill_circle(ICON_CX, ICON_CY, 23, COLOR_BLACK);
        break;
    case UI_ERROR:
        fill_circle(ICON_CX, ICON_CY, 32, COLOR_RED);
        display_text(ICON_CX - 11, ICON_CY - 19, "!", COLOR_WHITE, COLOR_RED, 6);
        break;
    default:
        break;   // die übrigen zeichnet die Animation
    }
    s_last_r = 0;
}

void ui_set_mode(ui_mode_t mode, const char *detail)
{
    static const char *labels[] = {"BEREIT", "HOERT ZU", "DENKT...", "SPRICHT", "FEHLER"};
    static const uint16_t colors[] = {COLOR_GREEN, COLOR_RED, COLOR_YELLOW, COLOR_CYAN, COLOR_RED};
    if (mode != UI_THINKING && mode != UI_SPEAKING) {
        reveal(0, true);
    }
    if (mode == UI_SPEAKING && s_mode != UI_SPEAKING) {
        s_reveal_ms = esp_timer_get_time() / 1000;   // Aufdecken beginnt mit dem ersten Ton
    }
    s_ready_since = (mode == UI_READY) ? esp_timer_get_time() / 1000 : 0;
    s_mode = mode;
    s_anim = 0;
    s_level = 0;
    draw_icon_static();

    display_fill_rect(LABEL_X, 48, SCREEN_W - LABEL_X, 21, COLOR_BLACK);
    bool connecting = mode == UI_THINKING && detail && strncmp(detail, "VERBINDE", 8) == 0;
    display_text(LABEL_X, 48, connecting ? "START" : labels[mode], colors[mode], COLOR_BLACK, 3);
    char line[LINE_CHARS + 1] = "";
    if (detail) {
        fold_ascii(detail, line, sizeof(line));
        line[(SCREEN_W - LABEL_X) / 12] = '\0';
    } else if (mode == UI_READY) {
        strlcpy(line, "SAG " CONFIG_WAKE_WORD_TEXT, sizeof(line));
    }
    display_fill_rect(LABEL_X, 80, SCREEN_W - LABEL_X, 14, COLOR_BLACK);
    display_text(LABEL_X, 80, line, COLOR_GRAY, COLOR_BLACK, 2);
    s_next_frame = 0;
}

void ui_set_level(int level)
{
    s_level = level < 0 ? 0 : (level > 100 ? 100 : level);
}

static void frame_listening(void)
{
    // Kreis wächst mit dem Mikrofonpegel
    int r = 16 + s_level * (ICON_R - 16) / 100;
    if (r < s_last_r) {
        fill_circle(ICON_CX, ICON_CY, s_last_r, COLOR_BLACK);
    }
    if (r != s_last_r || s_anim == 0) {
        fill_circle(ICON_CX, ICON_CY, r, COLOR_DRED);
        fill_circle(ICON_CX, ICON_CY, 16, COLOR_RED);
    }
    s_last_r = r;
}

static void frame_thinking(void)
{
    // 8 Punkte im Kreis, einer leuchtet und wandert
    static const int8_t pos[8][2] = {{0, -26}, {18, -18}, {26, 0}, {18, 18}, {0, 26}, {-18, 18}, {-26, 0}, {-18, -18}};
    for (int i = 0; i < 8; i++) {
        int d = (s_anim - i) & 7;
        uint16_t c = d == 0 ? COLOR_YELLOW : (d == 1 ? COLOR_DYELLOW : COLOR_DGRAY);
        if (s_anim == 0 || d <= 2) {
            fill_circle(ICON_CX + pos[i][0], ICON_CY + pos[i][1], 6, c);
        }
    }
}

static void frame_speaking(void)
{
    // 5 Balken, Höhe folgt dem Ausgabepegel
    static const int8_t shape[5] = {50, 80, 100, 80, 50};
    for (int i = 0; i < 5; i++) {
        int wobble = ((s_anim * 7 + i * 13) % 5) * 6;   // etwas Bewegung, auch bei gleichem Pegel
        int h = 6 + (s_level * shape[i] / 100) * (60 - wobble) / 100;
        if (h > 60) {
            h = 60;
        }
        int x = ICON_CX - 32 + i * 14;
        display_fill_rect(x, ICON_CY - 30, 10, 60 - h, COLOR_BLACK);
        display_fill_rect(x, ICON_CY + 30 - h, 10, h, COLOR_CYAN);
    }
}

void ui_tick(void)
{
    int64_t now = esp_timer_get_time() / 1000;
    if (s_mode == UI_SPEAKING) {
        reveal(now, false);
    }
    if (s_ready_since && now - s_ready_since > TEXT_CLEAR_MS) {
        s_ready_since = 0;
        if (s_nlines > 0) {
            ui_clear_text();
        }
    }
    if (now < s_next_frame) {
        return;
    }
    s_next_frame = now + 80;
    switch (s_mode) {
    case UI_LISTENING: frame_listening(); break;
    case UI_THINKING:  frame_thinking(); break;
    case UI_SPEAKING:  frame_speaking(); break;
    default: return;
    }
    s_anim++;
}

// ---------- Text: Frage und Antwort ----------

static char s_lines[TEXT_LINES][LINE_CHARS + 1];
static uint16_t s_line_color[TEXT_LINES];
static int s_nlines;             // belegte Zeilen
static int s_col;                // Länge der aktuellen (letzten) Zeile

static void draw_line(int i)
{
    int y = TEXT_Y + i * TEXT_LINE_H;
    display_fill_rect(0, y, SCREEN_W, TEXT_LINE_H, COLOR_BLACK);
    display_text(4, y + 2, s_lines[i], s_line_color[i], COLOR_BLACK, TEXT_SCALE);
}

void ui_clear_text(void)
{
    s_pend_len = s_pend_pos = 0;
    memset(s_lines, 0, sizeof(s_lines));
    s_nlines = 0;
    s_col = 0;
    display_fill_rect(0, TEXT_Y, SCREEN_W, SCREEN_H - TEXT_Y, COLOR_BLACK);
}

static void new_line(uint16_t color)
{
    if (s_nlines == TEXT_LINES) {
        // nach oben schieben, die älteste Zeile fällt heraus
        memmove(s_lines[0], s_lines[1], sizeof(s_lines[0]) * (TEXT_LINES - 1));
        memmove(&s_line_color[0], &s_line_color[1], sizeof(s_line_color[0]) * (TEXT_LINES - 1));
        s_nlines--;
        for (int i = 0; i < s_nlines; i++) {
            draw_line(i);
        }
    }
    s_lines[s_nlines][0] = '\0';
    s_line_color[s_nlines] = color;
    s_nlines++;
    s_col = 0;
}

// Text wortweise anhängen und umbrechen
static void append_words(const char *utf8, uint16_t color, bool start_new_line)
{
    static char text[512];   // static: nicht auf den Stack der Hauptschleife
    fold_ascii(utf8, text, sizeof(text));
    if (start_new_line || s_nlines == 0 || s_line_color[s_nlines - 1] != color) {
        new_line(color);
    }
    const char *p = text;
    while (*p) {
        while (*p == ' ') {
            p++;
        }
        if (!*p) {
            break;
        }
        int len = 0;
        while (p[len] && p[len] != ' ') {
            len++;
        }
        if (len > LINE_CHARS) {
            len = LINE_CHARS;   // überlanges Wort hart trennen
        }
        int need = (s_col > 0 ? 1 : 0) + len;
        if (s_col + need > LINE_CHARS) {
            draw_line(s_nlines - 1);
            new_line(color);
            need = len;
        }
        char *line = s_lines[s_nlines - 1];
        if (s_col > 0) {
            line[s_col++] = ' ';
        }
        memcpy(line + s_col, p, len);
        s_col += len;
        line[s_col] = '\0';
        p += len;
    }
    draw_line(s_nlines - 1);
}

void ui_add_question(const char *utf8)
{
    append_words(utf8, COLOR_GRAY, true);
}

void ui_append_answer(const char *utf8)
{
    // nur vormerken, angezeigt wird im Sprechtempo (reveal)
    if (s_pend_pos > 0 && s_pend_pos == s_pend_len) {
        s_pend_len = s_pend_pos = 0;
    }
    int n = strlen(utf8);
    if (s_pend_len + n + 2 > PENDING_MAX) {
        reveal(0, true);              // Puffer voll: erst alles zeigen
        s_pend_len = s_pend_pos = 0;
        if (n + 2 > PENDING_MAX) {
            n = PENDING_MAX - 2;
        }
    }
    if (s_pend_len > 0) {
        s_pending[s_pend_len++] = ' ';
    }
    memcpy(s_pending + s_pend_len, utf8, n);
    s_pend_len += n;
    s_pending[s_pend_len] = '\0';
    if (s_mode != UI_THINKING && s_mode != UI_SPEAKING) {
        reveal(0, true);              // keine Antwort im Gange: sofort zeigen
    }
}

// Ausstehenden Text wortweise anzeigen: alles (all) oder so viel, wie bis now gesprochen ist
static void reveal(int64_t now, bool all)
{
    static char word[128];
    while (s_pend_pos < s_pend_len) {
        int start = s_pend_pos;
        while (start < s_pend_len && s_pending[start] == ' ') {
            start++;
        }
        int end = start;
        while (end < s_pend_len && s_pending[end] != ' ') {
            end++;
        }
        int cost_ms = (end - s_pend_pos + 1) * 1000 / REVEAL_CPS;
        if (!all && s_reveal_ms + cost_ms > now) {
            return;
        }
        s_reveal_ms += cost_ms;
        int len = end - start;
        if (len >= (int)sizeof(word)) {
            len = sizeof(word) - 1;
        }
        memcpy(word, s_pending + start, len);
        word[len] = '\0';
        s_pend_pos = end;
        if (len > 0) {
            append_words(word, COLOR_WHITE, false);
        }
    }
}

void ui_init(void)
{
    display_fill_rect(0, 0, SCREEN_W, SCREEN_H, COLOR_BLACK);
    display_fill_rect(0, 0, SCREEN_W, BAR_H, COLOR_DGRAY);
    ui_set_status(false, 0, false, -1, 0);
    ui_set_mode(UI_READY, "START...");
}
