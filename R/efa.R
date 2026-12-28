#' Share objects across machines over AWS EFA (prototype)
#'
#' `efa_enable()` starts this process's EFA endpoint. After that, a shared object created
#' by `share()` in one process can be used by a process on **another machine** that can reach
#' it over EFA: when such a process resolves a shared-memory name that does not exist locally,
#' the region is pulled with one-sided RDMA reads into local memory and then mapped exactly
#' like a local region.
#'
#' Every process that should serve or fetch regions calls `efa_enable()` with the same
#' `registry`, a directory visible to all of them (for example on a shared file system; use one
#' per job). Each process publishes its endpoint address there, named after its PID, so a reader
#' can find the owner of a region from the PID embedded in the region name. The first process
#' also creates `<registry>/.token` (mode 0600), a shared secret sent with every lookup: an owner
#' ignores peers that do not have it, so other jobs and users cannot read the regions. The
#' registry directory is therefore the access boundary; nothing is encrypted by this package.
#'
#' Fetching is fast because the destination is populated while the read runs, because objects of
#' 256 MiB or more are fetched as a swarm (the owner sends each segment to one reading node and the
#' nodes exchange the rest, so the owner's link carries the object once), and because processes on
#' one machine share ONE fetched copy (the first process fetches it into `/dev/shm` as `moriefa_*`,
#' the others map it). A node that lacks space in `/dev/shm` collects garbage and retries, and then
#' reads into private memory (`private_fallbacks` in `efa_status()`). Mounting `/dev/shm` with
#' `huge=within_size` makes the populate step about 3 times faster.
#'
#' @param registry directory shared by all participating processes.
#' @param share if `TRUE` (the default), processes on one machine share ONE fetched copy of a remote
#'   region. The NAME of a copy is removed 30 s after it was published (`MORI_EFA_SHARE_TTL_MS`);
#'   processes that already mapped it keep working and the kernel frees the memory when the last
#'   mapping goes. A process that needs the region after that fetches it again. With `FALSE` every
#'   process keeps a private copy. The environment variable `MORI_EFA_SHARE` (0/1) overrides this.
#' @details Settings (environment variables read by `efa_enable()`): `MORI_EFA_REGISTRY`,
#'   `MORI_EFA_ACCESS` (`0` switches the token off), `MORI_EFA_SWARM` (`0` = no exchange between the
#'   reading nodes), `MORI_EFA_SEG_MB` (swarm segment size; automatic by default),
#'   `MORI_EFA_PIPELINE`, `MORI_EFA_POPULATE_THREADS`, `MORI_EFA_LOOKUP_TIMEOUT_MS` (3000),
#'   `MORI_EFA_READ_TIMEOUT_MS` (120000), `MORI_EFA_SHARE`, `MORI_EFA_SHARE_TTL_MS`, `MORI_EFA_POOL_*` (`MORI_EFA_POOL_AUTO=1` enables adaptive spare regions)
#'   and `MORI_EFA_DEBUG`. A fetch that fails raises the usual "shared memory region not found" error.
#' @return `efa_enable()` invisibly returns this process's endpoint address (hex).
#'   `efa_status()` returns counters as a named numeric vector (fetches, timings, pins, lookups
#'   served and denied, swarm segments from the owner and from peers, fallbacks, ...).
#' @name efa
NULL

#' @rdname efa
#' @export
efa_enable <- function(registry = Sys.getenv("MORI_EFA_REGISTRY", ""), share = TRUE) {
  if (!nzchar(registry)) stop("`registry` is required (or set MORI_EFA_REGISTRY)", call. = FALSE)
  invisible(.Call(mori_efa_enable, path.expand(registry), isTRUE(share)))
}

#' @rdname efa
#' @export
efa_disable <- function() invisible(.Call(mori_efa_disable))

#' @rdname efa
#' @export
efa_status <- function() .Call(mori_efa_status)

#' @rdname efa
#' @param ttl in `efa_reap()`: remove node-level copies older than this many milliseconds (default 30000).
#' @details `efa_reap()` removes, on the machine it runs on, shared copies (and stale lock files) older than `ttl` and
#'   pool entries of processes that no longer exist. It needs no `efa_enable()`; use it from a job epilog or a cron job
#'   (see the Slurm notes): a shared copy published shortly before a job ends can outlive the job.
#' @return `efa_reap()` returns the number of copies and of pool entries removed.
#' @export
efa_reap <- function(ttl = 30000) .Call(mori_efa_reap, as.numeric(ttl))
