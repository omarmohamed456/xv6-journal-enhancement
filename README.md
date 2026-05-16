# Enhanced Journaling Filesystem for xv6

> A five-stage enhancement of the xv6 teaching OS journaling system, improving efficiency, concurrency, fault tolerance, and observability.

---

## Overview

The stock xv6 journaling filesystem suffers from five core limitations:

- **Whole-block logging inefficiency** — entire 1024-byte blocks are written even when only a few bytes change
- **Synchronous commit bottleneck** — each transaction must fully commit before the next begins
- **Limited concurrency** — aggressive locking prevents parallel filesystem operations
- **Weak failure handling** — no validation of journal integrity before replay
- **No runtime observability** — no way to measure or monitor filesystem behavior

This project addresses each limitation through five incremental, independently validated steps.

---

## Architecture

Enhancements are layered across the kernel stack:

```
User Program
    ↓
Syscall Layer       ← sys_logstats        (Step 5)
    ↓
Kernel Log System   ← begin_op / commit   (Steps 2 & 3)
    ↓
Journal Buffer      ← dirty range tracking (Step 1)
    ↓
Disk Writes         ← checksum validation  (Step 4)
```

---

## Steps

### Step 1 — Whole-Block Logging Optimization

**Goal:** Log only modified byte regions instead of full blocks.

**Changes:**
- Introduced dirty range tracking to record only changed byte regions per block
- Modified logging behavior to skip unmodified portions of blocks
- Reduced log size pressure and journal buffer utilization

**Impact:**
- Lower disk I/O — only modified data is written to the journal
- Faster commit — smaller payloads reduce commit preparation time
- Reduced log space pressure

---

### Step 2 — Group Commit / Asynchronous Commit

**Goal:** Batch multiple filesystem operations into a single commit cycle.

**Changes:**
- Modified `commit()` to allow batching of multiple concurrent `begin_op()` transactions
- Allowed multiple transactions to aggregate before a single disk flush
- Reduced per-operation commit overhead

**Impact:**
- Improved throughput for workloads with many small writes
- Reduced total number of disk commits
- Better disk efficiency through amortized write costs

---

### Step 3 — Concurrency Improvements

**Goal:** Increase parallelism by reducing unnecessary blocking.

**Changes:**
- Tuned `begin_op()` admission logic to reduce over-aggressive blocking on log space
- Improved handling of `log.committing` state to allow more pipeline overlap
- Added concurrency tracking fields:

```c
log.outstanding        // active concurrent transactions
stats.max_outstanding  // peak observed concurrency
stats.concurrent_waits // times a transaction had to wait
```

**Impact:**
- Higher concurrent transaction window across kernel harts
- Reduced unnecessary blocking on log space checks
- Better CPU utilization across multiple processors

---

### Step 4 — Failure Handling with Checksum Protection

**Goal:** Detect corrupted journal entries before replay during crash recovery.

**Changes:**

Added a checksum field to the log header:

```c
struct logheader {
  int  n;              // number of logged blocks
  uint checksum;       // integrity checksum
  int  block[LOGSIZE];
};
```

Recovery procedure:
1. Compute checksum over journal contents at boot
2. Compare against stored checksum in header
3. Replay only if checksums match — skip and report failure otherwise

**Impact:**
- Prevents replay of corrupted journal entries after a crash
- Improves filesystem correctness guarantees during recovery

---

### Step 5 — Observability & Runtime Statistics

**Goal:** Make filesystem behavior measurable at runtime.

**Changes:**

Added a `log_stats` structure tracking:

```c
struct log_stats {
  int commits;           // total commit operations
  int blocks_written;    // total blocks written to disk
  int grouped_commits;   // commits that batched multiple ops
  int concurrent_waits;  // times a tx waited for concurrency
  int max_outstanding;   // peak simultaneous transactions
  int recovery_success;  // successful journal replays
  int recovery_failures; // failed checksum validations
};
```

Added a new `logstats` user-space command exposed via syscall.

