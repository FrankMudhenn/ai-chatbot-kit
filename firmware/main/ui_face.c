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
// Im Ruhezustand blinzelt er und macht ab und zu "hm" mit dem Mund. Nach 20 s ohne
// Gespräch schläft er ein (manchmal mit Gähnen): Augen zu, Atmen mit dem Mund, aufsteigende
// "Z", Hintergrundlicht auf 60 %. "Hey Buddy", eine Taste oder eine Antwort weckt ihn sofort.
// Bilder und Zeiten nach dem Schlaf-Paket des Grafikers (assets/face/sleep).

#include "ui.h"

#include <stdio.h>
#include <string.h>
#include "display.h"
#include "esp_log.h"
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

#define HM_MIN_MS       6000      // "hm" mit dem Mund, solange er wach ist
#define HM_MAX_MS       15000
#define SLEEP_AFTER_MS  20000     // so lange ohne Gespräch, dann schläft er ein
#define YAWN_CHANCE     40        // Prozent: vor dem Einschlafen gähnen
#define SLEEP_BRIGHT    15        // Hintergrundlicht im Schlaf in Prozent
#define Z_PAUSE_MIN_MS  3000      // Pause zwischen zwei aufsteigenden "Z"
#define Z_PAUSE_MAX_MS  8000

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

// Lebenszeichen und Schlaf im Ruhezustand
static int64_t s_ready_since;     // seit wann bereit (oder letzter Tastendruck)
static int64_t s_next_hm;
static int s_hm_ticks, s_yawn_ticks;
static enum { AWAKE, FALLING_ASLEEP, ASLEEP } s_sleep;
static int s_sleep_step;
static int64_t s_sleep_until;
static int s_z_step = -1;         // gerade sichtbares "Z" (-1 = keines)
static int64_t s_z_until;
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

// ---------- Schlaf ----------

static const struct {
    int x, y, w, h, offset;
} s_z[FACE_Z_COUNT] = FACE_Z_RECTS;

static void z_show(int i)
{
    if (s_z_step >= 0) {
        restore(s_z[s_z_step].x, s_z[s_z_step].y, s_z[s_z_step].w, s_z[s_z_step].h);
    }
    if (i >= 0) {
        display_image(s_z[i].x, s_z[i].y, s_z[i].w, s_z[i].h, face_data_start + s_z[i].offset, s_z[i].w);
    }
    s_z_step = i;
}

// Einschlafen: wach 400 ms, schläfrig 600 ms, Augen zu 1000 ms (animation.json)
static const struct {
    face_eyes_t eyes;
    int ms;
} s_fall_seq[] = {{FACE_EYES_OPEN, 400}, {FACE_EYES_HALF, 600}, {FACE_EYES_CLOSED, 1000}};

// Atmen im Schlaf: Ruhe 1000, halb 600, einatmen 1000, halb 600 ms (Schleife)
static const struct {
    face_mouth_t mouth;
    int ms;
} s_breath_seq[] = {{FACE_MOUTH_CLOSED, 1000}, {FACE_MOUTH_SLEEP_MID, 600},
                    {FACE_MOUTH_SLEEP_INHALE, 1000}, {FACE_MOUTH_SLEEP_MID, 600}};

// "Z": klein 450, mittel 450, hoch 550 ms
static const int s_z_ms[FACE_Z_COUNT] = {450, 450, 550};

#define N(a) ((int)(sizeof(a) / sizeof((a)[0])))

static void start_falling_asleep(int64_t now)
{
    s_sleep = FALLING_ASLEEP;
    s_sleep_step = 0;
    s_sleep_until = now;
}

static void wake_up(void)
{
    if (s_sleep == AWAKE) {
        return;
    }
    ESP_LOGI("ui", "wacht auf");
    z_show(-1);
    s_sleep = AWAKE;
    draw_eyes(FACE_EYES_OPEN);
    draw_mouth(FACE_MOUTH_CLOSED);
    display_set_brightness(100, 300);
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
    s_next_hm = now + rnd(HM_MIN_MS, HM_MAX_MS);
}

