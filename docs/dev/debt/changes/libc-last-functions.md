# libc

## add Functional

- [std::__1::messages<char>](../../../core/libs/prx/libc/src/LibcxxClassicFacets.cpp) (libc) - that no message catalog can be opened is inferred: the PS5 payload SDK lists no `catopen`, `catgets` or `catclose` among the exports of `libSceLibcInternal`. The classic facet follows libc++ 17 built without them: `do_open` returns -1, `do_get` a copy of the default text and `do_close` does nothing. A libc++ built with the SDK's own `catopen`, which returns 1 for every name, would return 0 from `do_open` and end the text at its first zero byte. An unreadable default or unwritable result calls `GuestFault_nid_no_patch`. Closes when: measured on a PS5
