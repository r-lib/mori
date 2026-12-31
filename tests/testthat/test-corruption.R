# Corruption guards: hand map_shared() regions that carry a valid mori name but
# malformed contents, and assert it errors rather than reading garbage. The
# validation contract is that a well-formed identifier which fails to map errors
# (a malformed identifier returns NULL silently). Like test-create.R, these
# craft regions as files, so they are deterministic only on Linux /dev/shm
# (macOS uses kernel-backed shm_open with no file-visible namespace).

# Little-endian field encoders matching the on-disk region layout.
i32 <- function(x) writeBin(as.integer(x), raw(), size = 4L, endian = "little")
i64 <- function(x) {
  x <- as.double(x)
  out <- raw(8L)
  for (k in seq_len(8L)) {
    out[k] <- as.raw(x %% 256)
    x <- x %/% 256
  }
  out
}

MORL <- strtoi("4d4f524c", 16L) # "MORL" magic, little-endian
MORH <- strtoi("4d4f5248", 16L) # "MORH" magic, little-endian
MORS <- strtoi("4d4f5253", 16L) # "MORS" magic, little-endian
MORT <- strtoi("4d4f5254", 16L) # "MORT" magic, little-endian
REALSXP <- 14L
STRSXP <- 16L
VECSXP <- 19L
TAG_REF <- 33L # remote leaf: the column lives in another region
TAG_TENSOR <- 34L # dense tensor leaf: an embedder layout mori does not read

# MORL header (64 bytes) + 32-byte directory entries (see SHM Region Layouts).
morl_header <- function(n, attrs_offset = 0, attrs_size = 0) {
  c(i32(MORL), i32(n), i64(attrs_offset), i64(attrs_size), raw(40L))
}
# MORL header with the validity pair [40-47]/[48-55] filled in — the remote
# leaf reader consults it for an entry's NA claim.
morl_header_v <- function(n, voff = 0, vcount = 0) {
  c(
    i32(MORL),
    i32(n),
    i64(0),
    i64(0),
    raw(16L),
    i64(voff),
    i64(vcount),
    raw(8L)
  )
}
morl_entry <- function(
  data_offset,
  data_size,
  sexptype,
  attrs_size = 0,
  length = 0
) {
  c(
    i64(data_offset),
    i64(data_size),
    i32(sexptype),
    i32(attrs_size),
    i64(length)
  )
}

# MORH header (64 bytes) and MORS header (64 bytes).
morh_header <- function(sexptype, length, attrs_size = 0) {
  c(i32(MORH), i32(sexptype), i64(length), i64(attrs_size), raw(40L))
}
mors_header <- function(n, str_data_size, attrs_size = 0) {
  c(i32(MORS), i32(attrs_size), i64(n), i64(str_data_size), raw(40L))
}

# The MORS string block: 64-byte sections — validity bitmap (1 = present),
# (n + 1) i64 offsets, n encoding bytes, packed strings — each section
# 64-byte aligned from the block start. Each section here fits its first 64
# bytes (n <= 7), so the block is exactly 192 bytes.
str_block <- function(n, offs, valid) {
  stopifnot(n <= 7L)
  c(
    valid,
    raw(64L - length(valid)),
    unlist(lapply(offs, i64)),
    raw(64L - 8L * length(offs)),
    raw(64L)
  )
}

# Write `bytes` to a fresh /dev/shm region with a well-formed mori name, arrange
# for its removal when the calling test exits, and return the identifier. The
# "f"-prefixed counter keeps these names clear of any real share() allocations.
corrupt_counter <- local({
  i <- 0L
  function() {
    i <<- i + 1L
    i
  }
})
write_corrupt <- function(bytes, envir = parent.frame()) {
  name <- sprintf("/mori_%x_f%07x", Sys.getpid(), corrupt_counter())
  writeBin(bytes, file.path("/dev/shm", sub("^/", "", name)))
  defer(unlink(file.path("/dev/shm", sub("^/", "", name))), envir = envir)
  name
}

test_that("map_shared() errors on an unknown magic number", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  name <- write_corrupt(c(i32(0L), raw(60L))) # 64-byte region, magic = 0
  expect_error(map_shared(name), "invalid or corrupted")
})

