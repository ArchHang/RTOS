/**
 * @file production_soak_usb.c
 * @brief Bounded export and acknowledgement over CherryUSB and RTOS USB OSAL.
 *
 * The test replaces only the USB controller entry points. EXTI3 runs endpoint
 * completions, while the USB core, classes, and synchronization are real code.
 */
#include "production_soak_usb.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "usb_scsi.h"
#include "usbd_core.h"
#include "usbd_msc.h"

#include "hil_target.h"
#include "rtos.h"

#if !RTOS_CONFIG_USE_USB || !RTOS_CONFIG_USB_USE_HID || !RTOS_CONFIG_USB_USE_MSC
#error "The USB soak requires CDC, HID and MSC"
#endif

enum {
    SOAK_USB_BUS = 0U,
    SOAK_USB_CDC_IN = 0x81U,
    SOAK_USB_CDC_OUT = 0x02U,
    SOAK_USB_HID_IN = 0x85U,
    SOAK_USB_HID_OUT = 0x01U,
    SOAK_USB_MSC_IN = 0x84U,
    SOAK_USB_MSC_OUT = 0x05U,
    SOAK_USB_QUEUE_CAPACITY = 4U,
    SOAK_USB_IRQ_PRIORITY = 6U,
    SOAK_USB_WORKER_PRIORITY = 27U,
    SOAK_USB_WORKER_STACK_WORDS = 256U,
    SOAK_USB_IO_MS = 40U,
    SOAK_USB_ACK_TICKS = 250U,
    SOAK_USB_SAMPLE_INTERVAL = 32U,
    SOAK_USB_RECONFIG_INTERVAL = 256U,
    SOAK_USB_FRAME_SIZE = 12U,
    SOAK_USB_SECTOR_SIZE = 512U,
    SOAK_USB_MAX_POOL_SLOTS = 128U,
};

#define SOAK_USB_GUARD UINT32_C(0x9C168D71)

typedef enum soak_usb_session_action {
    SOAK_USB_SESSION_NONE = 0,
    SOAK_USB_SESSION_RESET,
    SOAK_USB_SESSION_RECONFIGURE,
    SOAK_USB_SESSION_CLOSE,
} soak_usb_session_action_t;

typedef enum soak_usb_msc_event {
    SOAK_USB_MSC_NONE = 0,
    SOAK_USB_MSC_SEND_COMMAND,
    SOAK_USB_MSC_SEND_DATA,
    SOAK_USB_MSC_RECEIVE_DATA,
    SOAK_USB_MSC_RECEIVE_STATUS,
} soak_usb_msc_event_t;

typedef struct soak_usb_record {
    uint32_t sequence;
    uint32_t digest;
    uint32_t guard;
} soak_usb_record_t;

typedef struct soak_usb_export {
    rtos_usb_mq_t *queue;
    rtos_usb_sem_t *ack;
    rtos_usb_sem_t *host_event;
    rtos_usb_thread_t *worker;
    rtos_status_t result;
    uint32_t commits;
    uint32_t sent;
    uint32_t acked;
    uint32_t cdc;
    uint32_t hid;
    uint32_t msc;
    uint32_t sessions;
    uint32_t small_slots;
    uint32_t large_slots;
    uint32_t reads_before;
    uint32_t writes_before;
    uint32_t errors;
    bool is_ready;
    bool is_device_started;
} soak_usb_export_t;

typedef struct soak_usb_endpoint {
    uint8_t *buffer;
    uint32_t size;
} soak_usb_endpoint_t;

typedef struct soak_usb_transport {
    soak_usb_endpoint_t cdc_out;
    soak_usb_endpoint_t hid_out;
    soak_usb_endpoint_t msc_out;
    soak_usb_session_action_t action;
    soak_usb_msc_event_t msc_event;
    uint32_t irq;
    uint32_t errors;
    uint32_t msc_tag;
    uint8_t frame[SOAK_USB_FRAME_SIZE];
    uint8_t msc_data[SOAK_USB_SECTOR_SIZE];
    uint8_t msc_command[USB_SIZEOF_MSC_CBW];
    uint8_t msc_status[USB_SIZEOF_MSC_CSW];
    uint8_t tx_endpoint;
    bool is_msc_active;
    bool is_msc_write;
    bool has_msc_data;
    bool has_msc_valid_status;
    bool has_stalled;
} soak_usb_transport_t;

