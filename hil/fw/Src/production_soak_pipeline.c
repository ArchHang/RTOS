/**
 * @file production_soak_pipeline.c
 * @brief Encode, batch, commit and reconcile independently verified acquisition frames.
 *
 * Pointer queues pass one pool block along the processing stages. Only the receipt
 * task returns the block during normal operation. The input copies the caller packet.
 */
#include "production_soak_pipeline.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "production_soak_usb.h"
#include "rtos.h"
#include "rtos_heap.h"

enum {
    SOAK_POOL_CAPACITY = 16U,
    SOAK_QUEUE_CAPACITY = 4U,
    SOAK_STAGE_COUNT = 3U,
    SOAK_STACK_WORDS = 384U,
    SOAK_ENCODE_PRIORITY = 22U,
    SOAK_COMMIT_PRIORITY = 23U,
    SOAK_RECEIPT_PRIORITY = 24U,
    SOAK_JOB_PRIORITY = 22U,
    SOAK_FRAME_WORDS = 4U,
    SOAK_BATCH_PERIOD = 12U,
    SOAK_LEASE_PERIOD = 2U,
    SOAK_ACTION_TIMEOUT = 100U,
    SOAK_DRAIN_TIMEOUT = 2000U,
    SOAK_EVENT_LEASE = 1U,
    SOAK_EVENT_RECEIPT = 2U,
};

typedef enum soak_owner {
    SOAK_OWNER_INGRESS = 1,
    SOAK_OWNER_ENCODED,
    SOAK_OWNER_RECEIPT,
} soak_owner_t;

typedef struct soak_record {
    production_packet_t packet;
    uint32_t frame[SOAK_FRAME_WORDS];
    uint32_t digest;
    uint8_t *scratch;
    uint32_t scratch_size;
    uint32_t journal_ticket;
    soak_owner_t owner;
    bool is_aborted;
} soak_record_t;

typedef struct soak_ledger {
    uint32_t offered;
    uint32_t admitted;
    uint32_t rejected;
    uint32_t committed;
    uint32_t aborted;
    uint32_t errors;
    uint32_t batches;
    uint32_t leases;
    uint32_t heap;
    uint32_t jobs;
    uint32_t accepted_sum;
    uint32_t accepted_xor;
    uint32_t audited_sum;
    uint32_t audited_xor;
} soak_ledger_t;

typedef struct soak_job {
    uint32_t digest;
    bool is_ready;
} soak_job_t;

static uint32_t pipeline_seed;
static bool is_accepting;
static soak_ledger_t ledger;
static soak_job_t job;
static rtos_mempool_t frame_pool;
static soak_record_t frame_storage[SOAK_POOL_CAPACITY];
static rtos_queue_t ingress_queue;
static rtos_queue_t encoded_queue;
static rtos_queue_t receipt_queue;
static soak_record_t *ingress_slots[SOAK_QUEUE_CAPACITY];
static soak_record_t *encoded_slots[SOAK_QUEUE_CAPACITY];
static soak_record_t *receipt_slots[SOAK_QUEUE_CAPACITY];
static rtos_sem_t batch_sem;
static rtos_mutex_t journal_lock;
static rtos_event_t pipeline_event;
static uint32_t journal_issued;
static uint32_t journal_reconciled;
static rtos_timer_t batch_timer;
static rtos_timer_t lease_timer;
static rtos_tcb_t stage_tasks[SOAK_STAGE_COUNT];
static _Alignas(8) rtos_stack_t stage_stacks[SOAK_STAGE_COUNT][SOAK_STACK_WORDS];

static void record_error(void)
{
    RTOS_PORT_ENTER_CRITICAL();
    ledger.errors++;
    RTOS_PORT_EXIT_CRITICAL();
}

static void release_record(soak_record_t *record)
{
    if (record->scratch != NULL) {
        rtos_heap_free(record->scratch);
        record->scratch = NULL;
    }
    if (rtos_mempool_free(&frame_pool, record) != RTOS_OK) {
        record_error();
    }
}

static uint32_t record_key(const production_packet_t *packet)
{
    return packet->payload ^ (packet->sequence * UINT32_C(0x85EBCA77))
        ^ (packet->source * UINT32_C(0x9E3779B1));
}