test_that("tensor regions and leaves are refused", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  name <- write_corrupt(c(i32(MORT), raw(60L)))
  expect_error(map_shared(name), "invalid or corrupted")

  name <- write_corrupt(c(
    morl_header(n = 1L),
    morl_entry(
      data_offset = 128,
      data_size = 64,
      sexptype = TAG_TENSOR,
      length = 1
    ),
    raw(32L),
    i32(MORT),
    raw(60L)
  ))
  expect_error(map_shared(name)[[1]], "unsupported ALTREP type")
  expect_error(map_shared(paste0(name, "[1]")), "unsupported ALTREP type")
})

test_that("map_shared() errors on a truncated MORL header", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  name <- write_corrupt(c(i32(MORL), raw(4L))) # magic present, header < 64 bytes
  expect_error(map_shared(name), "invalid nested list region")
})

test_that("map_shared() errors on an out-of-range element count", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  name <- write_corrupt(morl_header(n = 1000L)) # 64-byte region claims 1000 elements
  expect_error(map_shared(name), "invalid nested list region")
})

test_that("element access errors when a directory offset is out of bounds", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  name <- write_corrupt(c(
    morl_header(n = 1L),
    morl_entry(
      data_offset = 2^40,
      data_size = 8,
      sexptype = REALSXP,
      length = 1
    )
  ))
  expect_error(map_shared(name)[[1]], "invalid element data")
})

test_that("element access errors when attrs exceed the element data", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  # raw(40L) pads the region so the entry's [128, 136) data claim is in
  # bounds and the attrs_size check (not the offset checks) fires
  name <- write_corrupt(c(
    morl_header(n = 1L),
    morl_entry(
      data_offset = 128,
      data_size = 8,
      sexptype = REALSXP,
      attrs_size = 16,
      length = 1
    ),
    raw(40L)
  ))
  expect_error(map_shared(name)[[1]], "invalid element data")
})

test_that("nested element access errors on a corrupt child region", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  # parent (n = 1) points element 0 at a full-header-size VECSXP child whose
  # magic is wrong — the 64-aligned, in-bounds claim passes the size and
  # alignment checks, so the magic check is the one that fires
  name <- write_corrupt(c(
    morl_header(n = 1L),
    morl_entry(data_offset = 128, data_size = 64, sexptype = VECSXP),
    raw(32L),
    c(i32(0L), raw(60L))
  ))
  expect_error(map_shared(name)[[1]], "invalid nested list region")
})

test_that("path-form map_shared() errors on an out-of-bounds intermediate", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  name <- write_corrupt(c(
    morl_header(n = 1L),
    morl_entry(data_offset = 2^40, data_size = 8, sexptype = VECSXP)
  ))
  expect_error(map_shared(paste0(name, "[1,1]")), "invalid nested region")
})

test_that("map_shared() errors on an out-of-range vector length", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  # 64-byte MORH region claims 2^40 REALSXP elements
  name <- write_corrupt(morh_header(REALSXP, length = 2^40))
  expect_error(map_shared(name), "invalid or corrupted")
})

test_that("map_shared() errors on a negative vector length", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  name <- write_corrupt(morh_header(REALSXP, length = -1))
  expect_error(map_shared(name), "invalid or corrupted")
})

test_that("map_shared() errors when vector attributes exceed the region", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  # length = 0 so the attrs_size check (not the length check) fires
  name <- write_corrupt(morh_header(REALSXP, length = 0, attrs_size = 2^40))
  expect_error(map_shared(name), "invalid or corrupted")
})

test_that("map_shared() errors when a string count exceeds its region", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  # 64-byte MORS region claims 1000 strings (fixed sections alone need ~9 KB)
  name <- write_corrupt(mors_header(n = 1000, str_data_size = 0))
  expect_error(map_shared(name), "invalid string data")
})

test_that("map_shared() errors on a negative string count", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  name <- write_corrupt(mors_header(n = -1, str_data_size = 0))
  expect_error(map_shared(name), "invalid or corrupted")
})

test_that("map_shared() errors when string data exceeds the region", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  name <- write_corrupt(mors_header(n = 0, str_data_size = 2^40))
  expect_error(map_shared(name), "invalid or corrupted")
})