static soak_usb_export_t s_export;
static soak_usb_transport_t s_transport;

/* These names match the GNU linker --wrap ABI and the CMSIS exception vector. */
int __wrap_usb_dc_init(uint8_t busid);
int __wrap_usb_dc_deinit(uint8_t busid);
int __wrap_usbd_set_address(uint8_t busid, uint8_t address);
uint8_t __wrap_usbd_get_port_speed(uint8_t busid);
int __wrap_usbd_ep_open(uint8_t busid, const struct usb_endpoint_descriptor *endpoint);
int __wrap_usbd_ep_close(uint8_t busid, uint8_t endpoint);
int __wrap_usbd_ep_set_stall(uint8_t busid, uint8_t endpoint);
int __wrap_usbd_ep_start_read(uint8_t busid, uint8_t endpoint, uint8_t *data, uint32_t size);
int __wrap_usbd_ep_start_write(uint8_t busid, uint8_t endpoint, const uint8_t *data, uint32_t size);
void EXTI3_IRQHandler(void);

int __wrap_usb_dc_init(uint8_t busid)
{
    return busid == SOAK_USB_BUS ? 0 : -1;
}

int __wrap_usb_dc_deinit(uint8_t busid)
{
    return busid == SOAK_USB_BUS ? 0 : -1;
}

int __wrap_usbd_set_address(uint8_t busid, uint8_t address)
{
    return busid == SOAK_USB_BUS && address <= 127U ? 0 : -1;
}

uint8_t __wrap_usbd_get_port_speed(uint8_t busid)
{
    (void)busid;
    return USB_SPEED_FULL;
}

int __wrap_usbd_ep_open(uint8_t busid, const struct usb_endpoint_descriptor *endpoint)
{
    return busid == SOAK_USB_BUS && endpoint != NULL ? 0 : -1;
}

int __wrap_usbd_ep_close(uint8_t busid, uint8_t endpoint)
{
    if (busid != SOAK_USB_BUS) {
        return -1;
    }
    if (endpoint == SOAK_USB_CDC_OUT) {
        s_transport.cdc_out.buffer = NULL;
    } else if (endpoint == SOAK_USB_HID_OUT) {
        s_transport.hid_out.buffer = NULL;
    } else if (endpoint == SOAK_USB_MSC_OUT) {
        s_transport.msc_out.buffer = NULL;
    }
    return 0;
}

int __wrap_usbd_ep_set_stall(uint8_t busid, uint8_t endpoint)
{
    (void)endpoint;
    if (busid != SOAK_USB_BUS) {
        return -1;
    }
    s_transport.has_stalled = true;
    return 0;
}

int __wrap_usbd_ep_start_read(uint8_t busid, uint8_t endpoint, uint8_t *data, uint32_t size)
{
    if (busid != SOAK_USB_BUS) {
        return -1;
    }
    if (endpoint == SOAK_USB_CDC_OUT) {
        s_transport.cdc_out.buffer = data;
        s_transport.cdc_out.size = size;
    } else if (endpoint == SOAK_USB_HID_OUT) {
        s_transport.hid_out.buffer = data;
        s_transport.hid_out.size = size;
    } else if (endpoint == SOAK_USB_MSC_OUT) {
        s_transport.msc_out.buffer = data;
        s_transport.msc_out.size = size;
        if (s_transport.is_msc_active && s_transport.is_msc_write
            && size == SOAK_USB_SECTOR_SIZE) {
            s_transport.msc_event = SOAK_USB_MSC_SEND_DATA;
            NVIC_SetPendingIRQ(EXTI3_IRQn);
        }
    }
    return 0;
}

