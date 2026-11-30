/* SPDX-License-Identifier: MIT */
#include "emmc_identify.h"
#include <cassert>

static_assert(sizeof(emmc_card_info)==48,"card-info C/C++ layout");
int main()
{
    emmc_identify_options options{};
    emmc_card_info info{};
    uint32_t response[4]{};
    assert(emmc_identify_card(nullptr,&options,&info)==EMMC_PIO_INVALID);
    assert(emmc_pio_command(nullptr,0,0,response)==EMMC_PIO_INVALID);
    assert(emmc_pio_read_ext_csd(nullptr,nullptr,512)==EMMC_PIO_INVALID);
    return 0;
}
