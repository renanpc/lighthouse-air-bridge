#ifndef PIMAX_CONTROLLER_IDENTITY_H
#define PIMAX_CONTROLLER_IDENTITY_H

#include "libsurvive/survive.h"

/* Wire sources are physical hands, never receiver/enumeration indices.
   libsurvive obtains the subtype from the controller's model configuration.
   Unknown models stay unassigned until that configuration has been decoded. */
static inline int source_for_object(const SurviveObject *object) {
    if (!object) return 0;
    if (object->object_type == SURVIVE_OBJECT_TYPE_HMD) return 3;
    if (object->object_type != SURVIVE_OBJECT_TYPE_CONTROLLER) return 0;
    switch (object->object_subtype) {
        case SURVIVE_OBJECT_SUBTYPE_KNUCKLES_L: return 1;
        case SURVIVE_OBJECT_SUBTYPE_KNUCKLES_R: return 2;
        default: return 0;
    }
}

#endif
