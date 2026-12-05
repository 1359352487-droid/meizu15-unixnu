#include "emmc_sdm660_pins.h"
#include <cassert>
int main()
{
    emmc_sdm660_pin_snapshot snapshot{};
    assert(emmc_sdm660_sdcc1_pins_apply(nullptr,nullptr,nullptr,EMMC_SDCC1_ACTIVE,&snapshot)==EMMC_PIO_INVALID);
    assert(emmc_sdm660_sdcc1_pins_restore(nullptr,nullptr,nullptr,0,&snapshot)==EMMC_PIO_INVALID);
}
