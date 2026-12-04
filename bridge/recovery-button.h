#ifndef G01PRO_RECOVERY_BUTTON_H
#define G01PRO_RECOVERY_BUTTON_H

enum {
    G01PRO_BUTTON_SAMPLE_MS = 20,
    G01PRO_BUTTON_DEBOUNCE = 2,
    G01PRO_BUTTON_MAX_PRESS = 500 / G01PRO_BUTTON_SAMPLE_MS,
    G01PRO_BUTTON_MAX_GAP = 1400 / G01PRO_BUTTON_SAMPLE_MS,
    G01PRO_BUTTON_WINDOW = 7000 / G01PRO_BUTTON_SAMPLE_MS,
    G01PRO_FIRST_TAP_FEEDBACK = 120 / G01PRO_BUTTON_SAMPLE_MS,
};

typedef struct {
    unsigned int raw_pressed;
    unsigned int stable_pressed;
    unsigned int debounce;
    unsigned int armed;
    unsigned int press_ticks;
    unsigned int gap_ticks;
    unsigned int clicks;
} g01pro_button_t;

static int g01pro_button_sample(g01pro_button_t *button, unsigned int pressed)
{
    if (pressed != button->raw_pressed) {
        button->raw_pressed = pressed;
        button->debounce = 0;
    }
    if (button->debounce < G01PRO_BUTTON_DEBOUNCE) {
        button->debounce++;
    }
    if (button->stable_pressed) {
        button->press_ticks++;
    }
    if (button->clicks && ++button->gap_ticks > G01PRO_BUTTON_MAX_GAP) {
        button->clicks = 0;
    }
    if (button->debounce < G01PRO_BUTTON_DEBOUNCE || pressed == button->stable_pressed) {
        return 0;
    }

    button->stable_pressed = pressed;
    if (pressed) {
        button->press_ticks = 0;
        return 0;
    }
    if (!button->armed || button->press_ticks > G01PRO_BUTTON_MAX_PRESS) {
        button->armed = 1;
        button->clicks = 0;
        return 0;
    }
    button->gap_ticks = 0;
    return ++button->clicks == 2;
}

#endif
