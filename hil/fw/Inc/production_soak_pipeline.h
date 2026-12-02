/**
 * @file production_soak_pipeline.h
 * @brief Bounded transactional processing driven by validated acquisition packets.
 */
#ifndef F446_RTOS_HIL_FW_INC_PRODUCTION_SOAK_PIPELINE_H_
#define F446_RTOS_HIL_FW_INC_PRODUCTION_SOAK_PIPELINE_H_

#include <stdint.h>

#include "production_stress.h"
#include "rtos_types.h"

/** @brief Start the pipeline once from the stress controller before enabling inputs. */
rtos_status_t production_soak_start(uint32_t seed);

/** @brief Copy a caller-owned packet into the pipeline without waiting for capacity. */
void production_soak_submit(const production_packet_t *packet);

/** @brief Print a consistent progress snapshot from the low-priority logger. */
void production_soak_report(uint32_t elapsed_seconds);

/** @brief Close admission, drain, recover resources and publish the terminal ledger. */
rtos_status_t production_soak_finish(void);

#endif /* F446_RTOS_HIL_FW_INC_PRODUCTION_SOAK_PIPELINE_H_ */
