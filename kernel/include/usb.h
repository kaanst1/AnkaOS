#pragma once
#include <stdint.h>
#include <stdbool.h>

// USB: xHCI denetleyici + HID önyükleme (boot) protokolü klavye/fare.
int usb_init(void);                 // bulunan xHCI denetleyici sayısı; aygıtları sayar, "usb" görevini başlatır

struct usb_dev_info {
    int controller, port, slot;
    const char *speed;
    uint16_t vendor, product;
    bool keyboard, mouse;
    bool hub;
    uint8_t dev_class;
};
int usb_list(struct usb_dev_info *out, int max);
void usb_stats(uint64_t *kbd_reports, uint64_t *mouse_reports);
