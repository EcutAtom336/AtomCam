#include "setting_item.h"

#include <stdint.h>
#include <stdio.h>

bool setting_item_adjust(const setting_item_t * item, int direction)
{
    if(!item || !direction) return false;
    switch(item->type) {
    case SETTING_READ_ONLY:
        return false;
    case SETTING_INTEGER: {
        int * value = item->data.integer.value;
        int min = item->data.integer.min, max = item->data.integer.max;
        int step = item->data.integer.step;
        if(!value || min > max || step <= 0) return false;
        int64_t next = (int64_t)*value + (direction > 0 ? (int64_t)step : -(int64_t)step);
        if(next < min) next = item->data.integer.wrap ? max : min;
        if(next > max) next = item->data.integer.wrap ? min : max;
        if(*value == next) return false;
        *value = (int)next;
        return true;
    }
    case SETTING_BOOLEAN:
        if(!item->data.boolean.value) return false;
        *item->data.boolean.value = !*item->data.boolean.value;
        return true;
    case SETTING_ENUM: {
        int * value = item->data.enumeration.value;
        size_t count = item->data.enumeration.count;
        if(!value || !item->data.enumeration.labels || !count || count > INT32_MAX) return false;
        int next;
        if(*value < 0 || (size_t)*value >= count) next = 0;
        else if(direction > 0) next = (size_t)*value + 1 == count ? 0 : *value + 1;
        else next = *value == 0 ? (int)count - 1 : *value - 1;
        if(*value == next) return false;
        *value = next;
        return true;
    }
    }
    return false;
}

void setting_item_format(const setting_item_t * item, char * buffer, size_t size)
{
    if(!buffer || !size) return;
    buffer[0] = '\0';
    if(!item) return;
    switch(item->type) {
    case SETTING_INTEGER:
        if(item->data.integer.value) {
            int width = item->data.integer.display_width;
            if(width < 0) width = 0;
            if(width > 32) width = 32;
            snprintf(buffer, size, "%0*d%s", width, *item->data.integer.value,
                     item->data.integer.suffix ? item->data.integer.suffix : "");
        }
        break;
    case SETTING_BOOLEAN:
        if(item->data.boolean.value)
            snprintf(buffer, size, "%s", *item->data.boolean.value ? "ON" : "OFF");
        break;
    case SETTING_READ_ONLY:
        if(item->data.read_only.text)
            snprintf(buffer, size, "%s", item->data.read_only.text);
        break;
    case SETTING_ENUM:
        if(item->data.enumeration.value && item->data.enumeration.labels &&
           *item->data.enumeration.value >= 0 &&
           (size_t)*item->data.enumeration.value < item->data.enumeration.count &&
           item->data.enumeration.labels[*item->data.enumeration.value])
            snprintf(buffer, size, "%s", item->data.enumeration.labels[*item->data.enumeration.value]);
        break;
    }
}
