# Fork only: run the whole upstream suite with the EFA open hook installed (set MORI_TEST_EFA to a registry directory).
# The hook tries the normal local open first, so every test must behave exactly as without it.
if (nzchar(Sys.getenv("MORI_TEST_EFA"))) {
  mori::efa_enable(Sys.getenv("MORI_TEST_EFA"))
}
