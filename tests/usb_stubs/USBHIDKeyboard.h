#pragma once

#include "fake_usb.h"

class USBHIDKeyboard {
public:
    void begin() { fake_usb::descriptorBegan = true; }
};
