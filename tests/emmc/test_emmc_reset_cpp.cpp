#include "emmc_sdhci_reset.h"
#include <cassert>
int main()
{
    auto reset = &emmc_sdhci_reset_lines;
    assert(reset(nullptr,nullptr,EMMC_SDHCI_RESET_COMMAND_DATA,100,10) == EMMC_PIO_INVALID);
}
