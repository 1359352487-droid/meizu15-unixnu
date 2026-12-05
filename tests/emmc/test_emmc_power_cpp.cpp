#include "emmc_sdm660_power.h"
#include <cassert>
int main()
{
    emmc_sdm660_power_clear_report report{};
    assert(emmc_sdm660_power_clear_captured(nullptr,nullptr,nullptr,EMMC_PWR_BUS_ON,&report)==EMMC_PIO_INVALID);
}
