/*
 * avr-lcd - LCD library for AVR microcontrollers.
 * Copyright (C) 2026 notweerdmonk
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
*/

/**
 * @file avr_lcd.c
 * @author notweerdmonk
 * #brief LCD module driver
 */

#include <avr/io.h>
#include <util/delay.h>

#include <avr_lcd.h>
#include <avr_portable.h>

typedef struct char_buffer {
  char c;
  bool is_dirty;
} char_buffer_t;

typedef struct screen_buffer {
  struct char_buffer buffer[AVR_LCD_ROWS][AVR_LCD_COLS];
} screen_buffer_t;

typedef struct avr_lcd {
#ifdef AVR_LCD_BUFFERED
  struct screen_buffer screen;
  uint8_t row_anchor;
#endif
  struct cursor cursor;

  avr_lcd_pwm_set_value_hook pwm_value_hook;

  struct hardware_repr hw; /* Hardware representation */

  volatile bool clear : 1;
  volatile bool update : 1;
  volatile bool ready : 1;
  volatile bool vscroll : 1;
  volatile bool f3  : 1;
  volatile bool f2  : 1;
  volatile bool f1  : 1;
  volatile bool f0  : 1;

} avr_lcd_t;


static struct avr_lcd lcd;

/*****************************************************************************/

/*
 * NOTE:
 * Always include hardware specific source after definition of struct lcd.
 */
#include LCD_SOURCE

/*****************************************************************************/

#ifdef AVR_LCD_BUFFERED
#define SCREEN(x, y) screen.buffer[y][x]
#endif

#define CURX cursor.col
#define CURY cursor.row

void avr_lcd_put_char(char c) {
  if (lcd.CURX >= AVR_LCD_COLS) {
    lcd.CURX = 0;

#ifdef AVR_LCD_BUFFERED

    if (lcd.row_anchor) {
      lcd.row_anchor = (lcd.row_anchor + 1) % AVR_LCD_ROWS;
    }

    if (lcd.CURY == (AVR_LCD_ROWS - 1)) {
      if (lcd.vscroll) {
        avr_lcd_set_cursor(AVR_LCD_ROWS, 0);
      } else {
        lcd.CURY = 0;
      }
    } else {
      ++lcd.CURY;
    }

#else

    if (++lcd.CURY == AVR_LCD_ROWS) {
        lcd.CURY = 0;
    }

#endif

#ifndef AVR_LCD_BUFFERED
    LCD_PREFIX(set_cursor)(lcd.CURY, lcd.CURX);
#endif
  }

#ifdef AVR_LCD_BUFFERED

  char_buffer_t *p_pixel =
    &lcd.SCREEN(
        lcd.CURX++,
        lcd.row_anchor ? lcd.row_anchor - 1 : lcd.CURY
    );
  if (p_pixel->c != c || lcd.clear) {
    p_pixel->c = c;
    p_pixel->is_dirty = true;
  }

  lcd.update = true;

#else

  LCD_PREFIX(put_char)(c);

#endif

}

void avr_lcd_put_string(char *str) {
  while(*str) avr_lcd_put_char(*str++);
}

void avr_lcd_put_pgm_string(PGM_P s) {
  for (char c = pgm_read_byte(s); c != 0; c = pgm_read_byte(++s)) {
    avr_lcd_put_char(c);
  }
}

void avr_lcd_put_uint(unsigned int u) {
#if (__SIZEOF_INT__ == 1)
  uint8_t digits[4];
#elif (__SIZEOF_INT__ == 2)
  uint8_t digits[6];
#endif
  uint8_t idx = 0;

  if (u == 0) {
    digits[idx++] = 0;
  } else {
    while (u > 0) {
      digits[idx++] = u % 10;
      u /= 10;
    }
  }

  while (idx) {
    avr_lcd_put_char(avr_util_ascii(digits[--idx]));
  }
}

void avr_lcd_put_int(int n) {
  if(n < 0) {
    avr_lcd_put_char('-');
    n = -n;
  }

  avr_lcd_put_uint(n);
}

/* TODO: sprintf with -lprintf_flt or dtostrf, but bigger size */
void avr_lcd_put_float(float f, uint8_t m) {
  /* Fractional part greater than 4 does not work */
  if (m > 4) m = 4;

  avr_lcd_put_int(f);
  avr_lcd_put_char('.');

  f = f - (int)f;
  for (uint8_t i = 0; i < m; i++) {
    f = f * 10;
  }

  avr_lcd_put_int(f);
}

bool avr_lcd_ready() {
  return (bool)lcd.ready;
}

#ifdef AVR_LCD_BUFFERED

void avr_lcd_set_vscroll(bool vscroll) {
  lcd.vscroll = vscroll;
}

#endif /* AVR_LCD_BUFFERED */

cursor_t avr_lcd_get_cursor() {
  return lcd.cursor;
}

uint8_t avr_lcd_get_row_anchor() {
  return lcd.row_anchor;
}

