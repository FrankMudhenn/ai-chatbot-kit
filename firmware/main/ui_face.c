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
// Im Ruhezustand zeigt er Lebenszeichen: Er schaut gelegentlich nach links oder rechts
// (Drehbilder aus assets/face/idle), macht ab und zu "hm" mit dem Mund und wird nach
// längerer Ruhe müde (Gähnen, häufigeres Blinzeln).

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

#define LOOK_MIN_MS     8000      // Abstand zwischen zwei Blicken zur Seite
#define LOOK_MAX_MS     25000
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
static int64_t s_next_look, s_next_hm, s_next_yawn;
static int s_look_step;           // 0 = schaut geradeaus, sonst Schritt der Kopfdrehung
static bool s_look_right;
static int64_t s_look_step_until;
static bool s_turned;             // gerade ist ein Drehbild zu sehen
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

// ---------- Kopfdrehung ----------

static void draw_turn(face_turn_t t)
{
    const uint8_t *p = face_data_start + FACE_TURN_OFFSET + (size_t)t * FACE_TURN_W * FACE_TURN_H * 2;
    display_image(FACE_TURN_X, FACE_TURN_Y, FACE_TURN_W, FACE_TURN_H, p, FACE_TURN_W);
    s_turned = true;
}

// zurück zur Mittelstellung: Grundbild, Augen und Mund
static void draw_center(void)
{
    restore(FACE_TURN_X, FACE_TURN_Y, FACE_TURN_W, FACE_TURN_H);
    draw_eyes(s_eyes);
    redraw_mouth();
    s_turned = false;
}

// Ablauf wie in animation.json des Grafikpakets: 15, 30, 45 (lange), 30, 15, Mitte
static const struct {
    int stage;                    // 0..2 = 15/30/45 Grad, -1 = Mitte
    int ms;
} s_look_seq[] = {{0, 130}, {1, 130}, {2, 850}, {1, 130}, {0, 130}, {-1, 100}};
#define LOOK_STEPS ((int)(sizeof(s_look_seq) / sizeof(s_look_seq[0])))

static void look_show(int step)
{
    int stage = s_look_seq[step].stage;
    if (stage < 0) {
        draw_center();
    } else {
        draw_turn((face_turn_t)((s_look_right ? FACE_TURN_RIGHT_15 : FACE_TURN_LEFT_15) + stage));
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
    s_next_look = now + rnd(LOOK_MIN_MS, LOOK_MAX_MS);
    s_next_hm = now + rnd(HM_MIN_MS, HM_MAX_MS);
    s_next_yawn = now + TIRED_AFTER_MS + rnd(0, YAWN_MIN_MS);
}

static void stop_idle(void)
{
    s_hm_ticks = s_yawn_ticks = s_look_step = 0;
    if (s_turned) {
        draw_center();
    }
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
    if (s_look_step || s_turned) {
        s_look_step = 0;              // Blick zur Seite abbrechen, die Leiste liegt über der Mitte
        draw_center();
        s_next_look = now_ms() + rnd(LOOK_MIN_MS, LOOK_MAX_MS);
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
        return false;
    }
    if (s_look_step > 0) {
        if (now >= s_look_step_until) {
            if (s_look_step >= LOOK_STEPS) {
                s_look_step = 0;
                s_next_look = now + rnd(LOOK_MIN_MS, LOOK_MAX_MS);
            } else {
                look_show(s_look_step);
                s_look_step_until = now + s_look_seq[s_look_step].ms;
                s_look_step++;
            }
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
    if (now >= s_next_look) {
        s_look_right = rnd(0, 1);
        look_show(0);
        s_look_step_until = now + s_look_seq[0].ms;
        s_look_step = 1;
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
