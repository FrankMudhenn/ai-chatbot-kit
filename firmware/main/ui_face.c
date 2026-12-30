// Anzeige mit sprechendem Gesicht ("Digitalmoderator") für 240 x 240 Pixel.
// Gleiche Schnittstelle wie ui.c (ui.h). Grafiken: assets/face, umgewandelt mit
// tools/face_convert.py in face_data.bin.
//
// Das Gesicht füllt das Display. Der Mund folgt beim Sprechen dem Pegel der Antwort,
// die Augen blinzeln in zufälligen Abständen. Zustände zeigt ein farbiger Rahmen
// (rot: hört zu, gelb: denkt, beim Denken halb geschlossene Augen). Hinweise wie
// "KEIN WLAN" erscheinen als Zeile unten, die Statusleiste nur kurz nach Änderungen.
// Frage und Antwort werden nicht als Text gezeigt.
//
// Im Ruhezustand zeigt er Lebenszeichen: kurze Bildstörungen wie bei einem alten
// Videoband (Streifen springen seitlich weg), ab und zu ein "hm" mit dem Mund und nach
// längerer Ruhe Müdigkeit (Gähnen, schläfrige Augen).

#include "ui.h"

#include <stdio.h>
#include <string.h>
#include "display.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "face_layout.h"

extern const uint8_t face_data_start[] asm("_binary_face_data_bin_start");

#define BORDER        3
#define BAR_H         24
#define BAR_SHOW_MS   3000        // Statusleiste nach einer Änderung so lange zeigen
#define NOTE_Y        212         // Hinweiszeile unten
#define NOTE_H        24
#define MOUTH_HOLD_MS 90          // eine Mundstellung mindestens so lange halten
#define COLOR_DYELLOW 0xC600

#define GLITCH_MIN_MS   8000      // Abstand zwischen zwei Störungen
#define GLITCH_MAX_MS   25000
#define GLITCH_BANDS    5         // höchstens so viele Streifen je Bild
#define HM_MIN_MS       20000     // "hm" mit dem Mund
#define HM_MAX_MS       60000
#define TIRED_AFTER_MS  (4 * 60 * 1000)   // ab dieser Ruhezeit gähnt er gelegentlich
#define YAWN_MIN_MS     (2 * 60 * 1000)
#define YAWN_MAX_MS     (5 * 60 * 1000)

static ui_mode_t s_mode = UI_READY;
static int s_level;
static uint16_t s_border;         // 0 = kein Rahmen
static bool s_note;               // Hinweiszeile sichtbar
static int64_t s_bar_until;       // Statusleiste sichtbar bis (0 = aus)
static face_eyes_t s_eyes = FACE_EYES_OPEN;
static face_mouth_t s_mouth = FACE_MOUTH_CLOSED;
static int64_t s_mouth_since;
static int64_t s_next_blink;
static int s_blink_step;          // 0 = kein Blinzeln im Gange

// Lebenszeichen im Ruhezustand
static int64_t s_ready_since;
static int64_t s_next_glitch, s_next_hm, s_next_yawn;
static int s_glitch_ticks;        // verbleibende Bilder der laufenden Störung
static int s_band_y[GLITCH_BANDS], s_band_h[GLITCH_BANDS], s_nbands;
static int s_hm_ticks, s_yawn_ticks;
static void schedule_idle(int64_t now);

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static int rnd(int lo, int hi)    // lo..hi
{
    return lo + (int)(esp_random() % (uint32_t)(hi - lo + 1));
}

// Grundbild in einem Rechteck wiederherstellen
static void restore(int x, int y, int w, int h)
{
    display_image(x, y, w, h, face_data_start + ((size_t)y * FACE_SIZE + x) * 2, FACE_SIZE);
}

static void draw_eyes(face_eyes_t e)
{
    const uint8_t *p = face_data_start + FACE_EYES_OFFSET + (size_t)e * FACE_EYES_W * FACE_EYES_H * 2;
    display_image(FACE_EYES_X, FACE_EYES_Y, FACE_EYES_W, FACE_EYES_H, p, FACE_EYES_W);
    s_eyes = e;
}

static void draw_mouth(face_mouth_t m)
{
    if (m == s_mouth) {
        return;
    }
    s_mouth = m;
    s_mouth_since = now_ms();
    const uint8_t *p = face_data_start + FACE_MOUTH_OFFSET + (size_t)m * FACE_MOUTH_W * FACE_MOUTH_H * 2;
    display_image(FACE_MOUTH_X, FACE_MOUTH_Y, FACE_MOUTH_W, FACE_MOUTH_H, p, FACE_MOUTH_W);
}

