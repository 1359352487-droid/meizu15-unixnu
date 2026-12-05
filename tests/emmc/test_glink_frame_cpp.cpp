#include "rpm_glink_frame.h"
#include <cassert>
int main(){rpm_glink_decoded_frame frame{};size_t bytes=0;
    assert(rpm_glink_decode_frame(nullptr,0,&frame,&bytes)==RPM_FRAME_INVALID);
    assert(rpm_glink_encode_data(1,nullptr,0,nullptr,0,&bytes)==RPM_FRAME_INVALID);
}
