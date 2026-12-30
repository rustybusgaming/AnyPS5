# libc

## add Functional

- [std::__1::__fs::filesystem copy](../../../core/libs/prx/libc/src/LibcxxFilesystemCopy.cpp) (libc) - `create_symlinks` and `copy_symlinks` throw for the targets `symlink` throws for: an absolute one, and a `..` one the host would not follow to the same guest path. `__copy` and `__copy_file` follow [LLVM libc++ 17.0.6](https://github.com/llvm/llvm-project/blob/llvmorg-17.0.6/libcxx/src/filesystem/operations.cpp); nothing was compared with a console. As in libc++, an error while reading a directory after its first entry ends the copy without being reported, as is a failure to close a file, a target that another process creates between the check and the open is not truncated, and a recursive copy of a directory into itself is not refused. A failed read or write of the contents reports `EIO`, the error of libc++'s stream path. Imported by the dolphin core of RetroArch (PPSA99169, #5927). Closes when: `symlink` accepts every target
