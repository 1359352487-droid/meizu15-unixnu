# Meizu 15 eMMC PIO transport preparation

This directory implements only a polled CMD17 single-block read transport. It
is not registered with XNU, does not select or initialize a card, and performs
no physical MMIO until a provider supplies callbacks. Passing model tests does
not prove the Meizu controller works.

Before connecting it to a controller, the provider must establish clocks,
regulators, reset state, pins, a selected card in transfer state, 512-byte block
length and correct capacity/addressing mode. It must serialize requests, enable
command/data status reporting, gate interrupt signals for polling, and provide
MMIO callbacks with correct widths, ordering, and an appropriate monotonic clock.
An error leaves recovery to the provider and invalidates the entire output,
including bytes read before a mid-transfer failure. Hardware reset/reselection,
power management, card enumeration, multiple blocks, DMA, GPT, XNU block-device
integration and writes are outside this transport.

The implementation checks command/data inhibit before issuing a request,
acknowledges only request-related W1C interrupt bits, rejects host/card errors,
handles block and byte addressing without overflow, and bounds polling even if
the supplied time source stops advancing. The provider must not retry an error
without establishing a recovered host/card state. The bounded polling fallback
does not prove the provider's delay/time implementation meets hardware timing.

Register meanings were checked against the public SDHCI register interface and
the pinned reference files below. The transport is newly written and does not
copy the platform driver's clock/regulator/DLL implementation:

- Reference repository: `LineageOS/android_kernel_qcom_sdm660`
- Reference commit: `af5601cec903cc8bb58a1f96f0742716af98b021`
- `drivers/mmc/host/sdhci.h` SHA256:
  `511df9defa0fdc168491b25b774c7b343df54df92ae46c57afce549ddf2b20a5`
- `drivers/mmc/host/sdhci-msm.c` SHA256:
  `435931a15e6c249f5275bf03ea744a0937214b8f9f59ad74a38526678467b9d8`

Host model verification:

```sh
cc -std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined \
  -Ikernel/storage/emmc kernel/storage/emmc/emmc_pio.c \
  tests/emmc/test_emmc_pio.c -o $TMPDIR/test-emmc-pio
$TMPDIR/test-emmc-pio
```

The controller model verifies successful and simultaneous status events,
unaligned output and endian conversion, stale W1C clearing without consuming
card events, command/data/transfer timeouts, frozen and wrapping clocks,
command/data CRC errors, partial transfer errors, R1 errors, invalid requests
and byte-address overflow. It rejects unexpected register writes and checks
that the command is exactly CMD17 with read-only PIO configuration.
