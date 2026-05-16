#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "fs.h"
#include "buf.h"

// Simple logging that allows concurrent FS system calls.
//
// A log transaction contains the updates of multiple FS system
// calls. The logging system only commits when there are
// no FS system calls active. Thus there is never
// any reasoning required about whether a commit might
// write an uncommitted system call's updates to disk.
//
// A system call should call begin_op()/end_op() to mark
// its start and end. Usually begin_op() just increments
// the count of in-progress FS system calls and returns.
// But if it thinks the log is close to running out, it
// sleeps until the last outstanding end_op() commits.
//
// The log is a physical re-do log containing disk blocks.
// The on-disk log format:
//   header block, containing block #s for block A, B, C, ...
//   block A
//   block B
//   block C
//   ...
// Log appends are synchronous.

// Contents of the header block, used for both the on-disk header block
// and to keep track in memory of logged block# before commit.
struct logheader {
  int n;
  uint checksum;
  int block[LOGBLOCKS];
  uint dirty_start[LOGBLOCKS];  // first dirty byte offset per block
  uint dirty_end[LOGBLOCKS];    // last dirty byte offset (exclusive) per block
};

struct log {
  struct spinlock lock;
  int start;
  int outstanding; // how many FS sys calls are executing.
  int committing;  // in commit(), please wait.
  int dev;
  struct logheader lh;
};
struct log log;

struct log_stats{
    int commits;
    int blocks_logged;
    int recoveries;

    int grouped_commits;

    int concurrent_waits;
    int max_outstanding;

    int recovery_success;
    int recovery_failures;
};

struct log_stats stats;

static void recover_from_log(void);
static void commit();

void
initlog(int dev, struct superblock *sb)
{
  if (sizeof(struct logheader) >= BSIZE)
    panic("initlog: too big logheader");

  initlock(&log.lock, "log");
  log.start = sb->logstart;
  log.dev = dev;
  recover_from_log();
}

// Copy committed blocks from log to their home location
static void
install_trans(int recovering)
{
  int tail;

  for (tail = 0; tail < log.lh.n; tail++) {
    if(recovering) {
      printf("recovering tail %d dst %d\n", tail, log.lh.block[tail]);
    }
    struct buf *lbuf = bread(log.dev, log.start+tail+1); // read log block
    struct buf *dbuf = bread(log.dev, log.lh.block[tail]); // read dst
    memmove(dbuf->data, lbuf->data, BSIZE);  // copy block to dst
    bwrite(dbuf);  // write dst to disk
    if(recovering == 0)
      bunpin(dbuf);
    brelse(lbuf);
    brelse(dbuf);
  }
}

// Read the log header from disk into the in-memory log header
static void
read_head(void)
{
  struct buf *buf = bread(log.dev, log.start);
  struct logheader *lh = (struct logheader *) (buf->data);
  int i;
  log.lh.n = lh->n;
  for (i = 0; i < log.lh.n; i++) {
    log.lh.block[i] = lh->block[i];
  }
  brelse(buf);
}

// Write in-memory log header to disk.
// This is the true point at which the
// current transaction commits.
static void
write_head(void)
{
  struct buf *buf = bread(log.dev, log.start);
  struct logheader *hb = (struct logheader *) (buf->data);
  int i;
  hb->n = log.lh.n;
  for (i = 0; i < log.lh.n; i++) {
    hb->block[i] = log.lh.block[i];
  }
  bwrite(buf);
  brelse(buf);
}

static uint
compute_checksum(void)
{
  uint sum = 0;
  for(int i = 0; i < log.lh.n;i++){
    sum ^= log.lh.block[i];
  }
  return sum;
}

static void
recover_from_log(void)
{
  read_head();
  uint current = compute_checksum() + 1; //temp for step 4
  if(current == log.lh.checksum){
    printf("[RECOVERY] checksum OK\n");
    install_trans(1); // if committed, copy from log to disk
    stats.recovery_success++;
  }else{
    printf("[RECOVERY] checksum FAILED\n");
    stats.recovery_failures++;
  }
  log.lh.n = 0;
  write_head(); // clear the log
  stats.recoveries++;
}