static int accept_msc_in(const uint8_t *data, uint32_t size)
{
    if (data == NULL || !s_transport.is_msc_active || s_transport.msc_event != SOAK_USB_MSC_NONE) {
        ++s_transport.errors;
        return -1;
    }
    if (size == sizeof(s_transport.msc_data) && !s_transport.is_msc_write) {
        (void)memcpy(s_transport.msc_data, data, size);
        s_transport.msc_event = SOAK_USB_MSC_RECEIVE_DATA;
    } else if (size == sizeof(s_transport.msc_status)) {
        (void)memcpy(s_transport.msc_status, data, size);
        s_transport.msc_event = SOAK_USB_MSC_RECEIVE_STATUS;
    } else {
        ++s_transport.errors;
        return -1;
    }
    NVIC_SetPendingIRQ(EXTI3_IRQn);
    return 0;
}

int __wrap_usbd_ep_start_write(uint8_t busid, uint8_t endpoint, const uint8_t *data, uint32_t size)
{
    if (busid != SOAK_USB_BUS) {
        return -1;
    }
    if (endpoint == USB_CONTROL_IN_EP0) {
        return 0;
    }
    if (endpoint == SOAK_USB_MSC_IN) {
        return accept_msc_in(data, size);
    }
    if ((endpoint != SOAK_USB_CDC_IN && endpoint != SOAK_USB_HID_IN)
        || data == NULL || size != SOAK_USB_FRAME_SIZE || s_transport.tx_endpoint != 0U) {
        ++s_transport.errors;
        return -1;
    }
    (void)memcpy(s_transport.frame, data, SOAK_USB_FRAME_SIZE);
    s_transport.tx_endpoint = endpoint;
    NVIC_SetPendingIRQ(EXTI3_IRQn);
    return 0;
}

static void send_configuration(uint8_t value)
{
    uint8_t setup[8] = {0U, USB_REQUEST_SET_CONFIGURATION, value, 0U, 0U, 0U, 0U, 0U};

    usbd_event_ep0_setup_complete_handler(SOAK_USB_BUS, setup);
    usbd_event_ep_in_complete_handler(SOAK_USB_BUS, USB_CONTROL_IN_EP0, 0U);
}

static void change_session(soak_usb_session_action_t action)
{
    if (action == SOAK_USB_SESSION_RESET) {
        usbd_event_reset_handler(SOAK_USB_BUS);
    } else {
        send_configuration(0U);
        if (rtos_usb_cdc_is_connected(SOAK_USB_BUS) || usb_device_is_configured(SOAK_USB_BUS)) {
            ++s_transport.errors;
        }
    }
    if (rtos_usb_sem_give(s_export.host_event) != RTOS_OK) {
        ++s_transport.errors;
    }
    if (action != SOAK_USB_SESSION_CLOSE) {
        send_configuration(1U);
        if (!rtos_usb_cdc_is_connected(SOAK_USB_BUS) || !usb_device_is_configured(SOAK_USB_BUS)) {
            ++s_transport.errors;
        }
    }
}

static void echo_endpoint(uint8_t endpoint)
{
    const bool is_cdc = endpoint == SOAK_USB_CDC_IN;
    const soak_usb_endpoint_t output = is_cdc ? s_transport.cdc_out : s_transport.hid_out;
    const uint8_t out_endpoint = is_cdc ? SOAK_USB_CDC_OUT : SOAK_USB_HID_OUT;

    if (output.buffer == NULL || output.size < SOAK_USB_FRAME_SIZE) {
        ++s_transport.errors;
        return;
    }
    (void)memcpy(output.buffer, s_transport.frame, SOAK_USB_FRAME_SIZE);
    usbd_event_ep_in_complete_handler(SOAK_USB_BUS, endpoint, SOAK_USB_FRAME_SIZE);
    usbd_event_ep_out_complete_handler(SOAK_USB_BUS, out_endpoint, SOAK_USB_FRAME_SIZE);
}

static uint32_t decode_u32(const uint8_t *data)
{
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8U) | ((uint32_t)data[2] << 16U)
           | ((uint32_t)data[3] << 24U);
}

static void complete_msc(bool is_valid)
{
    s_transport.is_msc_active = false;
    s_transport.has_msc_valid_status = is_valid;
    if (!is_valid) {
        ++s_transport.errors;
    }
    if (rtos_usb_sem_give(s_export.host_event) != RTOS_OK) {
        ++s_transport.errors;
    }
}