static uint32_t calculate_digest(const uint32_t *frame)
{
    uint32_t digest = UINT32_C(2166136261);
    for (uint32_t index = 0U; index < SOAK_FRAME_WORDS; ++index) {
        digest = (digest ^ frame[index]) * UINT32_C(16777619);
    }
    return digest;
}

static void encode_record(soak_record_t *record)
{
    const production_packet_t *const packet = &record->packet;
    uint32_t *const frame = record->frame;
    frame[0] = packet->source ^ UINT32_C(0x7A441BC3);
    frame[1] = packet->sequence + pipeline_seed;
    frame[2] = packet->payload ^ packet->sequence;
    frame[3] = packet->checksum ^ pipeline_seed ^ packet->source;
    record->digest = calculate_digest(frame);
}

static bool is_frame_correct(const soak_record_t *record)
{
    const uint32_t *const frame = record->frame;
    const uint32_t source = frame[0] ^ UINT32_C(0x7A441BC3);
    /* Wire sequence uses modulo 2^32 addition so the inverse wraps by design. */
    const uint32_t sequence = frame[1] - pipeline_seed;
    const uint32_t payload = frame[2] ^ sequence;
    const production_packet_t decoded = {source, sequence, payload, 0U};
    return (source == record->packet.source) && (sequence == record->packet.sequence)
        && (payload == production_stress_payload(source, sequence, pipeline_seed))
        && ((frame[3] ^ pipeline_seed ^ source) == production_stress_checksum(&decoded))
        && (calculate_digest(frame) == record->digest);
}

static bool is_scratch_correct(const soak_record_t *record)
{
    if (record->scratch == NULL) {
        return true;
    }
    const uint8_t data = (uint8_t)record->digest;
    const uint32_t tail = record->scratch_size - 1U;
    for (uint32_t offset = 0U; offset < tail; ++offset) {
        if (record->scratch[offset] != data) {
            return false;
        }
    }
    const uint32_t expected_tail = UINT32_C(255) - (uint32_t)data;
    return (uint32_t)record->scratch[tail] == expected_tail;
}

static void audit_record(soak_record_t *record)
{
    const bool is_aborted = record->is_aborted;
    if ((record->owner != SOAK_OWNER_RECEIPT) || !is_frame_correct(record)
        || !is_scratch_correct(record)) {
        record_error();
    }
    const uint32_t key = record_key(&record->packet);
    release_record(record);

    RTOS_PORT_ENTER_CRITICAL();
    ledger.audited_sum += key;
    ledger.audited_xor ^= key;
    if (is_aborted) {
        ledger.aborted++;
    } else {
        ledger.committed++;
    }
    RTOS_PORT_EXIT_CRITICAL();
}

static void encode_with_heap(soak_record_t *record)
{
    /* Variable scratch sizes interleave with the dynamic checker task's stack lifetime. */
    const uint32_t scratch_size = 24U + (record->packet.payload & 0x7FU);
    uint8_t *scratch = rtos_heap_alloc(scratch_size);
    if (scratch == NULL) {
        record_error();
        return;
    }
    const uint8_t pattern = (uint8_t)record->digest;
    (void)memset(scratch, (int)pattern, scratch_size);
    scratch[scratch_size - 1U] = (uint8_t)(pattern ^ UINT8_C(0xFF));
    record->scratch = scratch;
    record->scratch_size = scratch_size;
    RTOS_PORT_ENTER_CRITICAL();
    ledger.heap++;
    RTOS_PORT_EXIT_CRITICAL();
}

static void encode_stage(void *context)
{
    (void)context;
    for (;;) {
        soak_record_t *record = NULL;
        if (rtos_queue_recv(&ingress_queue, &record, RTOS_WAIT_FOREVER) != RTOS_OK) {
            record_error();
            rtos_task_delay(1U);
            continue;
        }
        if (record->owner != SOAK_OWNER_INGRESS) {
            record_error();
        }
        encode_record(record);
        if ((record->packet.payload & 3U) == 0U) {
            encode_with_heap(record);
        }
        record->owner = SOAK_OWNER_ENCODED;
        if (rtos_queue_send(&encoded_queue, &record, SOAK_ACTION_TIMEOUT,
                            RTOS_FALSE) != RTOS_OK) {
            record_error();
            record->owner = SOAK_OWNER_RECEIPT;
            record->is_aborted = true;
            audit_record(record);
        }
    }
}

