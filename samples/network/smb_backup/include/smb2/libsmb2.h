/* Stand-in for libsmb2's <smb2/libsmb2.h>: the entry points
 * network/cloud_sync/smb.c calls, each of which fake_smb.c defines
 * over its in-memory share. Prototypes follow the library's. */
#ifndef SMB_BACKUP_STANDIN_LIBSMB2_H
#define SMB_BACKUP_STANDIN_LIBSMB2_H

#include <stdint.h>
#include <smb2/smb2.h>

struct smb2_context;
struct smb2fh;

struct smb2_context *smb2_init_context(void);
void smb2_destroy_context(struct smb2_context *smb2);
const char *smb2_get_error(struct smb2_context *smb2);
void smb2_set_user(struct smb2_context *smb2, const char *user);
void smb2_set_password(struct smb2_context *smb2, const char *password);
void smb2_set_domain(struct smb2_context *smb2, const char *domain);
void smb2_set_authentication(struct smb2_context *smb2, int val);
void smb2_set_security_mode(struct smb2_context *smb2, uint16_t security_mode);
void smb2_set_timeout(struct smb2_context *smb2, int seconds);
void smb2_set_readahead(struct smb2_context *smb2, uint32_t bytes);
int smb2_connect_share(struct smb2_context *smb2, const char *server,
      const char *share, const char *user);
int smb2_disconnect_share(struct smb2_context *smb2);
int smb2_get_fd(struct smb2_context *smb2);
int smb2_get_nterror(struct smb2_context *smb2);
#ifndef SMB_TEST_PLAIN
#define SMB2_HAVE_WAS_CUT
#endif
int smb2_was_cut(struct smb2_context *smb2);
int smb2_was_told(struct smb2_context *smb2);
#ifndef SMB_TEST_PLAIN
#define SMB2_HAVE_PREVIOUS
#endif
uint64_t smb2_get_session(struct smb2_context *smb2);
void smb2_set_previous(struct smb2_context *smb2, uint64_t session);
uint32_t smb2_get_max_read_size(struct smb2_context *smb2);
uint32_t smb2_get_max_write_size(struct smb2_context *smb2);
struct smb2fh *smb2_open(struct smb2_context *smb2, const char *path, int flags);
int smb2_close(struct smb2_context *smb2, struct smb2fh *fh);
int smb2_read(struct smb2_context *smb2, struct smb2fh *fh, uint8_t *buf, uint32_t count);
int smb2_write(struct smb2_context *smb2, struct smb2fh *fh, const uint8_t *buf, uint32_t count);
int64_t smb2_lseek(struct smb2_context *smb2, struct smb2fh *fh, int64_t offset, int whence, uint64_t *current);
int smb2_fsync(struct smb2_context *smb2, struct smb2fh *fh);
int smb2_ftruncate(struct smb2_context *smb2, struct smb2fh *fh, uint64_t length);
int smb2_stat(struct smb2_context *smb2, const char *path, struct smb2_stat_64 *st);
int smb2_rename(struct smb2_context *smb2, const char *oldpath, const char *newpath);
/* net_smb2_compat.h's; the fake can refuse them, which is as without */
#ifndef SMB_TEST_PLAIN
#define SMB2_HAVE_RENAME_OVER
#endif
int smb2_rename_over(struct smb2_context *smb2, const char *oldpath, const char *newpath);
int smb2_copy(struct smb2_context *smb2, const char *from, const char *to);
/* SMB_TEST_PLAIN builds the driver as with libsmb2 itself */
#ifndef SMB_TEST_PLAIN
#define SMB2_HAVE_OPEN_READ
#endif
struct smb2fh *smb2_open_read(struct smb2_context *smb2, const char *path, struct smb2_stat_64 *st, const uint8_t **data, size_t *len, int *error);
void smb2_close_later(struct smb2_context *smb2, struct smb2fh *fh);
#ifndef SMB_TEST_PLAIN
#define SMB2_HAVE_PUT
#endif
int smb2_close_stat(struct smb2_context *smb2, struct smb2fh *fh, struct smb2_stat_64 *st);
uint8_t *smb2_put_begin(struct smb2_context *smb2, const char *path, size_t len);
int smb2_put_end(struct smb2_context *smb2, struct smb2_stat_64 *st);
int smb2_unlink(struct smb2_context *smb2, const char *path);
int smb2_mkdir(struct smb2_context *smb2, const char *path);
int smb2_rmdir(struct smb2_context *smb2, const char *path);
#ifndef SMB_TEST_PLAIN
#define SMB2_HAVE_WRITE_PLACE
#endif
uint8_t *smb2_write_place(struct smb2_context *smb2, struct smb2fh *fh, size_t *len);
int smb2_write_send(struct smb2_context *smb2, struct smb2fh *fh, size_t len);
int smb2_write_wait(struct smb2_context *smb2);
#ifndef SMB_TEST_PLAIN
#define SMB2_HAVE_MKDIR_HELD
#endif
struct smb2fh *smb2_mkdir_held(struct smb2_context *smb2, const char *path, struct smb2_stat_64 *st, int *error);

struct smb2dirent
{
   const char *name;
   struct smb2_stat_64 st;
};
struct smb2dir;
struct smb2dir *smb2_opendir(struct smb2_context *smb2, const char *path);
struct smb2dirent *smb2_readdir(struct smb2_context *smb2, struct smb2dir *dir);
#ifndef SMB_TEST_PLAIN
#define SMB2_HAVE_DIR_ENDED
#endif
int smb2_dir_ended(struct smb2dir *dir);
void smb2_closedir(struct smb2_context *smb2, struct smb2dir *dir);

#endif
