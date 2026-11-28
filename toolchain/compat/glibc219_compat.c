/* Symbols that Ubuntu's prebuilt GCC 11 libstdc++.a expects from glibc >= 2.32
 * but that nizovn's glibc 2.19 (the TouchPad runtime) does not provide.
 *
 * __libc_single_threaded: libstdc++ skips atomic refcounting when this is
 * non-zero. Pinning it to 0 means "always assume multi-threaded", which is
 * always correct (just marginally slower) and never set by anyone else. */
char __libc_single_threaded = 0;
