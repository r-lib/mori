# Single-pass literal substitution driven by a TSV map: <from>\t<to>[\tb].
# At each input position the longest matching <from> wins; output text is
# never rescanned, so rules cannot chain into one another — no ordering
# constraints and no repair rules. The optional third field `b` requires
# non-identifier characters ([^A-Za-z0-9_]) on both sides of the match,
# the same contract as sed's [[:<:]]...[[:>:]].
#
# Usage: awk -v mapfile=<map.tsv> -f tools/substitute.awk <file>...

BEGIN {
  if (mapfile == "") { print "substitute: -v mapfile= required" > "/dev/stderr"; exit 2 }
  FS = "\t"; n = 0
  while ((getline line < mapfile) > 0) {
    if (line ~ /^[[:space:]]*$/ || line ~ /^#/) continue
    m = split(line, f, FS)
    if (m < 2 || f[1] == "") { print "substitute: bad map line: " line > "/dev/stderr"; exit 2 }
    n++; frm[n] = f[1]; to[n] = f[2]; bnd[n] = (m >= 3 && f[3] == "b"); L[n] = length(f[1])
    c = substr(f[1], 1, 1)
    cnt[c]++; i = cnt[c]
    while (i > 1 && L[cidx[c, i - 1]] < L[n]) { cidx[c, i] = cidx[c, i - 1]; i-- }
    cidx[c, i] = n
  }
  close(mapfile)
  if (n == 0) { print "substitute: empty map: " mapfile > "/dev/stderr"; exit 2 }
}
{
  out = ""; len = length($0); i = 1
  while (i <= len) {
    c = substr($0, i, 1); replaced = 0
    if (c in cnt) {
      for (k = 1; k <= cnt[c]; k++) {
        j = cidx[c, k]
        if (i + L[j] - 1 > len) continue
        if (substr($0, i, L[j]) != frm[j]) continue
        if (bnd[j]) {
          if (i > 1 && substr($0, i - 1, 1) ~ /[A-Za-z0-9_]/) continue
          if (i + L[j] <= len && substr($0, i + L[j], 1) ~ /[A-Za-z0-9_]/) continue
        }
        out = out to[j]; i += L[j]; replaced = 1; break
      }
    }
    if (!replaced) { out = out c; i++ }
  }
  print out
}
