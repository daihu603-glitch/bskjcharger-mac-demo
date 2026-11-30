#pragma once

#include "transport.h"

namespace ota {
ProductInfo lookupProduct(const QByteArray &digest);
}
