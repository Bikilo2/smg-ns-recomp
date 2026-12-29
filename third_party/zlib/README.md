# zlib 1.3.1 (part)

`inflate.c`, `inftrees.c`, `inffast.c` and `adler32.c`, with the headers they include, unchanged from https://github.com/madler/zlib at `v1.3.1`.
License: [LICENSE](LICENSE). `smg/src/inflate_fast.c` compiles `inffast.c` under zlib's own prefixed name, to run natively in place
of the game's own copy of the same version; the rest is for the PNG reader in `smg/src/png_decode.h`.
