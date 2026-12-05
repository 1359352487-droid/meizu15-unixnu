#include "rpm_exchange.h"
#include <cassert>
int main(){rpm_exchange_session session=RPM_EXCHANGE_SESSION_INIT;
    rpm_message_reply reply{};rpm_exchange_report report{};
    assert(rpm_exchange_u32(&session,nullptr,nullptr,RPM_MESSAGE_V0,0,1,1,nullptr,0,100,10,&reply,&report)==RPM_EXCHANGE_INVALID);
}
