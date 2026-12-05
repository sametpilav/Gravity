#ifndef GRAVITY_DOM_INTERNAL_HPP
#define GRAVITY_DOM_INTERNAL_HPP

#include "gravity/dom/dom.h"

namespace gravity::dom_internal {

struct DomRuntimeState;

DomRuntimeState* create_runtime_state(const GravityAllocator* alloc);
void destroy_runtime_state(DomRuntimeState* state, const GravityAllocator* alloc);

void notify_mutation(GravityDocument* doc,
                     DomRuntimeState* state,
                     GravityNodeId target,
                     GravityMutationKind kind,
                     const char* attr_name,
                     size_t attr_len,
                     const char* old_val,
                     size_t old_len);

} /* namespace gravity::dom_internal */

#endif /* GRAVITY_DOM_INTERNAL_HPP */
