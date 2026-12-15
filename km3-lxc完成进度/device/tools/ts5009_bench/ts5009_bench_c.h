#pragma once
/* Non-RT, single-thread owner ABI 1. JSON is UTF-8; all exported calls contain
 * exceptions. No C++ allocation ownership crosses this interface. The caller
 * serializes all calls and destroys only after readers finish.
 * Buffer queries are cache-only: required includes terminating NUL. A NULL/0
 * query sets required and returns KM3_TS5009_BUFFER; retry never repeats IO.
 * create validates the complete JSON before opening any bus. readonly=1 cannot
 * issue actions, stop/brake/run on close, or auto-restore. interactive creation
 * authorizes best-effort 0x81 and initial-brake restoration on every exit.
 * sent is HAL acceptance only; neither it nor an equal echo proves physical ACK.
 */
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define KM3_TS5009_BENCH_ABI 1u
#define KM3_TS5009_BUFFER 1005
#define KM3_TS5009_JOG_MAX_RAW 18000
#define KM3_TS5009_TOTAL_MAX_RAW 4608000
#define KM3_TS5009_SPEED_MAX_DPS 72000
#define KM3_TS5009_A4_MAX_DPS 65535
/* Only these actions exist. No raw-send or parameter-write escape hatch. */
enum Km3Ts5009Action {
    KM3_TS5009_STOP = 1,
    KM3_TS5009_RUN = 2,
    KM3_TS5009_BRAKE_APPLY = 3,
    KM3_TS5009_BRAKE_RELEASE = 4,
    KM3_TS5009_JOG = 5,
    KM3_TS5009_RETURN_ORIGIN = 6,
    KM3_TS5009_CLEAR_FAULT = 7,
    KM3_TS5009_SET_MECHANICAL_ZERO = 8,
    KM3_TS5009_SET_SESSION_ZERO = 9,
    KM3_TS5009_BRAKE_TOGGLE = 10
};
uint32_t km3_ts5009_bench_abi_version(void);
/* Optional ABI-1 output-motion extension. Handshake before opening a session
 * when these operations are required. The original eight exports stay ABI 1. */
uint32_t km3_ts5009_bench_output_motion_abi_version(void);
/* Optional ABI-1 maintenance action extension. Outputs are in last_action. */
uint32_t km3_ts5009_bench_maintenance_abi_version(void);
/* Additive range extension v1. Mask bit (1u << (node_id - 1)) selects a
 * configured node. All selected nodes update together or none do. Bounds are
 * in physical mm (independent of session zero). Requires fresh stationary
 * feedback; sends zero CAN frames. The caller manages persistence. */
uint32_t km3_ts5009_bench_range_abi_version(void);
int km3_ts5009_bench_set_range_mm(void* handle, uint32_t node_mask, double minimum_mm,
                                  double maximum_mm);
/* absolute: 0 relative / 1 absolute. Angles and strictly positive speed use
 * configured-direction output-shaft degrees and degrees/s. Exact raw/motor-dps
 * quantization is checked in C++. Validation sends no frames, permits relative
 * angle=0 for speed editing, and does not certify fresh hardware safety. */
int km3_ts5009_bench_validate_output_motion(void* handle, uint32_t node_id, uint32_t absolute,
                                            double angle_degrees, double speed_degrees_s);
/* Revalidates and refreshes all native safety gates. Absolute delta and budgets
 * use the position from this same fresh Safety cycle; move-zero is rejected. */
int km3_ts5009_bench_move_output(void* handle, uint32_t node_id, uint32_t absolute,
                                 double angle_degrees, double speed_degrees_s);
/* Additive linear motion extension v1. Positions use the same relative or
 * session-zero absolute coordinates as the angular extension. Millimeters
 * round to the nearest motor position unit; the mm/s limit rounds down to
 * motor dps. Pure validation sends no frames. Move manages release/apply
 * with independent brake readback. A configured user range limits travel
 * instead of the legacy jog-distance limits for this extension only. */
uint32_t km3_ts5009_bench_linear_motion_abi_version(void);
int km3_ts5009_bench_validate_linear_motion(void* handle, uint32_t node_id, uint32_t absolute,
                                            double position_mm, double speed_mm_s);
int km3_ts5009_bench_move_linear(void* handle, uint32_t node_id, uint32_t absolute,
                                 double position_mm, double speed_mm_s);
/* Best-effort STOP followed by managed brake observation during refresh on
 * eligible nodes. Return success does not establish standstill or brake hold. */
int km3_ts5009_bench_stop_linear(void* handle, uint32_t node_id);
/* Optional group motion extension v1. Two to four configured mask members are
 * required for motion. All conversions and native gates precede any A4. Each member
 * retains its direction, ratio and physical range. STOP expands an active group.
 * last_action.members and tx_audit describe admission, never physical arrival. */