static void redraw_mouth(void)
{
    face_mouth_t m = s_mouth;
    const uint8_t *p = face_data_start + FACE_MOUTH_OFFSET + (size_t)m * FACE_MOUTH_W * FACE_MOUTH_H * 2;
    display_image(FACE_MOUTH_X, FACE_MOUTH_Y, FACE_MOUTH_W, FACE_MOUTH_H, p, FACE_MOUTH_W);
}

// ---------- Bildstörungen ----------

// Streifen y..y+h des Grundbilds um dx verschoben zeichnen, die freie Seite schwarz
static void draw_band_shifted(int y, int h, int dx)
{
    int w = FACE_SIZE - (dx < 0 ? -dx : dx);
    int src_x = dx < 0 ? -dx : 0;
    int dst_x = dx < 0 ? 0 : dx;
    display_image(dst_x, y, w, h, face_data_start + ((size_t)y * FACE_SIZE + src_x) * 2, FACE_SIZE);
    display_fill_rect(dx < 0 ? w : 0, y, FACE_SIZE - w, h, COLOR_BLACK);
}

static bool overlaps(int y, int h, int y0, int h0)
{
    return y < y0 + h0 && y0 < y + h;
}

// Streifen wiederherstellen, dabei Augen und Mund wieder darüber legen
static void restore_bands(void)
{
    bool eyes = false, mouth = false;
    for (int i = 0; i < s_nbands; i++) {
        restore(0, s_band_y[i], FACE_SIZE, s_band_h[i]);
        eyes |= overlaps(s_band_y[i], s_band_h[i], FACE_EYES_Y, FACE_EYES_H);
        mouth |= overlaps(s_band_y[i], s_band_h[i], FACE_MOUTH_Y, FACE_MOUTH_H);
    }
    s_nbands = 0;
    if (eyes) {
        draw_eyes(s_eyes);
    }
    if (mouth) {
        redraw_mouth();
    }
}

static void glitch_frame(void)
{
    restore_bands();
    s_nbands = rnd(2, GLITCH_BANDS);
    for (int i = 0; i < s_nbands; i++) {
        s_band_h[i] = rnd(2, 14);
        s_band_y[i] = rnd(BAR_H, FACE_SIZE - s_band_h[i] - 1);
        int dx = rnd(4, 18) * (rnd(0, 1) ? 1 : -1);
        if (rnd(0, 5) == 0) {
            // heller Streifen wie ein Bandfehler
            display_fill_rect(0, s_band_y[i], FACE_SIZE, s_band_h[i] < 3 ? s_band_h[i] : 2,
                              rnd(0, 1) ? COLOR_WHITE : 0x07FF);
        } else {
            draw_band_shifted(s_band_y[i], s_band_h[i], dx);
        }
    }
}

static void draw_border(uint16_t color)
{
    if (color == s_border) {
        return;
    }
    if (color) {
        display_fill_rect(0, 0, FACE_SIZE, BORDER, color);
        display_fill_rect(0, FACE_SIZE - BORDER, FACE_SIZE, BORDER, color);
        display_fill_rect(0, 0, BORDER, FACE_SIZE, color);
        display_fill_rect(FACE_SIZE - BORDER, 0, BORDER, FACE_SIZE, color);
    } else {
        restore(0, 0, FACE_SIZE, BORDER);
        restore(0, FACE_SIZE - BORDER, FACE_SIZE, BORDER);
        restore(0, 0, BORDER, FACE_SIZE);
        restore(FACE_SIZE - BORDER, 0, BORDER, FACE_SIZE);
    }
    s_border = color;
}

static void hide_bar(void)
{
    restore(0, 0, FACE_SIZE, BAR_H);
    s_bar_until = 0;
    uint16_t b = s_border;
    s_border = 0;
    draw_border(b);                // oberen Rahmen wieder darüber
}

static void show_note(const char *text, uint16_t color)
{
    char line[20];
    strlcpy(line, text, sizeof(line));
    int w = (int)strlen(line) * 12;
    display_fill_rect(BORDER, NOTE_Y, FACE_SIZE - 2 * BORDER, NOTE_H, COLOR_BLACK);
    display_text((FACE_SIZE - w) / 2, NOTE_Y + 5, line, color, COLOR_BLACK, 2);
    s_note = true;
}

static void hide_note(void)
{
    if (s_note) {
        restore(BORDER, NOTE_Y, FACE_SIZE - 2 * BORDER, NOTE_H);
        s_note = false;
    }
}

