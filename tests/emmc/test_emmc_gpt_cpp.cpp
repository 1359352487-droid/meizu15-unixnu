#include "emmc_gpt.h"
#include <cassert>
#include <cstring>
int main()
{
    emmc_gpt_partition result,saved;
    std::memset(&result,0xa7,sizeof(result));std::memcpy(&saved,&result,sizeof(result));
    assert(emmc_gpt_read_verified_partition(nullptr,1,&result)==EMMC_PIO_INVALID);
    assert(!std::memcmp(&result,&saved,sizeof(result)));
}
