# mori

Shared Memory for R Objects

→ [`share()`](https://mori.r-lib.org/dev/reference/share.md) writes an R
object into shared memory and returns a shared version

→ Compact ALTREP serialization allows shared objects to move through
[`serialize()`](https://rdrr.io/r/base/serialize.html) and
[`mirai()`](https://mirai.r-lib.org/reference/mirai.html) as small
references

→ Data is read lazily on demand and freed automatically by R’s garbage
collector

→ Pure C implementation using OS-level shared memory with no external
dependencies

  

## Installation

``` r

install.packages("mori")
```

## Why mori

[![Diagram showing share() writing an object once into OS-backed shared
memory, which is then memory-mapped by other processes using zero-copy
ALTREP wrappers](reference/figures/mori-diagram.svg)](#why-mori)

Parallel computing multiplies memory. 8 workers, each using the same 200
MB dataset, hold 8 separate copies in RAM, and require 1.6 GB of
serialization, transfer, and deserialization.

[`share()`](https://mori.r-lib.org/dev/reference/share.md) writes the
data into shared memory once. Each worker then maps the same physical
pages, and per-worker copies become per-worker references.

``` r

library(mori)
library(mirai)
library(lobstr)

daemons(8)

# 200 MB data frame — 5 columns × 5M rows
df <- as.data.frame(matrix(rnorm(25e6), ncol = 5))
shared_df <- share(df)
```

Without mori, each worker holds the full data frame. With mori, each
worker holds a small reference into the shared memory region:

``` r

mirai_map(1:8, \(i, data) format(lobstr::obj_size(data)),
          .args = list(data = df))[.flat] |> unique()
#> [1] "200.00 MB"

mirai_map(1:8, \(i, data) format(lobstr::obj_size(data)),
          .args = list(data = shared_df))[.flat] |> unique()
#> [1] "824 B"
```

The workers also skip 8 × 200 MB of serialization and deserialization,
which provides a significant runtime saving:

``` r

boot_mean <- \(i, data) colMeans(data[sample(nrow(data), replace = TRUE), ])

# Without mori — each daemon deserializes a full copy
mirai_map(1:8, boot_mean, .args = list(data = df))[] |> system.time()
#>    user  system elapsed 
#>   0.381   4.156   7.525

# With mori — each daemon maps the same shared memory
mirai_map(1:8, boot_mean, .args = list(data = shared_df))[] |> system.time()
#>    user  system elapsed 
#>   0.000   0.001   3.947

daemons(0)
```

## Usage

Workers must run on the same machine because mori shares physical RAM.

### Sharing by name

[`shared_name()`](https://mori.r-lib.org/dev/reference/shared_name.md)
returns the shared memory name of a shared object.
[`map_shared()`](https://mori.r-lib.org/dev/reference/map_shared.md)
opens a region by this name. This allows a reference to be passed
between processes without requiring R serialization:

``` r

x <- share(rnorm(1e6))

shared_name(x)
#> [1] "/mori_1249a_a03162bd"
```

``` r

# Another process can map the region by name
y <- map_shared(shared_name(x))
identical(x[], y[])
#> [1] TRUE
```

### Sharing through serialization

The ALTREP serialization hooks use the same shared memory names
internally. The serialized form is a few bytes, regardless of the data
size:

``` r

length(serialize(x, NULL))
#> [1] 132
```

This is transparent to any R serialization pathway. `mirai`, `parallel`,
`callr`, and base R
[`serialize()`](https://rdrr.io/r/base/serialize.html) all carry shared
objects as references rather than copies.

Sub-elements of a shared list serialize as references too. In this case,
each element travels as a path into the parent shared region, not as the
full data:

``` r

daemons(3)

# Share a list — all 3 vectors in a single shared region
lst <- share(list(a = rnorm(1e6), b = rnorm(1e6), c = rnorm(1e6)))

# Each element arrives on the worker as a zero-copy reference
mirai_map(lst, \(v) format(lobstr::obj_size(v)))[.flat] |> unique()
#> [1] "904 B"

daemons(0)
```

## How It Works

### What gets shared

[`share()`](https://mori.r-lib.org/dev/reference/share.md) writes all
atomic vector types, lists, and data frames directly into shared memory.
Attributes are preserved end-to-end. Pairlists become lists. The
returned ALTREP wrappers point into the shared memory region. There is
no deserialization and no per-process memory allocation.

[`share()`](https://mori.r-lib.org/dev/reference/share.md) returns all
other R objects (environments, closures, language objects) unchanged. It
creates no shared memory region for them.

### Lazy access

A data frame uses a single shared region. Workers read columns on
demand. A worker that needs 3 of 100 columns loads only 3. Character
strings load on demand, one element at a time.

``` r

df <- share(as.data.frame(matrix(rnorm(1e7), ncol = 100)))
shared_name(df)        # one region for all 100 columns
#> [1] "/mori_1249a_a03162bf"
shared_name(df[[50]])  # sub-path into the same region
#> [1] "/mori_1249a_a03162bf[50]"
```

### Lifetime

R’s garbage collector manages the shared memory. The process that calls
[`share()`](https://mori.r-lib.org/dev/reference/share.md) owns the
region’s name. The name stays available while that process holds the
object returned by
[`share()`](https://mori.r-lib.org/dev/reference/share.md) or a column
or sub-list extracted from it. A shared object also keeps the regions it
references available by name. When these references are gone, or when
the process exits cleanly, R frees the shared memory automatically.

You can still read an object opened by name with
[`map_shared()`](https://mori.r-lib.org/dev/reference/map_shared.md) or
[`unserialize()`](https://rdrr.io/r/base/serialize.html) after the
creating process releases its references. This object does not, however,
keep the name available for other processes.

**Important:** Keep the object returned by
[`share()`](https://mori.r-lib.org/dev/reference/share.md) in the
creating process until every consumer has mapped it.

If a process dies before cleanup runs (a crash, `SIGKILL`, or the OOM
killer), its region can be left behind.
[`prune_shared()`](https://mori.r-lib.org/dev/reference/prune_shared.md)
reclaims these orphans. It removes only regions whose creating process
is no longer running.

### Copy-on-write

Consumers map the shared data read-only. This prevents corruption of the
shared region. Changes are always local. Copy-on-write makes sure that
other processes continue to read the original shared data:

- **Structural changes** to a list or data frame (add, remove, or
  reorder elements) produce a regular R list. The shared region stays
  unchanged.
- **Modifying values** of a shared vector (for example, `X[1] <- 0`)
  materializes only that vector into a private copy. Other vectors in
  the same shared region stay zero-copy.

A modified object no longer matches its shared region, so it has no
shared memory name. Call
[`share()`](https://mori.r-lib.org/dev/reference/share.md) again to
share the new value:

``` r

x <- share(c(1, 2, 3))
x[1] <- 0
shared_name(x)
#> NULL

x <- share(x)
shared_name(x)
#> [1] "/mori_1249a_a03162c1"
```

## mori and mizu

[mizu](https://shikokuchuo.net/mizu/) builds a complete async and
parallel framework over the same shared-memory core.

mori-shared objects travel through mizu tasks as references. Workers map
the same physical pages and nothing is copied onto the pool, at any data
size:

``` r

library(mizu)

p <- mizu_pool(4)

# The 200 MB data frame shared above reaches the pool as a reference:
t <- mizu_submit(p, format(lobstr::obj_size(shared_df)), shared_df = shared_df)
mizu_collect(t)
#> [1] "824 B"

# A parallel map over its columns reads the same shared pages on each worker:
m <- mizu_map(p, shared_df, \(col) mean(col), .template = numeric(1))
mizu_collect(m)
#>            V1            V2            V3            V4            V5 
#> -0.0005363324 -0.0003269268  0.0002152924 -0.0009632001 -0.0005813433

mizu_pool_stop(p)
```

### When mori, even with mizu

Use mizu when you want the framework: task pools with sub-microsecond
round trips,
[`mizu_map()`](https://shikokuchuo.net/mizu/reference/mizu_map.html),
channels, `promises` integration for Shiny, reproducible parallel RNG,
and Python workers.

mori remains the right choice when:

- You have a parallel stack already. A mori shared object works for any
  [`serialize()`](https://rdrr.io/r/base/serialize.html) pathway (mirai,
  parallel, callr).
- Data must outlive a pool. While the creating process holds a shared
  object, any process on the machine can map its region by name.

–

The mori project is released with a [Contributor Code of
Conduct](https://mori.r-lib.org/CODE_OF_CONDUCT.html). When you
contribute to this project, you agree to obey its terms.
