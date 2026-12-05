#include "rpm_glink_transport.h"
int main()
{
    rpm_glink_transport link={};
    return rpm_glink_transport_init(&link,nullptr,nullptr,nullptr,0,0,0,0,0,0,nullptr,nullptr)==RPM_LINK_INVALID &&
        rpm_glink_transport_exchange_ops.send && !rpm_glink_transport_ready(&link)?0:1;
}
