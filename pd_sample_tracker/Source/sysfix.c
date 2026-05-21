// Stub out missing newlib syscalls for bare-metal ARM
// These are never actually called — they just satisfy the linker
#include <stdint.h>
#include <sys/stat.h>

void _close(void)  {}
void _lseek(void)  {}
void _read(void)   {}
void _write(void)  {}
void _fstat(void)  {}
void _getpid(void) {}
void _isatty(void) {}
void _kill(void)   {}
void _exit(int s)  { (void)s; while(1){} }
