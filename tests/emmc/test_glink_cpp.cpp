#include "rpm_glink_layout.h"
#include <cassert>
int main()
{
    rpm_glink_layout result{};
    assert(rpm_glink_parse_toc(nullptr,0,0,&result)==RPM_GLINK_INVALID);
    assert(rpm_glink_plan_tx(64,0,0,8,nullptr)==RPM_GLINK_INVALID);
}
