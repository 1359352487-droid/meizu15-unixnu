#include "rpm_glink_fifo_tx.h"
#include <cassert>
int main(){assert(rpm_glink_fifo_send(nullptr,nullptr,nullptr,nullptr,0,nullptr,0,nullptr)==RPM_FIFO_INVALID);}
