/* strerror() separated from str.c so callers that only format errno
 * messages (bsort, nget, rgrep) do not pull strcasecmp/strdup/strsep/memmem. */
#include <errno.h>
#include <string.h>

#ifdef __CC65__
char *strerror(int e)
#else
const char *strerror(int e)         /* the LLVM-MOS libc declares it const */
#endif
{
    static char unk[] = "Unknown error 000";
    switch (e) {
    case 0: return "Success";
    case EPERM: return "Operation not permitted";
    case ENOENT: return "No such file or directory";
    case ESRCH: return "No such process";
    case EINTR: return "Interrupted system call";
    case EIO: return "Input/output error";
    case E2BIG: return "Argument list too long";
    case EMSGSIZE: return "Message too long";
    case ENOEXEC: return "Exec format error";
    case EBADF: return "Bad file descriptor";
    case ECHILD: return "No child processes";
    case EAGAIN: return "Resource temporarily unavailable";
    case ENOMEM: return "Cannot allocate memory";
    case EACCES: return "Permission denied";
    case EBUSY: return "Device or resource busy";
    case EEXIST: return "File exists";
    case EXDEV: return "Invalid cross-device link";
    case ENODEV: return "No such device";
    case ENOTDIR: return "Not a directory";
    case EISDIR: return "Is a directory";
    case EINVAL: return "Invalid argument";
    case EMFILE: return "Too many open files";
    case ENOTTY: return "Inappropriate ioctl for device";
    case ENOSPC: return "No space left on device";
    case ESPIPE: return "Illegal seek";
    case EROFS: return "Read-only file system";
    case EPIPE: return "Broken pipe";
    case ETIMEDOUT: return "Connection timed out";
    case ECONNREFUSED: return "Connection refused";
    case ECONNRESET: return "Connection reset";
    case ENOTCONN: return "Not connected";
    case EHOSTUNREACH: return "Host unreachable";
    case EDOM: return "Numerical argument out of domain";
    case ERANGE: return "Numerical result out of range";
    case ENAMETOOLONG: return "File name too long";
    case ENOSYS: return "Function not implemented";
    case ENOTSUP: return "Operation not supported";
    case ENOTEMPTY: return "Directory not empty";
    case EILSEQ: return "Invalid or incomplete multibyte or wide character";
    }
    {
        unsigned u = e < 0 ? (unsigned)(0u - (unsigned)e) : (unsigned)e;
        unsigned char d;
        if (u > 999u)
            u = 999u;
        for (d = '0'; u >= 100u; u -= 100u)
            ++d;
        unk[14] = (char)d;
        for (d = '0'; u >= 10u; u -= 10u)
            ++d;
        unk[15] = (char)d;
        unk[16] = (char)('0' + u);
    }
    return unk;
}
