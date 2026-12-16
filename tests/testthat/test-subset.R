test_that("`[` subset hook matches base R for all atomic types", {
  cases <- list(
    runif(100),
    sample.int(100),
    runif(100) > 0.5,
    as.raw(0:99),
    complex(real = runif(100), imaginary = runif(100))
  )
  for (x in cases) {
    sx <- share(x)
    n <- length(x)

    # integer-path index: permutation, NA, out-of-range, fractional double
    idx <- c(sample(n), NA, n + 1L)
    expect_identical(sx[idx], x[idx])
    expect_identical(sx[c(2.7, 1)], x[c(2.7, 1)])

    # real-path index: only reached with an element above .Machine$integer.max
    ridx <- c(2.7, n + 0.5, 2^31)
    expect_identical(sx[ridx], x[ridx])
    expect_identical(sx[c(NA_real_, Inf, 2^31)], x[rep(NA_integer_, 3L)])

    # edge shapes that still reach the hook
    expect_identical(sx[integer(0)], x[integer(0)])
    expect_identical(sx[0], x[0])
    expect_identical(sx[n + 1], x[n + 1])
  }
})

test_that("linear and matrix indexing on a shared matrix match base R", {
  m <- matrix(runif(200), nrow = 20)
  sm <- share(m)

  idx <- c(sample(200), NA, 201L)
  expect_identical(sm[idx], m[idx])
  ridx <- c(2.7, 200.5, 2^31)
  expect_identical(sm[ridx], m[ridx])
  expect_identical(sm[c(NA_real_, Inf, 2^31)], m[rep(NA_integer_, 3L)])

  ij <- cbind(sample(20), sample(10))
  expect_identical(sm[ij], m[ij])

  # m[, j] stays per-element (base R's MatrixSubset has no ALTREP hook);
  # correctness unchanged
  expect_identical(sm[, 3], m[, 3])
  expect_identical(sm[1:5, ], m[1:5, ])
})

test_that("row subsetting a shared data frame matches base R", {
  df <- data.frame(a = runif(50), b = sample.int(50))
  sdf <- share(df)
  i <- c(sample(50), NA, 51L)
  expect_identical(sdf[i, ], df[i, ])
})

test_that("subsets of a materialized (post-COW) view match base R", {
  cases <- list(
    list(x = runif(100), mut = -1),
    list(x = sample.int(100), mut = -1L),
    list(x = runif(100) > 0.5, mut = FALSE),
    list(x = as.raw(0:99), mut = as.raw(255L)),
    list(x = complex(real = runif(100), imaginary = runif(100)), mut = 0i)
  )
  for (case in cases) {
    x <- case[["x"]]
    n <- length(x)
    sx <- share(x)
    sx[1] <- case[["mut"]] # COW: keeps the ALTREP, sets data2
    x[1] <- case[["mut"]]

    idx <- c(sample(n), NA, n + 1L)
    expect_identical(sx[idx], x[idx])
    ridx <- c(2.7, n + 0.5, 2^31)
    expect_identical(sx[ridx], x[ridx])
    expect_identical(sx[c(NA_real_, Inf, 2^31)], x[rep(NA_integer_, 3L)])
  }
})

test_that("subsetting never materializes the view nor mutates the region", {
  x <- runif(100)
  sx <- share(x)

  sub <- sx[c(sample(100), NA, 101L)]
  expect_false(is_shared(sub))
  expect_true(is_shared(sx))
  expect_lt(length(serialize(sx, NULL)), 200L)

  y <- map_shared(shared_name(sx))
  expect_identical(as.numeric(y), x)
})

test_that("string subsetting is unchanged", {
  x <- paste0("s", 1:100)
  sx <- share(x)
  idx <- c(sample(100), NA, 101L)
  expect_identical(sx[idx], x[idx])
  expect_true(is_shared(sx))
})
