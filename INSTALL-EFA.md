# mori with the EFA transport: install and operation

Prototype fork of [r-lib/mori](https://github.com/r-lib/mori) 0.3.0 (`mori-efa/`; the single edit to a vendored file is in `mori-efa.patch`).
A mori object created on one node can be used by an R process on another node: the first process on the reading node pulls the region with
one-sided RDMA reads over AWS EFA into local shared memory, everybody on that node maps the same copy. mirai/NNG keep using TCP.

## 1. Requirements

| | |
|---|---|
| OS | Linux (x86_64 tested, kernel 6.x/7.x, Ubuntu 24.04). Other systems build a plain mori (see below). |
| Instances | Any EFA-capable type. Nitro v4 (c6i, c6in, c6a, c7i, ...) does the reads in hardware (about 6.3 GB/s per 50 Gbit link); c5n (EFA v1) works but the owner's process serves the reads in software. |
| libfabric | **2.0 or newer with the `efa` provider**, from the AWS EFA installer (`/opt/amazon/efa`; tested with 2.7.0amzn4.0). The system libfabric of an Ubuntu image is usually too old. |
| Network | Instances in one subnet/placement group; the security group must allow **all traffic from itself** in both directions (EFA needs the outbound rule too). |
| Memory | `ulimit -l unlimited` in the job (RDMA pins pages); `/dev/shm` large enough for the owner's objects (on the owning node) and one copy per reading node; `/dev/shm` mounted `huge=within_size` (section 4b) for full speed on Nitro v4 instances. |
| R | 4.x with a C compiler; mirai (any recent version) if you want to use it. |

## 2. Install

The code is a patch against upstream mori (`mori-efa.patch`, for r-lib/mori 0.3.0 and the current `main`): from a clone of r-lib/mori, `git apply mori-efa.patch` (with plain `patch -p1` also run `chmod +x configure cleanup`) gives the source tree used below. The patch edits one vendored file (`src/altrep.c`, one added setter), registers the new R functions and adds the transport as new files; without libfabric the patched package builds and behaves as plain mori.

The package builds with or without libfabric from the same source. `./configure` looks for libfabric in `$EFA_HOME`, `$LIBFABRIC_HOME`,
`/opt/amazon/efa` and the compiler's default paths, and test-links a small program. If it finds one, the EFA transport is built and
the library path is recorded as `RPATH`; if not (or off Linux, or `MORI_EFA=no`), you get plain mori and `efa_enable()` fails with a clear message.

```sh
# on a node that has the EFA installer (a compute node of the EFA partition, or any machine with the same /opt/amazon/efa):
R CMD INSTALL --no-docs --library=$HOME/Rlib-efa mori-efa/
#   configure: EFA transport enabled (libfabric /opt/amazon/efa)
# a different libfabric:    EFA_HOME=/opt/libfabric-2.7 R CMD INSTALL ...
# force the plain build:    MORI_EFA=no R CMD INSTALL ...
```

Install into a library every node can see (the home directory on a shared file system is enough) and put it first in `R_LIBS`, also for the mirai
daemons. Delete `src/*.o` before reinstalling after you change the C code. Check:

```r
library(mori)
mori::efa_status()["enabled"]   # 0 before efa_enable()
```

## 3. Use

Every R process that should take part (the host that calls `share()`, and every mirai daemon) calls `efa_enable()` once with the **same
registry directory**. The registry is a directory on a file system all nodes see (EFS/FSx/NFS home); each process writes its endpoint
address there, readers find the owner from the process id inside the region name. Use one directory **per job**.

```r
# host (on the node that owns the data); `ip` and `port` are where the daemons connect (TCP, as usual with mirai)
library(mirai); library(mori)
reg <- file.path(Sys.getenv("SLURM_SUBMIT_DIR"), paste0("registry.", Sys.getenv("SLURM_JOB_ID")))
efa_enable(reg)
daemons(url = sprintf("tcp://%s:%s", ip, port))
# once the daemons have connected (they are started by srun steps on the other nodes, see below):
everywhere({ suppressMessages(library(mori)); invisible(mori::efa_enable(reg)); TRUE }, reg = reg)
x <- share(big_data_frame)                        # once, on the host
m <- mirai_map(1:100, function(i, x) mean(x$v[i:(i + 1000)]), x = x)   # each node fetches x over EFA once; its daemons map that copy
m[]
```

```sh
# daemons: D per reader node, from the same allocation (cleanup = FALSE keeps data a daemon assigned between tasks)
srun --overlap -N$K -n$((K*D)) --ntasks-per-node=$D -w "$READERS" Rscript -e "mirai::daemon('tcp://$HOST_IP:$PORT', cleanup = FALSE)" &
```

A complete, tested job script is `phase4/bench.sbatch` with `phase4/bench_host.R`.

Without `efa_enable()` nothing changes: regions stay host-local like in upstream mori.
`efa_status()` shows counters (fetches, bytes, seconds, pool hits, lookups served, `lookups_denied`, ...).

### Settings (environment variables, read by `efa_enable()`)

| variable | default | meaning |
|---|---|---|
| `MORI_EFA_REGISTRY` | none | registry directory (alternative to the argument) |
| `MORI_EFA_ACCESS` | on | `0` switches the per-registry access token off (section 5) |
| `MORI_EFA_LOOKUP_TIMEOUT_MS` | 3000 | wait for an owner's answer, per candidate |
| `MORI_EFA_READ_TIMEOUT_MS` | 120000 | upper bound for one RDMA fetch; a failed fetch is an error in that task (see 6) |
| `MORI_EFA_SHARE` / `MORI_EFA_SHARE_TTL_MS` | on / 30000 | one copy per node shared by all processes there; how long its name is kept |
| `MORI_EFA_SWARM` | on | the reading nodes serve each other: the owner sends every segment of an object once, the nodes exchange the rest (objects of 512 MiB or more; `phase1/SWARM.md`). `0` = every node reads everything from the owner |
| `EFAF_SWARM_LOG` | off | file to append one line per swarm event (fallbacks and their reason) to, for diagnosis |
| `MORI_EFA_SEG_MB` | automatic | swarm segment size in MiB; automatic = object size / 16 clamped to 32-256 MiB, objects below 256 MiB are read whole (`phase5/RESULTS.md` section 14) |
| `MORI_EFA_PIPELINE` | on | populate the destination while the read runs (pool misses); `MORI_EFA_SEG_MB` (automatic: see below) and `MORI_EFA_POPULATE_THREADS` (8) tune it |
| `MORI_EFA_POOL_*` | no spares | pre-faulted destination pool: `POOL_AUTO=1` turns on adaptive spare regions (each as big as an object: they only pay off for repeated fetches of the same size and cost node memory), `POOL_MAX_IDLE_GB`, `POOL_TTL_MS`, `POOL_THREADS` |
| `MORI_EFA_DEBUG` | off | print one line per fetch to stderr (daemons discard it unless started with `output = TRUE`) |

### Many reader nodes: the swarm

With N reader nodes the owner's single link would send N copies. Instead the owner hands each segment (256 MiB) of an object to exactly one reading node, and the nodes read the segments they lack from the nodes that hold them
(scatter + all-gather): the owner's link carries the object once. A silent or dead peer is replaced by the owner for the segments concerned, so the owner stays the only thing that must stay alive. Measured on 7 reader nodes: the
**data distribution is 3.0 times faster** (compute removed) and a whole benchmark job 28-29% shorter (`phase5/RESULTS.md` section 11); with one reader node nothing changes.

## 4. Slurm

* `--exclusive` (or enough `--mem`): the pages of `/dev/shm` count against the job's memory limit, and exceeding it OOM-kills the writer (measured).
* Partition with EFA, `ulimit -l unlimited` (check with `srun -N1 bash -c 'ulimit -l'`).
* **Per-job `/dev/shm`** (a SPANK plugin such as `tmpfs_mounts` with `bindself=/dev/shm`, or `job_container/tmpfs` where the scheduler allows it) makes
  clean-up automatic: regions of killed processes disappear with the job. Without it, run `phase5/epilog_mori_efa.sh` as the Slurm `Epilog`, or call
  `mori::efa_reap(ttl)` from the first job on a node; both are tested (`phase5/RESULTS.md`).
* Submit companions/daemons from the login node; start the mirai daemons of the other nodes with `srun` steps inside the job.

## 4b. Huge pages for `/dev/shm` (recommended, measured)

Populating a fresh 4 KiB-page tmpfs object costs about 0.27 s/GiB even with 8 threads and was the limit on c6i. Mounting the node's `/dev/shm` with **`huge=within_size`**
(2 MiB pages for every file of 2 MiB or more) raises the populate rate 2.5-3x (28 GB/s with 8 threads) and takes a 16 GiB fetch on c6i to **2.8 s = line rate**
(4.0 s before); a 48 GiB object fetches in 8.3 s (13.6 s); a 4-node, 24-daemon job ran 11-14% faster (`phase5/RESULTS.md` section 9).

```sh
sudo mount -o remount,huge=within_size /dev/shm        # now, on a node; check:  findmnt -T /dev/shm -o OPTIONS ; grep ShmemHugePages /proc/meminfo (while an object exists)
# permanently: fstab "tmpfs /dev/shm tmpfs defaults,nosuid,nodev,huge=within_size 0 0" in the AMI, or a systemd drop-in for dev-shm.mount,
# or (PCS) a cluster-level Prolog that runs the remount as root. With a per-job bind of a subdirectory of /dev/shm the host option applies to jobs.
```
`huge=advise` is enough for the fetch path of this package (it calls `madvise(MADV_HUGEPAGE)`) but not for objects created by mori or other software. Use `within_size`, not `always`
(which also gives a 2 MiB page to small regions). Huge pages are best effort: on a fragmented node the kernel falls back to 4 KiB pages, so nothing breaks, only the speed-up shrinks.

## 4c. Practical: single-threaded BLAS in the daemons

If R is linked to a multi-threaded BLAS (OpenBLAS on Ubuntu), every mirai daemon starts its own thread pool and many daemons per node oversubscribe the cores (measured: 8 daemons 3.9x instead of 6.3x, 64 daemons 3.4x slower per task).
Export `OPENBLAS_NUM_THREADS=1` and `OMP_NUM_THREADS=1` before starting the host and the daemons. Scaling measured with it: `phase5/RESULTS.md` section 12 (58x on 256 cores for a 2,424-task job).

## 4d. Long-lived daemons: keep `/dev/shm` from filling up

mori keeps up to 16 recently opened regions mapped per process, and a region (the node's copy of a fetched object) is only freed when **every** process on the node has unmapped it, which happens when R collects the garbage that references it. An idle mirai daemon does not collect garbage, so a fleet of 16 daemons per node, each having
seen different big objects, can hold far more than any one of them uses: in a soak test (objects of 1 MiB to 6 GiB, 3 per cycle) `Shmem` on a reader node reached 80-100 GB of a 124 GiB `/dev/shm` and fell back to 17-21 GB after `everywhere(gc())`.
When `/dev/shm` is full the next fetch cannot create its destination.

* **Recommended**: after a phase that used big objects, run `mirai::everywhere({ gc(); NULL })` (cheap), and size `/dev/shm` for about twice the working set of distinct big objects.
* **What the package does when the space runs out** (automatic, best effort): it checks the free space before creating a copy; if there is not enough it runs a garbage collection in that process and retries, and if that is still not enough it reads the object into **private anonymous memory** (outside `/dev/shm`, not shared with the other processes of the node; counter `private_fallbacks` in `efa_status()`).
* **Still a hazard**: when many processes run out of space at the same moment the fallbacks do not always succeed; a failed fetch makes the receiving mirai daemon exit (as with upstream mori), and a daemon that dies with tens of GiB mapped can take minutes to finish exiting, during which the host waits for its task. Monitor `Shmem`/`/dev/shm` use and `private_fallbacks`; treat a non-zero `private_fallbacks` as a sign that the memory is undersized or the daemons are not collecting garbage.

## 5. Security model

* A lookup must carry a 16-byte token. The first process creates `<registry>/.token` (mode 0600, atomically); everyone with read access to the
  registry directory has it. An owner drops lookups with another token **before** adding the requester to its address vector (EFA reads need that),
  so other jobs and users in the same security group can neither look up nor read your regions; they time out and `lookups_denied` counts them.
  The registry directory therefore **is** the access boundary: make it private to the user and job (a file system the other users cannot read).
* Not provided: encryption (RDMA data and the token travel as EFA traffic inside the VPC; Nitro instances encrypt in transit between supported types, but
  verify that for your instance types), protection against another process of the *same* user, or authentication of the owner to the reader.
* The owner only exports real mori regions (`/mori_<pid>_<counter>` with the mori header), readable by the owner's own user.

## 6. Failure behaviour (tested, `phase5/RESULTS.md`)

* Owner dead, frozen or unreachable: lookup times out (3 s per candidate), a fetch that stalls mid-read fails after the read timeout. Nothing hangs.
* A failed fetch raises an unserialization error inside the receiving process; **a mirai daemon exits on such an error** (the task returns error value 19). Use
  mirai's daemon restart (`daemons(..., autoexit)` plus a supervisor, or `maxtasks`) as for any worker loss. This is also how upstream mori behaves for a missing region.
* A node-level leader that is stuck: other processes wait up to the fetch bound, then fetch a private copy.
* On c5n an owner that is frozen (SIGSTOP) *during* a read for longer than the read timeout is aborted by the provider when it resumes; not on c6i.
* Leftovers: see section 4.

## 7. Troubleshooting

| symptom | usual cause |
|---|---|
| `efa_enable()`: "this build has no EFA support" | configure did not find libfabric: set `EFA_HOME`, reinstall, check the `configure:` line of the install log |
| `could not open an EFA endpoint` | no EFA device on the node (wrong partition/instance), old libfabric first in `LD_LIBRARY_PATH`, `FI_PROVIDER` set to something else |
| every remote use is a lookup timeout | security group lacks the self-referencing rules (inbound **and** outbound), instances in different subnets, registry directories differ, or the access token differs (`lookups_denied` > 0 on the owner) |
| "cannot create or read the access token" | `<registry>/.token` exists with another owner or group/world permissions; delete it or fix the permissions |
| "mori: cannot create region ... out of space" | `/dev/shm` of the node is full of leftovers (no per-job `/dev/shm`, killed owners) |
| task error 19 in mirai | the daemon died during unserialization (a failed fetch, see 6) |