static void submit_msc_out(const uint8_t *data, uint32_t size)
{
    const soak_usb_endpoint_t endpoint = s_transport.msc_out;
    if (endpoint.buffer == NULL || endpoint.size != size) {
        complete_msc(false);
        return;
    }
    (void)memcpy(endpoint.buffer, data, size);
    usbd_event_ep_out_complete_handler(SOAK_USB_BUS, SOAK_USB_MSC_OUT, size);
}

static void dispatch_msc(soak_usb_msc_event_t event)
{
    switch (event) {
        case SOAK_USB_MSC_SEND_COMMAND:
            submit_msc_out(s_transport.msc_command, sizeof(s_transport.msc_command));
            break;
        case SOAK_USB_MSC_SEND_DATA:
            s_transport.has_msc_data = true;
            submit_msc_out(s_transport.msc_data, sizeof(s_transport.msc_data));
            break;
        case SOAK_USB_MSC_RECEIVE_DATA:
            s_transport.has_msc_data = true;
            usbd_event_ep_in_complete_handler(SOAK_USB_BUS, SOAK_USB_MSC_IN,
                                              sizeof(s_transport.msc_data));
            break;
        case SOAK_USB_MSC_RECEIVE_STATUS: {
            const uint8_t *const status = s_transport.msc_status;
            const bool is_valid =
                decode_u32(status) == (uint32_t)MSC_CSW_Signature
                && decode_u32(&status[4]) == s_transport.msc_tag
                && decode_u32(&status[8]) == 0U && status[12] == CSW_STATUS_CMD_PASSED
                && s_transport.has_msc_data;
            usbd_event_ep_in_complete_handler(SOAK_USB_BUS, SOAK_USB_MSC_IN,
                                              sizeof(s_transport.msc_status));
            complete_msc(is_valid);
            break;
        }
        default:
            complete_msc(false);
            break;
    }
}

static void dispatch_transport(void *argument)
{
    (void)argument;
    ++s_transport.irq;
    if (s_transport.action != SOAK_USB_SESSION_NONE) {
        const soak_usb_session_action_t action = s_transport.action;
        s_transport.action = SOAK_USB_SESSION_NONE;
        change_session(action);
    } else if (s_transport.tx_endpoint != 0U) {
        const uint8_t endpoint = s_transport.tx_endpoint;
        s_transport.tx_endpoint = 0U;
        echo_endpoint(endpoint);
    } else if (s_transport.msc_event != SOAK_USB_MSC_NONE) {
        const soak_usb_msc_event_t event = s_transport.msc_event;
        s_transport.msc_event = SOAK_USB_MSC_NONE;
        dispatch_msc(event);
    } else {
        ++s_transport.errors;
    }
}

void EXTI3_IRQHandler(void)
{
    rtos_usb_irq_dispatch((uint32_t)EXTI3_IRQn);
}

static rtos_status_t request_session(soak_usb_session_action_t action)
{
    RTOS_PORT_ENTER_CRITICAL();
    s_transport.action = action;
    s_transport.has_stalled = false;
    NVIC_SetPendingIRQ(EXTI3_IRQn);
    RTOS_PORT_EXIT_CRITICAL();

    const rtos_status_t status = rtos_usb_sem_take(s_export.host_event, SOAK_USB_ACK_TICKS);
    if (status != RTOS_OK) {
        return status;
    }
    if (s_transport.has_stalled) {
        return RTOS_ERR_PARAM;
    }
    if (action != SOAK_USB_SESSION_CLOSE) {
        ++s_export.sessions;
    }
    return RTOS_OK;
}

static void encode_u32(uint32_t value, uint8_t *output)
{
    for (uint32_t index = 0U; index < sizeof(value); ++index) {
        output[index] = (uint8_t)(value >> (index * 8U));
    }
}