uint32_t km3_ts5009_bench_group_motion_abi_version(void);
int km3_ts5009_bench_move_linear_group(void* handle, uint32_t node_mask, uint32_t absolute,
                                       double mm, double mm_s);
int km3_ts5009_bench_stop_linear_group(void* handle, uint32_t node_mask);
/* Optional group brake extension v1. Bits node_id - 1 select two to four
 * configured nodes. Independent Safety reads precede all writes. All applied
 * selects Release; every other valid mix selects Apply. Already matching nodes
 * are read only. last_action carries the target and partial per-node evidence. */
uint32_t km3_ts5009_bench_group_brake_abi_version(void);
int km3_ts5009_bench_toggle_group_brake(void* handle, uint32_t node_mask);
/* Optional group mechanical zero extension v1. Select two to four configured
 * nodes (bits node_id - 1) and pass confirmation=1. Physical ranges and raw
 * position bounds prevent admission. All members must independently confirm
 * stationary brake hold before any 0x19. Writes are sequential and non-atomic;
 * failure stops remaining writes. Inspect last_action.members for exact
 * per-node attempts/ACKs. An ACK is pending manual repower, not readback. */
uint32_t km3_ts5009_bench_group_mechanical_zero_abi_version(void);
int km3_ts5009_bench_set_group_mechanical_zero(void* handle, uint32_t node_mask,
                                              uint32_t confirmation);
/* mock=1 uses an in-process C++ peer; never opens sockets. mock/readonly: 0 or 1.
 * Configure one to four nodes, each with an ID in 1–32.
 * Output handle is always NULL on failure. No initial CAN request is sent. */
int km3_ts5009_bench_create(const char* config_json, uint32_t mock, uint32_t readonly,
                            void** handle);
/* Explicit IO; full=0 safety inventory, full=1 all nine read commands. Returns
 * first error; cache still retains valid/raw/last-error facts for inspection. */
int km3_ts5009_bench_refresh(void* handle, uint32_t node_id, uint32_t full);
/* Optional peer telemetry v1. One read transaction of an idle non-member:
 * field 0=9A, 1=9C, 2=8C10, 3=92. Only healthy established managed motion
 * admits a slice, once all members complete a new Safety cycle; its full reply
 * budget must fit their freshness/arrival deadlines. Rejection sends nothing.
 * A peer timeout isolates only that node, forbids new control admission and
 * leaves active safety/STOP/brake followup available. snapshot_json exposes
 * peer_control_locked and peer_timeout_node_mask. No peer retry/write occurs. */
uint32_t km3_ts5009_bench_peer_sample_abi_version(void);
int km3_ts5009_bench_refresh_peer_sample(void* handle, uint32_t node_id, uint32_t field);
int km3_ts5009_bench_snapshot_json(void* handle, char* output, size_t capacity, size_t* required);
/* confirmation=1 required for every RUN or brake action. BRAKE_TOGGLE also
 * requires delta_raw=0 and speed_dps=0. It chooses the opposite of its own fresh
 * 8C10 reading; last_action.brake reports the independently confirmed result.
 * Jog delta is motor-axis
 * raw, not output degrees; speed is motor dps. RETURN_ORIGIN computes its delta
 * inside C++, and obeys the same single-jog and cumulative limits. Maintenance
 * requires delta_raw=0 and speed_dps=0. CLEAR_FAULT and SET_MECHANICAL_ZERO
 * require confirmation=1 and never retry. ROM attempts interlock subsequent
 * motion and brake writes for the node; reload takes effect only after repower.
 * SET_SESSION_ZERO (confirmation=0 or 1) changes only the local output frame. */
int km3_ts5009_bench_action(void* handle, uint32_t node_id, uint32_t action, int64_t delta_raw,
                            uint32_t speed_dps, uint32_t confirmation);
/* Idempotent. In interactive mode: best-effort stop, independently observe
 * standstill/status, attempt initial brake restoration if necessary, close bus.
 * Managed linear nodes retain the applied brake and report hold confirmation.
 * Failures are retained in snapshot_json.exit; nonzero never means restored.
 * No 0x80 is sent, including after 0x88; changed motorState is reported. */
int km3_ts5009_bench_close(void* handle);
/* Also calls close if required; returns close failure, then invalidates handle. */
int km3_ts5009_bench_destroy(void* handle);
/* Thread-local diagnostic, no IO. Copy before the next ABI call on that thread. */
int km3_ts5009_bench_last_error(char* output, size_t capacity, size_t* required);
#ifdef __cplusplus
}
#endif
