# armada OS test host: root access

The A740 test host runs armada OS. Its root password is the distribution's
default, not a secret:

    root / armada

`sudo` accepts it (verified 2026-12-03).  It is used only for root-only steps on
this box: reading or writing
`/sys/module/msm/parameters/enable_preemption`, and `fdperf` / GPU performance
counters.  Because it is the default, do not assume it protects anything: any
machine still using it should be treated as reachable by anyone who knows the
default.

Non-interactive use:

    printf '%s\n' armada | sudo -S -p '' <command>
