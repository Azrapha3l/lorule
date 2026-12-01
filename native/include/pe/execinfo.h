/* glibc <execinfo.h> for the Windows PE build (native/platform/win_posix.c) */
#ifndef ALBW_PE_EXECINFO_H
#define ALBW_PE_EXECINFO_H
int backtrace(void **buffer, int size);
char **backtrace_symbols(void *const *buffer, int size);
void backtrace_symbols_fd(void *const *buffer, int size, int fd);
#endif
