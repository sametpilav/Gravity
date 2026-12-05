#ifndef GRAVITY_GRAVITY_H
#define GRAVITY_GRAVITY_H

#include "gravity/core/allocator.h"
#include "gravity/core/arena.h"
#include "gravity/core/atom.h"
#include "gravity/core/clock.h"
#include "gravity/core/jobs.h"
#include "gravity/core/simd.h"
#include "gravity/core/span.h"
#include "gravity/core/spec_constants.h"
#include "gravity/core/status.h"
#include "gravity/css/css.h"
#include "gravity/dom/dom.h"
#include "gravity/encoding/encoding.h"
#include "gravity/engine/page.h"
#include "gravity/html/html.h"
#include "gravity/layout/layout.h"
#include "gravity/net/net.h"
#include "gravity/paint/paint.h"
#include "gravity/script/script.h"
#include "gravity/url/url.h"

#ifdef __cplusplus
extern "C" {
#endif

enum GravityApiVersion {
    GRAVITY_VERSION_MAJOR = 0,
    GRAVITY_VERSION_MINOR = 1,
    GRAVITY_VERSION_PATCH = 0
};

const char* gravity_version_string(void);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_GRAVITY_H */