void ui_init(void)
{
    restore(0, 0, FACE_SIZE, FACE_SIZE);
    s_mouth = (face_mouth_t)-1;
    draw_mouth(FACE_MOUTH_CLOSED);
    draw_eyes(FACE_EYES_OPEN);
    s_next_blink = now_ms() + rnd(2500, 6000);
    s_ready_since = now_ms();
    schedule_idle(s_ready_since);
}

static void schedule_idle(int64_t now)
{
    s_next_glitch = now + rnd(GLITCH_MIN_MS, GLITCH_MAX_MS);
    s_next_hm = now + rnd(HM_MIN_MS, HM_MAX_MS);
    s_next_yawn = now + TIRED_AFTER_MS + rnd(0, YAWN_MIN_MS);
}

static void stop_idle(void)
{
    if (s_nbands) {
        restore_bands();
    }
    s_glitch_ticks = s_hm_ticks = s_yawn_ticks = 0;
}

void ui_set_mode(ui_mode_t mode, const char *detail)
{
    stop_idle();
    if (mode == UI_READY) {
        s_ready_since = now_ms();
        schedule_idle(s_ready_since);
    }
    static const uint16_t borders[] = {
        [UI_READY] = 0, [UI_LISTENING] = COLOR_RED, [UI_THINKING] = COLOR_DYELLOW,
        [UI_SPEAKING] = 0, [UI_ERROR] = COLOR_RED,
    };
    s_mode = mode;
    s_level = 0;
    s_blink_step = 0;
    draw_border(borders[mode]);
    draw_eyes(mode == UI_THINKING ? FACE_EYES_HALF : FACE_EYES_OPEN);
    if (mode != UI_SPEAKING) {
        draw_mouth(FACE_MOUTH_CLOSED);
    }
    // Nur Hinweise zum Zustand zeigen (Fehler, Verbinden, Update), keinen Gesprächstext
    if (detail && (mode == UI_ERROR || mode == UI_THINKING)) {
        show_note(detail, mode == UI_ERROR ? COLOR_RED : COLOR_YELLOW);
    } else if (mode == UI_ERROR) {
        show_note("FEHLER", COLOR_RED);
    } else {
        hide_note();
    }
}

void ui_set_status(bool wifi, int rssi, bool server, int ping_ms, int volume)
{
    static int last_bars = -1, last_server = -1, last_vol = -1;
    int bars = !wifi ? 0 : rssi > -55 ? 4 : rssi > -65 ? 3 : rssi > -75 ? 2 : 1;
    bool changed = bars != last_bars || (int)server != last_server || volume != last_vol;
    bool first = last_vol < 0;
    last_bars = bars;
    last_server = server;
    last_vol = volume;
    // Ohne Verbindung bleibt die Leiste stehen, sonst nur kurz nach einer Änderung
    bool keep = !wifi || !server;
    if (!(changed && !first) && !keep) {
        return;
    }
    display_fill_rect(0, 0, FACE_SIZE, BAR_H, COLOR_DGRAY);
    for (int i = 0; i < 4; i++) {
        int h = 5 + 4 * i;
        display_fill_rect(6 + i * 7, 20 - h, 5, h, i < bars ? COLOR_WHITE : COLOR_BLACK);
    }
    display_fill_rect(44, 7, 10, 10, server ? COLOR_GREEN : COLOR_RED);
    char buf[16];
    snprintf(buf, sizeof(buf), "VOL %3d", volume);
    display_text(FACE_SIZE - 7 * 12 - 4, 5, buf, COLOR_WHITE, COLOR_DGRAY, 2);
    s_bar_until = now_ms() + BAR_SHOW_MS;
}

void ui_set_level(int level)
{
    s_level = level;
}

void ui_clear_text(void) {}
void ui_add_question(const char *utf8) { (void)utf8; }
void ui_append_answer(const char *utf8) { (void)utf8; }

// Mundstellung aus dem Pegel der Antwort. O und E kommen gelegentlich statt
// halb und weit offen dazu, MBP manchmal statt geschlossen, damit es nicht mechanisch wirkt.
static face_mouth_t mouth_for_level(int level)
{
    if (level < 12) {
        return (s_mouth != FACE_MOUTH_CLOSED && rnd(0, 9) == 0) ? FACE_MOUTH_MBP : FACE_MOUTH_CLOSED;
    }
    if (level < 45) {
        return rnd(0, 6) == 0 ? FACE_MOUTH_E : FACE_MOUTH_HALF;
    }
    return rnd(0, 4) == 0 ? FACE_MOUTH_O : FACE_MOUTH_WIDE;
}

