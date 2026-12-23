#ifndef SETTING_ITEM_H
#define SETTING_ITEM_H

#include <stdbool.h>
#include <stddef.h>

/* Values, enum labels, and read-only display strings must remain valid for the lifetime of the item. */
typedef enum {
    SETTING_INTEGER,
    SETTING_BOOLEAN,
    SETTING_ENUM,
    SETTING_READ_ONLY
} setting_type_t;

typedef struct {
    setting_type_t type;
    union {
        struct {
            int * value;
            int min, max, step;
            bool wrap;
            int display_width;
            const char * suffix;
        } integer;
        struct { bool * value; } boolean;
        struct {
            int * value;
            const char * const * labels;
            size_t count;
        } enumeration;
        struct { const char * text; } read_only;
    } data;
} setting_item_t;

/* Adjust one step in the indicated direction. Returns true if the value changed. */
bool setting_item_adjust(const setting_item_t * item, int direction);
void setting_item_format(const setting_item_t * item, char * buffer, size_t size);

#endif
