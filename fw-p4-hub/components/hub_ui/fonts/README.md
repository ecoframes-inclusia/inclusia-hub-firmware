# hub_ui fonts

The `ui_font_*.c` files are **generated**: do not edit them by hand. Regenerate them with
`python tools/fonts/make_ui_fonts.py` (or `... make_ui_fonts.py hifi` for one family).

## ui_font_intl_20 / 28 / 40
- **What they add:** the glyphs that LVGL's built-in Montserrat (ASCII only) lacks: Latin-1 and
  Latin Extended-A, Greek (monotonic, with tonos and dialytika), basic Cyrillic, and « » – — ‘ ’
  “ ” … · €.
- **How they are used:** `ui_fonts.c` (`ui_fonts_init`) attaches them as LVGL fallback fonts to
  Montserrat 20 / 28 / 40 (`ui_font_m`, `ui_font_l`, `ui_font_xl`), so Latin text keeps Montserrat.
- **Source:** Noto Sans Medium, the same weight as LVGL's Montserrat-Medium.
- **License:** SIL Open Font License 1.1, see [OFL.txt](OFL.txt).

## ui_font_hifi_20 / 28 / 40
- **What they are:** ASCII, Latin-1, Greek and the punctuation above in **Manrope**: Regular at
  20 px, Light at 28 and 40 px. Used by the Hi-Fi blue theme (`ui_font_hifi_m`, `ui_font_hifi_l`,
  `ui_font_hifi_xl`).
- **Fallback:** `ui_fonts.c` gives them the Montserrat + Noto Sans fonts above as fallback: LVGL's
  symbols (arrows, icons), Latin Extended-A and Cyrillic then come from there, in Noto's heavier
  weight. Leaving those two blocks out of Manrope saves about 130 KB of flash.
- **License:** SIL Open Font License 1.1, see [OFL-Manrope.txt](OFL-Manrope.txt).

## ui_font_inc_12 / 13 / 14 / 16 / 20, ui_font_inc_num_17
- **What they are:** the "inclusia" theme's text, the Show Player's Cinema look: Noto Sans Regular with Latin-1,
  Latin Extended-A, Greek, basic Cyrillic and the punctuation above. `ui_font_inc_num_17` holds only what a level
  needs (digits, the minus sign, the point) for the numbers in fixed boxes: Noto's digits all have the same width.
- **License:** SIL Open Font License 1.1, see [OFL.txt](OFL.txt).

## ui_font_inc_icons_14 / 16 / 22
- **What they are:** the few icons the "inclusia" theme draws (a check, a cross, an error and a warning mark, headphones,
  a smartphone, a speaker, the line out), from **Material Symbols Outlined**, weight 300. `ui_fonts.c` attaches each as the
  fallback of the text font of its size, so a label can mix words and icons.
- **License:** Apache License 2.0, <https://www.apache.org/licenses/LICENSE-2.0>. Copyright Google LLC. A subset converted
  to LVGL's format; the glyphs are not otherwise changed.

All families are converted with lv_font_conv 1.5.3 at 4 bpp, uncompressed, with the same options
LVGL uses for its built-in fonts. The source files are pinned by SHA-256 in the script.
