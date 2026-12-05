#include "rpm_ldo_votes.h"
int main()
{
    rpm_ldo_aggregate output={};
    return rpm_ldo_aggregate_votes(nullptr,nullptr,0,&output)==RPM_LDO_INVALID?0:1;
}
