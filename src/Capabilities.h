#pragma once

#include "MiniJson.h"
#include "Policy.h"

namespace zb {

json::Value BuildCapabilitiesCatalog(const SecurityPolicy& policy, bool paused,
                                     bool allowBasicResponsesWhilePaused);

}  // namespace zb