void avr_lcd_set_cursor(uint8_t row, uint8_t col) {
  lcd.CURX = col < AVR_LCD_COLS ? col : AVR_LCD_COLS - 1;
  lcd.CURY = row < AVR_LCD_ROWS ? row : AVR_LCD_ROWS - 1;

#ifndef AVR_LCD_BUFFERED

  LCD_PREFIX(set_cursor)(row, col);

#else

  if (!lcd.vscroll) {
    return;
  }

  /*
   * row_anchor     -> offset into screen buffer that represents the 0th physical
   * row on device graphics RAM
   * r              -> current row index
   * r + row_anchor -> current logical row
   *
   * screen[(r + row_anchor) % NUM_ROWS] = screen[r]
   */
  if (
      row < AVR_LCD_ROWS &&
      row == (lcd.row_anchor + row) % AVR_LCD_ROWS
  ) {
    lcd.update = false;

    /*
     * NOTE
     * This loop should run when row (physical screen row) is less than total
     * number of rows and lcd.row_anchor is not zero
     *
     * Also this loop should not run when lcd.row_anchor is not zero and row is
     * less than total number of rows but the logical screen buffer row is not
     * equal to the physical screen row
     */
    for (
        uint8_t r = 0;
        lcd.row_anchor && r < AVR_LCD_ROWS;
        ++r
    ) {
      for (uint8_t c = 0; c < AVR_LCD_COLS; ++c) {
        char_buffer_t *p1 = &lcd.SCREEN(c, (r + lcd.row_anchor) % AVR_LCD_ROWS);
        char_buffer_t *p2 = &lcd.SCREEN(c, r);
        if (p1->c != p2->c) {
          p1->c = p2->c;
        }
        p1->is_dirty = true;
      }
    }

    lcd.row_anchor = 0;

    lcd.update = false;
  } else {
    lcd.update = false;

    row = (row % AVR_LCD_ROWS) + lcd.row_anchor;
    uint8_t prev_row_anchor = lcd.row_anchor;
    lcd.row_anchor = (row + 1) % AVR_LCD_ROWS;

    for (uint8_t r = 0, clear_row = 0; r < AVR_LCD_ROWS; ++r) {
      if (
          (
            lcd.row_anchor > prev_row_anchor &&
            r >= prev_row_anchor && r < lcd.row_anchor
          ) ||
          (
            lcd.row_anchor < prev_row_anchor &&
            (r >= prev_row_anchor || r < lcd.row_anchor)
          )
      ) {
        clear_row = 1;
      }
      for (uint8_t c = 0; c < AVR_LCD_COLS; ++c) {
        lcd.SCREEN(c, r).is_dirty = true;
        if (clear_row) {
          lcd.SCREEN(c, r).c = ' ';
        }
      }
      clear_row = 0;
    }

    lcd.update = true;
  }

#endif
}

void avr_lcd_force_clear() {
  LCD_PREFIX(clear)();
}

void avr_lcd_clear() {
  lcd.CURX = lcd.CURY = 0;
  lcd.row_anchor = 0;

#ifdef AVR_LCD_BUFFERED

  lcd.clear = true;

#else

  avr_lcd_force_clear();
  LCD_PREFIX(cmd)(LCD_CMD_RETURN_HOME);

#endif
}

void avr_lcd_clear_till(uint8_t n) {
  cursor_t prev_cursor = lcd.cursor;

  while (n--) avr_lcd_put_char(' ');
  avr_lcd_set_cursor(prev_cursor.row, prev_cursor.col);
}

#ifdef AVR_LCD_BUFFERED

void avr_lcd_display() {
  bool set_ddram = true;

  if (lcd.clear) {
    LCD_PREFIX(clear)();
  }

  if (!lcd.update) {
    return;
  }

  for (uint8_t row = 0, lcd_row  = 0; row < AVR_LCD_ROWS; row++) {
    lcd_row = (lcd.row_anchor + row) % AVR_LCD_ROWS;
    set_ddram = true;

    for (uint8_t col = 0; col < AVR_LCD_COLS; col++) {
      if (lcd.SCREEN(col, row).is_dirty) {
        if (set_ddram) {
          LCD_PREFIX(set_cursor)(lcd_row, col);
          set_ddram = false;
        }

        LCD_PREFIX(put_char)(lcd.SCREEN(col, row).c);
        lcd.SCREEN(col, row).is_dirty = false;
      } else {
        if (lcd.clear) {
          lcd.SCREEN(col, row).c = ' ';
        }

        set_ddram = true;
      }
    }
  }

  lcd.clear = lcd.update = false;
}

#endif /* AVR_LCD_BUFFERED */

avr_lcd_pwm_set_value_hook
avr_lcd_set_pwm_set_value_hook(avr_lcd_pwm_set_value_hook hook) {
  avr_lcd_pwm_set_value_hook prev_hook = lcd.pwm_value_hook;
  lcd.pwm_value_hook = hook;
  return prev_hook;
}

void avr_lcd_set_brightness(uint8_t value) {
  if (lcd.pwm_value_hook) {
    lcd.pwm_value_hook(value);
  }
}
