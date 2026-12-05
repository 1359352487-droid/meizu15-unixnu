#include "rpm_ldo_apply.h"
int main()
{
    rpm_ldo_ack_state state={};
    return rpm_ldo_ack_init(&state,0,0,0,nullptr,nullptr)==RPM_LDO_APPLY_INVALID?0:1;
}
