# Reproduce the v1.0.0 ASI

Use an x86-64 Linux host with Bash, curl, tar with xz support, and sha256sum. The pinned Windows x86-64 UCRT cross-compiler is LLVM-MinGW 20261202 (Clang 23.1.7), using the Ubuntu 22.04 host archive. The build needs no game files, Steam installation, Wine prefix, or loader. [LLVM-MinGW 20261202](https://github.com/mstorsjo/llvm-mingw/releases/tag/20261202)

From the source repository root, download and verify the compiler archive before extracting it.

```bash
mkdir -p build
archive=llvm-mingw-20261202-ucrt-ubuntu-22.04-x86_64.tar.xz
curl -fL -o "build/$archive" \
  "https://github.com/mstorsjo/llvm-mingw/releases/download/20261202/$archive"
(
  cd build
  printf '%s  %s\n' a6e2251b0e80035795726afe6b8f5be7c095826ff28434188ce18c4b82f0802b "$archive" |
    sha256sum -c -
)
```

After the archive checksum passes, extract it and run the build.

```bash
mkdir -p build/toolchain
tar -xJf "build/$archive" -C build/toolchain --strip-components=1
CXX="$PWD/build/toolchain/bin/x86_64-w64-mingw32-clang++" bash build.sh
```

The script writes `build/DSR-RelationshipFix.asi` and verifies it against `ASI.sha256`. It fixes the linker timestamp through `SOURCE_DATE_EPOCH` to reproduce the validated binary. For a different output directory, pass it as the first argument to `build.sh`. A successful build ends with `DSR-RelationshipFix.asi: OK`.