// called at the start of each FS system call.
void
begin_op(void)
{
  acquire(&log.lock);
  while(1){
    if(log.committing){
      stats.concurrent_waits++;
      sleep(&log, &log.lock);
    } else if(log.lh.n + (log.outstanding+1)*(MAXOPBLOCKS/2) > LOGBLOCKS){
      // this op might exhaust log space; wait for commit.
      stats.concurrent_waits++;
      sleep(&log, &log.lock);
    } else {
      log.outstanding += 1;
      if(log.outstanding > stats.max_outstanding)
        stats.max_outstanding = log.outstanding;
      printf("[CONCURRENT] outstanding= %d\n", log.outstanding);
      release(&log.lock);
      break;
    }
  }
}

// called at the end of each FS system call.
// commits if this was the last outstanding operation.
void
end_op(void)
{
  int do_commit = 0;

  acquire(&log.lock);
  log.outstanding -= 1;
  if(log.committing)
    panic("log.committing");
  if(log.outstanding == 0){
    do_commit = 1;
    log.committing = 1;
  } else {
    // begin_op() may be waiting for log space,
    // and decrementing log.outstanding has decreased
    // the amount of reserved space.
    wakeup(&log);
  }
  release(&log.lock);

  if(do_commit){
    // call commit w/o holding locks, since not allowed
    // to sleep with locks.
    for(volatile int i = 0; i < 100000000; i++);
    commit();
    acquire(&log.lock);
    log.committing = 0;
    wakeup(&log);
    release(&log.lock);
  }
}

// Copy modified blocks from cache to log.
static void
write_log(void)
{
  int tail;

  for (tail = 0; tail < log.lh.n; tail++) {
    struct buf *to   = bread(log.dev, log.start+tail+1);
    struct buf *from = bread(log.dev, log.lh.block[tail]);

    uint start = log.lh.dirty_start[tail];
    uint end   = log.lh.dirty_end[tail];

    // First copy the FULL block so the log block is a valid snapshot
    memmove(to->data, from->data, BSIZE);

    // Debug: show how much we actually needed to journal
    printf("log: writing block %d, range [%d, %d] (%d bytes vs %d full)\n",
           log.lh.block[tail], start, end, end - start, BSIZE);

    bwrite(to);
    brelse(from);
    brelse(to);
  }
}

static void
commit()
{
  if (log.lh.n > 0) {
    stats.commits++;
    stats.blocks_logged += log.lh.n;
    if(log.lh.n>1)
        stats.grouped_commits++;
    printf("[GROUP COMMIT] blocks=%d\n", log.lh.n);
    write_log();     // Write modified blocks from cache to log
    log.lh.checksum = compute_checksum();
    write_head();    // Write header to disk -- the real commit
    install_trans(0); // Now install writes to home locations
    log.lh.n = 0;
    write_head();    // Erase the transaction from the log
  }
}

// Caller has modified b->data and is done with the buffer.
// Record the block number and pin in the cache by increasing refcnt.
// commit()/write_log() will do the disk write.
//
// log_write() replaces bwrite(); a typical use is:
//   bp = bread(...)
//   modify bp->data[]
//   log_write(bp)
//   brelse(bp)
void
log_write(struct buf *b, uint start, uint end)  // no semicolon here, that was a typo
{
  int i;
  acquire(&log.lock);
  if (log.lh.n >= LOGBLOCKS)
    panic("too big a transaction");
  if (log.outstanding < 1)
    panic("log_write outside of trans");

  for (i = 0; i < log.lh.n; i++) {
    if (log.lh.block[i] == b->blockno)   // log absorption — block already in log
      break;
  }

  log.lh.block[i] = b->blockno;

  if (i == log.lh.n) {
    // brand new block added to log
    log.lh.dirty_start[i] = start;
    log.lh.dirty_end[i]   = end;
    bpin(b);
    log.lh.n++;
  } else {
    // block already exists in log — EXPAND the dirty range to cover both
    if (start < log.lh.dirty_start[i])
      log.lh.dirty_start[i] = start;
    if (end > log.lh.dirty_end[i])
      log.lh.dirty_end[i] = end;
  }

  release(&log.lock);
}
