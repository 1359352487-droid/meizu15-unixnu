#include "rpm_message_codec.h"
#include <cassert>
int main()
{
    rpm_message_reply reply{};
    assert(rpm_message_decode_reply(RPM_MESSAGE_V0,2,nullptr,0,&reply)==RPM_CODEC_INVALID);
    size_t size=0;
    assert(rpm_message_encode_u32(RPM_MESSAGE_V0,2,0,1,1,nullptr,0,nullptr,0,&size)==RPM_CODEC_INVALID);
}
