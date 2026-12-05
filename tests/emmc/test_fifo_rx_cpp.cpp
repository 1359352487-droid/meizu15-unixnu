#include "rpm_glink_fifo_rx.h"
int main()
{
    rpm_glink_rx_session session={};
    return rpm_glink_fifo_receive(&session,nullptr,nullptr,nullptr,0,nullptr,0,nullptr,nullptr)==RPM_FIFO_INVALID?0:1;
}