test_that("element access errors when a vector length exceeds its data", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  # raw(40L) pads the region so the entry's [128, 136) data claim is in
  # bounds and the length check (not the offset checks) fires
  name <- write_corrupt(c(
    morl_header(n = 1L),
    morl_entry(
      data_offset = 128,
      data_size = 8,
      sexptype = REALSXP,
      length = 2^40
    ),
    raw(40L)
  ))
  expect_error(map_shared(name)[[1]], "invalid element data")
})

test_that("element access errors on a negative element attrs size", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  # raw(40L) pads the region so the entry's [128, 136) data claim is in
  # bounds and the attrs_size check (not the offset checks) fires
  name <- write_corrupt(c(
    morl_header(n = 1L),
    morl_entry(
      data_offset = 128,
      data_size = 8,
      sexptype = REALSXP,
      attrs_size = -1,
      length = 1
    ),
    raw(40L)
  ))
  expect_error(map_shared(name)[[1]], "invalid element data")
})

test_that("element access errors when a string count exceeds its data", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  # raw(40L) pads the region so the entry's [128, 136) data claim is in
  # bounds and the string block check (not the offset checks) fires
  name <- write_corrupt(c(
    morl_header(n = 1L),
    morl_entry(
      data_offset = 128,
      data_size = 8,
      sexptype = STRSXP,
      length = 100
    ),
    raw(40L)
  ))
  expect_error(map_shared(name)[[1]], "invalid string data")
})

test_that("string access errors on an out-of-bounds string span", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  # The block's fixed sections fit the 192-byte claim and the two end
  # offsets check out (first 0, last 0 = str_bytes), but string 1's span
  # [0, 1000) exceeds the packed area — caught at element access, not open.
  name <- write_corrupt(c(
    morl_header(n = 1L),
    morl_entry(
      data_offset = 128,
      data_size = 192,
      sexptype = STRSXP,
      length = 2
    ),
    raw(32L),
    str_block(n = 2L, offs = c(0, 1000, 0), valid = as.raw(3L))
  ))
  s <- map_shared(name)[[1]]
  expect_error(s[1], "invalid string data")
})

test_that("root string access errors on an out-of-bounds string span", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  # The same span-overrun craft as the nested case, at the region root.
  name <- write_corrupt(c(
    mors_header(n = 2, str_data_size = 192),
    str_block(n = 2L, offs = c(0, 1000, 0), valid = as.raw(3L))
  ))
  s <- map_shared(name)
  expect_error(s[1], "invalid string data")
})

test_that("map_shared() errors on an unsupported vector sexptype", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  # A MORH header claiming a sexptype with no element size passes the header
  # checks (the size checks skip such types) but the wrap constructor
  # rejects it.
  name <- write_corrupt(morh_header(99L, length = 1))
  expect_error(map_shared(name), "unsupported ALTREP type")
})

test_that("element access errors when string block sections exceed their data", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  # n = 1: the block's fixed sections (192 bytes for one string) far exceed
  # the entry's 16-byte data claim.
  name <- write_corrupt(c(
    morl_header(n = 1L),
    morl_entry(
      data_offset = 128,
      data_size = 16,
      sexptype = STRSXP,
      length = 1
    ),
    raw(48L)
  ))
  expect_error(map_shared(name)[[1]], "invalid string data")
})

test_that("element access errors on a truncated serialized payload", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  # A sexptype-0 entry holds serialized bytes in R's native binary format;
  # truncating the stream just after its 14-byte header makes the first
  # object read overrun the span.
  truncated <- serialize(42L, NULL, xdr = FALSE)[seq_len(14L)]
  name <- write_corrupt(c(
    morl_header(n = 1L),
    morl_entry(
      data_offset = 128,
      data_size = length(truncated),
      sexptype = 0L
    ),
    raw(32L),
    truncated
  ))
  expect_error(map_shared(name)[[1]], "corrupt payload stream")
})