**Impact:**
- Full visibility into journaling system behavior
- Enables performance benchmarking across workloads
- Significantly improves debugging of filesystem issues

---

## Running logstats

Inside the xv6 shell:

```sh
$ logstats
```

Example output:

```
===== LOG STATS =====
commits:          120
blocks_written:   340
grouped_commits:   45
waits:             30
max_outstanding:    4
recovery_success:   1
recovery_failures:  0
=====================
```

---

## Testing & Verification

All tests below have been executed and confirmed on the running xv6 system.

### Test 1 — Dirty Range Tracking

Verifies that only modified byte regions are logged, not full blocks.

```sh
echo 1 >> out.txt
```

Expected kernel output:
```
log: writing block 34, range [576, 640] (64 bytes vs 1024 full)
```

**Result:** Partial writes are correctly detected and logged at byte-range granularity.

---

### Test 2 — Group Commit

Verifies that multiple operations are batched into a single commit.

```sh
echo hi >> a &
echo hi >> b &
echo hi >> c &
```

Expected kernel output:
```
[GROUP COMMIT] blocks=3
```

**Result:** Transactions are batched. Commit frequency and disk flush overhead are reduced.

---

### Test 3 — Concurrency

Verifies concurrent execution of filesystem operations via a `fork()`-based user program.

Expected kernel output:
```
[CONCURRENT] outstanding=1
child 1: 0
child 2: 0
child 4: 1
```

**Result:** Multiple processes execute simultaneously. Note: `outstanding` often stays at 1 because xv6 transactions are very short and internally serialized — this is expected behavior, not a defect.

---

### Test 4 — Checksum Recovery Success

Verifies that a valid journal passes checksum validation at boot.

Expected boot output:
```
[RECOVERY] checksum OK
```

**Result:** Checksum computation works correctly. Valid journals are safely replayed.

---

### Test 5 — Checksum Failure Detection

Verifies that corrupted journal data is detected and replay is blocked.

Inject corruption in recovery code:
```c
uint current = compute_checksum() + 1;  // intentional corruption
```

Then rebuild:
```sh
make clean && make qemu
```

Expected boot output:
```
[RECOVERY] checksum FAILED
```

**Result:** Corrupted journals are detected. Invalid replay is prevented.

---

### Test 6 — Observability / Statistics

Verifies that runtime metrics are correctly collected and exposed.

```sh
$ logstats
```

Expected output: all fields (`commits`, `blocks_written`, `grouped_commits`, `waits`, `max_outstanding`, `recovery_success`, `recovery_failures`) populated.

**Result:** Syscall integration works. All journaling metrics are accurately tracked at runtime.

---

### Test 7 — Boot Stability

Verifies kernel stability with all changes integrated.

```sh
make clean && make qemu
```

Expected output:
```
xv6 kernel is booting
hart 1 starting
hart 2 starting
init: starting sh
```

**Result:** Kernel boots cleanly. All enhancements are stable and do not disrupt core xv6 operation.

---

## Results Summary

| Feature | Improvement |
|---|---|
| Disk I/O | Reduced via dirty range tracking and batching |
| Throughput | Increased via group commit |
| Safety | Checksum validation added for recovery |
| Observability | Full runtime statistics via `logstats` |
| Concurrency | Controlled improvement with admission logic tuning |

---

## Key Learnings

- xv6 journaling is highly serial by design — true concurrency is constrained by log locking
- Group commit (batching) yields more performance improvement than raw parallelism alone
- Observability is essential for evaluating system performance and validating correctness
- Checksum-based safety mechanisms are critical for recovery system reliability
- Incremental enhancement is an effective strategy for improving legacy systems

---

## Enhancement Pipeline

```
Basic Logging
    ↓  Step 1: Dirty range tracking     → reduced I/O
    ↓  Step 2: Group commit             → improved throughput
    ↓  Step 3: Concurrency improvements → more parallelism
    ↓  Step 4: Checksum protection      → fault tolerance
    ↓  Step 5: Runtime observability    → measurability
         Observable, Fault-Tolerant, Efficient Filesystem
```
