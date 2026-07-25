#ifndef FS_STUB_H
#define FS_STUB_H
#include <stdint.h>
typedef uint32_t u32;
#define FILESYS_OPEN_READ 1
static inline int filesys_init(void*h,u32 n){(void)h;(void)n;return 0;}
static inline int filesys_open(const char*p,u32 f){(void)p;(void)f;return -15;}
static inline int filesys_read(int fd,void*d,u32 n){(void)fd;(void)d;(void)n;return -1;}
static inline int filesys_close(int fd){(void)fd;return 0;}
static inline int filesys_remove(const char*p){(void)p;return 0;}
static inline int filesys_save_file(const char*p,const void*s,u32 n){(void)p;(void)s;(void)n;return 0;}
static inline int filesys_load_file(const char*p,void*d,u32 c,u32*l){(void)p;(void)d;(void)c;if(l)*l=0;return -15;}
static inline const char*filesys_strerror(int rc){(void)rc;return "err";}
#endif
