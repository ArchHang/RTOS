/**
 * @file production_soak_usb.h
 * @brief Long-run USB export and acknowledgement stage for the F446 fixture.
 */
#ifndef F446_RTOS_HIL_FW_INC_PRODUCTION_SOAK_USB_H_
#define F446_RTOS_HIL_FW_INC_PRODUCTION_SOAK_USB_H_

#include <stdint.h>

#include "rtos_types.h"

/**
 * @brief Start the USB device and its software-controller IRQ and export worker.
 * @return RTOS_OK on success or an RTOS error when startup fails.
 */
rtos_status_t production_soak_usb_start(void);

/**
 * @brief Export one journal result and wait for its acknowledgement.
 * @param[in] sequence Business record identifier.
 * @param[in] digest Journal digest calculated upstream.
 * @return RTOS_OK on verified completion or an RTOS error on failure.
 * @note Call from one pipeline task, after start and before finish.
 */
rtos_status_t production_soak_usb_commit(uint32_t sequence, uint32_t digest);

/**
 * @brief Drain the exporter, verify its resource ledger and print SOAK|USB.
 * @return RTOS_OK when every admitted record and resource is reconciled.
 */
rtos_status_t production_soak_usb_finish(void);

#endif /* F446_RTOS_HIL_FW_INC_PRODUCTION_SOAK_USB_H_ */
