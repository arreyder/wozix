/* A2-3646: compile-time layout assertions for b59asm.s mx_zone_slot_dbl.
 *
 * The assembly addresses the real Minix v2 structures at fixed offsets
 * (fs+12 s_firstdatazone, fs+20..23 s_zones, inode+56 zone[8]) and assumes
 * a 256-entry indirect block.  Compile this file with the same generated
 * Bank-59 headers as the VFS build (scripts/test-b59-asm.sh) so a layout
 * change fails the assembly gate instead of silently corrupting metadata.
 */
#include <stddef.h>
#include "minix_ro.h"

#ifdef __mos__
_Static_assert(offsetof(mx_fs_t, s_firstdatazone) == 12,
               "b59asm mx_zone_slot_dbl expects fs->s_firstdatazone at 12");
_Static_assert(offsetof(mx_fs_t, s_zones) == 20,
               "b59asm mx_zone_slot_dbl expects fs->s_zones at 20");
_Static_assert(offsetof(mx_inode_t, zone[8]) == 56,
               "b59asm mx_zone_slot_dbl expects inode->zone[8] at 56");
_Static_assert(MX_INDIRECT_PER == 256u,
               "b59asm mx_zone_slot_dbl expects MX_INDIRECT_PER == 256");
_Static_assert(sizeof(mx_inode_t) == 64u,
               "Minix v2 inode must remain 64 bytes");
#endif

typedef int asm_test_layout_anchor;