// Lebenszeichen im Ruhezustand; true, solange gerade eines läuft (dann nicht blinzeln)
static bool idle_tick(int64_t now)
{
    if (s_mode != UI_READY || s_bar_until) {
        if (s_nbands) {
            restore_bands();          // Statusleiste kam mitten in eine Störung
            s_glitch_ticks = 0;
        }
        return false;
    }
    if (s_glitch_ticks > 0) {
        if (--s_glitch_ticks == 0) {
            restore_bands();
            s_next_glitch = now + rnd(GLITCH_MIN_MS, GLITCH_MAX_MS);
        } else {
            glitch_frame();
        }
        return true;
    }
    if (s_yawn_ticks > 0) {
        // Gähnen: Augen halb, Mund rund, dann kurz zu, wieder auf
        int t = s_yawn_ticks--;
        if (t == 36) {
            draw_eyes(FACE_EYES_HALF);
            draw_mouth(FACE_MOUTH_HALF);
        } else if (t == 32) {
            draw_mouth(FACE_MOUTH_O);
        } else if (t == 20) {
            draw_eyes(FACE_EYES_CLOSED);
        } else if (t == 10) {
            draw_mouth(FACE_MOUTH_CLOSED);
        } else if (t == 4) {
            draw_eyes(FACE_EYES_HALF);
        } else if (t == 1) {
            draw_eyes(FACE_EYES_OPEN);
            s_next_yawn = now + rnd(YAWN_MIN_MS, YAWN_MAX_MS);
        }
        return true;
    }
    if (s_hm_ticks > 0) {
        if (--s_hm_ticks == 0) {
            draw_mouth(FACE_MOUTH_CLOSED);
            s_next_hm = now + rnd(HM_MIN_MS, HM_MAX_MS);
        }
        return true;
    }
    if (s_blink_step) {
        return false;             // laufendes Blinzeln erst beenden
    }
    if (now >= s_next_glitch) {
        s_glitch_ticks = rnd(3, 7);
        glitch_frame();
        return true;
    }
    if (now >= s_next_yawn && now - s_ready_since >= TIRED_AFTER_MS) {
        s_yawn_ticks = 36;        // knapp 2 s
        return true;
    }
    if (now >= s_next_hm) {
        draw_mouth(FACE_MOUTH_MBP);
        s_hm_ticks = rnd(5, 9);
        return true;
    }
    return false;
}

void ui_tick(void)
{
    int64_t now = now_ms();
    bool busy = idle_tick(now);

    if (s_mode == UI_SPEAKING && now - s_mouth_since >= MOUTH_HOLD_MS) {
        face_mouth_t m = mouth_for_level(s_level);
        // innerhalb derselben Öffnung nicht ständig zwischen den Varianten springen
        bool same_class = (m == FACE_MOUTH_HALF || m == FACE_MOUTH_E) == (s_mouth == FACE_MOUTH_HALF || s_mouth == FACE_MOUTH_E)
                          && (m == FACE_MOUTH_WIDE || m == FACE_MOUTH_O) == (s_mouth == FACE_MOUTH_WIDE || s_mouth == FACE_MOUTH_O)
                          && (m == FACE_MOUTH_CLOSED || m == FACE_MOUTH_MBP) == (s_mouth == FACE_MOUTH_CLOSED || s_mouth == FACE_MOUTH_MBP);
        if (!same_class) {
            draw_mouth(m);
        }
    }

    // Blinzeln: halb, zu, zu, halb, offen (je ein Takt von etwa 50 ms)
    if (s_mode != UI_THINKING && !busy) {
        // nach längerer Ruhe öfter blinzeln, wie müde
        if (s_blink_step == 0 && now >= s_next_blink) {
            s_blink_step = 1;
        }
        if (s_blink_step > 0) {
            static const face_eyes_t seq[] = {FACE_EYES_HALF, FACE_EYES_CLOSED, FACE_EYES_CLOSED, FACE_EYES_HALF, FACE_EYES_OPEN};
            draw_eyes(seq[s_blink_step - 1]);
            if (++s_blink_step > (int)(sizeof(seq) / sizeof(seq[0]))) {
                s_blink_step = 0;
                bool tired = s_mode == UI_READY && now - s_ready_since >= TIRED_AFTER_MS;
                s_next_blink = now + (tired ? rnd(1500, 4000) : rnd(2500, 6500));
            }
        }
    }

    if (s_bar_until && now >= s_bar_until) {
        hide_bar();
    }
}
