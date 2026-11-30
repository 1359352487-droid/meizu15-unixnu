# Meizu 15 eMMC PIO transport preparation

This directory implements a polled CMD17 single-block read transport, native
MMC initialization/status command primitives, and CMD8 EXT_CSD reads. It
is not registered with XNU, does not run a card-enumeration state machine, and performs
no physical MMIO until a provider supplies callbacks. Passing model tests does
not prove the Meizu controller works.

Before connecting it to a controller, the provider must establish clocks,
regulators, reset state and pins. CMD17 additionally needs a selected card in
transfer state, 512-byte block length and correct capacity/addressing mode.
EXT_CSD needs native MMC transfer state and 512-byte data units, but can be read
before capacity is known. The provider must serialize requests, enable
command/data status reporting, gate interrupt signals for polling, and provide
MMIO callbacks with correct widths, ordering, and an appropriate monotonic clock.
An error leaves recovery to the provider and invalidates the entire output,
including bytes read before a mid-transfer failure. Power-up sequencing,
recovery/reselection, OCR retry/negotiation policy, identity/capacity parsing,
power management, complete card enumeration, multiple blocks, DMA, GPT, XNU block-device
integration and writes are outside this transport.

The implementation checks command/data inhibit before issuing a request,
acknowledges only request-related W1C interrupt bits, rejects host/card errors,
handles block and byte addressing without overflow, and bounds polling even if
the supplied time source stops advancing. The provider must not retry an error
without establishing a recovered host/card state. The bounded polling fallback
does not prove the provider's delay/time implementation meets hardware timing.

`emmc_pio_command` accepts only CMD0/1/2/3/7/9/13/16 with command-specific
arguments. Response flags cannot be supplied by the caller. R3 deliberately
disables CRC/index checking and is not interpreted as an R1 status. R2 is
normalized most-significant word first using the standard SDHCI response layout;
providers must establish whether their controller has a response-layout quirk.
The four response words are committed only after success. CMD7 follows the
pinned native MMC reference's R1 selection and no-response deselection; callers
must separately establish ready/transfer state with CMD13 before reading data.
The interface exposes no programming, erase, partition-switch or high-speed
configuration command. CMD8 here means MMC SEND_EXT_CSD, not SD SEND_IF_COND.

The command/EXT_CSD model additionally checks exact command encodings, golden
R2 response reconstruction, R3 OCR bits, initialization before capacity exists,
forbidden opcodes/arguments without MMIO, unchanged response output on error,
bounded frozen/wrapping-clock timeouts and EXT_CSD partial/error transfers.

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