static void stop_idle(void)
{
    s_hm_ticks = s_yawn_ticks = 0;
    wake_up();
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
    static int last_vol_seen = -1;
    int bars = !wifi ? 0 : rssi > -55 ? 4 : rssi > -65 ? 3 : rssi > -75 ? 2 : 1;
    // Schwankende WLAN-Balken allein blenden die Leiste nicht ein, nur Verbindung und Lautstärke
    bool changed = (bars == 0) != (last_bars == 0) || (int)server != last_server || volume != last_vol;
    bool first = last_vol < 0;
    last_bars = bars;
    last_server = server;
    last_vol = volume;
    // Ohne Verbindung bleibt die Leiste stehen, sonst nur kurz nach einer Änderung
    bool keep = !wifi || !server;
    if (!(changed && !first) && !keep) {
        return;
    }
    // Lautstärke per Taste weckt ihn und zählt als Aktivität, schwankendes WLAN nicht
    if (volume != last_vol_seen) {
        stop_idle();
        s_ready_since = now_ms();
        schedule_idle(s_ready_since);
    }
    last_vol_seen = volume;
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

// Lebenszeichen und Schlaf im Ruhezustand; true, solange gerade etwas läuft (dann nicht blinzeln)
static bool idle_tick(int64_t now)
{
    if (s_mode != UI_READY || s_bar_until) {
        return false;
    }
    if (s_sleep == ASLEEP) {
        if (now >= s_sleep_until) {
            s_sleep_step = (s_sleep_step + 1) % N(s_breath_seq);
            draw_mouth(s_breath_seq[s_sleep_step].mouth);
            s_sleep_until = now + s_breath_seq[s_sleep_step].ms;
        }
        if (now >= s_z_until) {
            int next = s_z_step + 1;
            if (next < FACE_Z_COUNT) {
                z_show(next);
                s_z_until = now + s_z_ms[next];
            } else {
                z_show(-1);
                s_z_until = now + rnd(Z_PAUSE_MIN_MS, Z_PAUSE_MAX_MS);
            }
        }
        return true;
    }
    if (s_sleep == FALLING_ASLEEP) {
        if (now >= s_sleep_until) {
            if (s_sleep_step < N(s_fall_seq)) {
                draw_eyes(s_fall_seq[s_sleep_step].eyes);
                if (s_sleep_step == 1) {
                    ESP_LOGI("ui", "schläft ein, Licht %d %%", SLEEP_BRIGHT);
                    display_set_brightness(SLEEP_BRIGHT, 1600);
                }
                s_sleep_until = now + s_fall_seq[s_sleep_step].ms;
                s_sleep_step++;
            } else {
                s_sleep = ASLEEP;
                display_log_brightness();
                s_sleep_step = 0;
                draw_mouth(s_breath_seq[0].mouth);
                s_sleep_until = now + s_breath_seq[0].ms;
                s_z_step = -1;
                s_z_until = now + rnd(Z_PAUSE_MIN_MS, Z_PAUSE_MAX_MS);
            }
        }
        return true;
    }
    if (s_yawn_ticks > 0) {
        // Gähnen: Augen halb, Mund rund, dann kurz zu, wieder auf; danach schläft er ein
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
            start_falling_asleep(now);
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
    if (now - s_ready_since >= SLEEP_AFTER_MS) {
        if (rnd(0, 99) < YAWN_CHANCE) {
            s_yawn_ticks = 36;    // knapp 2 s
        } else {
            start_falling_asleep(now);
        }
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
    if (s_mode != UI_THINKING && !busy && s_sleep == AWAKE) {
        if (s_blink_step == 0 && now >= s_next_blink) {
            s_blink_step = 1;
        }
        if (s_blink_step > 0) {
            static const face_eyes_t seq[] = {FACE_EYES_HALF, FACE_EYES_CLOSED, FACE_EYES_CLOSED, FACE_EYES_HALF, FACE_EYES_OPEN};
            draw_eyes(seq[s_blink_step - 1]);
            if (++s_blink_step > (int)(sizeof(seq) / sizeof(seq[0]))) {
                s_blink_step = 0;
                s_next_blink = now + rnd(2500, 6500);
            }
        }
    }

    if (s_bar_until && now >= s_bar_until) {
        hide_bar();
    }
}
