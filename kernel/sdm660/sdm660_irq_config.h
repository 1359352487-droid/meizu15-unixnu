/* SPDX-License-Identifier: MIT */
#ifndef MEIZU15_SDM660_IRQ_CONFIG_H
#define MEIZU15_SDM660_IRQ_CONFIG_H

/* Meizu15 FDT /soc/timer: the third tuple (EL1 virtual) is <1 3 0xf08>.
 * GIC PPI IDs are offset by16, hence INTID19. See the independently decoded
 * evidence in docs/evidence/meizu15-timer-routing.json. This is platform
 * routing for the existing GIC driver, independent of sdm660_shim=1 logging.
 */
#define SDM660_EL1_VTIMER_INTID 19

#if SDM660_EL1_VTIMER_INTID < 16 || SDM660_EL1_VTIMER_INTID > 31
#error "Meizu EL1 virtual timer must use a private peripheral interrupt"
#endif
#endif