test_that("remote leaf access errors on a malformed identifier span", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  # data_size 0: below the 1-byte minimum identifier span
  empty <- write_corrupt(c(
    morl_header(n = 1L),
    morl_entry(
      data_offset = 128,
      data_size = 0,
      sexptype = TAG_REF,
      length = 1
    ),
    raw(64L)
  ))
  expect_error(map_shared(empty)[[1]], "invalid MORL remote leaf")

  # data_size 256: above the 255-byte maximum identifier span
  wide <- write_corrupt(c(
    morl_header(n = 1L),
    morl_entry(
      data_offset = 128,
      data_size = 256,
      sexptype = TAG_REF,
      length = 1
    ),
    raw(64L),
    raw(256L)
  ))
  expect_error(map_shared(wide)[[1]], "invalid MORL remote leaf")

  # the S4 bit set: never valid on a remote leaf (MORI_ELEM_S4 = bit 30)
  s4 <- write_corrupt(c(
    morl_header(n = 1L),
    morl_entry(
      data_offset = 128,
      data_size = 1,
      sexptype = TAG_REF + 2^30,
      length = 1
    ),
    raw(64L)
  ))
  expect_error(map_shared(s4)[[1]], "invalid MORL remote leaf")
})

test_that("remote leaf access errors on a header NA claim that is none", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  # The header validity pair {0, 5}: an offset of 0 admits only the {0, 0}
  # and {0, -1} claims. The span is valid; the claim check fires first.
  name <- write_corrupt(c(
    morl_header_v(n = 1L, voff = 0, vcount = 5),
    morl_entry(
      data_offset = 128,
      data_size = 1,
      sexptype = TAG_REF,
      length = 1
    ),
    raw(64L)
  ))
  expect_error(map_shared(name)[[1]], "invalid MORL remote leaf")
})

test_that("remote leaf access errors when claims mismatch the referenced region", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  target <- share(1:10)
  id_bytes <- charToRaw(shared_name(target))
  # The entry claims length 999; the referenced region holds 10 elements.
  name <- write_corrupt(c(
    morl_header(n = 1L),
    morl_entry(
      data_offset = 128,
      data_size = length(id_bytes),
      sexptype = TAG_REF,
      length = 999
    ),
    raw(32L),
    id_bytes,
    raw(64L)
  ))
  expect_error(
    map_shared(name)[[1]],
    "claims do not match the referenced region"
  )
})

test_that("remote leaf resolves a well-formed reference", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  target <- share(1:10)
  id_bytes <- charToRaw(shared_name(target))
  name <- write_corrupt(c(
    morl_header(n = 1L),
    morl_entry(
      data_offset = 128,
      data_size = length(id_bytes),
      sexptype = TAG_REF,
      length = 10
    ),
    raw(32L),
    id_bytes,
    raw(64L)
  ))
  expect_identical(map_shared(name)[[1]][1:3], 1:3)
})

# Path-form remote leaves ("<name>[1,1]"): the resolved column is validated
# twice, by mori_walk_path's own reader for the result and by the MIZL
# directory reader (mori_morl_elem) for the descriptor's claims check. The
# descriptor's reader is the stricter of the two and the only one that
# consults a region's header validity pair/table.
TAG_INT64 <- 32L # class-only integer64: the tag carries the class
INTSXP <- 13L

# Craft a referenced region whose root's one element is `nested` (an inline
# child MORL at offset 128), then a parent region whose one element is a
# remote leaf naming "<ref>[1,1]". `envir` defers the unlinks to the calling
# test (write_corrupt's default would unlink at this helper's return).
craft_ref_pair <- function(
  nested,
  parent_len,
  parent_hdr = morl_header(n = 1L),
  envir = parent.frame()
) {
  ref <- write_corrupt(
    c(
      morl_header(n = 1L),
      morl_entry(
        data_offset = 128L,
        data_size = length(nested),
        sexptype = VECSXP,
        length = 1L
      ),
      raw(32L),
      nested
    ),
    envir = envir
  )
  id_bytes <- charToRaw(paste0(ref, "[1,1]"))
  write_corrupt(
    c(
      parent_hdr,
      morl_entry(
        data_offset = 128L,
        data_size = length(id_bytes),
        sexptype = TAG_REF,
        length = parent_len
      ),
      raw(32L),
      id_bytes,
      raw(64L)
    ),
    envir = envir
  )
}

