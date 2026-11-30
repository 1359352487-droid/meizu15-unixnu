/* SPDX-License-Identifier: MIT
 * Capability queries for XNU 8796 on the Meizu 15 non-monitor build.
 *
 * The signed iPhone10,2 20H392 ARM64 kernel returns zero without side effects
 * from every entry below. These mean unavailable Apple translation hardware or
 * protected I/O writes; they do not implement DMA, an IOMMU, or Apple PPL.
 * Original image SHA256: ae36144edbd1aebce562b662ed0c19053c95026d0950eeab5c9e695fe72e2f71.
 * Instruction evidence: docs/target-zero-query-evidence.json in this trial.
 * Keep assembly to preserve each exported ABI without inventing private C types.
 */
#include <arm64/asm.h>

#if XNU_MONITOR
#error These unavailable-capability queries apply only to the non-monitor port.
#endif

.text

.p2align 2
.globl _sart_get_desc
_sart_get_desc:
    mov x0, #0
    ret

.p2align 2
.globl _t6000dart_get_desc
_t6000dart_get_desc:
    mov x0, #0
    ret

.p2align 2
.globl _t6000dart_vo_tte
_t6000dart_vo_tte:
    mov x0, #0
    ret

.p2align 2
.globl _t8020dart_get_desc
_t8020dart_get_desc:
    mov x0, #0
    ret

.p2align 2
.globl _t8020dart_vo_tte
_t8020dart_vo_tte:
    mov x0, #0
    ret

.p2align 2
.globl _t8110dart_get_desc
_t8110dart_get_desc:
    mov x0, #0
    ret

.p2align 2
.globl _t8110dart_max_translation_levels
_t8110dart_max_translation_levels:
    mov w0, #0
    ret

.p2align 2
.globl _t8110dart_vo_tt_index
_t8110dart_vo_tt_index:
    mov w0, #0
    ret

.p2align 2
.globl _t8110dart_vo_tte
_t8110dart_vo_tte:
    mov x0, #0
    ret

.p2align 2
.globl _nvme_ppl_get_desc
_nvme_ppl_get_desc:
    mov x0, #0
    ret

.p2align 2
.globl _uat_get_desc
_uat_get_desc:
    mov x0, #0
    ret

.p2align 2
.globl _pmap_has_iofilter_protected_write
_pmap_has_iofilter_protected_write:
    mov w0, #0
    ret