static void signal_batch(void *context)
{
    (void)context;
    const rtos_status_t status = rtos_sem_give(&batch_sem);
    /* A pending permit already represents a batch window, so timer windows coalesce. */
    if ((status != RTOS_OK) && (status != RTOS_ERR_OVERFLOW)) {
        record_error();
    }
}

static void expire_lease(void *context)
{
    (void)context;
    (void)rtos_event_set(&pipeline_event, SOAK_EVENT_LEASE);
}

static bool await_lease_expiry(void)
{
    (void)rtos_event_clear(&pipeline_event, SOAK_EVENT_LEASE);
    if (rtos_timer_start(&lease_timer) != RTOS_OK) {
        return false;
    }
    const rtos_event_bits_t seen = rtos_event_wait(&pipeline_event, SOAK_EVENT_LEASE,
        RTOS_EVENT_WAIT_ALL | RTOS_EVENT_CLEAR_ON_EXIT, SOAK_ACTION_TIMEOUT);
    return (seen & SOAK_EVENT_LEASE) != 0U;
}

static void reserve_journal_ticket(soak_record_t *record)
{
    if (rtos_mutex_take(&journal_lock, SOAK_ACTION_TIMEOUT) != RTOS_OK) {
        record_error();
        return;
    }
    journal_issued++;
    record->journal_ticket = journal_issued;
    if (rtos_mutex_give(&journal_lock) != RTOS_OK) {
        record_error();
    }
}

static void commit_record(soak_record_t *record)
{
    static uint32_t commit_attempts;
    commit_attempts++;
    bool is_aborted = false;
    if (record->owner != SOAK_OWNER_ENCODED) {
        record_error();
        is_aborted = true;
    } else if ((commit_attempts & 63U) == 0U) {
        /* Model an unavailable downstream slot and exercise lease rollback. */
        if (await_lease_expiry()) {
            RTOS_PORT_ENTER_CRITICAL();
            ledger.leases++;
            RTOS_PORT_EXIT_CRITICAL();
        } else {
            record_error();
        }
        is_aborted = true;
    } else if (production_soak_usb_commit(commit_attempts, record->digest) != RTOS_OK) {
        record_error();
        is_aborted = true;
    }
    record->is_aborted = is_aborted;
    record->owner = SOAK_OWNER_RECEIPT;
    reserve_journal_ticket(record);
    if (rtos_queue_send(&receipt_queue, &record, SOAK_ACTION_TIMEOUT, RTOS_FALSE) != RTOS_OK) {
        record_error();
        audit_record(record);
    } else {
        (void)rtos_event_set(&pipeline_event, SOAK_EVENT_RECEIPT);
    }
}

static void commit_stage(void *context)
{
    (void)context;
    for (;;) {
        const rtos_status_t permit = rtos_sem_take(&batch_sem, RTOS_WAIT_FOREVER);
        if (permit != RTOS_OK) {
            record_error();
            rtos_task_delay(1U);
            continue;
        }
        uint32_t batch_count = 0U;
        for (uint32_t index = 0U; index < SOAK_QUEUE_CAPACITY; ++index) {
            soak_record_t *record = NULL;
            const rtos_status_t status = rtos_queue_recv(&encoded_queue, &record, RTOS_NO_WAIT);
            if (status == RTOS_ERR_TIMEOUT) {
                break;
            }
            if (status != RTOS_OK) {
                record_error();
                break;
            }
            commit_record(record);
            batch_count++;
        }
        if (batch_count != 0U) {
            RTOS_PORT_ENTER_CRITICAL();
            ledger.batches++;
            RTOS_PORT_EXIT_CRITICAL();
        }
    }
}

static void check_snapshot(void *context)
{
    const soak_job_t *const snapshot = context;
    /* Suspend until the supervisor commits the configuration snapshot. */
    if (rtos_task_suspend(NULL) != RTOS_OK) {
        record_error();
        return;
    }
    RTOS_PORT_ENTER_CRITICAL();
    const bool is_ready = snapshot->is_ready;
    const uint32_t digest = snapshot->digest;
    RTOS_PORT_EXIT_CRITICAL();
    if (!is_ready) {
        record_error();
    }
    if (rtos_task_notify(&stage_tasks[2], digest, RTOS_NOTIFY_VALUE) != RTOS_OK) {
        record_error();
    }
    /* Returning releases the dynamic task through the existing deferred reclamation path. */
}

