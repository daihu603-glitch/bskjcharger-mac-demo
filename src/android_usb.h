#pragma once

#include "transport.h"

namespace ota {

bool usbPermissionPending();
void retryUsbPermission();

} // namespace ota
