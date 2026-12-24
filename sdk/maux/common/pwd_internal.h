/* Private parse helpers shared by common/pwd.c, common/grp.c and their
 * host tests (A2-705). Not installed API: the public surface is
 * <pwd.h>/<grp.h>. Parsers work on in-memory file text: blank lines and
 * '#' comments are skipped, malformed lines (missing fields, non-numeric
 * ids, empty name) are skipped, over-long fields truncate safely. Records
 * are LF-separated; a trailing CR (CRLF) and trailing spaces/tabs at the
 * end of a record are stripped (A2-3555/gh#44). CR-only and Apple II
 * high-bit ($8D) files are not split into records. */
#ifndef MAUX_PWD_INTERNAL_H
#define MAUX_PWD_INTERNAL_H

#define MAUX_PWD_NAME_MAX   24
#define MAUX_PWD_PASSWD_MAX 8
#define MAUX_PWD_GECOS_MAX  32
#define MAUX_PWD_DIR_MAX    48
#define MAUX_PWD_SHELL_MAX  32
#define MAUX_GRP_MEMBERS_MAX 128
#define MAUX_GRP_MAX_MEMBERS 8

struct maux_pwd_fields {
    char name[MAUX_PWD_NAME_MAX];
    char passwd[MAUX_PWD_PASSWD_MAX];
    unsigned uid;
    unsigned gid;
    char gecos[MAUX_PWD_GECOS_MAX];
    char dir[MAUX_PWD_DIR_MAX];
    char shell[MAUX_PWD_SHELL_MAX];
};

struct maux_grp_fields {
    char name[MAUX_PWD_NAME_MAX];
    char passwd[MAUX_PWD_PASSWD_MAX];
    unsigned gid;
    char members[MAUX_GRP_MEMBERS_MAX];   /* raw comma list, may truncate */
};

/* Parse one passwd line [p,eol). 0 ok, -1 malformed. */
int maux_pwd_parse_line(const char *p, const char *eol,
                        struct maux_pwd_fields *out);
/* Parse one group line [p,eol). 0 ok, -1 malformed. */
int maux_grp_parse_line(const char *p, const char *eol,
                        struct maux_grp_fields *out);

/* Whole-text lookups over a slurped file. 0 found, -1 absent. */
int maux_pwd_find_name(const char *text, int len, const char *name,
                       struct maux_pwd_fields *out);
int maux_pwd_find_uid(const char *text, int len, unsigned uid,
                      struct maux_pwd_fields *out);
int maux_grp_find_name(const char *text, int len, const char *name,
                       struct maux_grp_fields *out);
int maux_grp_find_gid(const char *text, int len, unsigned gid,
                      struct maux_grp_fields *out);

/* Next valid entry at/after *offset (advances past it). 0 ok, -1 end. */
int maux_pwd_next(const char *text, int len, int *offset,
                  struct maux_pwd_fields *out);
int maux_grp_next(const char *text, int len, int *offset,
                  struct maux_grp_fields *out);

#endif /* MAUX_PWD_INTERNAL_H */