test_that("a path remote leaf errors when the descriptor rejects what the walk accepts", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  # The walk checks only that the intermediate's VECSXP claim is in bounds;
  # the descriptor's reader also enforces 64-byte alignment of data_offset.
  nested <- c(
    morl_header(n = 1L),
    morl_entry(
      data_offset = 128L,
      data_size = 8L,
      sexptype = REALSXP,
      length = 1L
    ),
    raw(32L),
    writeBin(3.5, raw(), size = 8L)
  )
  stopifnot(length(nested) == 136L)
  ref <- write_corrupt(c(
    morl_header(n = 1L),
    morl_entry(
      data_offset = 136L,
      data_size = 136L,
      sexptype = VECSXP,
      length = 1L
    ),
    raw(40L),
    nested
  ))
  id_bytes <- charToRaw(paste0(ref, "[1,1]"))
  name <- write_corrupt(c(
    morl_header(n = 1L),
    morl_entry(
      data_offset = 128L,
      data_size = length(id_bytes),
      sexptype = TAG_REF,
      length = 1L
    ),
    raw(32L),
    id_bytes,
    raw(64L)
  ))
  expect_error(map_shared(name)[[1]], "invalid MORL remote leaf")
})

test_that("a path remote leaf honors a validity table on the referenced region", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  # Nested header carries a table at offset 128 with one {0, -1} row: the
  # leaf is known NA-free, matching the parent's {0, -1} claim.
  nested <- c(
    morl_header_v(n = 1L, voff = 128L, vcount = 0L),
    morl_entry(
      data_offset = 192L,
      data_size = 16L,
      sexptype = REALSXP,
      length = 2L
    ),
    raw(32L),
    c(i64(0L), i64(-1L)),
    raw(48L),
    writeBin(c(1.5, 2.5), raw(), size = 8L)
  )
  stopifnot(length(nested) == 208L)
  name <- craft_ref_pair(
    nested,
    parent_len = 2L,
    parent_hdr = morl_header_v(n = 1L, voff = 0L, vcount = -1L)
  )
  expect_identical(map_shared(name)[[1]][], c(1.5, 2.5))

  # A bitmap-backed row {192, 0} is equally valid — a {0, 0} parent claim,
  # which asserts nothing about NAs.
  nested <- c(
    morl_header_v(n = 1L, voff = 128L, vcount = 0L),
    morl_entry(
      data_offset = 256L,
      data_size = 16L,
      sexptype = REALSXP,
      length = 2L
    ),
    raw(32L),
    c(i64(192L), i64(0L)),
    raw(48L),
    c(as.raw(3L), raw(63L)),
    writeBin(c(1.5, 2.5), raw(), size = 8L)
  )
  stopifnot(length(nested) == 272L)
  name <- craft_ref_pair(nested, parent_len = 2L)
  expect_identical(map_shared(name)[[1]][], c(1.5, 2.5))
})

test_that("a path remote leaf errors on a malformed validity table", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  dbl <- writeBin(c(1.5, 2.5), raw(), size = 8L)

  # Table offset not 64-byte aligned.
  name <- craft_ref_pair(
    c(
      morl_header_v(n = 1L, voff = 72L, vcount = 0L),
      morl_entry(
        data_offset = 192L,
        data_size = 16L,
        sexptype = REALSXP,
        length = 2L
      ),
      raw(32L),
      c(i64(0L), i64(-1L)),
      raw(48L),
      dbl
    ),
    parent_len = 2L
  )
  expect_error(map_shared(name)[[1]], "invalid MORL remote leaf")

  # Table offset beyond the region.
  name <- craft_ref_pair(
    c(
      morl_header_v(n = 1L, voff = 4096L, vcount = 0L),
      morl_entry(
        data_offset = 192L,
        data_size = 16L,
        sexptype = REALSXP,
        length = 2L
      ),
      raw(32L),
      c(i64(0L), i64(-1L)),
      raw(48L),
      dbl
    ),
    parent_len = 2L
  )
  expect_error(map_shared(name)[[1]], "invalid MORL remote leaf")

  # A row whose bitmap offset is not 64-byte aligned.
  name <- craft_ref_pair(
    c(
      morl_header_v(n = 1L, voff = 128L, vcount = 0L),
      morl_entry(
        data_offset = 192L,
        data_size = 16L,
        sexptype = REALSXP,
        length = 2L
      ),
      raw(32L),
      c(i64(63L), i64(0L)),
      raw(48L),
      dbl
    ),
    parent_len = 2L
  )
  expect_error(map_shared(name)[[1]], "invalid MORL remote leaf")

  # A string leaf claiming a table bitmap: STR rows carry no bitmap.
  name <- craft_ref_pair(
    c(
      morl_header_v(n = 1L, voff = 128L, vcount = 0L),
      morl_entry(
        data_offset = 192L,
        data_size = 192L,
        sexptype = STRSXP,
        length = 1L
      ),
      raw(32L),
      c(i64(192L), i64(0L)),
      raw(48L),
      str_block(n = 1L, offs = c(0L, 0L), valid = as.raw(1L))
    ),
    parent_len = 1L
  )
  expect_error(map_shared(name)[[1]], "invalid MORL remote leaf")
})

