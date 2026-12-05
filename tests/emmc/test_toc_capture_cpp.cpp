#include "rpm_glink_toc_capture.h"
int main()
{
    rpm_glink_toc_snapshot snapshot={};
    return rpm_glink_capture_toc(nullptr,nullptr,0,0,&snapshot)==RPM_TOC_INVALID?0:1;
}
