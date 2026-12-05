#include "rpm_glink_channel.h"
#include <cassert>
int main(){rpm_glink_channel channel{};
    assert(!rpm_glink_channel_ready(&channel));
    assert(rpm_glink_channel_init(nullptr,1,1,0,100)==RPM_CHANNEL_INVALID);
}