test_that("a path remote leaf resolves through a chained reference", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  # The terminal entry is itself a remote leaf (tag 33): it resolves
  # recursively. Its {0, -1} NA-free claim must match the referenced
  # region's own stamped {0, -1} pair.
  q <- write_corrupt(c(
    i32(MORH),
    i32(INTSXP),
    i64(5L),
    i64(0L),
    raw(16L),
    i64(0L),
    i64(-1L),
    raw(8L),
    writeBin(1:5, raw(), size = 4L, endian = "little")
  ))
  q_bytes <- charToRaw(q)
  nested <- c(
    morl_header_v(n = 1L, voff = 0L, vcount = -1L),
    morl_entry(
      data_offset = 128L,
      data_size = length(q_bytes),
      sexptype = TAG_REF,
      length = 5L
    ),
    raw(32L),
    q_bytes
  )
  name <- craft_ref_pair(nested, parent_len = 5L)
  expect_identical(map_shared(name)[[1]][], 1:5)
})

test_that("a path remote leaf resolves an integer64 terminal", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  nested <- c(
    morl_header(n = 1L),
    morl_entry(
      data_offset = 128L,
      data_size = 16L,
      sexptype = TAG_INT64,
      length = 2L
    ),
    raw(32L),
    writeBin(c(1, 2), raw(), size = 8L)
  )
  stopifnot(length(nested) == 144L)
  name <- craft_ref_pair(nested, parent_len = 2L)
  y <- map_shared(name)[[1]]
  expect_identical(class(y), "integer64")
  expect_identical(unclass(y[]), c(1, 2))
})

test_that("element access errors on an unaligned directory offset", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  name <- write_corrupt(c(
    morl_header(n = 1L),
    morl_entry(
      data_offset = 136,
      data_size = 8,
      sexptype = REALSXP,
      length = 1
    ),
    raw(48L)
  ))
  expect_error(map_shared(name)[[1]], "invalid element data")
})

test_that("map_shared() errors on a nonzero first string offset", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  name <- write_corrupt(c(
    mors_header(n = 1L, str_data_size = 192),
    str_block(n = 1L, offs = c(1, 0), valid = as.raw(1L))
  ))
  expect_error(map_shared(name), "invalid string data")
})

test_that("remote leaf access errors on malformed identifier contents", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  name <- write_corrupt(c(
    morl_header(n = 1L),
    morl_entry(
      data_offset = 128,
      data_size = 4,
      sexptype = TAG_REF,
      length = 1
    ),
    raw(32L),
    charToRaw("junk")
  ))
  expect_error(map_shared(name)[[1]], "invalid MORL remote leaf")
})

test_that("attribute restoration errors on an invalid header validity pair", {
  if (Sys.info()[["sysname"]] != "Linux") {
    skip("requires file-backed /dev/shm (Linux only)")
  }

  name <- write_corrupt(c(
    morl_header_v(n = 1L, voff = 0, vcount = 5),
    morl_entry(
      data_offset = 128,
      data_size = 16,
      sexptype = REALSXP,
      attrs_size = 8,
      length = 1
    ),
    raw(32L),
    raw(16L)
  ))
  expect_error(map_shared(name)[[1]], "invalid element data")
})
