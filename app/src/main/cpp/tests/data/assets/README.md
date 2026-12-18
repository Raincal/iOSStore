LZFSE fixtures for `tests/assets/codec_test.cpp`.

The uncompressed inputs are generated deterministically by
`ipa::test::assets::make_vector()` (tests/assets/vectors.h); only the
compressed streams are stored here.

- `<kind>.lzfse` — `compression_tool -encode -a lzfse -i <kind>.bin -o <kind>.lzfse`
  on macOS 27 (Apple's encoder: `bvx2` blocks, `bvxn` for the small input).
- `text_large_v1.lzfse` — `text_large.lzfse` with every `bvx2` block rewritten
  as the equivalent uncompressed-table `bvx1` block (772-byte header: the
  packed V2 fields and the 360 decoded frequencies, plus two padding bytes;
  payloads unchanged).

`apfs_fixture.img.zz` (for `tests/assets/apfs_test.cpp`) — zlib-compressed raw
4 MiB APFS container (volume "Fixture"): `dir/big.txt` written with
`ditto --noclone --hfsCompression` (decmpfs), `dir/small.txt`, `dir/sub/rand.bin`
(xattr `com.example.test=value`) and a symlink `link`; built with
`hdiutil create -srcfolder src -fs APFS -layout NONE -format UDRW -size 4m` and
`hdiutil convert -format UDTO`.
