/* Notes against the loop's grid and its end: what was played short must not come back held. SNAP moves a
 * note-on to the grid, and its note-off has to stay after it, or the note sounds until the loop comes round.
 * Run by tests/run_tests.sh: the core alone, its panel worked as a hand would. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../core/internal.h"
#include "../core/h1.h"

static int fails, checks;
#define CHECK(c, what) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, what); } } while (0)
static uint64_t smp;
static uint32_t ms;
static double on_at[128], held[128];
static int ons[128];
static double now(void) { return (double)smp * 1000.0 / 44100.0; }
static void midi(uint8_t s, uint8_t n, uint8_t v)
{
    n &= 127;
    if ((s & 0xF0) == 0x90 && v) { ons[n]++; on_at[n] = now(); }
    else if (((s & 0xF0) == 0x80 || (s & 0xF0) == 0x90) && on_at[n] >= 0) {
        if (now() - on_at[n] > held[n]) held[n] = now() - on_at[n];
        on_at[n] = -1;
    }
}
static void until(double at)
{
    static int32_t out[256];
    while (now() < at) { h1_render(out, 128); smp += 128; if ((smp / 128) % 6 == 0) h1_frame(ms += 17); }
}
static void tap(int b) { h1_button(b, 1); until(now() + 30); h1_button(b, 0); until(now() + 30); }
static void reset(void) { int i; for (i = 0; i < 128; i++) { on_at[i] = -1; held[i] = 0; ons[i] = 0; } }

/* a 1-bar take at 120: a first note on the bar, then key 7 down at `at` ms for `len`. Then one pass heard. */
static double pass(int layers_on, int snap, double at, double len, int *n)
{
    double t0;
    h1_init(44100);
    h1_midi_out(midi);
    smp = 0; ms = 0;
    st.glo[0] = 120; st.seq[1] = 0; st.seq[3] = (uint8_t)snap; st.seq[5] = CLICK_OFF; st.seq[6] = (uint8_t)layers_on;
    until(200);
    tap(H1_BTN_REC);
    t0 = now();
    h1_key(0, 1); until(t0 + 100); h1_key(0, 0);
    until(t0 + at); h1_key(7, 1); until(t0 + at + len); h1_key(7, 0);
    until(t0 + 2000 - 5);                    /* one bar: the take closes itself, and it plays */
    until(t0 + 2000 + 30);
    reset();
    until(t0 + 4000 + 30);
    reset();
    until(t0 + 6000 + 30);
    *n = ons[60];
    return held[60];
}

int main(void)
{
    static const double AT[] = {440, 460, 700, 930, 1190, 1950}, LEN[] = {20, 35, 60};
    int L, s, a, l, n;
    for (L = 0; L < 2; L++)
        for (s = 0; s < 3; s++)
            for (a = 0; a < 6; a++)
                for (l = 0; l < 3; l++) {
                    double h = pass(L, s, AT[a], LEN[l], &n);
                    if (AT[a] + LEN[l] > 1985) continue;   /* (still down as the take closes) */
                    checks++;
                    if (n != 1 || h > LEN[l] + 260.0) {
                        fails++;
                        printf("FAIL layers %d snap %d: played at %.0f ms for %.0f ms, comes back %d times, held %.0f ms\n", L, s, AT[a], LEN[l], n, h);
                    }
                }
    printf("held: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
