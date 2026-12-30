// SPDX-License-Identifier: GPL-3.0-only
#pragma once

/* Coordinates on the 480-unit menu grid. Reserve y=424 for key hints. */
enum { UI_LEFT = 16, UI_RIGHT = 464, UI_COLUMNS = (UI_RIGHT - UI_LEFT) / 24,
       UI_BODY_Y = 68, UI_LINE = 44, UI_FOOTER = 424 };

typedef struct {
    const char *const *parts;
    int count, index;
    size_t offset;
} UiParagraph;

/* Legacy strings were split to fit the old LCD. Treat those breaks as spaces.
 * Keep the cursor on the next whole word, splitting only oversized tokens. */
static void ui_paragraph_from(UiParagraph *text, int y)
{
    char row[UI_COLUMNS + 1];
    int used = 0;
    while (text->index < text->count) {
        const char *part = text->parts[text->index];
        if (part) text->offset += strspn(part + text->offset, " \r\n\t");
        if (!part || !part[text->offset]) {
            ++text->index;
            text->offset = 0;
            continue;
        }
        const char *word = part + text->offset;
        size_t length = strcspn(word, " \r\n\t");
        bool space = used && !strchr(".,!?;:)]", *word);
        if (used && used + space + length > UI_COLUMNS) {
            row[used] = 0;
            grid_text(row, UI_LEFT, y, 1, UI_RIGHT, 2, false);
            used = 0;
            y += UI_LINE;
            if (y + UI_LINE > UI_FOOTER) return;
            continue;
        }
        if (space) row[used++] = ' ';
        if (length > UI_COLUMNS) length = UI_COLUMNS;
        memcpy(row + used, word, length);
        used += length;
        text->offset += length;
    }
    if (used) {
        row[used] = 0;
        grid_text(row, UI_LEFT, y, 1, UI_RIGHT, 2, false);
    }
}

static void ui_paragraph_page(UiParagraph *text)
{
    ui_paragraph_from(text, UI_BODY_Y);
}