static void run_snapshot_job(uint32_t digest)
{
    RTOS_PORT_ENTER_CRITICAL();
    job.is_ready = false;
    job.digest = digest;
    RTOS_PORT_EXIT_CRITICAL();
    rtos_tcb_t *task = NULL;
    if (rtos_task_create(&task, SOAK_STACK_WORDS, check_snapshot, &job, SOAK_JOB_PRIORITY,
                         "soak-job") != RTOS_OK) {
        record_error();
        return;
    }
    RTOS_PORT_ENTER_CRITICAL();
    job.is_ready = true;
    RTOS_PORT_EXIT_CRITICAL();
    if (rtos_task_resume(task) != RTOS_OK) {
        record_error();
        if (rtos_task_delete(task) != RTOS_OK) {
            record_error();
        }
        return;
    }
    uint32_t reply = 0U;
    if ((rtos_task_notify_wait(SOAK_ACTION_TIMEOUT, &reply) != RTOS_OK) || (reply != digest)) {
        record_error();
        return;
    }
    RTOS_PORT_ENTER_CRITICAL();
    ledger.jobs++;
    RTOS_PORT_EXIT_CRITICAL();
}

static void reconcile_receipt(soak_record_t *record)
{
    if (rtos_mutex_take(&journal_lock, SOAK_ACTION_TIMEOUT) == RTOS_OK) {
        journal_reconciled++;
        if ((record->journal_ticket != journal_reconciled)
            || (journal_reconciled > journal_issued)) {
            record_error();
        }
        if ((journal_reconciled & 63U) == 1U) {
            /* The checkpoint owns the journal until its dynamic checker replies. */
            run_snapshot_job(record->digest);
        }
        if (rtos_mutex_give(&journal_lock) != RTOS_OK) {
            record_error();
        }
    } else {
        record_error();
    }
    audit_record(record);
}

static void receipt_stage(void *context)
{
    (void)context;
    for (;;) {
        const rtos_event_bits_t seen = rtos_event_wait(&pipeline_event, SOAK_EVENT_RECEIPT,
            RTOS_EVENT_WAIT_ANY | RTOS_EVENT_CLEAR_ON_EXIT, RTOS_WAIT_FOREVER);
        if ((seen & SOAK_EVENT_RECEIPT) == 0U) {
            record_error();
            rtos_task_delay(1U);
            continue;
        }
        for (;;) {
            soak_record_t *record = NULL;
            const rtos_status_t status = rtos_queue_recv(&receipt_queue, &record, RTOS_NO_WAIT);
            if (status == RTOS_ERR_TIMEOUT) {
                break;
            }
            if (status != RTOS_OK) {
                record_error();
                break;
            }
            reconcile_receipt(record);
        }
    }
}

static rtos_status_t initialize_queues(void)
{
    const uint32_t item_size = (uint32_t)sizeof(soak_record_t *);
    rtos_status_t status =
        rtos_queue_init(&ingress_queue, ingress_slots, item_size, SOAK_QUEUE_CAPACITY);
    if (status == RTOS_OK) {
        status = rtos_queue_init(&encoded_queue, encoded_slots, item_size, SOAK_QUEUE_CAPACITY);
    }
    if (status == RTOS_OK) {
        status = rtos_queue_init(&receipt_queue, receipt_slots, item_size, SOAK_QUEUE_CAPACITY);
    }
    return status;
}

static rtos_status_t initialize_resources(void)
{
    rtos_status_t status = initialize_queues();
    if (status == RTOS_OK) {
        status = rtos_mempool_init(&frame_pool, frame_storage, (uint32_t)sizeof(soak_record_t),
                                   SOAK_POOL_CAPACITY);
    }
    if (status == RTOS_OK) {
        status = rtos_sem_init(&batch_sem, 0U, 1U);
    }
    if (status == RTOS_OK) {
        status = rtos_mutex_init(&journal_lock);
    }
    if (status == RTOS_OK) {
        status = rtos_event_init(&pipeline_event);
    }
    if (status == RTOS_OK) {
        status = rtos_timer_create(&batch_timer, "soak-batch", signal_batch, NULL,
                                   SOAK_BATCH_PERIOD, RTOS_TIMER_PERIODIC);
    }
    if (status == RTOS_OK) {
        status = rtos_timer_create(&lease_timer, "soak-lease", expire_lease, NULL,
                                   SOAK_LEASE_PERIOD, RTOS_TIMER_ONE_SHOT);
    }
    return status;
}

