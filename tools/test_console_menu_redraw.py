#!/usr/bin/env python3
"""Guard against per-frame console text-layer invalidation on PSP."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "console/console.c").read_text()

assert "static int menu_drawn_choice = -1;" in source
assert "menu_drawn_choice = -1;" in source[source.index("static void open_menu(void)"):source.index("/* A pick:")]
run_menu = source[source.index("static void run_menu(void)"):source.index("/* ---- OPTIONS:")]
assert "if (menu_drawn_choice != menu_choice)\n\t\tdraw_menu();" in run_menu

draw_menu = source[source.index("static void draw_menu(void)"):source.index("static void erase_menu(void)")]
assert "const int previous_choice = menu_drawn_choice;" in draw_menu
assert "if (previous_choice < 0)" in draw_menu
assert "menu_items[previous_choice], MENU_TEXT" in draw_menu
assert "menu_items[menu_choice], MENU_CHOSEN" in draw_menu
assert "menu_drawn_choice = menu_choice;" in draw_menu

# The policy draws all rows once, none while idle, and only the two changed
# labels when the selection moves. The old code redrew all rows every frame.
def labels_to_recolour(previous, current, count=3):
    if previous == current:
        return []
    if previous < 0:
        return list(range(count))
    return [previous, current]

assert labels_to_recolour(-1, 0) == [0, 1, 2]
assert labels_to_recolour(0, 0) == []
assert labels_to_recolour(0, 1) == [0, 1]
assert labels_to_recolour(2, 0) == [2, 0]
assert labels_to_recolour(1, 2, 4) == [1, 2]

# The other static console pages had the same erase-then-rewrite pattern.
# Guard that they are now drawn only when their displayed state changes.
assert "static bool options_drawn;" in source
run_options = source[source.index("static void run_options(void)"):source.index("/* ---- TIME ATTACK ----")]
assert "redraw = !options_drawn || previous_choice != option_choice || step != 0;" in run_options
assert "if (redraw)" in run_options and "options_drawn = true;" in run_options
assert "static bool controls_drawn;" in source
run_controls = source[source.index("static void run_controls(void)"):source.index("/* The options:")]
assert "if (!controls_drawn)" in run_controls
assert "controls_drawn = true;" in run_controls
assert "controls_drawn = false;" in run_controls

times = source[source.rindex("static void draw_times(void)"):source.rindex("static void close_times(void)")]
assert "if (times_drawn && times_drawn_blink == blinking)" in times
assert "return; /* (the table is static; only the new-record blink can change it) */" in times
assert "times_drawn = true;" in times
clock = source[source.rindex("static void draw_clock(void)"):source.index("/* From the title's menu:")]
assert "write_centered(CLOCK_ROW, text, MENU_CHOSEN);" in clock
assert "erase_line(CLOCK_ROW);" not in clock

def centered_span(length):
    start = 20 - (length + 1) // 2
    return start, start + length

# TIME ATTACK elapsed text only grows by adding minute digits. Centering it
# this way expands the occupied interval; it never leaves stale tail cells.
for length in range(12, 100):
    old_start, old_end = centered_span(length)
    new_start, new_end = centered_span(length + 1)
    assert new_start <= old_start and new_end >= old_end

print("PASS: title menu text is drawn once, then only when selection changes")
print("PASS: cursor movement redraws only old/new labels; idle frames write no menu text")
print("PASS: OPTIONS and CONTROLS redraw only when their visible state changes")
print("PASS: BEST TIMES redraws only initially and when its blink phase changes")
print("PASS: TIME ATTACK clock no longer clears its entire text row every frame")

# Compile the production draw_menu() body with tiny write stubs. This checks
# actual label/row operations, not just a reimplementation of the redraw policy.
start = source.index("static void draw_menu(void)\n{")
brace = source.index("{", start)
depth = 0
end = None
for pos in range(brace, len(source)):
    if source[pos] == "{":
        depth += 1
    elif source[pos] == "}":
        depth -= 1
        if depth == 0:
            end = pos + 1
            break
assert end is not None
production_draw_menu = source[start:end]
harness = r'''#include <stdint.h>
#include <string.h>
#define MENU_ITEMS 3
#define MENU_ROW 23u
#define MENU_CHOSEN 10u
#define MENU_TEXT 0u
static const char *const menu_items[MENU_ITEMS] = {"START GAME", "TIME ATTACK", "OPTIONS"};
static int menu_drawn_choice = -1;
static int menu_choice;
static int erase_cells, written_chars;
static void erase_line(uint32_t row) { (void)row; erase_cells += 40; }
static void write_centered(uint32_t row, const char *text, uint8_t attr)
{ (void)row; (void)attr; written_chars += (int)strlen(text); }
'''
harness += production_draw_menu
harness += r'''
int main(void)
{
    if (menu_drawn_choice != menu_choice) draw_menu();
    if (erase_cells != 120 || written_chars != 28) return 1;
    if (menu_drawn_choice != menu_choice) draw_menu();
    if (erase_cells != 120 || written_chars != 28) return 2;
    menu_choice = 1;
    if (menu_drawn_choice != menu_choice) draw_menu();
    if (erase_cells != 120 || written_chars != 49) return 3;
    menu_choice = 2;
    if (menu_drawn_choice != menu_choice) draw_menu();
    if (erase_cells != 120 || written_chars != 67) return 4;
    menu_choice = 0;
    if (menu_drawn_choice != menu_choice) draw_menu();
    if (erase_cells != 120 || written_chars != 84) return 5;
    return 0;
}
'''
with tempfile.TemporaryDirectory() as directory:
    cfile = Path(directory) / "menu_test.c"
    executable = Path(directory) / "menu_test"
    cfile.write_text(harness)
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", str(cfile), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print("PASS: production draw_menu() performs 120 clears + 28 chars once, zero idle writes, then 17-21 label chars per cursor move")