static bool verify_cdc_hid(const soak_usb_record_t *record)
{
    uint8_t sent[SOAK_USB_FRAME_SIZE];
    uint8_t arrived[SOAK_USB_FRAME_SIZE];
    encode_u32(record->sequence, &sent[0]);
    encode_u32(record->digest, &sent[4]);
    encode_u32(record->guard, &sent[8]);
    if (rtos_usb_cdc_write(SOAK_USB_BUS, sent, sizeof(sent), SOAK_USB_IO_MS)
            != (int32_t)sizeof(sent)
        || rtos_usb_cdc_read(SOAK_USB_BUS, arrived, sizeof(arrived), SOAK_USB_IO_MS)
            != (int32_t)sizeof(arrived)
        || memcmp(sent, arrived, sizeof(sent)) != 0) {
        return false;
    }
    ++s_export.cdc;
    if (rtos_usb_hid_write(SOAK_USB_BUS, sent, sizeof(sent), SOAK_USB_IO_MS)
            != (int32_t)sizeof(sent)
        || rtos_usb_hid_read(SOAK_USB_BUS, arrived, sizeof(arrived), SOAK_USB_IO_MS)
            != (int32_t)sizeof(arrived)
        || memcmp(sent, arrived, sizeof(sent)) != 0) {
        return false;
    }
    ++s_export.hid;
    return true;
}

static uint8_t sector_byte(const soak_usb_record_t *record, uint32_t index)
{
    const uint32_t word = record->digest ^ record->sequence;
    return (uint8_t)((word >> ((index % 4U) * 8U)) ^ index ^ (index >> 4U));
}

static bool run_msc_command(uint32_t lba, bool is_write)
{
    uint8_t *const command = s_transport.msc_command;
    (void)memset(command, 0, sizeof(s_transport.msc_command));
    const uint32_t tag = ++s_transport.msc_tag;
    encode_u32(MSC_CBW_Signature, &command[0]);
    encode_u32(tag, &command[4]);
    encode_u32(SOAK_USB_SECTOR_SIZE, &command[8]);
    command[12] = is_write ? 0U : 0x80U;
    command[14] = 10U;
    command[15] = is_write ? SCSI_CMD_WRITE10 : SCSI_CMD_READ10;
    command[17] = (uint8_t)(lba >> 24U);
    command[18] = (uint8_t)(lba >> 16U);
    command[19] = (uint8_t)(lba >> 8U);
    command[20] = (uint8_t)lba;
    command[23] = 1U; /* One block in the command data block. */

    RTOS_PORT_ENTER_CRITICAL();
    s_transport.is_msc_active = true;
    s_transport.is_msc_write = is_write;
    s_transport.has_msc_data = false;
    s_transport.has_msc_valid_status = false;
    s_transport.msc_event = SOAK_USB_MSC_SEND_COMMAND;
    NVIC_SetPendingIRQ(EXTI3_IRQn);
    RTOS_PORT_EXIT_CRITICAL();
    return rtos_usb_sem_take(s_export.host_event, SOAK_USB_ACK_TICKS) == RTOS_OK
           && s_transport.has_msc_valid_status;
}

static bool verify_msc_sector(const soak_usb_record_t *record)
{
    uint32_t sectors = 0U;
    uint32_t sector_size = 0U;
    usbd_msc_get_cap(SOAK_USB_BUS, 0U, &sectors, &sector_size);
    if (sectors == 0U || sector_size != SOAK_USB_SECTOR_SIZE) {
        return false;
    }
    uint8_t *const sector = rtos_usb_malloc(sector_size);
    if (sector == NULL) {
        return false;
    }
    const uint32_t lba = record->sequence % sectors;
    for (uint32_t index = 0U; index < sector_size; ++index) {
        sector[index] = sector_byte(record, index);
    }
    (void)memcpy(s_transport.msc_data, sector, sector_size);
    bool is_valid = run_msc_command(lba, true);
    if (is_valid) {
        (void)memset(s_transport.msc_data, 0, sector_size);
        is_valid = run_msc_command(lba, false)
                   && memcmp(s_transport.msc_data, sector, sector_size) == 0;
    }
    rtos_usb_free(sector);
    if (is_valid) {
        ++s_export.msc;
    }
    return is_valid;
}