rtos_status_t production_soak_start(uint32_t seed)
{
    static const rtos_task_func_t entries[SOAK_STAGE_COUNT] =
        {encode_stage, commit_stage, receipt_stage};
    static const rtos_prio_t priorities[SOAK_STAGE_COUNT] =
        {SOAK_ENCODE_PRIORITY, SOAK_COMMIT_PRIORITY, SOAK_RECEIPT_PRIORITY};
    static const char *const names[SOAK_STAGE_COUNT] = {"soak-encode", "soak-commit", "soak-ack"};
    pipeline_seed = seed;
    rtos_status_t status = initialize_resources();
    if (status != RTOS_OK) {
        return status;
    }
    for (uint32_t index = 0U; index < SOAK_STAGE_COUNT; ++index) {
        status = rtos_task_create_static(&stage_tasks[index], stage_stacks[index],
            SOAK_STACK_WORDS, entries[index], NULL, priorities[index], names[index]);
        if (status != RTOS_OK) {
            return status;
        }
    }
    status = rtos_timer_start(&batch_timer);
    if (status == RTOS_OK) {
        RTOS_PORT_ENTER_CRITICAL();
        is_accepting = true;
        RTOS_PORT_EXIT_CRITICAL();
    }
    return status;
}

void production_soak_submit(const production_packet_t *packet)
{
    RTOS_PORT_ENTER_CRITICAL();
    const bool can_admit = is_accepting;
    if (can_admit) {
        ledger.offered++;
    }
    RTOS_PORT_EXIT_CRITICAL();
    if (!can_admit) {
        return;
    }
    soak_record_t *const record = rtos_mempool_alloc(&frame_pool);
    rtos_status_t status = RTOS_ERR_NO_MEM;
    if (record != NULL) {
        record->packet = *packet;
        record->scratch = NULL;
        record->scratch_size = 0U;
        record->journal_ticket = 0U;
        record->owner = SOAK_OWNER_INGRESS;
        record->is_aborted = false;
        status = rtos_queue_send(&ingress_queue, &record, RTOS_NO_WAIT, RTOS_FALSE);
        if (status != RTOS_OK) {
            release_record(record);
        }
    }
    RTOS_PORT_ENTER_CRITICAL();
    if (status == RTOS_OK) {
        const uint32_t key = record_key(packet);
        ledger.admitted++;
        ledger.accepted_sum += key;
        ledger.accepted_xor ^= key;
    } else {
        ledger.rejected++;
    }
    RTOS_PORT_EXIT_CRITICAL();
    if ((status != RTOS_OK) && (status != RTOS_ERR_NO_MEM) && (status != RTOS_ERR_TIMEOUT)) {
        record_error();
    }
}

void production_soak_report(uint32_t elapsed_seconds)
{
    RTOS_PORT_ENTER_CRITICAL();
    const soak_ledger_t snapshot = ledger;
    RTOS_PORT_EXIT_CRITICAL();
    if (printf("SOAK|PIPE_PROGRESS|seconds=%lu|offered=%lu|admitted=%lu|committed=%lu"
               "|aborted=%lu|errors=%lu\r\n", (unsigned long)elapsed_seconds,
               (unsigned long)snapshot.offered, (unsigned long)snapshot.admitted,
               (unsigned long)snapshot.committed, (unsigned long)snapshot.aborted,
               (unsigned long)snapshot.errors) < 0) {
        record_error();
    }
}

static bool has_drained(void)
{
    RTOS_PORT_ENTER_CRITICAL();
    const bool is_drained = ledger.admitted == (ledger.committed + ledger.aborted);
    RTOS_PORT_EXIT_CRITICAL();
    return is_drained;
}

