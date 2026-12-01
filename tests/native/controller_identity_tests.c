#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../headset/app/src/main/cpp/controller_identity.h"

int main(void) {
    SurviveObject left = {.object_type = SURVIVE_OBJECT_TYPE_CONTROLLER,
                         .object_subtype = SURVIVE_OBJECT_SUBTYPE_KNUCKLES_L};
    SurviveObject right = {.object_type = SURVIVE_OBJECT_TYPE_CONTROLLER,
                          .object_subtype = SURVIVE_OBJECT_SUBTYPE_KNUCKLES_R};
    /* Deliberately reverse discovery order, including after re-enumeration. */
    strcpy(left.codename, "WM1");
    strcpy(right.codename, "WM0");
    assert(source_for_object(&left) == 1);
    assert(source_for_object(&right) == 2);
    strcpy(left.codename, "WM3");
    strcpy(right.codename, "KN0");
    assert(source_for_object(&left) == 1);
    assert(source_for_object(&right) == 2);
    SurviveObject pending = {.object_type = SURVIVE_OBJECT_TYPE_CONTROLLER};
    strcpy(pending.codename, "WM0");
    assert(source_for_object(&pending) == 0);
    pending.object_subtype = SURVIVE_OBJECT_SUBTYPE_KNUCKLES_R;
    assert(source_for_object(&pending) == 2);
    pending.object_type = SURVIVE_OBJECT_TYPE_OTHER;
    assert(source_for_object(&pending) == 0);
    pending.object_type = SURVIVE_OBJECT_TYPE_HMD;
    assert(source_for_object(&pending) == 3);
    assert(source_for_object(NULL) == 0);
    left.object_subtype = SURVIVE_OBJECT_SUBTYPE_WAND;
    assert(source_for_object(&left) == 0);
    puts("PASS physical hand routing: reversed/repeated enumeration, pending model, unsupported model, non-controller, HMD and null");
    return 0;
}