static uint32_t count_pool_slots(size_t size)
{
    void *blocks[SOAK_USB_MAX_POOL_SLOTS];
    uint32_t count = 0U;
    while (count < SOAK_USB_MAX_POOL_SLOTS) {
        blocks[count] = rtos_usb_malloc(size);
        if (blocks[count] == NULL) {
            break;
        }
        ++count;
    }
    for (uint32_t index = 0U; index < count; ++index) {
        rtos_usb_free(blocks[index]);
    }
    return count;
}

static void export_records(void *argument)
{
    (void)argument;
    uint32_t processed = 0U;
    for (;;) {
        uintptr_t message = 0U;
        const rtos_status_t status = rtos_usb_mq_recv(s_export.queue, &message, RTOS_WAIT_FOREVER);
        if (status != RTOS_OK || message == 0U) {
            s_export.result = status;
            if (rtos_usb_sem_give(s_export.ack) != RTOS_OK) {
                ++s_export.errors;
            }
            break;
        }
        soak_usb_record_t *const record = (soak_usb_record_t *)message;
        bool is_valid = record->guard == (record->sequence ^ record->digest ^ SOAK_USB_GUARD);
        if (is_valid && processed != 0U && processed % SOAK_USB_RECONFIG_INTERVAL == 0U) {
            is_valid = request_session(SOAK_USB_SESSION_RECONFIGURE) == RTOS_OK;
        }
        if (is_valid && processed % SOAK_USB_SAMPLE_INTERVAL == 0U) {
            is_valid = verify_cdc_hid(record) && verify_msc_sector(record);
        }
        ++processed;
        rtos_usb_free(record);
        s_export.result = is_valid ? RTOS_OK : RTOS_ERR_PARAM;
        const rtos_status_t ack_status = rtos_usb_sem_give(s_export.ack);
        if (!is_valid || ack_status != RTOS_OK) {
            ++s_export.errors;
        }
    }
    for (;;) {
        rtos_task_delay(RTOS_WAIT_FOREVER);
    }
}

static void release_exporter(void)
{
    NVIC_DisableIRQ(EXTI3_IRQn);
    NVIC_ClearPendingIRQ(EXTI3_IRQn);
    if (s_export.worker != NULL) {
        rtos_usb_thread_delete(s_export.worker);
    }
    if (s_export.is_device_started && usbd_deinitialize(SOAK_USB_BUS) != 0) {
        ++s_export.errors;
    }
    rtos_usb_sem_delete(s_export.host_event);
    rtos_usb_sem_delete(s_export.ack);
    rtos_usb_mq_delete(s_export.queue);
    s_export.is_ready = false;
}

rtos_status_t production_soak_usb_start(void)
{
    rtos_status_t status = rtos_usb_init();
    if (status != RTOS_OK) {
        return status;
    }
    s_export.queue = rtos_usb_mq_create(SOAK_USB_QUEUE_CAPACITY);
    s_export.ack = rtos_usb_sem_create(0U, 1U);
    s_export.host_event = rtos_usb_sem_create(0U, 1U);
    if (s_export.queue == NULL || s_export.ack == NULL || s_export.host_event == NULL) {
        release_exporter();
        return RTOS_ERR_NO_MEM;
    }
    status = rtos_usb_cdc_init(SOAK_USB_BUS, 0U);
    if (status != RTOS_OK) {
        release_exporter();
        return status;
    }
    s_export.is_device_started = true;
    status = rtos_usb_register_isr((uint32_t)EXTI3_IRQn, dispatch_transport, NULL);
    if (status != RTOS_OK) {
        release_exporter();
        return status;
    }
    NVIC_SetPriority(EXTI3_IRQn, SOAK_USB_IRQ_PRIORITY);
    NVIC_ClearPendingIRQ(EXTI3_IRQn);
    NVIC_EnableIRQ(EXTI3_IRQn);
    status = request_session(SOAK_USB_SESSION_RESET);
    if (status != RTOS_OK) {
        release_exporter();
        return status;
    }
    s_export.worker = rtos_usb_thread_create("soak-usb", SOAK_USB_WORKER_STACK_WORDS,
                                             SOAK_USB_WORKER_PRIORITY, export_records, NULL);
    if (s_export.worker == NULL) {
        release_exporter();
        return RTOS_ERR_NO_MEM;
    }
    s_export.small_slots = count_pool_slots(sizeof(soak_usb_record_t));
    s_export.large_slots = count_pool_slots(SOAK_USB_SECTOR_SIZE);
    rtos_usb_msc_get_stats(SOAK_USB_BUS, &s_export.reads_before, &s_export.writes_before);
    s_export.is_ready = true;
    return RTOS_OK;
}