static void stop_pipeline_timers(void)
{
    const rtos_status_t batch = rtos_timer_delete(&batch_timer);
    const rtos_status_t lease = rtos_timer_delete(&lease_timer);
    if ((batch != RTOS_OK) || (lease != RTOS_OK)) {
        record_error();
        return;
    }
    for (uint32_t tick = 0U; tick < SOAK_ACTION_TIMEOUT; ++tick) {
        RTOS_PORT_ENTER_CRITICAL();
        const bool are_deleted = (batch_timer.is_initialized == 0U)
            && (lease_timer.is_initialized == 0U);
        RTOS_PORT_EXIT_CRITICAL();
        if (are_deleted) {
            return;
        }
        rtos_task_delay(1U);
    }
    record_error();
}

static void deinitialize_resources(void)
{
    for (uint32_t index = 0U; index < SOAK_STAGE_COUNT; ++index) {
        if (rtos_task_delete(&stage_tasks[index]) != RTOS_OK) {
            record_error();
        }
    }
    const rtos_status_t ingress = rtos_queue_deinit(&ingress_queue);
    const rtos_status_t encoded = rtos_queue_deinit(&encoded_queue);
    const rtos_status_t receipts = rtos_queue_deinit(&receipt_queue);
    const rtos_status_t batch = rtos_sem_deinit(&batch_sem);
    const rtos_status_t lock = rtos_mutex_deinit(&journal_lock);
    const rtos_status_t event = rtos_event_deinit(&pipeline_event);
    if ((ingress != RTOS_OK) || (encoded != RTOS_OK) || (receipts != RTOS_OK)
        || (batch != RTOS_OK) || (lock != RTOS_OK) || (event != RTOS_OK)) {
        record_error();
    }
}

static rtos_status_t verify_ledger(void)
{
    RTOS_PORT_ENTER_CRITICAL();
    const soak_ledger_t snapshot = ledger;
    RTOS_PORT_EXIT_CRITICAL();
    const uint32_t pool_free = rtos_mempool_get_free(&frame_pool);
    const bool checksum_agrees = (snapshot.accepted_sum == snapshot.audited_sum)
        && (snapshot.accepted_xor == snapshot.audited_xor);
    const bool journal_agrees = (journal_issued == journal_reconciled)
        && (journal_reconciled == snapshot.admitted);
    const int32_t printed = printf("SOAK|PIPE|offered=%lu|admitted=%lu|rejected=%lu"
        "|committed=%lu|aborted=%lu|errors=%lu|batches=%lu|leases=%lu|heap=%lu|jobs=%lu"
        "|pool_free=%lu|pool_capacity=%lu|checksum_agrees=%u\r\n",
        (unsigned long)snapshot.offered, (unsigned long)snapshot.admitted,
        (unsigned long)snapshot.rejected, (unsigned long)snapshot.committed,
        (unsigned long)snapshot.aborted, (unsigned long)snapshot.errors,
        (unsigned long)snapshot.batches, (unsigned long)snapshot.leases,
        (unsigned long)snapshot.heap, (unsigned long)snapshot.jobs, (unsigned long)pool_free,
        (unsigned long)SOAK_POOL_CAPACITY, (unsigned int)checksum_agrees);
    return (printed >= 0) && (snapshot.errors == 0U) && (snapshot.committed != 0U)
        && (snapshot.batches != 0U) && (snapshot.leases != 0U)
        && (snapshot.heap != 0U) && (snapshot.jobs != 0U) && checksum_agrees && journal_agrees
        && (snapshot.offered == (snapshot.admitted + snapshot.rejected))
        && (snapshot.admitted == (snapshot.committed + snapshot.aborted))
        && (snapshot.aborted == snapshot.leases) && (pool_free == SOAK_POOL_CAPACITY)
        ? RTOS_OK : RTOS_ERR_PARAM;
}

rtos_status_t production_soak_finish(void)
{
    RTOS_PORT_ENTER_CRITICAL();
    is_accepting = false;
    RTOS_PORT_EXIT_CRITICAL();
    for (uint32_t tick = 0U; tick < SOAK_DRAIN_TIMEOUT; ++tick) {
        if (has_drained()) {
            stop_pipeline_timers();
            deinitialize_resources();
            /* Let Idle release the last self-deleted checker task before heap accounting. */
            rtos_task_delay(10U);
            return verify_ledger();
        }
        rtos_task_delay(1U);
    }
    record_error();
    return verify_ledger();
}
