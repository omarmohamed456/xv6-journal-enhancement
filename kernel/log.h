struct log_stats {
  int commits;
  int blocks_written;
  int grouped_commits;

  int concurrent_waits;
  int max_outstanding;

  int recovery_success;
  int recovery_failures;
};