rtos_status_t production_soak_usb_commit(uint32_t sequence, uint32_t digest)
{
    if (!s_export.is_ready || s_export.commits != s_export.acked) {
        return RTOS_ERR_SCHED;
    }
    soak_usb_record_t *const record = rtos_usb_malloc(sizeof(*record));
    if (record == NULL) {
        ++s_export.errors;
        return RTOS_ERR_NO_MEM;
    }
    record->sequence = sequence;
    record->digest = digest;
    record->guard = sequence ^ digest ^ SOAK_USB_GUARD;
    ++s_export.commits;
    rtos_status_t status = rtos_usb_mq_send(s_export.queue, (uintptr_t)record, RTOS_NO_WAIT);
    if (status != RTOS_OK) {
        rtos_usb_free(record);
        ++s_export.errors;
        return status;
    }
    ++s_export.sent;
    status = rtos_usb_sem_take(s_export.ack, SOAK_USB_ACK_TICKS);
    if (status != RTOS_OK) {
        ++s_export.errors;
        return status;
    }
    ++s_export.acked;
    return s_export.result;
}

rtos_status_t production_soak_usb_finish(void)
{
    if (!s_export.is_ready) {
        return RTOS_ERR_SCHED;
    }
    if (s_export.sent != s_export.acked
        && rtos_usb_sem_take(s_export.ack, SOAK_USB_ACK_TICKS) == RTOS_OK) {
        ++s_export.acked;
    }
    if (s_export.sent == s_export.acked) {
        rtos_status_t status = rtos_usb_mq_send(s_export.queue, 0U, RTOS_NO_WAIT);
        if (status == RTOS_OK) {
            status = rtos_usb_sem_take(s_export.ack, SOAK_USB_ACK_TICKS);
        }
        if (status == RTOS_OK) {
            status = request_session(SOAK_USB_SESSION_CLOSE);
        }
        if (status != RTOS_OK) {
            ++s_export.errors;
        }
    }
    release_exporter();

    uint32_t reads = 0U;
    uint32_t writes = 0U;
    rtos_usb_msc_get_stats(SOAK_USB_BUS, &reads, &writes);
    const uint32_t outstanding = s_export.sent - s_export.acked;
    if (s_export.errors != 0U || s_export.commits == 0U || s_export.commits != s_export.sent
        || outstanding != 0U || s_transport.errors != 0U || s_export.cdc == 0U
        || s_export.cdc != s_export.hid || s_export.hid != s_export.msc
        || reads - s_export.reads_before != s_export.msc
        || writes - s_export.writes_before != s_export.msc
        || s_export.small_slots != count_pool_slots(sizeof(soak_usb_record_t))
        || s_export.large_slots != count_pool_slots(SOAK_USB_SECTOR_SIZE)) {
        ++s_export.errors;
    }
    const int32_t printed = printf("SOAK|USB|commits=%lu|sent=%lu|acked=%lu|cdc=%lu|hid=%lu"
                                   "|msc=%lu|sessions=%lu|irq=%lu|outstanding=%lu|errors=%lu\r\n",
                                   (unsigned long)s_export.commits, (unsigned long)s_export.sent,
                                   (unsigned long)s_export.acked, (unsigned long)s_export.cdc,
                                   (unsigned long)s_export.hid, (unsigned long)s_export.msc,
                                   (unsigned long)s_export.sessions, (unsigned long)s_transport.irq,
                                   (unsigned long)outstanding, (unsigned long)s_export.errors);
    return printed >= 0 && s_export.errors == 0U ? RTOS_OK : RTOS_ERR_PARAM;
}
